/* Host test for kernel/mm/vm.c: map/unmap/protect splitting + lazy faults.
 * Uses fake PMM/VMM/heap stubs (scripts/host_stubs_vm). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "mm.h"
#include "vmm.h"
#include "pmm.h"
#include "heap.h"
#include "process.h"
#include "vm.h"
#include "neko_abi.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

/* ---- fake kernel services ---- */
typedef struct { int present; uint64_t va, phys, flags; } host_map_t;
static host_map_t g_maps[512];
static int g_live_pages = 0;
static int g_alloc_pages = 0;

phys_addr_t pmm_alloc_page(void) {
    void* p = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
    if (!p) abort();
    memset(p, 0x5A, PAGE_SIZE);
    g_live_pages++;
    g_alloc_pages++;
    return (phys_addr_t)(uintptr_t)p;
}
void pmm_free_page(phys_addr_t phys) {
    if (!phys) return;
    g_live_pages--;
    free((void*)(uintptr_t)phys);
}
bool vmm_map_page(pagetable_t pml4, virt_addr_t virt, phys_addr_t phys, uint64_t flags) {
    (void)pml4;
    for (int i = 0; i < 512; ++i) {
        if (g_maps[i].present && g_maps[i].va == virt) {
            g_maps[i].phys = phys;
            g_maps[i].flags = flags;
            return true;
        }
    }
    for (int i = 0; i < 512; ++i) {
        if (!g_maps[i].present) {
            g_maps[i].present = 1;
            g_maps[i].va = virt;
            g_maps[i].phys = phys;
            g_maps[i].flags = flags;
            return true;
        }
    }
    return false;
}
bool vmm_unmap_page(pagetable_t pml4, virt_addr_t virt) {
    (void)pml4;
    for (int i = 0; i < 512; ++i) {
        if (g_maps[i].present && g_maps[i].va == virt) {
            g_maps[i].present = 0;
            return true;
        }
    }
    return false;
}
bool vmm_unmap_page_nosync(pagetable_t pml4, virt_addr_t virt) {
    return vmm_unmap_page(pml4, virt);
}
bool vmm_virt_to_phys(pagetable_t pml4, virt_addr_t virt, phys_addr_t* phys) {
    (void)pml4;
    if (!phys) return false;
    uint64_t page = virt & ~0xFFFULL;
    for (int i = 0; i < 512; ++i) {
        if (g_maps[i].present && g_maps[i].va == page) {
            *phys = g_maps[i].phys | (virt & 0xFFFULL);
            return true;
        }
    }
    return false;
}
void vmm_tlb_shootdown(pagetable_t pml4, virt_addr_t virt) { (void)pml4; (void)virt; }
void* kmalloc(size_t size) { return malloc(size); }
void* kzalloc(size_t size) { return calloc(1, size); }
void kfree(void* ptr) { free(ptr); }

static uint64_t map_flags(uint64_t va) {
    for (int i = 0; i < 512; ++i)
        if (g_maps[i].present && g_maps[i].va == va) return g_maps[i].flags;
    return 0;
}
static int proc_fresh(process_t* p) {
    memset(p, 0, sizeof(*p));
    memset(g_maps, 0, sizeof(g_maps));
    p->pml4 = (void*)1;
    p->exec_ring = 3;
    p->mem_pages_used = 0;
    p->vm_regions = NULL;
    p->vm_region_count = 0;
    return 0;
}
static void proc_teardown(process_t* p) {
    while (p->vm_regions) {
        vm_region_t* r = p->vm_regions;
        process_vm_unmap(p, r->start, r->length);
    }
    process_vm_cleanup(p);
}

