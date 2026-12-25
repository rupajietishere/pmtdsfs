# pmtdsfs (Parallel Multi-Target Data Striping Filesystem)

[![CI](https://github.com/rupajietishere/pmtdsfs/actions/workflows/ci.yml/badge.svg)](https://github.com/rupajietishere/pmtdsfs/actions/workflows/ci.yml)

`pmtdsfs` is a C11 user-space storage engine that demonstrates how parallel filesystems (like Lustre) separate file metadata from bulk data I/O.

Instead of storing file data and metadata together on one server, `pmtdsfs` splits them into two independent paths:

1. **Metadata Control Path (MDT):** Creates a lightweight stub file on an Ext4 filesystem, assigns a unique File Identifier (`FID`), and saves the file's striping layout inside an Ext4 extended attribute (`user.pmtds.lov`).
2. **Parallel Data Path (LOV + OSTs):** Reads the striping layout once, splits `pread()` and `pwrite()` byte ranges across stripe boundaries, and spawns parallel `pthread` workers to read and write data directly across multiple Object Storage Targets (`OST-0` through `OST-3`).

---

## Architecture Overview

```text
+-----------------------------------------------------------------------+

|                         CLIENT (pmtdsctl / LOV)                       |
|                                                                       |
|  1. setstripe / getstripe (Metadata Control Path)                     |
|     |                                                                 |
|     v                                                                 |
|  +-----------------------------------+                                |
|  | MDT (Ext4 Extended Attributes)    |                                |
|  |  - Assigns FID [seq:oid:ver]      |                                |
|  |  - Stores stripe layout in xattr  |                                |
|  +-----------------------------------+                                |
|     |                                                                 |
|     | Returns: { stripe_size: 1MB, stripe_count: 4, OSTs: } |
|     v                                                                 |
|  2. lov_pwrite / lov_pread (Parallel pthread Data Path)               |
|     Splits file offsets at 1MB boundaries and writes concurrently:    |
|                                                                       |
|     +---> [0..1MB, 4..5MB] ---> OST-1/obj_200000400_1 (2.0 MB)        |
|     +---> [1..2MB, 5..6MB] ---> OST-2/obj_200000400_1 (2.0 MB)        |
|     +---> [2..3MB, 6..7MB] ---> OST-3/obj_200000400_1 (2.0 MB)        |
|     +---> [3..4MB, 7..8MB] ---> OST-0/obj_200000400_1 (2.0 MB)        |
+-----------------------------------------------------------------------+
```

---

## Key Features

* **Decoupled Metadata and Data:** The MDT only handles file creation and layout lookups, keeping metadata out of the bulk data path.
* **Ext4 Extended Attribute Storage:** Uses `fsetxattr()` and `getxattr()` to persist striping metadata (`pmtds_layout_t`) directly on MDT inodes.
* **Multi-Threaded Striping I/O:** Uses POSIX threads (`pthread`) with `pread()` and `pwrite()` to transfer stripe chunks across multiple OST directories concurrently.
* **Partial I/O and Holes:** `pwrite`/`pread` at arbitrary offsets, sparse holes read back as zeros, and `truncate` grows or shrinks every stripe object to match.
* **Consistency Checking:** `fsck` reports missing objects, oversized (stale-tail) objects, and orphan objects; `fsck repair` recreates, truncates, or removes them.
* **Hotspot Avoidance:** Rotates the starting OST index (`oid % total_osts`) when creating files so small, single-stripe files do not overload `OST-0`.

---

## Project Structure

```text
pmtdsfs/
├── include/
│   └── pmtds.h        # FID, stripe layout structs, and public API
├── src/
│   ├── mds.c          # MDT stub creation and Ext4 xattr layout storage
│   ├── lov_io.c       # Offset-to-OST mapping and parallel pthread I/O
│   └── main.c         # CLI tool (pmtdsctl): all commands below
└── Makefile           # Strict C11 build (-Wall -Wextra -Werror -pedantic -pthread)
```

---

## Quick Start

### Prerequisites
* `gcc` with C11 and POSIX threads (`-pthread`)
* A Linux filesystem with `user.*` extended attributes enabled (such as `ext4` or `xfs`) for the MDT directory

### Build and Run

```bash
# 1. Compile the binary
make

# 2. Create an 8MB random test file
dd if=/dev/urandom of=/tmp/sample.bin bs=1M count=8 status=none

# 3. Create a striped file layout (1MB stripe size across 4 OSTs)
./build/pmtdsctl ~/pmtds_cluster setstripe model_weights.bin 1048576 4

# 4. Inspect the FID and target OSTs stored in the MDT xattr
./build/pmtdsctl ~/pmtds_cluster getstripe model_weights.bin

# 5. Write the 8MB file in parallel across OST-0..3
./build/pmtdsctl ~/pmtds_cluster write model_weights.bin /tmp/sample.bin

# 6. Read back from the OSTs and verify SHA-256 data integrity
./build/pmtdsctl ~/pmtds_cluster read model_weights.bin /tmp/restored.bin
sha256sum /tmp/sample.bin /tmp/restored.bin
```

---

## Commands

All commands take the cluster root first: `pmtdsctl <root> <command> [args...]`.
Filenames are flat (no `/`, no leading `.`); `setstripe` and `mv` refuse to overwrite an existing file.

| Command | Description |
| --- | --- |
| `ls` | List files with sizes |
| `df` | Per-OST object count, logical and allocated bytes |
| `setstripe <file> <stripe_size> <stripe_count>` | Create file with a stripe layout (size 0 = 1 MiB default) |
| `getstripe <file>` | Show FID, stripe size/count, target OSTs |
| `stat <file>` | `getstripe` plus file size |
| `write <file> <local>` | Replace file contents with a local file |
| `pwrite <file> <local> <offset>` | Write a local file at a byte offset |
| `append <file> <local>` | Append a local file at end of file |
| `read <file> <local> [length]` | Read whole file (or `length` bytes) to a local file |
| `pread <file> <local> <offset> [length]` | Read from a byte offset |
| `cat <file>` | Write file contents to stdout |
| `cksum <file>` | Print CRC32, size, and name |
| `truncate <file> <size>` | Grow (zero-filled) or shrink the file |
| `mv <old> <new>` | Rename, keeping FID and stripe objects |
| `cp <src> <dst>` | Copy to a new FID with the same stripe geometry |
| `restripe <file> <stripe_size> <stripe_count>` | Rewrite a file with a new stripe geometry |
| `rm <file>` | Delete metadata and all stripe objects |
| `fsck [repair]` | Check missing/oversized/orphan objects, optionally fix them |

## Tests

    make test   # builds, then runs tests/smoke.sh in a temp cluster

The smoke suite covers round-trip striping at several geometries, partial overwrites, holes, truncate grow/shrink, parallel-write correctness, path-traversal and bad-argument rejection, and `fsck` detection and repair of orphan and missing objects.
