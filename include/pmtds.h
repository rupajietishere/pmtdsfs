#ifndef PMTDS_H
#define PMTDS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define PMTDS_MAX_OSTS       8U
#define PMTDS_DEFAULT_STRIPE (1024U * 1024U)
#define PMTDS_LOV_XATTR      "user.pmtds.lov"

typedef struct {
    uint64_t seq;
    uint32_t oid;
    uint32_t ver;
} pmtds_fid_t;

typedef struct {
    pmtds_fid_t fid;
    uint32_t stripe_size;
    uint32_t stripe_count;
    uint32_t ost_indices[PMTDS_MAX_OSTS];
} pmtds_layout_t;

int     mds_create_file(const char *mdt_dir, const char *filename,
                        uint32_t stripe_size, uint32_t stripe_count,
                        uint32_t total_osts, pmtds_layout_t *out_layout);
int     mds_get_layout(const char *mdt_dir, const char *filename,
                       pmtds_layout_t *out_layout);
int     mds_set_size(const char *mdt_dir, const char *filename, uint64_t size);
int     mds_get_size(const char *mdt_dir, const char *filename, uint64_t *out_size);
ssize_t lov_pwrite(const char *ost_root, const pmtds_layout_t *layout,
                   const void *buf, size_t count, uint64_t file_offset);
ssize_t lov_pread(const char *ost_root, const pmtds_layout_t *layout,
                  void *buf, size_t count, uint64_t file_offset);

#endif /* PMTDS_H */