int main(void) {
    process_t proc;
    uint64_t a = 0, b = 0, c = 0, h = 0;

    /* 1) Map placement, first-fit fallback, hint preference. */
    proc_fresh(&proc);
    CHECK(process_vm_map(&proc, 0, 8192, VM_PROT_READ | VM_PROT_WRITE, &a) == 0);
    CHECK(a == NEKO_VM_ARENA_BASE);
    CHECK(process_vm_map(&proc, 0, 4096, VM_PROT_READ, &b) == 0);
    CHECK(b == a + 8192);
    CHECK(process_vm_map(&proc, a + 4096, 4096, VM_PROT_READ | VM_PROT_WRITE, &c) == 0);
    CHECK(c == a + 12288);              /* hint overlaps => first fit above */
    CHECK(process_vm_map(&proc, a + 0x400000, 4096, VM_PROT_READ, &h) == 0);
    CHECK(h == a + 0x400000);           /* free aligned hint honored */
    CHECK(process_vm_map(&proc, 0, 4096, 0, &h) == -NEKO_EINVAL);        /* prot 0 */
    CHECK(process_vm_map(&proc, 0, 4096, 8, &h) == -NEKO_EINVAL);        /* bad prot bit */
    CHECK(process_vm_map(&proc, 0, 0, VM_PROT_READ, &h) == -NEKO_EINVAL); /* len 0 */
    CHECK(proc.vm_region_count == 4);

    /* 2) Lazy zero faults + permission checks. */
    {
        phys_addr_t tmp = 0;
        CHECK(!vmm_virt_to_phys(proc.pml4, a, &tmp));
    }
    CHECK(process_vm_fault(&proc, a + 0x123, VM_FAULT_WRITE) == true);
    CHECK(g_live_pages == 1 && proc.mem_pages_used == 1);
    CHECK(vmm_virt_to_phys(proc.pml4, a + 0x123, &(phys_addr_t){0}));
    CHECK(process_vm_fault(&proc, b + 0x10, VM_FAULT_WRITE) == false); /* read-only */
    CHECK(process_vm_fault(&proc, b + 0x10, 0) == true);               /* read fault */
    CHECK(process_vm_fault(&proc, c + 0x20, VM_FAULT_WRITE) == true);
    CHECK(g_live_pages == 3 && g_alloc_pages == 3);
    CHECK(process_vm_fault(&proc, a + 0x900000, VM_FAULT_WRITE) == false); /* no region */
    /* A hardware fault on an already-present page has P=1 (protection). */
    CHECK(process_vm_fault(&proc, a + 0x123, VM_FAULT_PRESENT | VM_FAULT_WRITE) == false);

    /* 3) Prefault_range materializes pages cooperatively. */
    proc_teardown(&proc);
    CHECK(g_live_pages == 0);
    {
        process_t p2; proc_fresh(&p2);
        uint64_t base = 0;
        CHECK(process_vm_map(&p2, 0, 8192, VM_PROT_READ | VM_PROT_WRITE, &base) == 0);
        CHECK(process_vm_prefault_range(&p2, base + 0x10, 100, false) == true);
        CHECK(g_live_pages == 1);
        CHECK(process_vm_prefault_range(&p2, base + 0x10, 100, false) == true);
        CHECK(g_live_pages == 1); /* no duplicate allocation */
        CHECK(process_vm_prefault_range(&p2, base + 0x10, 8192, false) == true);
        CHECK(g_live_pages == 2);
        proc_teardown(&p2);
        CHECK(g_live_pages == 0);
    }

    /* 4) VM_PROTECT split into 3 regions and PTE flag updates. */
    proc_fresh(&proc);
    {
        uint64_t p = 0;
        CHECK(process_vm_map(&proc, NEKO_VM_ARENA_BASE + 0x100000, 16384,
                             VM_PROT_READ | VM_PROT_WRITE, &p) == 0);
        CHECK(p == NEKO_VM_ARENA_BASE + 0x100000);
        CHECK(process_vm_prefault_range(&proc, p, 16384, true) == true);
        uint32_t before = proc.vm_region_count;
        CHECK(process_vm_protect(&proc, p + 4096, 8192, VM_PROT_READ) == 0);
        CHECK(proc.vm_region_count == before + 2);
        CHECK((map_flags(p) & PTE_WRITABLE) != 0);
        CHECK((map_flags(p + 4096) & PTE_WRITABLE) == 0);
        CHECK((map_flags(p + 8192) & PTE_WRITABLE) == 0);
        CHECK((map_flags(p + 12288) & PTE_WRITABLE) != 0);
        CHECK(process_vm_fault(&proc, p + 4096, VM_FAULT_PRESENT | VM_FAULT_WRITE) == false);
        CHECK(process_vm_fault(&proc, p + 8192, VM_FAULT_PRESENT | VM_FAULT_WRITE) == false);
        CHECK(process_vm_fault(&proc, p + 12288, VM_FAULT_WRITE) == true);
        /* protect the whole range again -> all writable, split regions kept */
        CHECK(process_vm_protect(&proc, p, 16384, VM_PROT_READ | VM_PROT_WRITE) == 0);
        CHECK((map_flags(p + 4096) & PTE_WRITABLE) != 0);
        CHECK(process_vm_fault(&proc, p + 4096, VM_FAULT_WRITE) == true);
        CHECK(process_vm_protect(&proc, p + 0x100, 4096, VM_PROT_READ) == -NEKO_EINVAL);
        /* unmap the middle 2 pages, then the rest */
        uint64_t live_before = (uint64_t)g_live_pages;
        CHECK(process_vm_unmap(&proc, p + 4096, 8192) == 0);
        CHECK(g_live_pages == (int)live_before - 2);
        CHECK(!vmm_virt_to_phys(proc.pml4, p + 4096, &(phys_addr_t){0}));
        CHECK(vmm_virt_to_phys(proc.pml4, p, &(phys_addr_t){0}));
        CHECK(vmm_virt_to_phys(proc.pml4, p + 12288, &(phys_addr_t){0}));
        CHECK(process_vm_unmap(&proc, p, 16384) == 0);
        CHECK(proc.vm_regions == NULL && proc.vm_region_count == 0);
        CHECK(proc.mem_pages_used == 0 && g_live_pages == 0);
        CHECK(process_vm_fault(&proc, p, VM_FAULT_WRITE) == false);
    }

    /* 5) Unmap splitting, error handling, full cleanup. */
    proc_teardown(&proc);
    CHECK(g_live_pages == 0);
    proc_fresh(&proc);
    {
        uint64_t p = 0;
        CHECK(process_vm_map(&proc, 0, 16384, VM_PROT_READ | VM_PROT_WRITE, &p) == 0);
        CHECK(process_vm_prefault_range(&proc, p, 16384, true) == true);
        CHECK(process_vm_unmap(&proc, p + 0x200, 100) == -NEKO_EINVAL); /* unaligned */
        CHECK(process_vm_unmap(&proc, p + 4096, 8192) == 0);
        CHECK(proc.vm_region_count == 2);
        CHECK(process_vm_fault(&proc, p + 4096, VM_FAULT_WRITE) == false);
        CHECK(process_vm_fault(&proc, p + 0, VM_FAULT_WRITE) == true);
        CHECK(process_vm_fault(&proc, p + 12288, VM_FAULT_WRITE) == true);
        CHECK(process_vm_protect(&proc, p + 0x800000, 4096, VM_PROT_READ) == -NEKO_ENOENT);
        CHECK(process_vm_unmap(&proc, p, 16384) == 0);
        CHECK(proc.vm_regions == NULL && proc.vm_region_count == 0);
        CHECK(proc.mem_pages_used == 0 && g_live_pages == 0);
        /* protect uncovered range in the middle of a mapping */
        uint64_t q = 0;
        CHECK(process_vm_map(&proc, 0, 4096, VM_PROT_READ, &q) == 0);
        CHECK(process_vm_protect(&proc, q, 8192, VM_PROT_READ) == -NEKO_ENOENT);
        CHECK(process_vm_unmap(&proc, q, 4096) == 0);
    }
    proc_teardown(&proc);
    CHECK(proc.vm_regions == NULL && g_live_pages == 0);

    if (failures) { printf("test_vm_logic: %d failure(s)\n", failures); return 1; }
    printf("test_vm_logic: OK\n");
    return 0;
}
