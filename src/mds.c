#define _GNU_SOURCE
#include "pmtds.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/xattr.h>
#include <unistd.h>

static uint32_t next_oid = 1;

int mds_create_file(const char *mdt_dir, const char *filename,
                    uint32_t stripe_size, uint32_t stripe_count,
                    uint32_t total_osts, pmtds_layout_t *out_layout) {
    if (!mdt_dir || !filename || stripe_count == 0 ||
        stripe_count > total_osts || stripe_count > PMTDS_MAX_OSTS) {
        return -EINVAL;
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);

    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (fd < 0) {
        return -errno;
    }

    pmtds_layout_t layout = {0};
    layout.fid.seq      = 0x200000400ULL;
    layout.fid.oid      = next_oid++;
    layout.fid.ver      = 0;
    layout.stripe_size  = stripe_size ? stripe_size : PMTDS_DEFAULT_STRIPE;
    layout.stripe_count = stripe_count;

    uint32_t start_ost = layout.fid.oid % total_osts;
    for (uint32_t i = 0; i < stripe_count; i++) {
        layout.ost_indices[i] = (start_ost + i) % total_osts;
    }

    if (fsetxattr(fd, PMTDS_LOV_XATTR, &layout, sizeof(layout), 0) != 0) {
        int err = -errno;
        close(fd);
        return err;
    }

    close(fd);
    if (out_layout) {
        *out_layout = layout;
    }
    return 0;
}

int mds_get_layout(const char *mdt_dir, const char *filename,
                   pmtds_layout_t *out_layout) {
    if (!mdt_dir || !filename || !out_layout) {
        return -EINVAL;
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);

    ssize_t n = getxattr(path, PMTDS_LOV_XATTR, out_layout, sizeof(*out_layout));
    if (n < 0) {
        return -errno;
    }
    if (n != sizeof(*out_layout)) {
        return -EIO;
    }
    return 0;
}
