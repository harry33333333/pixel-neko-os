#ifndef _HOST_STUB_VMM_H
#define _HOST_STUB_VMM_H
#include "mm.h"
#include <stdbool.h>
typedef void* pagetable_t;
#define PTE_PRESENT  (1ULL << 0)
#define PTE_WRITABLE (1ULL << 1)
#define PTE_USER     (1ULL << 2)
#define PTE_NX       (1ULL << 63)
bool vmm_map_page(pagetable_t pml4, virt_addr_t virt, phys_addr_t phys, uint64_t flags);
bool vmm_unmap_page(pagetable_t pml4, virt_addr_t virt);
bool vmm_unmap_page_nosync(pagetable_t pml4, virt_addr_t virt);
bool vmm_virt_to_phys(pagetable_t pml4, virt_addr_t virt, phys_addr_t* phys);
void vmm_tlb_shootdown(pagetable_t pml4, virt_addr_t virt);
#endif
