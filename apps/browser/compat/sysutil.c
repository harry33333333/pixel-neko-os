/*
 * Small OS/filesystem helpers shared by the browser networking layer.
 */
#include <sysutil.h>

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <pxe/fs.h>
#include <pxe/sys.h>

/* Force picolibc's stdio globals archive member to be linked.  The only
 * references to `stdout` are weak until something strongly references it;
 * the PXE image loader (mkpxe) requires all symbols to be resolved. */
FILE* bsys_stdio_anchor(void) {
    return stdout;
}

int bsys_system_drive(void) {
    char drives[4];
    int n = bsys_drive_candidates(drives, 4);
    return n > 0 ? (int)(unsigned char)drives[0] : 'C';
}

int bsys_drive_candidates(char* out, int max) {
    if (!out || max <= 0) return 0;
    pxe_basic_sysinfo_t si;
    memset(&si, 0, sizeof(si));
    int count = 0;
    if (pxe_sys_get_basic_info(&si) == 0) {
        char cands[2];
        cands[0] = si.system_drive;
        cands[1] = si.cdrom_drive;
        for (int i = 0; i < 2; i++) {
            char d = cands[i];
            if (d >= 'a' && d <= 'z') d = (char)(d - 'a' + 'A');
            if (d < 'A' || d > 'Z') continue;
            int dup = 0;
            for (int j = 0; j < count; j++) if (out[j] == d) dup = 1;
            if (!dup && count < max) out[count++] = d;
        }
    }
    if (count == 0 && max > 0) out[count++] = 'C';
    return count;
}

int bsys_system_path(char* out, size_t cap, const char* rel) {
    return bsys_system_path_on((char)bsys_system_drive(), out, cap, rel);
}

int bsys_system_path_on(char drive, char* out, size_t cap, const char* rel) {
    if (!out || cap < 8 || !rel) return -1;
    while (*rel == '\\' || *rel == '/') rel++;
    int n = snprintf(out, cap, "%c:\\%s", drive, rel);
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

int bsys_find_system_file(const char* rel, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    char drives[4];
    int n = bsys_drive_candidates(drives, 4);
    char first[300];
    first[0] = '\0';
    for (int i = 0; i < n; i++) {
        char path[300];
        if (bsys_system_path_on(drives[i], path, sizeof(path), rel) != 0) continue;
        if (first[0] == '\0') {
            memcpy(first, path, sizeof(first));
        }
        if (bsys_exists(path)) {
            snprintf(out, cap, "%s", path);
            return 1;
        }
    }
    if (first[0]) snprintf(out, cap, "%s", first);
    return 0;
}

int bsys_browser_dir(char* out, size_t cap) {
    return bsys_system_path(out, cap, "system\\browser");
}

int bsys_read_file(const char* path, void** out_buf, size_t* out_len, size_t max_len) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!path || !out_buf) return -1;
    pxe_dirent_t st;
    memset(&st, 0, sizeof(st));
    if (pxe_stat(path, &st) != 0 || st.is_dir) return -1;
    if (st.size > max_len) return -1;
    size_t len = (size_t)st.size;
    uint8_t* buf = (uint8_t*)malloc(len + 1u);
    if (!buf) return -1;
    int rc = 0;
    if (len > 0) rc = pxe_read_file(path, buf, len);
    if (rc < 0 || (size_t)rc > len) {
        free(buf);
        return -1;
    }
    len = (size_t)rc;
    buf[len] = 0;
    *out_buf = buf;
    if (out_len) *out_len = len;
    return 0;
}

int bsys_write_file(const char* path, const void* data, size_t len) {
    if (!path) return -1;
    if (!data && len) return -1;
    int rc = pxe_write_file(path, data ? data : "", len);
    if (rc < 0) {
        /* Some VFS backends refuse to overwrite existing files. */
        (void)pxe_unlink(path);
        rc = pxe_write_file(path, data ? data : "", len);
    }
    return rc < 0 ? -1 : 0;
}

int bsys_mkdir(const char* path) {
    if (!path) return -1;
    if (pxe_mkdir(path) == 0) return 0;
    return bsys_exists(path) ? 0 : -1;
}

int bsys_exists(const char* path) {
    if (!path) return 0;
    pxe_dirent_t st;
    memset(&st, 0, sizeof(st));
    return pxe_stat(path, &st) == 0 ? 1 : 0;
}

int bsys_unlink(const char* path) {
    if (!path) return -1;
    return pxe_unlink(path) == 0 ? 0 : -1;
}
