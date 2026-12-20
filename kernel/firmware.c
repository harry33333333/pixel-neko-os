#include "firmware.h"
#include "settings.h"
#include "vfs.h"
#include "heap.h"
#include "log.h"
#include "string.h"

#define FIRMWARE_MAX_BYTES (8u * 1024u * 1024u)

const char* firmware_dir_path(void) {
    static char path[64];
    char drive = settings_get_active_drive();
    if (!drive) { path[0] = 0; return path; }
    path[0] = drive; path[1] = ':'; path[2] = '\\';
    strncpy(path + 3, "system\\firmware", sizeof(path) - 4);
    path[sizeof(path) - 1] = 0;
    return path;
}

int request_firmware(const char* name, void** out_buf, size_t* out_len) {
    if (!name || !name[0] || !out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;
    char path[160];
    char drive = settings_get_active_drive();
    if (!drive) return -2;
    path[0] = drive; path[1] = ':'; path[2] = '\\';
    strncpy(path + 3, "system\\firmware\\", sizeof(path) - 4);
    path[sizeof(path) - 1] = 0;
    size_t used = strlen(path);
    strncpy(path + used, name, sizeof(path) - used - 1);
    path[sizeof(path) - 1] = 0;
    vfs_dirent_t dent;
    if (vfs_find_file(path, &dent) != VFS_OK || dent.is_dir) {
        log_printf("[FW  ] firmware %s not found\n", path);
        return -3;
    }
    if (dent.size == 0 || dent.size > FIRMWARE_MAX_BYTES) return -4;
    void* buf = kmalloc((size_t)dent.size);
    if (!buf) return -5;
    int rd = vfs_read_file(path, (unsigned char*)buf, (unsigned int)dent.size);
    if (rd != (int)dent.size) {
        kfree(buf);
        return -6;
    }
    *out_buf = buf;
    *out_len = (size_t)dent.size;
    log_printf("[FW  ] loaded %s (%u bytes)\n", path, (unsigned)dent.size);
    return 0;
}

void release_firmware(void* buf) {
    if (buf) kfree(buf);
}
