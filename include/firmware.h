#ifndef _FIRMWARE_H
#define _FIRMWARE_H

#include <stddef.h>

/*
 * Load a firmware image from <sysdrive>:\system\firmware\<name>.
 * Returns 0 on success; caller releases the buffer with release_firmware().
 */
int request_firmware(const char* name, void** out_buf, size_t* out_len);
void release_firmware(void* buf);
const char* firmware_dir_path(void);

#endif
