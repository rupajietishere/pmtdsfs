#define _GNU_SOURCE
#include "pmtds.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

static uint32_t load_next_oid(const char *mdt_dir) {
    char path[512];
    snprintf(path, sizeof(path), "%s/.next_oid", mdt_dir);

    FILE *f = fopen(path, "r");
    if (!f) return 1;

    uint32_t oid = 1;
    if (fscanf(f, "%u", &oid) != 1 || oid == 0)
        oid = 1;
    fclose(f);
    return oid;
}

static int save_next_oid(const char *mdt_dir, uint32_t oid) {
    char path[512];
    snprintf(path, sizeof(path), "%s/.next_oid", mdt_dir);

    FILE *f = fopen(path, "w");
    if (!f) return -errno;

    fprintf(f, "%u\n", oid);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    return 0;
}

int mds_create_file(const char *mdt_dir, const char *filename,
                    uint32_t stripe_size, uint32_t stripe_count,
                    uint32_t total_osts, pmtds_layout_t *out_layout) {
    if (!mdt_dir || !filename || stripe_count == 0 ||
        stripe_count > total_osts || stripe_count > PMTDS_MAX_OSTS) {
        return -EINVAL;
    }

    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);

    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
    if (fd < 0) return -errno;

    uint32_t oid = load_next_oid(mdt_dir);
    int rc = save_next_oid(mdt_dir, oid + 1);
    if (rc != 0) { close(fd); unlink(path); return rc; }

    pmtds_layout_t layout = {0};
    layout.fid.seq      = 0x200000400ULL;
    layout.fid.oid      = oid;
    layout.fid.ver      = 0;
    layout.stripe_size  = stripe_size ? stripe_size : PMTDS_DEFAULT_STRIPE;
    layout.stripe_count = stripe_count;

    uint32_t start_ost = (oid - 1) % total_osts;
    for (uint32_t i = 0; i < stripe_count; i++) {
        layout.ost_indices[i] = (start_ost + i) % total_osts;
    }

    if (fsetxattr(fd, PMTDS_LOV_XATTR, &layout, sizeof(layout), 0) != 0) {
        int err = -errno;
        close(fd);
        unlink(path);
        return err;
    }

    close(fd);
    if (out_layout) *out_layout = layout;
    return 0;
}

int mds_get_layout(const char *mdt_dir, const char *filename,
                   pmtds_layout_t *out_layout) {
    if (!mdt_dir || !filename || !out_layout) return -EINVAL;

    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);

    ssize_t n = getxattr(path, PMTDS_LOV_XATTR, out_layout, sizeof(*out_layout));
    if (n < 0) return -errno;
    if (n != sizeof(*out_layout)) return -EIO;
    return 0;
}

int mds_set_size(const char *mdt_dir, const char *filename, uint64_t size) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);
    if (truncate(path, (off_t)size) != 0) return -errno;
    return 0;
}

int mds_get_size(const char *mdt_dir, const char *filename, uint64_t *out_size) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", mdt_dir, filename);
    struct stat st;
    if (stat(path, &st) != 0) return -errno;
    *out_size = (uint64_t)st.st_size;
    return 0;
}
