#ifndef _PXE_SYS_MMAN_H
#define _PXE_SYS_MMAN_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_SHARED_VALIDATE 0x03
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS
#define MAP_NORESERVE 0x4000

#define MAP_FAILED ((void*)-1)

/* Anonymous private memory is backed by PXE VM_MAP (lazy zero pages).
 * File-backed mappings and MAP_SHARED are not supported yet. */
void* mmap(void* addr, size_t length, int prot, int flags, int fd, off_t offset);
int   munmap(void* addr, size_t length);
int   mprotect(void* addr, size_t length, int prot);
int   msync(void* addr, size_t length, int flags);

/* Advisory only on PXE; returns 0. */
int   posix_madvise(void* addr, size_t length, int advice);
#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4

#ifdef __cplusplus
}
#endif

#endif /* _PXE_SYS_MMAN_H */
