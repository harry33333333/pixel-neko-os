#ifndef _HOST_STUB_PMM_H
#define _HOST_STUB_PMM_H
#include "mm.h"
phys_addr_t pmm_alloc_page(void);
void pmm_free_page(phys_addr_t phys);
static inline void* phys_to_virt(phys_addr_t p) { return (void*)(uintptr_t)p; }
#endif
