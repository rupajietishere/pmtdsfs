#define _POSIX_C_SOURCE 200809L
#include "pmtds.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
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

static uint64_t obj_size_for(const pmtds_layout_t *layout, uint32_t slot,
                             uint64_t size) {
    uint64_t cycle = (uint64_t)layout->stripe_size * layout->stripe_count;
    uint64_t obj_size = (size / cycle) * layout->stripe_size;
    uint64_t rem = size % cycle;
    uint64_t slot_start = (uint64_t)slot * layout->stripe_size;
    if (rem > slot_start) {
        uint64_t extra = rem - slot_start;
        obj_size += extra < layout->stripe_size ? extra : layout->stripe_size;
    }
    return obj_size;
}

static int truncate_objects(const char *root, const pmtds_layout_t *layout,
                            uint64_t size) {
    for (uint32_t i = 0; i < layout->stripe_count; i++) {
        uint64_t obj_size = obj_size_for(layout, i, size);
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

static int obj_referenced(const char *mdt_dir, uint32_t ost, const char *name) {
    DIR *d = opendir(mdt_dir);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        pmtds_layout_t layout;
        if (mds_get_layout(mdt_dir, e->d_name, &layout) != 0) continue;
        for (uint32_t i = 0; i < layout.stripe_count; i++) {
            char expect[128];
            snprintf(expect, sizeof(expect), "obj_%llx_%u",
                     (unsigned long long)layout.fid.seq, layout.fid.oid);
            if (layout.ost_indices[i] == ost && strcmp(expect, name) == 0)
                found = 1;
        }
    }
    closedir(d);
    return found;
}

static int valid_name(const char *s) {
    return s && s[0] != '\0' && s[0] != '.' && strchr(s, '/') == NULL;
}

static int copy_file(const char *root, const char *mdt_dir, const char *src,
                     const char *dst, uint32_t stripe_size,
                     uint32_t stripe_count, uint64_t *out_size) {
    pmtds_layout_t src_layout, dst_layout;
    uint64_t fsize = 0;
    if (mds_get_layout(mdt_dir, src, &src_layout) != 0 ||
        mds_get_size(mdt_dir, src, &fsize) != 0) return -1;
    if (stripe_size == 0) stripe_size = src_layout.stripe_size;
    if (stripe_count == 0) stripe_count = src_layout.stripe_count;
    int rc = mds_create_file(mdt_dir, dst, stripe_size, stripe_count,
                             TOTAL_OSTS, &dst_layout);
    if (rc != 0) return rc;
    for (uint32_t i = 0; i < dst_layout.stripe_count; i++) {
        char obj[512];
        if (snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                     dst_layout.ost_indices[i],
                     (unsigned long long)dst_layout.fid.seq,
                     dst_layout.fid.oid) >= (int)sizeof(obj)) return -1;
        FILE *o = fopen(obj, "ab");
        if (!o) return -1;
        fclose(o);
    }
    uint8_t *buf = malloc(65536);
    if (!buf) return -1;
    uint64_t done = 0;
    int failed = 0;
    while (done < fsize && !failed) {
        size_t want = (fsize - done < 65536) ? (size_t)(fsize - done) : 65536;
        ssize_t n = lov_pread(root, &src_layout, buf, want, done);
        if (n <= 0 || lov_pwrite(root, &dst_layout, buf, (size_t)n, done) != n)
            failed = 1;
        else
            done += (uint64_t)n;
    }
    free(buf);
    if (failed || mds_set_size(mdt_dir, dst, fsize) != 0) return -1;
    *out_size = fsize;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <root> <ls|df|fsck|stat|rm|mv|cp|restripe|setstripe|getstripe|write|pwrite|append|read|pread|cat|cksum|truncate> [file] [args...]\n", argv[0]);
        return 1;
    }

    const char *root = argv[1], *cmd = argv[2], *file = (argc >= 4) ? argv[3] : NULL;
    if (file && !valid_name(file)) {
        fprintf(stderr, "invalid filename: %s\n", file);
        return 1;
    }
    ensure_cluster_dirs(root);

    char mdt_dir[512];
    snprintf(mdt_dir, sizeof(mdt_dir), "%s/mdt", root);

    if (strcmp(cmd, "df") == 0) {
        uint64_t total_logical = 0, total_alloc = 0;
        for (uint32_t ost = 0; ost < TOTAL_OSTS; ost++) {
            char dir[512];
            if (snprintf(dir, sizeof(dir), "%s/ost%u", root, ost) >= (int)sizeof(dir))
                return 1;
            DIR *d = opendir(dir);
            if (!d) { perror(dir); return 1; }
            uint64_t logical = 0, alloc = 0;
            int objects = 0;
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (strncmp(e->d_name, "obj_", 4) != 0) continue;
                char obj[512];
                if (snprintf(obj, sizeof(obj), "%s/%s", dir, e->d_name) >= (int)sizeof(obj))
                    continue;
                struct stat st;
                if (stat(obj, &st) != 0) continue;
                objects++;
                logical += (uint64_t)st.st_size;
                alloc += (uint64_t)st.st_blocks * 512;
            }
            closedir(d);
            total_logical += logical;
            total_alloc += alloc;
            printf("OST-%u: %d objects, %llu logical, %llu allocated\n", ost,
                   objects, (unsigned long long)logical,
                   (unsigned long long)alloc);
        }
        int files = 0;
        uint64_t file_bytes = 0;
        DIR *d = opendir(mdt_dir);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (e->d_name[0] == '.') continue;
                uint64_t sz = 0;
                mds_get_size(mdt_dir, e->d_name, &sz);
                files++;
                file_bytes += sz;
            }
            closedir(d);
        }
        printf("MDT: %d files, %llu bytes\n", files,
               (unsigned long long)file_bytes);
        printf("Total: %llu logical, %llu allocated\n",
               (unsigned long long)total_logical,
               (unsigned long long)total_alloc);
        return 0;
    }

    if (strcmp(cmd, "fsck") == 0) {
        int repair = (file && strcmp(file, "repair") == 0);
        if (file && !repair) {
            fprintf(stderr, "usage: fsck [repair]\n"); return 1;
        }
        int errors = 0, files = 0, objects = 0, fixed = 0;
        DIR *d = opendir(mdt_dir);
        if (!d) { perror(mdt_dir); return 1; }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            files++;
            pmtds_layout_t layout;
            uint64_t fsize = 0;
            if (mds_get_layout(mdt_dir, e->d_name, &layout) != 0) {
                printf("ERROR %s: missing or bad layout\n", e->d_name);
                errors++;
                continue;
            }
            mds_get_size(mdt_dir, e->d_name, &fsize);
            if (layout.stripe_size == 0 || layout.stripe_count == 0 ||
                layout.stripe_count > TOTAL_OSTS) {
                printf("ERROR %s: bad stripe geometry %u/%u\n", e->d_name,
                       layout.stripe_size, layout.stripe_count);
                errors++;
                continue;
            }
            for (uint32_t i = 0; i < layout.stripe_count; i++) {
                char obj[512];
                snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                         layout.ost_indices[i],
                         (unsigned long long)layout.fid.seq, layout.fid.oid);
                struct stat st;
                if (stat(obj, &st) != 0) {
                    if (repair) {
                        int fd = open(obj, O_CREAT | O_WRONLY, 0644);
                        if (fd >= 0) {
                            close(fd); fixed++;
                            printf("FIXED %s: created missing %s\n", e->d_name, obj);
                            continue;
                        }
                    }
                    printf("ERROR %s: missing object %s\n", e->d_name, obj);
                    errors++;
                    continue;
                }
                objects++;
                uint64_t expect = obj_size_for(&layout, i, fsize);
                if ((uint64_t)st.st_size > expect) {
                    if (repair && truncate(obj, (off_t)expect) == 0) {
                        fixed++;
                        printf("FIXED %s: truncated %s to %llu\n", e->d_name,
                               obj, (unsigned long long)expect);
                    } else {
                        printf("ERROR %s: %s size %lld > expected %llu\n",
                               e->d_name, obj, (long long)st.st_size,
                               (unsigned long long)expect);
                        errors++;
                    }
                }
            }
        }
        closedir(d);
        for (uint32_t ost = 0; ost < TOTAL_OSTS; ost++) {
            char dir[512];
            snprintf(dir, sizeof(dir), "%s/ost%u", root, ost);
            DIR *od = opendir(dir);
            if (!od) continue;
            while ((e = readdir(od)) != NULL) {
                if (strncmp(e->d_name, "obj_", 4) != 0) continue;
                if (!obj_referenced(mdt_dir, ost, e->d_name)) {
                    char obj[512];
                    if (snprintf(obj, sizeof(obj), "%s/%s", dir, e->d_name)
                            >= (int)sizeof(obj)) {
                        printf("ERROR path too long: %s/%s\n", dir, e->d_name);
                        errors++;
                        continue;
                    }
                    if (repair && unlink(obj) == 0) {
                        fixed++;
                        printf("FIXED removed orphan %s\n", obj);
                    } else {
                        printf("ERROR orphan object %s\n", obj);
                        errors++;
                    }
                }
            }
            closedir(od);
        }
        printf("fsck: %d files, %d objects, %d errors, %d fixed\n",
               files, objects, errors, fixed);
        return errors ? 1 : 0;
    }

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

    if (strcmp(cmd, "mv") == 0 && argc >= 5) {
        if (!valid_name(argv[4])) {
            fprintf(stderr, "invalid filename: %s\n", argv[4]); return 1;
        }
        char src[512], dst[512];
        if (snprintf(src, sizeof(src), "%s/%s", mdt_dir, file) >= (int)sizeof(src) ||
            snprintf(dst, sizeof(dst), "%s/%s", mdt_dir, argv[4]) >= (int)sizeof(dst))
            return 1;
        if (link(src, dst) != 0) {
            fprintf(stderr, "mv error: %s\n", strerror(errno)); return 1;
        }
        if (unlink(src) != 0) {
            fprintf(stderr, "mv error: %s\n", strerror(errno)); return 1;
        }
        printf("Renamed %s to %s\n", file, argv[4]);
        return 0;
    }

    if (strcmp(cmd, "cp") == 0 && argc >= 5) {
        if (!valid_name(argv[4])) {
            fprintf(stderr, "invalid filename: %s\n", argv[4]); return 1;
        }
        uint64_t fsize = 0;
        int rc = copy_file(root, mdt_dir, file, argv[4], 0, 0, &fsize);
        if (rc != 0) {
            fprintf(stderr, "cp error: %s\n", rc < -1 ? strerror(-rc) : "failed");
            return 1;
        }
        printf("Copied %s to %s (%llu bytes)\n", file, argv[4],
               (unsigned long long)fsize);
        return 0;
    }

    if (strcmp(cmd, "restripe") == 0 && argc >= 6) {
        uint64_t stripe_size, stripe_count;
        if (parse_u64(argv[4], &stripe_size) != 0 || stripe_size > UINT32_MAX ||
            parse_u64(argv[5], &stripe_count) != 0 || stripe_count > UINT32_MAX ||
            stripe_count == 0 || stripe_count > TOTAL_OSTS) {
            fprintf(stderr, "invalid stripe argument\n"); return 1;
        }
        pmtds_layout_t old_layout;
        if (mds_get_layout(mdt_dir, file, &old_layout) != 0) return 1;
        char tmp[300], old_path[512], tmp_path[512], file_path[512];
        if (snprintf(tmp, sizeof(tmp), "%s.restripe-tmp", file) >= (int)sizeof(tmp))
            return 1;
        uint64_t fsize = 0;
        if (copy_file(root, mdt_dir, file, tmp, (uint32_t)stripe_size,
                      (uint32_t)stripe_count, &fsize) != 0) {
            fprintf(stderr, "restripe error: copy failed (tmp exists?)\n");
            return 1;
        }
        if (snprintf(old_path, sizeof(old_path), "%s/.restripe-old-%u",
                     mdt_dir, old_layout.fid.oid) >= (int)sizeof(old_path) ||
            snprintf(tmp_path, sizeof(tmp_path), "%s/%s", mdt_dir, tmp) >= (int)sizeof(tmp_path) ||
            snprintf(file_path, sizeof(file_path), "%s/%s", mdt_dir, file) >= (int)sizeof(file_path))
            return 1;
        if (rename(file_path, old_path) != 0) { perror("restripe"); return 1; }
        if (rename(tmp_path, file_path) != 0) {
            rename(old_path, file_path);
            perror("restripe");
            return 1;
        }
        for (uint32_t i = 0; i < old_layout.stripe_count; i++) {
            char obj[512];
            if (snprintf(obj, sizeof(obj), "%s/ost%u/obj_%llx_%u", root,
                         old_layout.ost_indices[i],
                         (unsigned long long)old_layout.fid.seq,
                         old_layout.fid.oid) < (int)sizeof(obj))
                unlink(obj);
        }
        unlink(old_path);
        printf("Restriped %s to %llu/%llu (%llu bytes)\n", file,
               (unsigned long long)stripe_size,
               (unsigned long long)stripe_count,
               (unsigned long long)fsize);
        return 0;
    }

    if (strcmp(cmd, "cat") == 0) {
        pmtds_layout_t layout;
        uint64_t fsize = 0;
        if (mds_get_layout(mdt_dir, file, &layout) != 0 ||
            mds_get_size(mdt_dir, file, &fsize) != 0) return 1;
        uint8_t *buf = malloc(65536);
        if (!buf) return 1;
        uint64_t done = 0;
        int failed = 0;
        while (done < fsize && !failed) {
            size_t want = (fsize - done < 65536) ? (size_t)(fsize - done) : 65536;
            ssize_t n = lov_pread(root, &layout, buf, want, done);
            if (n <= 0 || fwrite(buf, 1, (size_t)n, stdout) != (size_t)n)
                failed = 1;
            else
                done += (uint64_t)n;
        }
        free(buf);
        if (failed || fflush(stdout) != 0) return 1;
        return 0;
    }

    if (strcmp(cmd, "cksum") == 0) {
        pmtds_layout_t layout;
        uint64_t fsize = 0;
        if (mds_get_layout(mdt_dir, file, &layout) != 0 ||
            mds_get_size(mdt_dir, file, &fsize) != 0) return 1;
        uint8_t *buf = malloc(65536);
        if (!buf) return 1;
        uint32_t crc = 0xFFFFFFFFu;
        uint64_t done = 0;
        int failed = 0;
        while (done < fsize && !failed) {
            size_t want = (fsize - done < 65536) ? (size_t)(fsize - done) : 65536;
            ssize_t n = lov_pread(root, &layout, buf, want, done);
            if (n <= 0) { failed = 1; break; }
            for (ssize_t i = 0; i < n; i++) {
                crc ^= buf[i];
                for (int k = 0; k < 8; k++)
                    crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
            }
            done += (uint64_t)n;
        }
        free(buf);
        if (failed) return 1;
        printf("%08x %llu %s\n", crc ^ 0xFFFFFFFFu,
               (unsigned long long)fsize, file);
        return 0;
    }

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
    bool is_append = (strcmp(cmd, "append") == 0);
    if ((strcmp(cmd, "write") == 0 || is_pwrite || is_append) && argc >= 5) {
        uint64_t offset = 0;
        if (is_pwrite && argc >= 6 && parse_u64(argv[5], &offset) != 0) {
            fprintf(stderr, "invalid offset: %s\n", argv[5]); return 1;
        }
        pmtds_layout_t layout;
        if (mds_get_layout(mdt_dir, file, &layout) != 0) return 1;
        if (is_append && mds_get_size(mdt_dir, file, &offset) != 0) return 1;
        FILE *in = fopen(argv[4], "rb");
        if (!in) return 1;
        uint8_t *buf = malloc(65536);
        if (!buf) { fclose(in); return 1; }
        uint64_t done = 0;
        ssize_t w = 0;
        int failed = 0;
        while (!failed) {
            size_t n = fread(buf, 1, 65536, in);
            if (n == 0) {
                if (ferror(in)) failed = 1;
                break;
            }
            ssize_t pw = lov_pwrite(root, &layout, buf, n, offset + done);
            if (pw != (ssize_t)n) { failed = 1; w = pw; break; }
            done += n;
        }
        fclose(in);
        free(buf);
        if (failed) {
            fprintf(stderr, "write error: %s\n",
                    strerror(w < 0 ? (int)-w : EIO));
            return 1;
        }
        w = (ssize_t)done;
        uint64_t new_size = offset + (uint64_t)w;
        if (is_pwrite || is_append) {
            uint64_t old_size = 0;
            mds_get_size(mdt_dir, file, &old_size);
            if (old_size > new_size) new_size = old_size;
        }
        if (!is_pwrite && !is_append && truncate_objects(root, &layout, new_size) != 0) return 1;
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
        FILE *out = fopen(argv[4], "wb");
        if (!out) return 1;
        uint8_t *buf = malloc(65536);
        if (!buf) { fclose(out); return 1; }
        uint64_t done = 0;
        int failed = 0;
        while (done < len && !failed) {
            size_t want = (len - done < 65536) ? (size_t)(len - done) : 65536;
            ssize_t n = lov_pread(root, &layout, buf, want, offset + done);
            if (n <= 0 || fwrite(buf, 1, (size_t)n, out) != (size_t)n)
                failed = 1;
            else
                done += (uint64_t)n;
        }
        free(buf);
        if (fclose(out) != 0) failed = 1;
        if (failed) { fprintf(stderr, "read error\n"); return 1; }
        printf("Reassembled %llu bytes from %u OSTs\n",
               (unsigned long long)done, layout.stripe_count);
        return 0;
    }

    fprintf(stderr, "Invalid arguments\n");
    return 1;
}
