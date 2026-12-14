/*
 * Streaming download helpers for Neko Browse v2.
 *
 * - bnet_file_sink_*: 32 KiB buffered writer over pxe_create/pxe_write/pxe_close
 * - bnet_download_to_file(): synchronous URL -> file with progress/cancel
 * - bnet_download_*: asynchronous download job on its own 128 KiB stack thread
 */
#include "browser_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pxe/fs.h>
#include <pxe/sys.h>
#include <pxe/thread.h>

#include "netutil.h"

#define BNET_SINK_BUF_CAP (32u * 1024u)
#define BNET_DOWNLOAD_TIMEOUT_MS (30 * 60 * 1000)

int bnet_file_sink_open(bnet_file_sink_t* sink, const char* path) {
    if (!sink || !path || !path[0]) return BNET_ERR_INVALID;
    memset(sink, 0, sizeof(*sink));
    sink->fd = -1;
    if (strlen(path) >= sizeof(sink->path)) return BNET_ERR_INVALID;
    snprintf(sink->path, sizeof(sink->path), "%s", path);
    int fd = pxe_create(path);
    if (fd < 0) return BNET_ERR_IO;
    sink->fd = fd;
    sink->buf = (uint8_t*)malloc(BNET_SINK_BUF_CAP);
    if (!sink->buf) {
        pxe_close(fd);
        sink->fd = -1;
        return BNET_ERR_NOMEM;
    }
    sink->cap = BNET_SINK_BUF_CAP;
    sink->used = 0;
    return BNET_OK;
}

static int sink_flush(bnet_file_sink_t* sink) {
    if (!sink || sink->fd < 0) return -1;
    size_t off = 0;
    while (off < sink->used) {
        int n = pxe_write(sink->fd, sink->buf + off, sink->used - off);
        if (n <= 0) {
            sink->failed = 1;
            return -1;
        }
        off += (size_t)n;
    }
    sink->used = 0;
    return 0;
}

int bnet_file_sink_write(bnet_file_sink_t* sink, const void* data, size_t len) {
    if (!sink || sink->failed || sink->fd < 0) return BNET_ERR_IO;
    const uint8_t* p = (const uint8_t*)data;
    while (len > 0) {
        if (sink->used == sink->cap) {
            if (sink_flush(sink) != 0) return BNET_ERR_IO;
        }
        size_t space = sink->cap - sink->used;
        size_t take = len < space ? len : space;
        memcpy(sink->buf + sink->used, p, take);
        sink->used += take;
        sink->total += take;
        p += take;
        len -= take;
    }
    return BNET_OK;
}

int bnet_file_sink_finish(bnet_file_sink_t* sink, int commit) {
    if (!sink) return BNET_ERR_INVALID;
    int ok = 1;
    if (commit) {
        if (sink_flush(sink) != 0) ok = 0;
    }
    if (sink->fd >= 0) {
        int rc = pxe_close(sink->fd);
        sink->fd = -1;
        if (commit && rc < 0) ok = 0;
    }
    free(sink->buf);
    sink->buf = NULL;
    sink->used = 0;
    sink->cap = 0;
    if (!commit || !ok) {
        (void)pxe_unlink(sink->path);
    }
    if (!commit) return BNET_OK;
    return ok ? BNET_OK : BNET_ERR_IO;
}

/* =========================================================================
 * Synchronous helper
 * ========================================================================= */

typedef struct {
    bnet_file_sink_t sink;
    void (*progress)(void* user, uint64_t received, int64_t total);
    void* user;
} dl_sync_ctx_t;

static int dl_sync_stream(void* user, const uint8_t* data, size_t len) {
    dl_sync_ctx_t* c = (dl_sync_ctx_t*)user;
    return bnet_file_sink_write(&c->sink, data, len) == BNET_OK ? 0 : 1;
}

static void dl_sync_progress(void* user, uint64_t received, int64_t total) {
    dl_sync_ctx_t* c = (dl_sync_ctx_t*)user;
    if (c->progress) c->progress(c->user, received, total);
}

