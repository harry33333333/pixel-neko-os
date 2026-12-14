#ifndef _BROWSER_COMPAT_SYS_STAT_H
#define _BROWSER_COMPAT_SYS_STAT_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct stat {
    uint64_t st_size;
    mode_t   st_mode;
};

#define S_IFMT   0170000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)

int stat(const char* path, struct stat* st);

#ifdef __cplusplus
}
#endif

#endif
