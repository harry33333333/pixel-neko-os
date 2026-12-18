/* Phase A2: anonymous private user VM (VM_MAP / VM_UNMAP / VM_PROTECT). */
#include "vm.h"
#include "pmm.h"
#include "vmm.h"
#include "heap.h"
#include "string.h"
#include "process.h"
#include "neko_abi.h"

#define VM_ARENA_BASE NEKO_VM_ARENA_BASE
#define VM_ARENA_END  NEKO_VM_ARENA_END

static inline uint64_t vm_region_end(const vm_region_t* r) {
    return r->start + r->length;
}

static uint64_t pte_flags_for_prot(uint32_t prot) {
    uint64_t flags = PTE_PRESENT | PTE_USER;
    if (prot & VM_PROT_WRITE) flags |= PTE_WRITABLE;
    if (!(prot & VM_PROT_EXEC)) flags |= PTE_NX;
    return flags;
}

static bool vm_round_length(uint64_t length, uint64_t* out) {
    if (length == 0 || length > (UINT64_MAX - (PAGE_SIZE - 1))) return false;
    uint64_t rounded = (length + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (rounded == 0 || rounded > (VM_ARENA_END - VM_ARENA_BASE)) return false;
    *out = rounded;
    return true;
}

static vm_region_t* vma_find_locked(process_t* proc, uint64_t addr) {
    for (vm_region_t* r = proc->vm_regions; r; r = r->next) {
        if (addr >= r->start && addr - r->start < r->length) return r;
    }
    return NULL;
}

static bool vma_overlaps_locked(process_t* proc, uint64_t start, uint64_t end) {
    for (vm_region_t* r = proc->vm_regions; r; r = r->next) {
        if (r->start < end && start < vm_region_end(r)) return true;
    }
    return false;
}

#define VM_UNMAP_BATCH_PAGES 256u

/* Unmap every present user page in [start, end) without cross-CPU IPIs and
 * record the physical frames in batch[] for post-shootdown release.
 * Caller holds process->lock. */
static void vm_unmap_pages_collect_locked(process_t* proc, uint64_t start,
                                          uint64_t end, phys_addr_t* batch,
                                          size_t* batch_n) {
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        phys_addr_t phys = 0;
        if (!vmm_virt_to_phys(proc->pml4, va, &phys)) continue;
        vmm_unmap_page_nosync(proc->pml4, va);
        phys_addr_t page = phys & ~(phys_addr_t)(PAGE_SIZE - 1);
        if (proc->mem_pages_used > 0) proc->mem_pages_used--;
        if (*batch_n < VM_UNMAP_BATCH_PAGES) {
            batch[(*batch_n)++] = page;
        } else {
            /* Should never happen since callers chunk at VM_UNMAP_BATCH_PAGES. */
            pmm_free_page(page);
        }
    }
}

/* Materialize one lazy zero page for a VMA. Caller holds process->lock. */
static bool vm_fault_page_locked(process_t* proc, vm_region_t* r, uint64_t va,
                                 bool want_write) {
    if (!(r->prot & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC))) return false;
    if (want_write && !(r->prot & VM_PROT_WRITE)) return false;
    phys_addr_t phys = pmm_alloc_page();
    if (!phys) return false;
    memset(phys_to_virt(phys), 0, PAGE_SIZE);
    if (!vmm_map_page(proc->pml4, va, phys, pte_flags_for_prot(r->prot))) {
        pmm_free_page(phys);
        return false;
    }
    proc->mem_pages_used++;
    return true;
}

