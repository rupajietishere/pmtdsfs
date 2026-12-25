#define _POSIX_C_SOURCE 200809L
#include "pmtds.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TOTAL_OSTS 4U

static void ensure_cluster_dirs(const char *root) {
    char path[512];
    mkdir(root, 0755);
    snprintf(path, sizeof(path), "%s/mdt", root);
    mkdir(path, 0755);
    for (uint32_t i = 0; i < TOTAL_OSTS; i++) {
        snprintf(path, sizeof(path), "%s/ost%u", root, i);
        mkdir(path, 0755);
    }
}


static int parse_u64(const char *s, uint64_t *out) {
    if (!s || s[0] < '0' || s[0] > '9') return -1;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno == ERANGE || !end || *end != '\0') return -1;
    *out = (uint64_t)v;
    return 0;
}

static int truncate_objects(const char *root, const pmtds_layout_t *layout,
                            uint64_t size) {
    uint64_t cycle = (uint64_t)layout->stripe_size * layout->stripe_count;
    for (uint32_t i = 0; i < layout->stripe_count; i++) {
        uint64_t obj_size = (size / cycle) * layout->stripe_size;
        uint64_t rem = size % cycle;
        uint64_t slot_start = (uint64_t)i * layout->stripe_size;
        if (rem > slot_start) {
            uint64_t extra = rem - slot_start;
            obj_size += extra < layout->stripe_size ? extra : layout->stripe_size;
        }
        char obj[512];
        snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                 layout->ost_indices[i],
                 (unsigned long long)layout->fid.seq, layout->fid.oid);
        if (truncate(obj, (off_t)obj_size) != 0) {
            fprintf(stderr, "OST-%u truncate %s: %s\n",
                    layout->ost_indices[i], obj, strerror(errno));
            return 1;
        }
    }
    return 0;
}