int bnet_download_to_file(const char* url, const char* dest_path,
                          void (*progress)(void* user, uint64_t received, int64_t total),
                          void* progress_user,
                          int (*canceled)(void* user), void* cancel_user,
                          char* final_url, size_t final_url_cap) {
    if (!url || !dest_path) return BNET_ERR_INVALID;
    dl_sync_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.progress = progress;
    ctx.user = progress_user;
    int rc = bnet_file_sink_open(&ctx.sink, dest_path);
    if (rc != BNET_OK) return rc;
    bnet_request_t req;
    bnet_request_init(&req);
    req.method = BNET_METHOD_GET;
    req.follow_redirects = 1;
    req.timeout_ms = BNET_DOWNLOAD_TIMEOUT_MS;
    req.stream = dl_sync_stream;
    req.stream_user = &ctx;
    req.progress = dl_sync_progress;
    req.progress_user = &ctx;
    req.is_canceled = canceled;
    req.cancel_user = cancel_user;
    rc = bnet_fetch(url, &req, NULL, NULL);
    if (rc == BNET_OK && ctx.sink.failed) rc = BNET_ERR_IO;
    int frc = bnet_file_sink_finish(&ctx.sink, rc == BNET_OK);
    if (rc == BNET_OK && frc != BNET_OK) rc = frc;
    if (final_url && final_url_cap) snprintf(final_url, final_url_cap, "%s", req.final_url);
    return rc;
}

/* =========================================================================
 * Asynchronous download job
 * ========================================================================= */

struct bnet_download {
    pxe_thread_t tid;
    pxe_mutex_t lock;
    int state;
    int cancel;
    int thread_started;
    uint64_t received;
    int64_t total;
    char final_url[BNET_MAX_URL];
    int status;
    char error[BNET_MAX_ERROR];
    char dest_path[260];
    char url[BNET_MAX_URL];
    bnet_download_progress_fn progress;
    void* user;
};

typedef struct {
    bnet_file_sink_t sink;
    bnet_download_t* job;
} dl_job_ctx_t;

static int dl_job_canceled(void* user) {
    bnet_download_t* job = (bnet_download_t*)user;
    return __atomic_load_n(&job->cancel, __ATOMIC_ACQUIRE);
}

static int dl_job_stream(void* user, const uint8_t* data, size_t len) {
    dl_job_ctx_t* c = (dl_job_ctx_t*)user;
    return bnet_file_sink_write(&c->sink, data, len) == BNET_OK ? 0 : 1;
}

static void dl_job_progress(void* user, uint64_t received, int64_t total) {
    bnet_download_t* job = (bnet_download_t*)user;
    pxe_mutex_lock(&job->lock);
    job->received = received;
    job->total = total;
    bnet_download_progress_fn cb = job->progress;
    void* cb_user = job->user;
    pxe_mutex_unlock(&job->lock);
    if (cb) cb(cb_user, received, total, BNET_DL_RUNNING);
}

static void* dl_job_thread(void* arg) {
    bnet_download_t* job = (bnet_download_t*)arg;
    dl_job_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.job = job;
    bnet_request_t req;
    bnet_request_init(&req);
    req.method = BNET_METHOD_GET;
    req.follow_redirects = 1;
    req.timeout_ms = BNET_DOWNLOAD_TIMEOUT_MS;
    req.stream = dl_job_stream;
    req.stream_user = &ctx;
    req.progress = dl_job_progress;
    req.progress_user = job;
    req.is_canceled = dl_job_canceled;
    req.cancel_user = job;

    int rc = bnet_file_sink_open(&ctx.sink, job->dest_path);
    if (rc == BNET_OK) {
        rc = bnet_fetch(job->url, &req, NULL, NULL);
        if (rc == BNET_OK && ctx.sink.failed) {
            rc = BNET_ERR_IO;
            bnet_copy_error(req.error, sizeof(req.error), "writing destination file failed");
        }
        if (rc == BNET_OK) {
            int frc = bnet_file_sink_finish(&ctx.sink, 1);
            if (frc != BNET_OK) {
                rc = frc;
                bnet_copy_error(req.error, sizeof(req.error), "finalizing destination file failed");
            }
        } else {
            bnet_file_sink_finish(&ctx.sink, 0);
        }
    }
    int canceled = __atomic_load_n(&job->cancel, __ATOMIC_ACQUIRE);
    int state;
    if (rc == BNET_OK) state = BNET_DL_DONE;
    else if (canceled || rc == BNET_ERR_ABORTED) state = BNET_DL_CANCELED;
    else state = BNET_DL_FAILED;

    pxe_mutex_lock(&job->lock);
    job->status = req.status;
    job->received = req.received;
    job->total = req.content_length;
    if (rc == BNET_OK) {
        snprintf(job->final_url, sizeof(job->final_url), "%s", req.final_url);
        job->error[0] = '\0';
    } else {
        snprintf(job->final_url, sizeof(job->final_url), "%s", job->url);
        if (state == BNET_DL_CANCELED)
            bnet_copy_error(job->error, sizeof(job->error), "download canceled");
        else
            snprintf(job->error, sizeof(job->error), "%s",
                     req.error[0] ? req.error : bnet_strerror(rc));
    }
    job->state = state;
    uint64_t received = job->received;
    int64_t total = job->total;
    bnet_download_progress_fn cb = job->progress;
    void* cb_user = job->user;
    pxe_mutex_unlock(&job->lock);
    if (cb) cb(cb_user, received, total, state);
    return (void*)(intptr_t)state;
}

