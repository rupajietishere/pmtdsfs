#define _POSIX_C_SOURCE 200809L
#include "pmtds.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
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

    ssize_t n = task->is_write
                    ? pwrite(fd, task->buf_ptr, task->len, (off_t)task->obj_offset)
                    : pread(fd, task->buf_ptr, task->len, (off_t)task->obj_offset);
    close(fd);

    task->result = (n < 0) ? -errno : n;
    return NULL;
}

static ssize_t dispatch_parallel_io(const char *ost_root, const pmtds_layout_t *layout,
                                    uint8_t *buf, size_t count, uint64_t file_offset,
                                    bool is_write) {
    if (!ost_root || !layout || !buf || count == 0) {
        return -EINVAL;
    }

    size_t num_tasks = 0;
    size_t scanned = 0;
    while (scanned < count) {
        uint32_t ost_id = 0;
        uint64_t obj_off = 0;
        size_t space = 0;
        map_offset_to_ost(layout, file_offset + scanned, &ost_id, &obj_off, &space);

        size_t step = count - scanned;
        if (step > space) {
            step = space;
        }
        scanned += step;
        num_tasks++;
    }

    stripe_task_t *tasks = calloc(num_tasks, sizeof(stripe_task_t));
    pthread_t *threads   = calloc(num_tasks, sizeof(pthread_t));
    if (!tasks || !threads) {
        free(tasks);
        free(threads);
        return -ENOMEM;
    }

    size_t offset_cursor = 0;
    for (size_t i = 0; i < num_tasks; i++) {
        uint32_t ost_id = 0;
        uint64_t obj_off = 0;
        size_t space = 0;
        map_offset_to_ost(layout, file_offset + offset_cursor, &ost_id, &obj_off, &space);

        size_t step = count - offset_cursor;
        if (step > space) {
            step = space;
        }

        tasks[i] = (stripe_task_t){
            .ost_root   = ost_root,
            .fid        = layout->fid,
            .ost_id     = ost_id,
            .obj_offset = obj_off,
            .buf_ptr    = buf + offset_cursor,
            .len        = step,
            .is_write   = is_write,
            .result     = 0
        };
        offset_cursor += step;
    }

    size_t spawned = 0;
    for (; spawned < num_tasks; spawned++) {
        if (pthread_create(&threads[spawned], NULL, ost_worker, &tasks[spawned]) != 0) {
            break;
        }
    }

    for (size_t i = 0; i < spawned; i++) {
        pthread_join(threads[i], NULL);
    }

    ssize_t total = 0;
    for (size_t i = 0; i < spawned; i++) {
        if (tasks[i].result < 0) {
            total = tasks[i].result;
            break;
        }
        total += tasks[i].result;
        if ((size_t)tasks[i].result < tasks[i].len) {
            break;
        }
    }

    free(threads);
    free(tasks);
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