static void print_layout(const char *filename, const pmtds_layout_t *l) {
    printf("File: %s | FID: [0x%llx:0x%x:0x%x] | stripe_size: %u B | stripe_count: %u\n",
           filename, (unsigned long long)l->fid.seq, l->fid.oid, l->fid.ver,
           l->stripe_size, l->stripe_count);
    printf("Target OSTs: ");
    for (uint32_t i = 0; i < l->stripe_count; i++) {
        printf("OST-%u%s", l->ost_indices[i], (i + 1 < l->stripe_count) ? ", " : "\n");
    }
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <root> <ls|stat|rm|setstripe|getstripe|write|pwrite|read|pread|truncate> [file] [args...]\n", argv[0]);
        return 1;
    }

    const char *root = argv[1], *cmd = argv[2], *file = (argc >= 4) ? argv[3] : NULL;
    if (file && (file[0] == '\0' || file[0] == '.' || strchr(file, '/') != NULL)) {
        fprintf(stderr, "invalid filename: %s\n", file);
        return 1;
    }
    ensure_cluster_dirs(root);

    char mdt_dir[512];
    snprintf(mdt_dir, sizeof(mdt_dir), "%s/mdt", root);

    if (strcmp(cmd, "ls") == 0) {
        DIR *d = opendir(mdt_dir);
        if (!d) return 1;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            uint64_t sz = 0;
            mds_get_size(mdt_dir, e->d_name, &sz);
            printf("%10llu  %s\n", (unsigned long long)sz, e->d_name);
        }
        closedir(d);
        return 0;
    }

    if (!file) { fprintf(stderr, "missing file\n"); return 1; }

    if (strcmp(cmd, "stat") == 0) {
        pmtds_layout_t layout; uint64_t sz = 0;
        if (mds_get_layout(mdt_dir, file, &layout) != 0) return 1;
        if (mds_get_size(mdt_dir, file, &sz) != 0) return 1;
        print_layout(file, &layout);
        printf("Size: %llu bytes\n", (unsigned long long)sz);
        return 0;
    }

    if (strcmp(cmd, "rm") == 0) {
        pmtds_layout_t layout;
        if (mds_get_layout(mdt_dir, file, &layout) != 0) return 1;
        for (uint32_t i = 0; i < layout.stripe_count; i++) {
            char obj[512];
            if (snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                         layout.ost_indices[i],
                         (unsigned long long)layout.fid.seq, layout.fid.oid)
                    >= (int)sizeof(obj)) return 1;
            unlink(obj);
        }
        char path[512];
        if (snprintf(path, sizeof(path), "%s/%s", mdt_dir, file)
                >= (int)sizeof(path)) return 1;
        if (unlink(path) != 0) return 1;
        printf("Removed %s\n", file);
        return 0;
    }

    if (strcmp(cmd, "setstripe") == 0 && argc >= 6) {
        uint64_t stripe_size, stripe_count;
        if (parse_u64(argv[4], &stripe_size) != 0 || stripe_size > UINT32_MAX ||
            parse_u64(argv[5], &stripe_count) != 0 || stripe_count > UINT32_MAX) {
            fprintf(stderr, "invalid stripe argument\n"); return 1;
        }
        pmtds_layout_t layout;
        int rc = mds_create_file(mdt_dir, file, (uint32_t)stripe_size,
                                 (uint32_t)stripe_count, TOTAL_OSTS, &layout);
        if (rc != 0) { fprintf(stderr, "setstripe error: %s\n", strerror(-rc)); return 1; }
        for (uint32_t i = 0; i < layout.stripe_count; i++) {
            char obj[512];
            snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                     layout.ost_indices[i],
                     (unsigned long long)layout.fid.seq, layout.fid.oid);
            FILE *o = fopen(obj, "ab");
            if (!o) { fprintf(stderr, "OST-%u create %s: %s\n",
                              layout.ost_indices[i], obj, strerror(errno)); return 1; }
            fclose(o);
        }
        print_layout(file, &layout);
        return 0;
    }

    if (strcmp(cmd, "getstripe") == 0) {
        pmtds_layout_t layout;
        int rc = mds_get_layout(mdt_dir, file, &layout);
        if (rc != 0) { fprintf(stderr, "getstripe error: %s\n", strerror(-rc)); return 1; }
        print_layout(file, &layout);
        return 0;
    }

    if (strcmp(cmd, "truncate") == 0 && argc >= 5) {
        uint64_t size;
        if (parse_u64(argv[4], &size) != 0) {
            fprintf(stderr, "invalid size: %s\n", argv[4]); return 1;
        }
        pmtds_layout_t layout;
        int rc = mds_get_layout(mdt_dir, file, &layout);
        if (rc != 0) { fprintf(stderr, "truncate error: %s\n", strerror(-rc)); return 1; }
        if (truncate_objects(root, &layout, size) != 0) return 1;
        rc = mds_set_size(mdt_dir, file, size);
        if (rc != 0) { fprintf(stderr, "truncate error: %s\n", strerror(-rc)); return 1; }
        printf("Truncated %s to %llu bytes\n", file, (unsigned long long)size);
        return 0;
    }

    bool is_pwrite = (strcmp(cmd, "pwrite") == 0);
    if ((strcmp(cmd, "write") == 0 || is_pwrite) && argc >= 5) {
        uint64_t offset = 0;
        if (is_pwrite && argc >= 6 && parse_u64(argv[5], &offset) != 0) {
            fprintf(stderr, "invalid offset: %s\n", argv[5]); return 1;
        }
        pmtds_layout_t layout;
        if (mds_get_layout(mdt_dir, file, &layout) != 0) return 1;
        FILE *in = fopen(argv[4], "rb");
        if (!in) return 1;
        fseek(in, 0, SEEK_END);
        long sz = ftell(in);
        fseek(in, 0, SEEK_SET);
        uint8_t *buf = malloc((size_t)sz);
        if (!buf || fread(buf, 1, (size_t)sz, in) != (size_t)sz) { fclose(in); free(buf); return 1; }
        fclose(in);
        ssize_t w = lov_pwrite(root, &layout, buf, (size_t)sz, offset);
        free(buf);
        if (w < 0) { fprintf(stderr, "write error: %s\n", strerror((int)-w)); return 1; }
        uint64_t new_size = offset + (uint64_t)w;
        if (is_pwrite) {
            uint64_t old_size = 0;
            mds_get_size(mdt_dir, file, &old_size);
            if (old_size > new_size) new_size = old_size;
        }
        if (!is_pwrite && truncate_objects(root, &layout, new_size) != 0) return 1;
        if (mds_set_size(mdt_dir, file, new_size) != 0) return 1;
        printf("Striped %zd bytes across %u OSTs\n", w, layout.stripe_count);
        return 0;
    }

    bool is_pread = (strcmp(cmd, "pread") == 0);
    if ((strcmp(cmd, "read") == 0 || is_pread) && argc >= 5) {
        uint64_t offset = 0;
        if (is_pread && argc >= 6 && parse_u64(argv[5], &offset) != 0) {
            fprintf(stderr, "invalid offset: %s\n", argv[5]); return 1;
        }
        int len_arg = is_pread ? 6 : 5;
        uint64_t fsize = 0;
        if (mds_get_size(mdt_dir, file, &fsize) != 0) return 1;
        size_t len = (offset < fsize) ? (size_t)(fsize - offset) : 0;
        if (argc > len_arg) {
            uint64_t want;
            if (parse_u64(argv[len_arg], &want) != 0) {
                fprintf(stderr, "invalid length: %s\n", argv[len_arg]); return 1;
            }
            if (want < len) len = (size_t)want;
        }
        pmtds_layout_t layout;
        if (mds_get_layout(mdt_dir, file, &layout) != 0) return 1;
        uint8_t *buf = calloc(1, len ? len : 1);
        ssize_t n = lov_pread(root, &layout, buf, len, offset);
        if (n < 0) { fprintf(stderr, "read error: %s\n", strerror((int)-n)); free(buf); return 1; }
        FILE *out = fopen(argv[4], "wb");
        if (!out) { free(buf); return 1; }
        fwrite(buf, 1, (size_t)n, out);
        fclose(out); free(buf);
        printf("Reassembled %zd bytes from %u OSTs\n", n, layout.stripe_count);
        return 0;
    }

    fprintf(stderr, "Invalid arguments\n");
    return 1;
}