int bnet_download_start(const char* url, const char* dest_path,
                        bnet_download_progress_fn progress, void* user,
                        bnet_download_t** out_job) {
    if (out_job) *out_job = NULL;
    if (!url || !dest_path || !out_job || !url[0] || !dest_path[0]) return BNET_ERR_INVALID;
    if (strlen(url) >= BNET_MAX_URL || strlen(dest_path) >= 260) return BNET_ERR_INVALID;
    bnet_download_t* job = (bnet_download_t*)calloc(1, sizeof(bnet_download_t));
    if (!job) return BNET_ERR_NOMEM;
    pxe_mutex_init(&job->lock);
    snprintf(job->url, sizeof(job->url), "%s", url);
    snprintf(job->dest_path, sizeof(job->dest_path), "%s", dest_path);
    job->progress = progress;
    job->user = user;
    job->state = BNET_DL_RUNNING;
    job->status = 0;
    job->total = -1;
    job->received = 0;
    job->cancel = 0;
    job->final_url[0] = '\0';
    job->error[0] = '\0';
    if (pxe_thread_create_ex(&job->tid, dl_job_thread, job, 128u * 1024u, NULL) != 0) {
        free(job);
        return BNET_ERR_NOMEM;
    }
    job->thread_started = 1;
    *out_job = job;
    return BNET_OK;
}

int bnet_download_state(bnet_download_t* job, uint64_t* out_received, int64_t* out_total) {
    if (!job) return BNET_ERR_INVALID;
    pxe_mutex_lock(&job->lock);
    int st = job->state;
    if (out_received) *out_received = job->received;
    if (out_total) *out_total = job->total;
    pxe_mutex_unlock(&job->lock);
    return st;
}

int bnet_download_cancel(bnet_download_t* job) {
    if (!job) return BNET_ERR_INVALID;
    __atomic_store_n(&job->cancel, 1, __ATOMIC_RELEASE);
    return BNET_OK;
}

int bnet_download_wait(bnet_download_t* job, int timeout_ms) {
    if (!job) return BNET_ERR_INVALID;
    uint64_t deadline = bnet_now_ms() + (timeout_ms > 0 ? (uint64_t)timeout_ms : 0);
    for (;;) {
        pxe_mutex_lock(&job->lock);
        int st = job->state;
        pxe_mutex_unlock(&job->lock);
        if (st != BNET_DL_RUNNING) return st;
        if (timeout_ms <= 0 || bnet_now_ms() >= deadline) return BNET_DL_RUNNING;
        pxe_sleep_ms(20);
    }
}

int bnet_download_result(bnet_download_t* job, char* final_url, size_t final_url_cap,
                         int* status, char* error, size_t error_cap) {
    if (!job) return BNET_ERR_INVALID;
    pxe_mutex_lock(&job->lock);
    int st = job->state;
    if (final_url && final_url_cap) snprintf(final_url, final_url_cap, "%s", job->final_url);
    if (status) *status = job->status;
    if (error && error_cap) snprintf(error, error_cap, "%s", job->error);
    pxe_mutex_unlock(&job->lock);
    return st;
}

void bnet_download_free(bnet_download_t* job) {
    if (!job) return;
    pxe_mutex_lock(&job->lock);
    int running = (job->state == BNET_DL_RUNNING);
    pxe_mutex_unlock(&job->lock);
    if (running) {
        __atomic_store_n(&job->cancel, 1, __ATOMIC_RELEASE);
    }
    if (job->thread_started) {
        int status = 0;
        (void)pxe_thread_join(job->tid, &status);
    }
    free(job);
}