int process_vm_map(process_t* proc, uint64_t hint, uint64_t length,
                   uint32_t prot, uint64_t* out_addr) {
    if (!proc || !proc->pml4 || proc->exec_ring != 3 || !out_addr) return -NEKO_EINVAL;
    if (prot & ~(uint32_t)(VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) return -NEKO_EINVAL;
    if (prot == 0) return -NEKO_EINVAL;
    uint64_t len = 0;
    if (!vm_round_length(length, &len)) return -NEKO_EINVAL;

    vm_region_t* node = (vm_region_t*)kzalloc(sizeof(*node));
    if (!node) return -NEKO_ENOMEM;

    uint64_t flags = spin_lock_irqsave(&proc->lock);
    uint64_t addr = 0;
    if (hint != 0) {
        if ((hint & (PAGE_SIZE - 1)) == 0 && hint >= VM_ARENA_BASE &&
            hint <= VM_ARENA_END - len &&
            !vma_overlaps_locked(proc, hint, hint + len)) {
            addr = hint;
        }
    }
    if (addr == 0) {
        uint64_t cand = VM_ARENA_BASE;
        for (vm_region_t* r = proc->vm_regions; r; r = r->next) {
            if (cand + len <= r->start) break;
            if (vm_region_end(r) > cand) cand = vm_region_end(r);
            if (cand > VM_ARENA_END - len) { cand = 0; break; }
        }
        if (cand == 0 || cand > VM_ARENA_END - len) {
            spin_unlock_irqrestore(&proc->lock, flags);
            kfree(node);
            return -NEKO_ENOMEM;
        }
        addr = cand;
    }

    /* Insert sorted by start address, coalescing with adjacent identical-prot
     * regions so repeated unmap+remap cycles (e.g. mimalloc decommit) do not
     * fragment the VMA list. */
    vm_region_t* prev = NULL;
    vm_region_t* curr = proc->vm_regions;
    while (curr && curr->start < addr) {
        prev = curr;
        curr = curr->next;
    }

    vm_region_t* free_a = NULL;
    vm_region_t* free_b = NULL;
    vm_region_t* merged = NULL;

    if (prev && vm_region_end(prev) == addr && prev->prot == prot) {
        prev->length += len;
        free_a = node;
        merged = prev;
    } else {
        node->start = addr;
        node->length = len;
        node->prot = prot;
        node->next = curr;
        if (prev) prev->next = node;
        else proc->vm_regions = node;
        proc->vm_region_count++;
        merged = node;
    }

    if (curr && vm_region_end(merged) == curr->start && merged->prot == curr->prot) {
        merged->length += curr->length;
        merged->next = curr->next;
        free_b = curr;
        if (proc->vm_region_count > 0) proc->vm_region_count--;
    }

    spin_unlock_irqrestore(&proc->lock, flags);
    if (free_a) kfree(free_a);
    if (free_b) kfree(free_b);
    *out_addr = addr;
    return 0;
}

int process_vm_unmap(process_t* proc, uint64_t addr, uint64_t length) {
    if (!proc || !proc->pml4 || proc->exec_ring != 3) return -NEKO_EINVAL;
    uint64_t len = 0;
    if ((addr & (PAGE_SIZE - 1)) != 0) return -NEKO_EINVAL;
    if (!vm_round_length(length, &len)) return -NEKO_EINVAL;
    if (addr < VM_ARENA_BASE || addr > VM_ARENA_END - len) return -NEKO_EINVAL;
    uint64_t total_end = addr + len;

    /* Process in bounded 1 MiB (256-page) chunks so we never issue cross-CPU
     * TLB shootdown IPIs while holding proc->lock with IRQs disabled (which
     * deadlocks SMP threads spinning on proc->lock) and only do one shootdown
     * per chunk instead of one per 4 KiB page. */
    const uint64_t chunk_bytes = (uint64_t)VM_UNMAP_BATCH_PAGES * PAGE_SIZE;
    vm_region_t* spare = (vm_region_t*)kzalloc(sizeof(*spare));
    if (!spare) return -NEKO_ENOMEM;

    for (uint64_t start = addr; start < total_end; ) {
        uint64_t end = (total_end - start > chunk_bytes) ? (start + chunk_bytes) : total_end;
        if (!spare) {
            spare = (vm_region_t*)kzalloc(sizeof(*spare));
            if (!spare) return -NEKO_ENOMEM;
        }
        phys_addr_t batch[VM_UNMAP_BATCH_PAGES];
        size_t batch_n = 0;

        uint64_t flags = spin_lock_irqsave(&proc->lock);
        vm_region_t** link = &proc->vm_regions;
        while (*link) {
            vm_region_t* r = *link;
            uint64_t r_end = vm_region_end(r);
            if (r_end <= start) { link = &r->next; continue; }
            if (r->start >= end) break;
            uint64_t ov_s = r->start > start ? r->start : start;
            uint64_t ov_e = r_end < end ? r_end : end;
            vm_unmap_pages_collect_locked(proc, ov_s, ov_e, batch, &batch_n);
            if (ov_s == r->start && ov_e == r_end) {
                /* Whole region removed. */
                *link = r->next;
                kfree(r);
                if (proc->vm_region_count > 0) proc->vm_region_count--;
                continue;
            }
            if (ov_s == r->start) {
                /* Trim from the front. */
                r->start = ov_e;
                r->length = r_end - ov_e;
                link = &r->next;
                continue;
            }
            if (ov_e == r_end) {
                /* Trim from the back. */
                r->length = ov_s - r->start;
                link = &r->next;
                continue;
            }
            /* Split: keep the left piece in r, add the right piece after it. */
            vm_region_t* right = spare;
            spare = NULL;
            right->start = ov_e;
            right->length = r_end - ov_e;
            right->prot = r->prot;
            right->reserved = 0;
            right->next = r->next;
            r->length = ov_s - r->start;
            r->next = right;
            proc->vm_region_count++;
            link = &right->next;
        }
        spin_unlock_irqrestore(&proc->lock, flags);

        if (batch_n > 0) {
            vmm_tlb_shootdown(proc->pml4, 0);
            for (size_t i = 0; i < batch_n; ++i) {
                pmm_free_page(batch[i]);
            }
        }
        start = end;
    }
    if (spare) kfree(spare);
    return 0;
}

static bool vma_covers_locked(process_t* proc, uint64_t start, uint64_t end) {
    uint64_t cur = start;
    for (vm_region_t* r = proc->vm_regions; r && cur < end; r = r->next) {
        uint64_t r_end = vm_region_end(r);
        if (r_end <= cur) continue;
        if (r->start > cur) return false;
        cur = r_end;
    }
    return cur >= end;
}

/* Rewrite PTEs in [start, end) to match prot (caller shoots down TLB after
 * releasing process->lock). Returns true if any present PTE was modified. */
static bool vm_apply_prot_locked(process_t* proc, uint64_t start, uint64_t end,
                                 uint32_t prot) {
    uint64_t flags = pte_flags_for_prot(prot);
    bool touched = false;
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        phys_addr_t phys = 0;
        if (!vmm_virt_to_phys(proc->pml4, va, &phys)) continue;
        phys_addr_t page = phys & ~(phys_addr_t)(PAGE_SIZE - 1);
        if (vmm_map_page(proc->pml4, va, page, flags)) {
            touched = true;
        }
    }
    return touched;
}

