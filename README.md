# pmtdsfs: Persistent Memory Tiered Distributed Storage File System

**pmtdsfs** is a high-performance distributed storage file system prototype written in pure **C11** (`gcc -std=c11 -Wall -Wextra -Werror -pedantic -pthread`). Modeled directly after **Lustre** and **DDN EXAScaler**, it implements Lustre-style **File Identifiers (FIDs)** (`[seq:oid:ver]`), decoupled metadata (`MDT`) and striped object storage (`OST-0`..`OST-N`), online layout migration (`restripe`), and bidirectional `fsck` self-healing via `pmtdsctl`.

---

## Key Capabilities

* **Lustre-Style FID & Decoupled MDT/OST Architecture:** Assigns structured 128-bit style File Identifiers (`[0x200000400:0x1:0x0]`) and separates namespace/layout metadata (`mdt/`) from striped object storage across multiple Object Storage Targets (`OST-0`, `OST-1`, ...).
* **LOV Striping & Online Restriping (`restripe`):** Supports configurable `stripe_size` and `stripe_count` via `setstripe`, rotating target placement (`OST-1, OST-2`), and live data re-striping with atomic FID sequence increment (`0x1` -> `0x2`) and verified checksum invariance (`cksum`).
* **Sparse File & Logical vs. Allocated Space Accounting:** Implements `write`, `read`, `pwrite`, `pread`, `append`, and `truncate` with sparse hole semantics, accurately tracking both logical file size and physical allocated OST bytes in `df`.
* **LFSCK-Style Consistency & Self-Healing (`fsck` / `fsck repair`):** Cross-checks MDT metadata entries against OST backing objects to detect orphaned objects and missing stripe components, repairing cluster state automatically.
* **Hardened Input & Path Security:** Rejects directory traversal (`../`), internal metadata dotfile collisions (`.next_oid`), negative offsets, and integer overflows.
* **Strict C11 & Sanitizer Verified:** Compiled cleanly with `-Wall -Wextra -Werror -pedantic` and validated under AddressSanitizer (`-fsanitize=address`) and UndefinedBehaviorSanitizer (`-fsanitize=undefined`).

---

## Repository Structure

```text
pmtdsfs/
├── include/          # Data structures and interfaces for MDS, FIDs, LOV layouts, and OST I/O
├── src/
│   ├── mds.c         # Metadata Server (MDT namespace, FID allocator, layout attributes, fsck)
│   ├── lov_io.c      # Logical Object Volume (LOV) striping, sparse I/O, restripe, and checksums
│   └── main.c        # pmtdsctl CLI command parser and dispatcher
├── scripts/          # Helper automation scripts
├── tests/
│   └── smoke.sh      # Comprehensive end-to-end functional, fault-injection, and security test suite
└── Makefile          # C11 release, smoke test, and ASan/UBSan build targets
```

---

## System Architecture & Lustre Mapping

pmtdsfs mirrors the decoupled control and data path design of **Lustre / DDN EXAScaler**:

| pmtdsfs Component | Lustre / DDN Equivalent | Role & Architectural Responsibility |
| :--- | :--- | :--- |
| **`src/mds.c` (`mdt/`)** | **MDS / MDT** *(Metadata Server & Target)* | Manages namespace entries, allocates sequence/OID File Identifiers (`[0x200000400:0x1:0x0]`), and stores stripe layout descriptors. |
| **`src/lov_io.c`** | **LOV / OSC** *(Logical Object Volume & Client)* | Translates logical file offsets into `(ost_index, object_offset)` pairs, handles multi-OST striping, sparse zero-fill reads, and `restripe` migrations. |
| **`OST-0` .. `OST-N`** | **OST** *(Object Storage Targets)* | Independent storage targets holding striped data objects for parallel bandwidth scaling and balanced target utilization. |
| **`pmtdsctl setstripe / getstripe`** | **`lfs setstripe` / `lfs getstripe`** | Configures per-file `stripe_size` and `stripe_count` on creation and inspects FIDs and target OST mappings. |
| **`pmtdsctl restripe`** | **`lfs migrate`** | Re-layouts existing file data across a new stripe geometry, incrementing the FID OID (`0x1` -> `0x2`) while preserving byte-for-byte checksums. |
| **`pmtdsctl fsck [repair]`** | **`lfsck` (OI Scrub & Layout Verification)** | Verifies MDT-to-OST object consistency (`files`, `objects`, `errors`, `fixed`) and repairs orphan or missing object anomalies. |
| **`pmtdsctl df`** | **`lfs df`** | Reports per-target object counts alongside logical and allocated byte usage across `OST-N` and `MDT`. |

### Architecture Diagram

```text
+-------------------------------------------------------------------+

|                     pmtdsctl CLI (src/main.c)                     |
|   setstripe | getstripe | restripe | read/write | fsck | df       |
+-----------------------------+-------------------------------------+
                              |
         +--------------------+--------------------+

         | (1) FID & Layout Lookup                 | (2) Striped Chunk I/O
         v                                         v
+------------------------+            +-----------------------------+

|   MDS / MDT (mds.c)    |            |   LOV Stripe Engine         |
|  +------------------+  |            |        (lov_io.c)           |
|  | FID [seq:oid:ver]|  |            +---+---------+---------+-----+
|  | & Layout EAs     |  |                |         |         |
|  +------------------+  |                v         v         v
+------------------------+            +-------+ +-------+ +-------+

                                      | OST-0 | | OST-1 | | OST-2 |
                                      | obj_* | | obj_* | | obj_* |
                                      +-------+ +-------+ +-------+
```

