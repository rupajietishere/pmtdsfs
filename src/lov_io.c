#define _POSIX_C_SOURCE 200809L
#include "pmtds.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const char *ost_root;
    pmtds_fid_t fid;
    uint32_t    ost_id;
    uint64_t    obj_offset;
    uint8_t    *buf_ptr;
    size_t      len;
    bool        is_write;
    ssize_t     result;
} stripe_task_t;

static void map_offset_to_ost(const pmtds_layout_t *layout, uint64_t file_offset,
                              uint32_t *out_ost_id, uint64_t *out_obj_offset,
                              size_t *out_chunk_space) {
    uint64_t stripe_sz    = layout->stripe_size;
    uint64_t stripe_num   = file_offset / stripe_sz;
    uint64_t offset_in_st = file_offset % stripe_sz;

    uint32_t slot         = (uint32_t)(stripe_num % layout->stripe_count);
    uint64_t stripe_round = stripe_num / layout->stripe_count;

    *out_ost_id      = layout->ost_indices[slot];
    *out_obj_offset  = (stripe_round * stripe_sz) + offset_in_st;
    *out_chunk_space = (size_t)(stripe_sz - offset_in_st);
}

static void *ost_worker(void *arg) {
    stripe_task_t *task = (stripe_task_t *)arg;

    char obj_path[512];
    snprintf(obj_path, sizeof(obj_path), "%s/ost%u/obj_%llx_%u",
             task->ost_root, task->ost_id,
             (unsigned long long)task->fid.seq, task->fid.oid);

    int flags = task->is_write ? (O_CREAT | O_WRONLY) : O_RDONLY;
    int fd = open(obj_path, flags, 0644);
    if (fd < 0) {
        task->result = -errno;
        return NULL;
    }

    size_t done = 0;
    while (done < task->len) {
        ssize_t n = task->is_write
            ? pwrite(fd, task->buf_ptr + done, task->len - done,
                     (off_t)(task->obj_offset + done))
            : pread(fd, task->buf_ptr + done, task->len - done,
                    (off_t)(task->obj_offset + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            task->result = -errno;
            close(fd);
            return NULL;
        }
        if (n == 0) {
            if (task->is_write) { task->result = -EIO; close(fd); return NULL; }
            memset(task->buf_ptr + done, 0, task->len - done);
            done = task->len;
            break;
        }
        done += (size_t)n;
    }
    close(fd);
    task->result = (ssize_t)done;
    return NULL;
}

static ssize_t dispatch_parallel_io(const char *ost_root, const pmtds_layout_t *layout,
                                    uint8_t *buf, size_t count, uint64_t file_offset,
                                    bool is_write) {
    if (!ost_root || !layout || !buf) return -EINVAL;
    if (count == 0) return 0;

    size_t num_tasks = 0, scanned = 0;
    while (scanned < count) {
        uint32_t ost_id; uint64_t obj_off; size_t space;
        map_offset_to_ost(layout, file_offset + scanned, &ost_id, &obj_off, &space);
        size_t step = (count - scanned > space) ? space : (count - scanned);
        scanned += step;
        num_tasks++;
    }

    stripe_task_t *tasks = calloc(num_tasks, sizeof(stripe_task_t));
    pthread_t *threads   = calloc(num_tasks, sizeof(pthread_t));
    if (!tasks || !threads) {
        free(tasks); free(threads);
        return -ENOMEM;
    }

    size_t cursor = 0;
    for (size_t i = 0; i < num_tasks; i++) {
        uint32_t ost_id; uint64_t obj_off; size_t space;
        map_offset_to_ost(layout, file_offset + cursor, &ost_id, &obj_off, &space);
        size_t step = (count - cursor > space) ? space : (count - cursor);

        tasks[i] = (stripe_task_t){
            .ost_root = ost_root, .fid = layout->fid, .ost_id = ost_id,
            .obj_offset = obj_off, .buf_ptr = buf + cursor,
            .len = step, .is_write = is_write, .result = 0
        };
        cursor += step;
    }

    size_t spawned = 0;
    for (; spawned < num_tasks; spawned++) {
        if (pthread_create(&threads[spawned], NULL, ost_worker, &tasks[spawned]) != 0) break;
    }
    for (size_t i = 0; i < spawned; i++) pthread_join(threads[i], NULL);

    ssize_t total = 0;
    for (size_t i = 0; i < spawned; i++) {
        if (tasks[i].result < 0) {
            fprintf(stderr, "OST-%u %s failed at object offset %llu: %s\n",
                    tasks[i].ost_id, tasks[i].is_write ? "write" : "read",
                    (unsigned long long)tasks[i].obj_offset,
                    strerror((int)-tasks[i].result));
            total = tasks[i].result; break;
        }
        total += tasks[i].result;
        if ((size_t)tasks[i].result < tasks[i].len) break;
    }

    free(threads); free(tasks);
    return total;
}

ssize_t lov_pwrite(const char *ost_root, const pmtds_layout_t *layout,
                   const void *buf, size_t count, uint64_t file_offset) {
    return dispatch_parallel_io(ost_root, layout, (uint8_t *)buf, count, file_offset, true);
}

ssize_t lov_pread(const char *ost_root, const pmtds_layout_t *layout,
                  void *buf, size_t count, uint64_t file_offset) {
    return dispatch_parallel_io(ost_root, layout, (uint8_t *)buf, count, file_offset, false);
}
