# PMTDSFS: Persistent Memory Tiered Distributed Storage File System

**PMTDSFS** is a high-performance distributed storage file system prototype written in pure **C11** (`gcc -std=c11 -Wall -Wextra -Werror -pedantic -pthread`). Modeled directly after **Lustre** and **DDN EXAScaler**, it separates metadata management (`mdt` in `src/mds.c`) from striped object data I/O (`ost*` via `src/lov_io.c`) and exposes a full Lustre-inspired administrative and I/O CLI (`pmtdsctl`).

---

## Key Capabilities

* **Decoupled MDT / OST Architecture:** Separates namespace, layout metadata (`mdt/`), and object ID allocation (`.next_oid`) from striped chunk storage across multiple Object Storage Targets (`ost0`, `ost1`, ...).
* **Full LOV Striping & Online Restriping:** Supports configurable `stripe_size` and `stripe_count` via `setstripe`, layout inspection via `getstripe`, and dynamic live data redistribution across new stripe geometries via `restripe` with verified checksum preservation (`cksum`).
* **Rich POSIX-Like File & Sparse I/O Semantics:** Implements `write`, `read`, `pwrite`, `pread`, `append`, `truncate` (sparse hole extension and shrink), `mv`, `cp`, `rm`, `stat`, `ls`, `cat`, and `df`.
* **LFSCK-Style Consistency & Self-Healing (`fsck` / `fsck repair`):** Detects orphaned OST objects (`obj_<oid>_<idx>`) and missing stripe objects, automatically reclaiming orphans and reconstructing missing object state during `fsck repair`.
* **Hardened Input & Path Security:** Rejects directory traversal (`../`), dotfile metadata collisions (`.next_oid`), malformed integer arguments, and overwrite races on existing targets.
* **Strict C11 & Sanitizer Verified:** Compiled cleanly with `-Wall -Wextra -Werror -pedantic` and validated under AddressSanitizer (`-fsanitize=address`) and UndefinedBehaviorSanitizer (`-fsanitize=undefined`).

---

## Repository Structure

```text
pmtdsfs/
├── include/          # Data structures and interfaces for MDS, LOV layouts, and OST I/O
├── src/
│   ├── mds.c         # Metadata Server (MDT namespace, layout attributes, OID allocation, fsck)
│   ├── lov_io.c      # Logical Object Volume (LOV) striping, sparse I/O, restripe, and checksums
│   └── main.c        # pmtdsctl CLI command parser and dispatcher
├── tests/
│   └── smoke.sh      # Comprehensive end-to-end functional, fault-injection, and security test suite
└── Makefile          # C11 release, smoke test, and ASan/UBSan build targets
```

---

## System Architecture & Lustre Mapping

PMTDSFS mirrors the decoupled control and data path design of **Lustre / DDN EXAScaler**:

| PMTDSFS Component | Lustre / DDN Equivalent | Role & Architectural Responsibility |
| :--- | :--- | :--- |
| **`src/mds.c` (`mdt/`)** | **MDS / MDT** *(Metadata Server & Target)* | Stores file metadata, permissions, and stripe layout descriptors (`stripe_size`, `stripe_count`, object mappings) decoupled from bulk data. |
| **`src/lov_io.c`** | **LOV / OSC** *(Logical Object Volume & Client)* | Translates logical file offsets into `(ost_index, object_offset)` pairs, handling multi-OST striping, sparse zero-fill reads, and `restripe` migrations. |
| **`ost0`, `ost1`, ...** | **OST** *(Object Storage Targets)* | Independent storage targets holding striped data objects (`obj_<oid>_<stripe_idx>`) for parallel throughput scaling. |
| **`pmtdsctl setstripe / getstripe`** | **`lfs setstripe` / `lfs getstripe`** | Configures per-file stripe size and stripe count on creation and inspects active OST object layouts. |
| **`pmtdsctl restripe`** | **`lfs migrate`** | Re-layouts existing file data across a new stripe size and OST count while preserving byte-for-byte integrity. |
| **`pmtdsctl fsck [repair]`** | **`lfsck` (OI Scrub & Layout Verification)** | Cross-checks MDT layout entries against OST backing objects to detect and repair orphans or missing stripe components. |
| **`pmtdsctl df`** | **`lfs df`** | Reports per-target capacity and utilization across the `MDT` and individual `OST-N` targets. |

### Architecture Diagram

```text
+-------------------------------------------------------------------+

|                     pmtdsctl CLI (src/main.c)                     |
|   setstripe | getstripe | restripe | read/write | fsck | df       |
+-----------------------------+-------------------------------------+
                              |
         +--------------------+--------------------+

         | (1) Layout & Namespace Lookup           | (2) Striped Chunk I/O
         v                                         v
+------------------------+            +-----------------------------+

|   MDS / MDT (mds.c)    |            |   LOV Stripe Engine         |
|  +------------------+  |            |        (lov_io.c)           |
|  | mdt/ Layout EAs  |  |            +---+---------+---------+-----+
|  | & OID Allocator  |  |                |         |         |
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
git clone https://github.com
cd pmtdsfs

# Build optimized C11 binary (build/pmtdsctl)
make

# Run full functional, fault-injection, and security test suite
make test

# Build and run with AddressSanitizer + UndefinedBehaviorSanitizer
make sanitize
```

### CLI Usage Examples (`pmtdsctl`)
```bash
# Initialize a cluster root and configure a 1 MiB stripe size across 4 OSTs
./build/pmtdsctl /tmp/pmtds_cluster setstripe checkpoint.bin 1048576 4

# Write a file across the striped OSTs and inspect its layout
./build/pmtdsctl /tmp/pmtds_cluster write checkpoint.bin ./local_input.bin
./build/pmtdsctl /tmp/pmtds_cluster getstripe checkpoint.bin

# Online restripe to a new geometry (stripe_size=524288, stripe_count=2) and verify checksum
./build/pmtdsctl /tmp/pmtds_cluster restripe checkpoint.bin 524288 2
./build/pmtdsctl /tmp/pmtds_cluster cksum checkpoint.bin

# Check MDT/OST utilization and run consistency verification
./build/pmtdsctl /tmp/pmtds_cluster df
./build/pmtdsctl /tmp/pmtds_cluster fsck repair
```

---

## Verified Execution & Test Coverage

Running `make test` executes `./tests/smoke.sh`, which validates 10+ MB multi-OST striping, sparse `pwrite`/`pread` holes, `truncate` expansion/shrinking, `restripe` checksum invariance, `fsck repair` recovery, and security boundary checks:

```text
\$ make test
./tests/smoke.sh
ALL TESTS PASSED

\$ make sanitize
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

1. **Lustre-Authentic LOV Striping & Offset Math (`src/lov_io.c`):**
   * Implements exact stripe-to-OST mapping, handling unaligned writes, multi-stripe spanning I/O, sparse hole zero-filling, and truncation without corrupting adjacent OST objects.
2. **Online Layout Migration (`restripe`):**
   * Re-stripes live datasets across different stripe sizes and target counts while preserving file content and `cksum` integrity, directly mirroring Lustre `lfs migrate` workflows used to rebalance hot OSTs.
3. **Storage Consistency & Self-Healing (`fsck` / `fsck repair`):**
   * Implements bidirectional verification between MDT metadata entries and OST backing objects, catching and repairing split-brain states caused by orphaned objects or missing stripe targets.
4. **Defensive Systems Programming in C11:**
   * Enforces strict path canonicalization, overflow-safe integer parsing, `-Wall -Wextra -Werror -pedantic` compilation, and clean execution under ASan and UBSan.
