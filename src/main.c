#define _POSIX_C_SOURCE 200809L
#include "pmtds.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

static void print_layout(const char *filename, const pmtds_layout_t *l) {
    printf("File: %s | FID: [0x%llx:0x%x:0x%x] | stripe_size: %u B | stripe_count: %u\n",
           filename,
           (unsigned long long)l->fid.seq, l->fid.oid, l->fid.ver,
           l->stripe_size, l->stripe_count);
    printf("Target OSTs: ");
    for (uint32_t i = 0; i < l->stripe_count; i++) {
        printf("OST-%u%s", l->ost_indices[i], (i + 1 < l->stripe_count) ? ", " : "\n");
    }
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr,
                "Usage:\n"
                "  %s <cluster_root> setstripe <filename> <stripe_size> <stripe_count>\n"
                "  %s <cluster_root> getstripe <filename>\n"
                "  %s <cluster_root> write     <filename> <source_local_file>\n"
                "  %s <cluster_root> read      <filename> <dest_local_file> <byte_len>\n",
                argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    const char *root = argv[1];
    const char *cmd  = argv[2];
    const char *file = argv[3];

    ensure_cluster_dirs(root);

    char mdt_dir[512];
    snprintf(mdt_dir, sizeof(mdt_dir), "%s/mdt", root);

    if (strcmp(cmd, "setstripe") == 0) {
        if (argc < 6) {
            fprintf(stderr, "setstripe requires <stripe_size> and <stripe_count>\n");
            return 1;
        }
        uint32_t stripe_sz  = (uint32_t)strtoul(argv[4], NULL, 10);
        uint32_t stripe_cnt = (uint32_t)strtoul(argv[5], NULL, 10);

        pmtds_layout_t layout;
        int rc = mds_create_file(mdt_dir, file, stripe_sz, stripe_cnt, TOTAL_OSTS, &layout);
        if (rc != 0) {
            fprintf(stderr, "mds_create_file failed: %s\n", strerror(-rc));
            return 1;
        }
        print_layout(file, &layout);
        return 0;
    }

    if (strcmp(cmd, "getstripe") == 0) {
        pmtds_layout_t layout;
        int rc = mds_get_layout(mdt_dir, file, &layout);
        if (rc != 0) {
            fprintf(stderr, "mds_get_layout failed: %s\n", strerror(-rc));
            return 1;
        }
        print_layout(file, &layout);
        return 0;
    }

    if (strcmp(cmd, "write") == 0) {
        if (argc < 5) {
            fprintf(stderr, "write requires <source_local_file>\n");
            return 1;
        }
        pmtds_layout_t layout;
        int rc = mds_get_layout(mdt_dir, file, &layout);
        if (rc != 0) {
            fprintf(stderr, "File not found on MDT (run setstripe first): %s\n", strerror(-rc));
            return 1;
        }

        FILE *in = fopen(argv[4], "rb");
        if (!in) {
            perror("fopen source");
            return 1;
        }

        fseek(in, 0, SEEK_END);
        long sz = ftell(in);
        fseek(in, 0, SEEK_SET);

        uint8_t *buf = malloc((size_t)sz);
        if (!buf || fread(buf, 1, (size_t)sz, in) != (size_t)sz) {
            fprintf(stderr, "Failed to read source file\n");
            fclose(in);
            free(buf);
            return 1;
        }
        fclose(in);

        ssize_t written = lov_pwrite(root, &layout, buf, (size_t)sz, 0);
        free(buf);
        if (written < 0) {
            fprintf(stderr, "lov_pwrite failed: %s\n", strerror((int)-written));
            return 1;
        }
        printf("Striped %zd bytes across %u OSTs\n", written, layout.stripe_count);
        return 0;
    }

    if (strcmp(cmd, "read") == 0) {
        if (argc < 6) {
            fprintf(stderr, "read requires <dest_local_file> and <byte_len>\n");
            return 1;
        }
        size_t len = (size_t)strtoull(argv[5], NULL, 10);

        pmtds_layout_t layout;
        int rc = mds_get_layout(mdt_dir, file, &layout);
        if (rc != 0) {
            fprintf(stderr, "mds_get_layout failed: %s\n", strerror(-rc));
            return 1;
        }

        uint8_t *buf = calloc(1, len);
        ssize_t n = lov_pread(root, &layout, buf, len, 0);
        if (n < 0) {
            fprintf(stderr, "lov_pread failed: %s\n", strerror((int)-n));
            free(buf);
            return 1;
        }

        FILE *out = fopen(argv[4], "wb");
        if (!out) {
            perror("fopen dest");
            free(buf);
            return 1;
        }
        fwrite(buf, 1, (size_t)n, out);
        fclose(out);
        free(buf);
        printf("Reassembled %zd bytes from %u OSTs\n", n, layout.stripe_count);
        return 0;
    }

    fprintf(stderr, "Unknown command: %s\n", cmd);
    return 1;
}