---

## Build & Quick Start

### Compilation & Verification
```bash
git clone https://github.comrupajietishere/pmtdsfs.git

cd pmtdsfs

# Build optimized C11 binary (build/pmtdsctl)
make

# Run full functional, fault-injection, and security test suite
make test

# Build and run with AddressSanitizer + UndefinedBehaviorSanitizer
make sanitize
```

---

## Verified Execution Output

### 1. Live Cluster Striping, `df`, Online `restripe`, and `fsck`
```text
$ ./build/pmtdsctl /tmp/cl setstripe model.ckpt 1048576 4
File: model.ckpt | FID: [0x200000400:0x1:0x0] | stripe_size: 1048576 B | stripe_count: 4
Target OSTs: OST-0, OST-1, OST-2, OST-3

$ ./build/pmtdsctl /tmp/cl write model.ckpt ./sample.bin
Striped 4194304 bytes across 4 OSTs

$ ./build/pmtdsctl /tmp/cl df
OST-0: 1 objects, 1048576 logical, 1048576 allocated
OST-1: 1 objects, 1048576 logical, 1048576 allocated
OST-2: 1 objects, 1048576 logical, 1048576 allocated
OST-3: 1 objects, 1048576 logical, 1048576 allocated
MDT: 1 files, 4194304 bytes
Total: 4194304 logical, 4194304 allocated

$ ./build/pmtdsctl /tmp/cl cksum model.ckpt
6cd3d9c3 4194304 model.ckpt

$ ./build/pmtdsctl /tmp/cl restripe model.ckpt 524288 2
Restriped model.ckpt to 524288/2 (4194304 bytes)

$ ./build/pmtdsctl /tmp/cl getstripe model.ckpt
File: model.ckpt | FID: [0x200000400:0x2:0x0] | stripe_size: 524288 B | stripe_count: 2
Target OSTs: OST-1, OST-2

$ ./build/pmtdsctl /tmp/cl cksum model.ckpt
6cd3d9c3 4194304 model.ckpt

$ ./build/pmtdsctl /tmp/cl fsck
fsck: 1 files, 2 objects, 0 errors, 0 fixed
```

### 2. Automated Smoke & Sanitizer Verification (`make test` / `make sanitize`)
```text
$ make test
./tests/smoke.sh
ALL TESTS PASSED

$ make sanitize
gcc -std=c11 -O2 -Wall -Wextra -Werror -pedantic -pthread -Iinclude -O1 -g -fsanitize=address,undefined src/mds.c src/lov_io.c src/main.c -o build/pmtdsctl-asan
BIN=./build/pmtdsctl-asan ./tests/smoke.sh
ALL TESTS PASSED
```

### Scenarios Verified in `tests/smoke.sh`
* **Multi-OST Striped I/O:** Verified 10 MiB+ (`10,485,763` bytes) random binary transfers across 4 OSTs with 1 MiB stripes (`cmp` byte-exact match).
* **Sparse Files & Partial Offsets:** Verified `pwrite` at non-zero offsets creating zero-filled sparse holes, `pread` boundary reads past EOF, and `truncate` both shrinking and extending files.
* **Online Restriping Integrity:** Verified `restripe` across changing geometries (`4x2 -> 3x3 -> 5x2`) with identical `cksum` digests before and after migration.
* **Fault Injection & `fsck repair`:** Simulated missing OST stripe objects (`obj_*`) and injected orphaned objects (`obj_deadbeef_998`), confirming `fsck` detects both anomalies and `fsck repair` restores cluster consistency.
* **Security & Input Validation:** Confirmed rejection of path traversal (`../evil.txt`), internal metadata dotfile access (`.next_oid`), negative offsets, and integer overflow inputs.

---

## DDN / HPC Storage Engineering Highlights

If you are reviewing this project in the context of **DataDirect Networks (DDN)** or parallel file system engineering, here are the core distributed storage problems addressed in this C11 codebase:

1. **Lustre-Authentic FID & LOV Striping (`src/mds.c`, `src/lov_io.c`):**
   * Implements structured File Identifiers (`[0x200000400:0x1:0x0]`), rotating target OST selection (`OST-1, OST-2`) to avoid OST-0 hotspots, and exact stripe-to-OST offset math for unaligned and multi-stripe spanning I/O.
2. **Atomic Online Layout Migration (`restripe`):**
   * Re-stripes live datasets across different stripe sizes and target counts while allocating a new FID OID (`0x1` -> `0x2`) and preserving byte-for-byte `cksum` integrity (`6cd3d9c3`), mirroring Lustre `lfs migrate` workflows.
3. **Storage Consistency & Self-Healing (`fsck` / `fsck repair`):**
   * Implements bidirectional verification between MDT metadata entries and OST backing objects, catching and repairing split-brain states caused by orphaned objects or missing stripe targets.
4. **Defensive Systems Programming in C11:**
   * Enforces strict path canonicalization, overflow-safe integer parsing, `-Wall -Wextra -Werror -pedantic` compilation, and clean execution under ASan and UBSan.
