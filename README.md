# pmtdsfs — Parallel Multi-Target Data Striping Filesystem

A user-space C11 prototype modeling disaggregated parallel filesystem architecture (inspired by Lustre's MDS/OST separation and LOV striping layer).

`pmtdsfs` decouples the **metadata control path** from the **parallel data I/O path**:
- **MDT (Metadata Target):** Stores stub inodes and persists file stripe layouts (`FID`, `stripe_size`, `stripe_count`, and target `OST` indices) inside **Ext4 extended attributes (`user.pmtds.lov`)** via `fsetxattr()`/`getxattr()`.
- **LOV Client Striping Layer:** Queries the MDT once for the file layout, slices arbitrary `pread`/`pwrite` byte ranges at stripe boundaries, and dispatches concurrent `pthread` workers directly to target OST object files.
- **OST (Object Storage Targets):** Independent backing object stores (`ost0..ostN`) holding flat object slices (`obj_<seq>_<oid>`).

## Architecture

```text
+-----------------------------------------------------------------------+

|                         CLIENT (pmtdsctl / LOV)                       |
|                                                                       |
|  1. setstripe / getstripe (Control Path)                              |
|     |                                                                 |
|     v                                                                 |
|  +-----------------------------------+                                |
|  | MDT (Ext4 Extended Attributes)    |                                |
|  |  - Assigns FID [seq:oid:ver]      |                                |
|  |  - Stores pmtds_layout_t in xattr |                                |
|  +-----------------------------------+                                |
|     |                                                                 |
|     | Returns { stripe_size: 1MB, stripe_count: 4, OSTs: [1,2,3,0] }  |
|     v                                                                 |
|  2. lov_pwrite / lov_pread (Parallel pthread Data Path)               |
|     Slices logical offset across stripe boundaries -> parallel I/O:   |
|                                                                       |
|     +---> [0..1MB, 4..5MB] ---> OST-1/obj_200000400_1 (2.0 MB)        |
|     +---> [1..2MB, 5..6MB] ---> OST-2/obj_200000400_1 (2.0 MB)        |
|     +---> [2..3MB, 6..7MB] ---> OST-3/obj_200000400_1 (2.0 MB)        |
|     +---> [3..4MB, 7..8MB] ---> OST-0/obj_200000400_1 (2.0 MB)        |
+-----------------------------------------------------------------------+
```

## Build & Run

Requires `gcc` with C11/POSIX thread support and an `ext4` (or `xattr`-enabled) directory for the MDT.

```bash
make

# 1. Create a file striped across 4 OSTs with a 1 MB stripe size
./build/pmtdsctl ~/pmtds_cluster setstripe model_weights.bin 1048576 4

# 2. Inspect the FID and stripe layout persisted in the MDT xattr
./build/pmtdsctl ~/pmtds_cluster getstripe model_weights.bin

# 3. Stripe an 8 MB payload in parallel across OST-0..3
dd if=/dev/urandom of=/tmp/sample.bin bs=1M count=8 status=none
./build/pmtdsctl ~/pmtds_cluster write model_weights.bin /tmp/sample.bin

# 4. Reassemble from OSTs and verify SHA-256 integrity
./build/pmtdsctl ~/pmtds_cluster read model_weights.bin /tmp/restored.bin 8388608
sha256sum /tmp/sample.bin /tmp/restored.bin
```
