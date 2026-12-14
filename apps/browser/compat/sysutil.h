#ifndef BROWSER_COMPAT_SYSUTIL_H
#define BROWSER_COMPAT_SYSUTIL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns system drive letter ('C'..'Z'), or 'C' when unknown. */
int  bsys_system_drive(void);
/* Candidate drives in priority order: system_drive (if valid), cdrom_drive
 * (if valid and different, Live CD mode), then 'C'. Returns count (>=1). */
int  bsys_drive_candidates(char* out, int max);
/* Builds "<sysdrive>:\<rel>" (rel uses backslashes, no leading slash). */
int  bsys_system_path(char* out, size_t cap, const char* rel);
int  bsys_system_path_on(char drive, char* out, size_t cap, const char* rel);
/* Tries every candidate drive for "<drive>:\<rel>"; writes the first existing
 * path to out (or the first candidate path when none exists). Returns 1 if an
 * existing file was found, 0 otherwise. */
int  bsys_find_system_file(const char* rel, char* out, size_t cap);
/* Reads a whole file via pxe_stat/pxe_read_file into a malloc'd NUL-terminated
 * buffer. Returns 0 on success (*out_buf must be free()d), -1 on error. */
int  bsys_read_file(const char* path, void** out_buf, size_t* out_len, size_t max_len);
/* Writes/replaces a file via pxe_write_file (retries after unlink). Returns 0
 * on success, -1 on error. */
int  bsys_write_file(const char* path, const void* data, size_t len);
int  bsys_mkdir(const char* path);
int  bsys_exists(const char* path);
int  bsys_unlink(const char* path);
/* "<sysdrive>:\system\browser" directory helper. */
int  bsys_browser_dir(char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