int process_vm_protect(process_t* proc, uint64_t addr, uint64_t length,
                       uint32_t prot) {
    if (!proc || !proc->pml4 || proc->exec_ring != 3) return -NEKO_EINVAL;
    if (prot & ~(uint32_t)(VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) return -NEKO_EINVAL;
    uint64_t len = 0;
    if ((addr & (PAGE_SIZE - 1)) != 0) return -NEKO_EINVAL;
    if (!vm_round_length(length, &len)) return -NEKO_EINVAL;
    if (addr < VM_ARENA_BASE || addr > VM_ARENA_END - len) return -NEKO_EINVAL;
    uint64_t start = addr, end = addr + len;

    /* Up to two partial regions can each split into three pieces: four
     * spare nodes cover the worst case (existing node reused for one piece). */
    vm_region_t* spare[4] = { NULL, NULL, NULL, NULL };
    for (int i = 0; i < 4; ++i) {
        spare[i] = (vm_region_t*)kzalloc(sizeof(vm_region_t));
        if (!spare[i]) {
            for (int j = 0; j < i; ++j) kfree(spare[j]);
            return -NEKO_ENOMEM;
        }
    }
    int spare_next = 0;

    uint64_t flags = spin_lock_irqsave(&proc->lock);
    if (!vma_covers_locked(proc, start, end)) {
        spin_unlock_irqrestore(&proc->lock, flags);
        for (int i = 0; i < 4; ++i) kfree(spare[i]);
        return -NEKO_ENOENT;
    }

    bool need_shootdown = false;
    vm_region_t** link = &proc->vm_regions;
    while (*link) {
        vm_region_t* r = *link;
        uint64_t r_end = vm_region_end(r);
        if (r_end <= start) { link = &r->next; continue; }
        if (r->start >= end) break;
        uint64_t ov_s = r->start > start ? r->start : start;
        uint64_t ov_e = r_end < end ? r_end : end;
        if (vm_apply_prot_locked(proc, ov_s, ov_e, prot)) need_shootdown = true;
        if (ov_s == r->start && ov_e == r_end) {
            r->prot = prot;
            link = &r->next;
            continue;
        }
        /* Build pieces: left (old prot), middle (new prot), right (old prot).
         * The existing node r is reused for left or middle; the remaining
         * pieces come from the spare pool. */
        uint32_t old_prot = r->prot;
        uint64_t old_start = r->start;
        vm_region_t* old_next = r->next;
        vm_region_t* pieces[3];
        int npieces = 0;
        if (ov_s > old_start) {
            vm_region_t* left = r;
            left->start = old_start;
            left->length = ov_s - old_start;
            left->prot = old_prot;
            pieces[npieces++] = left;
        }
        {
            vm_region_t* mid = (npieces == 0) ? r : spare[spare_next++];
            mid->start = ov_s;
            mid->length = ov_e - ov_s;
            mid->prot = prot;
            mid->reserved = 0;
            pieces[npieces++] = mid;
        }
        if (ov_e < r_end) {
            vm_region_t* right = spare[spare_next++];
            right->start = ov_e;
            right->length = r_end - ov_e;
            right->prot = old_prot;
            right->reserved = 0;
            pieces[npieces++] = right;
        }
        for (int i = 0; i + 1 < npieces; ++i) {
            pieces[i]->next = pieces[i + 1];
        }
        proc->vm_region_count += (uint32_t)(npieces - 1);
        pieces[npieces - 1]->next = old_next;
        *link = pieces[0];
        link = &pieces[npieces - 1]->next;
    }
    spin_unlock_irqrestore(&proc->lock, flags);
    if (need_shootdown) {
        vmm_tlb_shootdown(proc->pml4, 0);
    }
    for (int i = spare_next; i < 4; ++i) kfree(spare[i]);
    return 0;
}

bool process_vm_fault(process_t* proc, uint64_t cr2, uint64_t err) {
    if (!proc || !proc->pml4 || proc->exec_ring != 3) return false;
    if (err & VM_FAULT_PRESENT) return false; /* protection violation: fatal */
    if (err & VM_FAULT_INSTR) {
        /* Instruction fetch from a lazy page: only executable regions. */
    }
    uint64_t va = cr2 & ~(uint64_t)(PAGE_SIZE - 1);
    if (va < VM_ARENA_BASE || va >= VM_ARENA_END) return false;
    bool want_write = (err & VM_FAULT_WRITE) != 0;

    uint64_t flags = spin_lock_irqsave(&proc->lock);
    vm_region_t* r = vma_find_locked(proc, va);
    bool ok = false;
    if (r) {
        if (err & VM_FAULT_INSTR) {
            if (r->prot & VM_PROT_EXEC) {
                phys_addr_t present = 0;
                ok = vmm_virt_to_phys(proc->pml4, va, &present)
                         ? true
                         : vm_fault_page_locked(proc, r, va, false);
            }
        } else {
            phys_addr_t present = 0;
            if (vmm_virt_to_phys(proc->pml4, va, &present)) {
                ok = true; /* already materialized (spurious fault) */
            } else {
                ok = vm_fault_page_locked(proc, r, va, want_write);
            }
        }
    }
    spin_unlock_irqrestore(&proc->lock, flags);
    return ok;
}

bool process_vm_prefault_range(process_t* proc, uint64_t addr, size_t size,
                               bool write) {
    if (size == 0) return true;
    if (!proc || !proc->pml4 || proc->exec_ring != 3) return true;
    if (size > UINT64_MAX - addr) return true;
    if (addr >= VM_ARENA_END || addr + size <= VM_ARENA_BASE) return true;
    if (addr < VM_ARENA_BASE || addr + size > VM_ARENA_END) return true;
    uint64_t start = addr & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t end = (addr + size + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);

    uint64_t flags = spin_lock_irqsave(&proc->lock);
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        phys_addr_t present = 0;
        if (vmm_virt_to_phys(proc->pml4, va, &present)) continue;
        vm_region_t* r = vma_find_locked(proc, va);
        if (!r) continue;
        (void)vm_fault_page_locked(proc, r, va, write);
    }
    spin_unlock_irqrestore(&proc->lock, flags);
    return true;
}

void process_vm_cleanup(process_t* proc) {
    if (!proc) return;
    vm_region_t* r = proc->vm_regions;
    proc->vm_regions = NULL;
    proc->vm_region_count = 0;
    while (r) {
        vm_region_t* next = r->next;
        kfree(r);
        r = next;
    }
}
