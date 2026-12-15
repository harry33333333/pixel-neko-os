#include "bnet_host_test.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile int64_t g_fake_time = -1;

void bnet_host_set_time(int64_t epoch) {
    __atomic_store_n(&g_fake_time, epoch, __ATOMIC_RELEASE);
}

void bnet_host_reset_time(void) {
    __atomic_store_n(&g_fake_time, (int64_t)-1, __ATOMIC_RELEASE);
}

void bnet_mutex_init(bnet_mutex_t* m) { pthread_mutex_init(m, NULL); }
void bnet_mutex_destroy(bnet_mutex_t* m) { pthread_mutex_destroy(m); }
void bnet_mutex_lock(bnet_mutex_t* m) { pthread_mutex_lock(m); }
void bnet_mutex_unlock(bnet_mutex_t* m) { pthread_mutex_unlock(m); }
void bnet_cond_init(bnet_cond_t* c) { pthread_cond_init(c, NULL); }
void bnet_cond_destroy(bnet_cond_t* c) { pthread_cond_destroy(c); }

int bnet_cond_timedwait(bnet_cond_t* c, bnet_mutex_t* m, uint64_t timeout_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t nsec = (uint64_t)ts.tv_nsec + (timeout_ms % 1000) * 1000000ULL;
    ts.tv_sec += (time_t)(timeout_ms / 1000) + (time_t)(nsec / 1000000000ULL);
    ts.tv_nsec = (long)(nsec % 1000000000ULL);
    return pthread_cond_timedwait(c, m, &ts);
}

void bnet_cond_broadcast(bnet_cond_t* c) { pthread_cond_broadcast(c); }

int64_t bnet_time_sec(void) {
    int64_t fake = __atomic_load_n(&g_fake_time, __ATOMIC_ACQUIRE);
    if (fake >= 0) return fake;
    return (int64_t)time(NULL);
}

uint64_t bnet_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000);
}

int bnet_fs_read(const char* path, void** out_buf, size_t* out_len, size_t max_len) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!path || !out_buf) return -1;
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz > max_len) { fclose(f); return -1; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return -1; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    if (got != (size_t)sz) { free(buf); return -1; }
    buf[sz] = '\0';
    *out_buf = buf;
    if (out_len) *out_len = (size_t)sz;
    return 0;
}

int bnet_fs_mkdir_p(const char* path) {
    if (!path || !path[0]) return -1;
    char tmp[600];
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] != '/' && tmp[i] != '\\') continue;
        if (i + 1 == n) continue;
        char saved = tmp[i];
        tmp[i] = '\0';
        (void)mkdir(tmp, 0777);
        tmp[i] = saved;
    }
    if (mkdir(path, 0777) == 0) return 0;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    return -1;
}

int bnet_fs_write_atomic(const char* path, const void* data, size_t len) {
    if (!path || !path[0]) return -1;
    char parent[600];
    snprintf(parent, sizeof(parent), "%s", path);
    char* slash = strrchr(parent, '/');
    char* bslash = strrchr(parent, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) {
        *slash = '\0';
        if (parent[0]) (void)bnet_fs_mkdir_p(parent);
    }
    char tmp[640];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE* f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t wrote = len ? fwrite(data, 1, len, f) : 0;
    int fail = (wrote != len) || fflush(f) != 0;
    fclose(f);
    if (fail) { remove(tmp); return -1; }
    if (rename(tmp, path) == 0) return 0;
    remove(path);
    if (rename(tmp, path) == 0) return 0;
    remove(tmp);
    f = fopen(path, "wb");
    if (!f) return -1;
    wrote = len ? fwrite(data, 1, len, f) : 0;
    fclose(f);
    return wrote == len ? 0 : -1;
}

int bnet_fs_exists(const char* path) { return path && access(path, F_OK) == 0; }
int bnet_fs_unlink(const char* path) { return path ? remove(path) : -1; }

int bnet_fs_rename(const char* src, const char* dst) {
    if (!src || !dst) return -1;
    if (rename(src, dst) == 0) return 0;
    remove(dst);
    return rename(src, dst) == 0 ? 0 : -1;
}

int bnet_fs_listdir(const char* path, int (*cb)(const char* name, void* user), void* user) {
    if (!path || !cb) return -1;
    DIR* d = opendir(path);
    if (!d) return -1;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (cb(ent->d_name, user) != 0) break;
    }
    closedir(d);
    return 0;
}

int bnet_fs_is_readonly(void) { return 0; }

int bnet_fs_system_path(const char* rel, char* out, size_t cap) {
    const char* root = getenv("BNET_HOST_SYSTEM_ROOT");
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", rel ? rel : "");
    for (char* p = tmp; *p; p++) if (*p == '\\') *p = '/';
    int n;
    if (root && root[0])
        n = snprintf(out, cap, "%s/%s", root, tmp);
    else
        n = snprintf(out, cap, "./bnet-host-system/%s", tmp);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}
