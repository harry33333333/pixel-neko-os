/*
 * PXE SDK implementation of the network services portability layer.
 * Host unit tests use tests/browser/support/bnet_host_test.c instead.
 */
#include "bnet_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pxe/fs.h>
#include <pxe/sys.h>
#include <pxe/thread.h>

#include "netutil.h"
#include "sysutil.h"

/* NTP-corrected UTC clock from syscall 98 (pxe_get_unix_time_ms, SDK
 * wrapper in sdk/libpxe/runtime_r3.c). Falls back to time() if unavailable. */
void bnet_mutex_init(bnet_mutex_t* m) { pxe_mutex_init(m); }
void bnet_mutex_destroy(bnet_mutex_t* m) { (void)m; }
void bnet_mutex_lock(bnet_mutex_t* m) { pxe_mutex_lock(m); }
void bnet_mutex_unlock(bnet_mutex_t* m) { pxe_mutex_unlock(m); }
void bnet_cond_init(bnet_cond_t* c) { pxe_cond_init(c); }
void bnet_cond_destroy(bnet_cond_t* c) { (void)c; }
int bnet_cond_timedwait(bnet_cond_t* c, bnet_mutex_t* m, uint64_t timeout_ms) {
    return pxe_cond_timedwait(c, m, timeout_ms * 1000000ULL);
}
void bnet_cond_broadcast(bnet_cond_t* c) { pxe_cond_broadcast(c); }

int64_t bnet_time_sec(void) {
    int64_t ms = pxe_get_unix_time_ms();
    if (ms > 0) return ms / 1000;
    /* Fallback when the kernel has no UTC clock: time(). */
    return (int64_t)time(NULL);
}

uint64_t bnet_mono_ms(void) {
    return bnet_now_ms();
}

int bnet_fs_read(const char* path, void** out_buf, size_t* out_len, size_t max_len) {
    void* buf = NULL;
    size_t len = 0;
    if (!path) return -1;
    if (bsys_read_file(path, &buf, &len, max_len) != 0) return -1;
    if (out_buf) *out_buf = buf; else free(buf);
    if (out_len) *out_len = len;
    return 0;
}

int bnet_fs_mkdir_p(const char* path) {
    if (!path || !path[0]) return -1;
    char tmp[320];
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (size_t i = 0; i < n; i++) {
        if (tmp[i] != '\\' && tmp[i] != '/') continue;
        /* Keep "C:\" root intact. */
        if (i == 0 || (i == 2 && tmp[1] == ':')) continue;
        char saved = tmp[i];
        tmp[i] = '\0';
        if (tmp[0]) (void)bsys_mkdir(tmp);
        tmp[i] = saved;
    }
    return bsys_mkdir(path) == 0 ? 0 : -1;
}

static void fs_parent_dir(const char* path, char* out, size_t cap) {
    out[0] = '\0';
    size_t n = strlen(path);
    size_t cut = 0;
    for (size_t i = 0; i < n; i++) {
        if (path[i] == '\\' || path[i] == '/') cut = i;
    }
    if (cut == 0 || cut >= cap) return;
    memcpy(out, path, cut);
    out[cut] = '\0';
}

int bnet_fs_write_atomic(const char* path, const void* data, size_t len) {
    if (!path || !path[0]) return -1;
    if (!data && len) return -1;
    char parent[320];
    fs_parent_dir(path, parent, sizeof(parent));
    if (parent[0]) (void)bnet_fs_mkdir_p(parent);
    char tmp[360];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return -1;
    if (bsys_write_file(tmp, data ? data : "", len) != 0) {
        (void)bsys_unlink(tmp);
        return -1;
    }
    if (pxe_rename(tmp, path) == 0) return 0;
    (void)bsys_unlink(path);
    if (pxe_rename(tmp, path) == 0) return 0;
    (void)bsys_unlink(tmp);
    /* Last resort on filesystems without rename: direct overwrite. */
    return bsys_write_file(path, data ? data : "", len);
}

int bnet_fs_exists(const char* path) { return path ? bsys_exists(path) : 0; }

int bnet_fs_unlink(const char* path) { return path ? bsys_unlink(path) : -1; }

int bnet_fs_rename(const char* src, const char* dst) {
    if (!src || !dst) return -1;
    if (pxe_rename(src, dst) == 0) return 0;
    (void)pxe_unlink(dst);
    return pxe_rename(src, dst) == 0 ? 0 : -1;
}

int bnet_fs_listdir(const char* path, int (*cb)(const char* name, void* user), void* user) {
    if (!path || !cb) return -1;
    int cap = 64;
    for (int tries = 0; tries < 4; tries++) {
        pxe_dirent_t* entries = (pxe_dirent_t*)calloc((size_t)cap, sizeof(pxe_dirent_t));
        if (!entries) return -1;
        int n = pxe_listdir(path, entries, cap);
        if (n < 0) {
            free(entries);
            return -1;
        }
        if (n >= cap && cap < 4096) {
            free(entries);
            cap *= 4;
            continue;
        }
        if (n > cap) n = cap;
        int stop = 0;
        for (int i = 0; i < n; i++) {
            const char* name = entries[i].name;
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            if (cb(name, user) != 0) { stop = 1; break; }
        }
        free(entries);
        return stop ? 0 : 0;
    }
    return -1;
}

int bnet_fs_is_readonly(void) {
    pxe_basic_sysinfo_t si;
    memset(&si, 0, sizeof(si));
    if (pxe_sys_get_basic_info(&si) != 0) return 0;
    char sys = si.system_drive;
    char cd = si.cdrom_drive;
    if (sys >= 'a' && sys <= 'z') sys = (char)(sys - 'a' + 'A');
    if (cd >= 'a' && cd <= 'z') cd = (char)(cd - 'a' + 'A');
    if (sys && cd && sys == cd) return 1;
    pxe_drive_info_t drives[16];
    memset(drives, 0, sizeof(drives));
    int n = pxe_get_drives(drives, 16);
    if (n < 0) return 0;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        char l = drives[i].letter;
        if (l >= 'a' && l <= 'z') l = (char)(l - 'a' + 'A');
        if (sys && l == sys) return drives[i].is_readonly ? 1 : 0;
    }
    return 0;
}

int bnet_fs_system_path(const char* rel, char* out, size_t cap) {
    return bsys_system_path(out, cap, rel);
}
