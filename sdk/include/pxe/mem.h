#ifndef _PXE_MEM_H
#define _PXE_MEM_H

#include <stddef.h>
#include <stdint.h>

void* pxe_sbrk(intptr_t delta);
void* malloc(size_t size);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);
void  free(void* ptr);

/* Phase A2: anonymous private virtual memory (lazy zero pages, page granular).
 * Pages are only backed by physical memory once touched and are returned to
 * the kernel on pxe_vm_unmap or process exit. Compatible with the picolibc
 * mmap/munmap anonymous subset. */
#define PXE_PROT_NONE   0u
#define PXE_PROT_READ   1u
#define PXE_PROT_WRITE  2u
#define PXE_PROT_EXEC   4u

int   pxe_vm_map_ex(void* hint, size_t length, uint32_t prot, void** out_addr);
void* pxe_vm_map(void* hint, size_t length, uint32_t prot);
int   pxe_vm_unmap(void* addr, size_t length);
int   pxe_vm_protect(void* addr, size_t length, uint32_t prot);

#endif /* _PXE_MEM_H */
