#ifndef _VM_H
#define _VM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "process.h"

/*
 * Phase A2 anonymous user virtual memory.
 *
 * Each process owns a sorted, non-overlapping list of private anonymous
 * regions in [NEKO_VM_ARENA_BASE, NEKO_VM_ARENA_END). Physical pages are
 * allocated lazily on the first user access (zero-filled) or when the kernel
 * prefaults a range for copy_from_user/copy_to_user. Pages are returned to
 * the PMM on VM_UNMAP, VM_PROTECT shrink, or process address-space teardown.
 */

#define VM_PROT_READ   1u
#define VM_PROT_WRITE  2u
#define VM_PROT_EXEC   4u

#define VM_FAULT_PRESENT   (1u << 0)
#define VM_FAULT_WRITE     (1u << 1)
#define VM_FAULT_USER      (1u << 2)
#define VM_FAULT_INSTR     (1u << 4)

typedef struct vm_region {
    uint64_t start;
    uint64_t length;
    uint32_t prot;
    uint32_t reserved;
    struct vm_region* next;
} vm_region_t;

int  process_vm_map(process_t* proc, uint64_t hint, uint64_t length,
                    uint32_t prot, uint64_t* out_addr);
int  process_vm_unmap(process_t* proc, uint64_t addr, uint64_t length);
int  process_vm_protect(process_t* proc, uint64_t addr, uint64_t length,
                        uint32_t prot);
/* Called from the #PF handler (current process, user-mode fault). Returns
 * true when the fault was resolved and the instruction should be retried. */
bool process_vm_fault(process_t* proc, uint64_t cr2, uint64_t err);
/* Materialize lazy pages inside [addr, addr+size) so kernel copies and range
 * checks can walk the resulting PTEs. */
bool process_vm_prefault_range(process_t* proc, uint64_t addr, size_t size,
                               bool write);
void process_vm_cleanup(process_t* proc);

#endif /* _VM_H */
