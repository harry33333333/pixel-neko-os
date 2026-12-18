#include "vmm.h"
#include "pmm.h"
#include "spinlock.h"
#include "apic.h"
#include "smp.h"
#include "log.h"
#include "string.h"
#include "boot_framebuffer.h"
#include "limine.h"

#define IA32_PAT_MSR 0x277

extern volatile struct limine_memmap_request memmap_request;

static pagetable_t g_kernel_pml4 = NULL;
static spinlock_t g_vmm_lock = SPINLOCK_INIT;
static spinlock_t g_tlb_lock = SPINLOCK_INIT;
static volatile phys_addr_t g_tlb_target_cr3 = 0;
static volatile virt_addr_t g_tlb_target_va = 0;
static volatile uint32_t g_tlb_pending = 0;

static inline void rdmsr(uint32_t msr, uint32_t* lo, uint32_t* hi) {
    __asm__ volatile ("rdmsr" : "=a"(*lo), "=d"(*hi) : "c"(msr));
}

static inline void wrmsr(uint32_t msr, uint32_t lo, uint32_t hi) {
    __asm__ volatile ("wrmsr" : : "a"(lo), "d"(hi), "c"(msr));
}

void vmm_invlpg(virt_addr_t virt) {
    __asm__ volatile ("invlpg (%0)" : : "r"(virt) : "memory");
}

void vmm_handle_tlb_shootdown_ipi(void) {
    phys_addr_t target_cr3 = g_tlb_target_cr3;
    virt_addr_t target_va  = g_tlb_target_va;
    uint64_t cur_cr3 = 0;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cur_cr3));
    if (target_cr3 == 0 || (cur_cr3 & PTE_ADDR_MASK) == (target_cr3 & PTE_ADDR_MASK)) {
        if (target_va != 0) {
            vmm_invlpg(target_va);
        } else {
            __asm__ volatile ("mov %0, %%cr3" : : "r"(cur_cr3) : "memory");
        }
    }
    __atomic_sub_fetch(&g_tlb_pending, 1u, __ATOMIC_RELEASE);
}

void vmm_tlb_shootdown(pagetable_t pml4, virt_addr_t virt) {
    if (virt != 0) {
        vmm_invlpg(virt);
    }
    uint32_t online = smp_get_online_cpus();
    if (online <= 1) return;

    phys_addr_t cr3 = 0;
    if (pml4 && pml4 != g_kernel_pml4) {
        (void)virt_to_phys_checked(pml4, &cr3);
    }

    uint64_t flags = spin_lock_irqsave(&g_tlb_lock);
    g_tlb_target_cr3 = cr3;
    g_tlb_target_va  = virt;
    __atomic_store_n(&g_tlb_pending, online - 1u, __ATOMIC_RELEASE);
    lapic_broadcast_ipi_others(VEC_IPI_TLB_SHOOTDOWN);

    uint32_t timeout = 2000000u;
    while (__atomic_load_n(&g_tlb_pending, __ATOMIC_ACQUIRE) > 0 && --timeout) {
        __asm__ volatile ("pause" : : : "memory");
    }
    spin_unlock_irqrestore(&g_tlb_lock, flags);
}

void vmm_init_pat_ap(void) {
    uint32_t pat_lo = 0, pat_hi = 0;
    rdmsr(IA32_PAT_MSR, &pat_lo, &pat_hi);
    pat_lo &= ~(0xFFu << 8);
    pat_lo |= (0x01u << 8);
    wrmsr(IA32_PAT_MSR, pat_lo, pat_hi);
    if (g_kernel_pml4) {
        vmm_switch_pml4(g_kernel_pml4);
    }
}

void vmm_switch_pml4(pagetable_t pml4) {
    phys_addr_t phys = 0;
    if (virt_to_phys_checked(pml4, &phys)) {
        __asm__ volatile ("mov %0, %%cr3" : : "r"(phys) : "memory");
    }
}

pagetable_t vmm_get_kernel_pml4(void) {
    return g_kernel_pml4;
}

pagetable_t vmm_create_address_space(void) {
    if (!g_kernel_pml4) return NULL;

    phys_addr_t pml4_phys = pmm_alloc_page();
    if (!pml4_phys) return NULL;

    pagetable_t pml4 = (pagetable_t)phys_to_virt(pml4_phys);
    if (!pml4) {
        pmm_free_page(pml4_phys);
        return NULL;
    }

    memset(pml4, 0, PAGE_SIZE);

    /*
     * Copy only the kernel half. The low half deliberately starts empty so
     * Ring 3 never inherits the P2 identity maps.
     */
    for (uint32_t i = 256; i < 512; i++) {
        pml4[i] = g_kernel_pml4[i];
    }

    return pml4;
}

void vmm_destroy_address_space(pagetable_t pml4) {
    if (!pml4 || pml4 == g_kernel_pml4) return;

    /* Walk user lower-half entries [0..255]. Shared surfaces reside in
     * [0x0000600000000000 .. 0x0000700000000000) and are owned by IPC/WM. */
    for (uint64_t i4 = 0; i4 < 256; i4++) {
        uint64_t pml4e = pml4[i4];
        if (!(pml4e & PTE_PRESENT)) continue;
        phys_addr_t pdpt_phys = pml4e & PTE_ADDR_MASK;
        pagetable_t pdpt = (pagetable_t)phys_to_virt(pdpt_phys);
        if (pdpt) {
            for (uint64_t i3 = 0; i3 < 512; i3++) {
                uint64_t pdpte = pdpt[i3];
                if (!(pdpte & PTE_PRESENT) || (pdpte & PTE_LARGE_PAGE)) continue;
                phys_addr_t pd_phys = pdpte & PTE_ADDR_MASK;
                pagetable_t pd = (pagetable_t)phys_to_virt(pd_phys);
                if (pd) {
                    for (uint64_t i2 = 0; i2 < 512; i2++) {
                        uint64_t pde = pd[i2];
                        if (!(pde & PTE_PRESENT) || (pde & PTE_LARGE_PAGE)) continue;
                        phys_addr_t pt_phys = pde & PTE_ADDR_MASK;
                        pagetable_t pt = (pagetable_t)phys_to_virt(pt_phys);
                        if (pt) {
                            for (uint64_t i1 = 0; i1 < 512; i1++) {
                                uint64_t pte = pt[i1];
                                if (!(pte & PTE_PRESENT)) continue;
                                uint64_t vaddr = (i4 << 39) | (i3 << 30) |
                                                 (i2 << 21) | (i1 << 12);
                                if (vaddr < 0x0000600000000000ULL ||
                                    vaddr >= 0x0000700000000000ULL) {
                                    pmm_free_page(pte & PTE_ADDR_MASK);
                                }
                            }
                        }
                        pmm_free_page(pt_phys);
                    }
                }
                pmm_free_page(pd_phys);
            }
        }
        pmm_free_page(pdpt_phys);
        pml4[i4] = 0;
    }

    phys_addr_t pml4_phys = 0;
    if (virt_to_phys_checked(pml4, &pml4_phys)) {
        pmm_free_page(pml4_phys);
    }
}

bool vmm_virt_to_phys(pagetable_t pml4, virt_addr_t virt, phys_addr_t* phys) {
    if (!pml4 || !phys) return false;

    uint64_t pml4_idx = (virt >> 39) & 0x1FF;
    uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
    uint64_t pd_idx   = (virt >> 21) & 0x1FF;
    uint64_t pt_idx   = (virt >> 12) & 0x1FF;

    uint64_t pml4e = pml4[pml4_idx];
    if (!(pml4e & PTE_PRESENT)) return false;
    pagetable_t pdpt = (pagetable_t)phys_to_virt(pml4e & PTE_ADDR_MASK);
    if (!pdpt) return false;

    uint64_t pdpte = pdpt[pdpt_idx];
    if (!(pdpte & PTE_PRESENT)) return false;
    if (pdpte & PTE_LARGE_PAGE) {
        *phys = (pdpte & PTE_ADDR_MASK & ~((1ULL << 30) - 1)) |
                (virt & ((1ULL << 30) - 1));
        return true;
    }

    pagetable_t pd = (pagetable_t)phys_to_virt(pdpte & PTE_ADDR_MASK);
    if (!pd) return false;

    uint64_t pde = pd[pd_idx];
    if (!(pde & PTE_PRESENT)) return false;
    if (pde & PTE_LARGE_PAGE) {
        *phys = (pde & PTE_ADDR_MASK & ~((1ULL << 21) - 1)) |
                (virt & ((1ULL << 21) - 1));
        return true;
    }

    pagetable_t pt = (pagetable_t)phys_to_virt(pde & PTE_ADDR_MASK);
    if (!pt) return false;

    uint64_t pte = pt[pt_idx];
    if (!(pte & PTE_PRESENT)) return false;
    *phys = (pte & PTE_ADDR_MASK) | (virt & 0xFFFULL);
    return true;
}

bool vmm_user_range_ok(pagetable_t pml4, virt_addr_t virt, size_t size, bool write) {
    if (!pml4) return false;
    if (size == 0) return true;
    if (virt >= 0x0000800000000000ULL) return false;
    if (size > UINT64_MAX - virt) return false;
    if (virt + size - 1 >= 0x0000800000000000ULL) return false;

    uint64_t first = virt & PAGE_MASK;
    uint64_t last = (virt + size - 1) & PAGE_MASK;

    for (uint64_t page = first; ; page += PAGE_SIZE) {
        uint64_t pml4_idx = (page >> 39) & 0x1FF;
        uint64_t pdpt_idx = (page >> 30) & 0x1FF;
        uint64_t pd_idx   = (page >> 21) & 0x1FF;
        uint64_t pt_idx   = (page >> 12) & 0x1FF;

        uint64_t pml4e = pml4[pml4_idx];
        if (!(pml4e & PTE_PRESENT) || !(pml4e & PTE_USER)) return false;
        pagetable_t pdpt = (pagetable_t)phys_to_virt(pml4e & PAGE_MASK);
        if (!pdpt) return false;

        uint64_t pdpte = pdpt[pdpt_idx];
        if (!(pdpte & PTE_PRESENT) || !(pdpte & PTE_USER)) return false;
        if (pdpte & PTE_LARGE_PAGE) {
            if (write && !(pdpte & PTE_WRITABLE)) return false;
        } else {
            pagetable_t pd = (pagetable_t)phys_to_virt(pdpte & PAGE_MASK);
            if (!pd) return false;

            uint64_t pde = pd[pd_idx];
            if (!(pde & PTE_PRESENT) || !(pde & PTE_USER)) return false;
            if (pde & PTE_LARGE_PAGE) {
                if (write && !(pde & PTE_WRITABLE)) return false;
            } else {
                pagetable_t pt = (pagetable_t)phys_to_virt(pde & PAGE_MASK);
                if (!pt) return false;
                uint64_t pte = pt[pt_idx];
                if (!(pte & PTE_PRESENT) || !(pte & PTE_USER)) return false;
                if (write && !(pte & PTE_WRITABLE)) return false;
            }
        }

        if (page == last) break;
    }

    return true;
}

static pagetable_t get_next_level(pagetable_t table, uint64_t index, bool allocate, uint64_t flags) {
    uint64_t entry = table[index];
    if (entry & PTE_PRESENT) {
        if (entry & PTE_LARGE_PAGE) {
            return NULL; // Already mapped as large page (1GB / 2MB)
        }
        if (flags & PTE_WRITABLE) {
            table[index] |= PTE_WRITABLE;
        }
        if (flags & PTE_USER) {
            table[index] |= PTE_USER;
        }
        phys_addr_t phys = entry & ~0xFFFULL;
        return (pagetable_t)phys_to_virt(phys);
    }

    if (!allocate) return NULL;

    phys_addr_t new_table_phys = pmm_alloc_page();
    if (!new_table_phys) return NULL;

    pagetable_t new_table = (pagetable_t)phys_to_virt(new_table_phys);
    memset(new_table, 0, PAGE_SIZE);

    table[index] = new_table_phys | PTE_PRESENT | PTE_WRITABLE |
                  (flags & (PTE_USER | PTE_WRITABLE));
    return new_table;
}

bool vmm_map_page(pagetable_t pml4, virt_addr_t virt, phys_addr_t phys, uint64_t flags) {
    if (!pml4) return false;

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    uint64_t pml4_idx = (virt >> 39) & 0x1FF;
    uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
    uint64_t pd_idx   = (virt >> 21) & 0x1FF;
    uint64_t pt_idx   = (virt >> 12) & 0x1FF;

    pagetable_t pdpt = get_next_level(pml4, pml4_idx, true, flags);
    if (!pdpt) {
        bool ok = (pml4[pml4_idx] & PTE_LARGE_PAGE) != 0;
        spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
        return ok;
    }

    if (pdpt[pdpt_idx] & PTE_LARGE_PAGE) {
        spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
        return true; // Covered by 1GB large page
    }

    pagetable_t pd = get_next_level(pdpt, pdpt_idx, true, flags);
    if (!pd) {
        spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
        return false;
    }

    if (pd[pd_idx] & PTE_LARGE_PAGE) {
        spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
        return true; // Covered by 2MB large page
    }

    pagetable_t pt = get_next_level(pd, pd_idx, true, flags);
    if (!pt) {
        spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
        return false;
    }

    pt[pt_idx] = (phys & ~0xFFFULL) | flags | PTE_PRESENT;
    vmm_invlpg(virt);
    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return true;
}

bool vmm_map_range(pagetable_t pml4, virt_addr_t virt, phys_addr_t phys, size_t size, uint64_t flags) {
    if (!pml4 || size == 0) return false;
    uint64_t page_offset = virt & 0xFFFULL;
    uint64_t start_virt = virt & ~0xFFFULL;
    uint64_t start_phys = phys & ~0xFFFULL;
    uint64_t total_size = size + page_offset;
    uint64_t page_count = (total_size + PAGE_SIZE - 1) / PAGE_SIZE;

    for (uint64_t i = 0; i < page_count; i++) {
        if (!vmm_map_page(pml4, start_virt + i * PAGE_SIZE, start_phys + i * PAGE_SIZE, flags)) {
            return false;
        }
    }
    return true;
}

bool vmm_unmap_page_nosync(pagetable_t pml4, virt_addr_t virt) {
    if (!pml4) return false;

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    uint64_t pml4_idx = (virt >> 39) & 0x1FF;
    uint64_t pdpt_idx = (virt >> 30) & 0x1FF;
    uint64_t pd_idx   = (virt >> 21) & 0x1FF;
    uint64_t pt_idx   = (virt >> 12) & 0x1FF;

    pagetable_t pdpt = get_next_level(pml4, pml4_idx, false, 0);
    if (!pdpt) { spin_unlock_irqrestore(&g_vmm_lock, irq_flags); return false; }

    pagetable_t pd = get_next_level(pdpt, pdpt_idx, false, 0);
    if (!pd) { spin_unlock_irqrestore(&g_vmm_lock, irq_flags); return false; }

    pagetable_t pt = get_next_level(pd, pd_idx, false, 0);
    if (!pt) { spin_unlock_irqrestore(&g_vmm_lock, irq_flags); return false; }

    pt[pt_idx] = 0;
    vmm_invlpg(virt);
    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return true;
}

bool vmm_unmap_page(pagetable_t pml4, virt_addr_t virt) {
    if (!vmm_unmap_page_nosync(pml4, virt)) return false;
    vmm_tlb_shootdown(pml4, virt);
    return true;
}

void vmm_init(void) {
    // 1. Get current PML4 physical base from CR3
    uint64_t cr3 = 0;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    phys_addr_t pml4_phys = cr3 & ~0xFFFULL;
    g_kernel_pml4 = (pagetable_t)phys_to_virt(pml4_phys);

    log_printf("[VMM] 4-Level Paging initialized. Kernel PML4 @ Phys 0x%016llx, Virt 0x%016llx\n",
               pml4_phys, (uint64_t)g_kernel_pml4);

    // 2. Configure IA32_PAT MSR (0x277): Set Entry 1 (bits 8..15) to Write-Combining (WC = 0x01)
    uint32_t pat_lo = 0, pat_hi = 0;
    rdmsr(IA32_PAT_MSR, &pat_lo, &pat_hi);
    
    // Clear Entry 1 (bits 8..15) and set to 0x01 (WC)
    pat_lo &= ~(0xFF << 8);
    pat_lo |= (0x01 << 8);
    wrmsr(IA32_PAT_MSR, pat_lo, pat_hi);
    vmm_switch_pml4(g_kernel_pml4);

    log_printf("[VMM] IA32_PAT MSR configured: PAT Entry 1 = 0x01 (Write-Combining WC enabled).\n");

    // 3. Explicitly map low 1MB BIOS / EBDA / ROM area (0x00001000 .. 0x00100000)
    // Page 0 (0x0..0x1000) is kept unmapped to trap NULL pointers!
    for (uint64_t addr = PAGE_SIZE; addr < 0x100000; addr += PAGE_SIZE) {
        vmm_map_page(g_kernel_pml4, g_hhdm.hhdm_offset + addr, addr, PTE_PRESENT | PTE_WRITABLE);
        vmm_map_page(g_kernel_pml4, addr, addr, PTE_PRESENT | PTE_WRITABLE);
    }
    log_printf("[VMM] Low 1MB (0x00001000 - 0x00100000, 255 pages) mapped to HHDM & Identity.\n");

    // 4. Explicitly map all ACPI_RECLAIMABLE, ACPI_NVS, and RESERVED ranges reported by Limine
    if (memmap_request.response) {
        uint64_t total_mapped_pages = 0;
        for (uint64_t i = 0; i < memmap_request.response->entry_count; i++) {
            struct limine_memmap_entry* e = memmap_request.response->entries[i];
            if (e->type == LIMINE_MEMMAP_ACPI_RECLAIMABLE ||
                e->type == LIMINE_MEMMAP_ACPI_NVS ||
                e->type == LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE ||
                (e->type == LIMINE_MEMMAP_RESERVED && e->length <= 16 * 1024 * 1024)) {
                
                uint64_t start = e->base & ~0xFFFULL;
                uint64_t end = (e->base + e->length + PAGE_SIZE - 1) & ~0xFFFULL;
                for (uint64_t p = start; p < end; p += PAGE_SIZE) {
                    if (p == 0) continue; // Keep NULL trap
                    vmm_map_page(g_kernel_pml4, g_hhdm.hhdm_offset + p, p, PTE_PRESENT | PTE_WRITABLE);
                    total_mapped_pages++;
                }
            }
        }
        log_printf("[VMM] ACPI & System Reserved tables (%llu pages) mapped to HHDM.\n", total_mapped_pages);
    }

    // 5. Explicitly map Local APIC (0xFEE00000) and IOAPIC (0xFEC00000) MMIO pages
    vmm_map_page(g_kernel_pml4, g_hhdm.hhdm_offset + 0xFEE00000, 0xFEE00000, PTE_PRESENT | PTE_WRITABLE | PTE_PCD);
    vmm_map_page(g_kernel_pml4, 0xFEE00000, 0xFEE00000, PTE_PRESENT | PTE_WRITABLE | PTE_PCD);

    vmm_map_page(g_kernel_pml4, g_hhdm.hhdm_offset + 0xFEC00000, 0xFEC00000, PTE_PRESENT | PTE_WRITABLE | PTE_PCD);
    vmm_map_page(g_kernel_pml4, 0xFEC00000, 0xFEC00000, PTE_PRESENT | PTE_WRITABLE | PTE_PCD);
    log_printf("[VMM] LAPIC (0xFEE00000) & IOAPIC (0xFEC00000) MMIO pages mapped (PCD enabled).\n");
}

bool vmm_remap_framebuffer_wc(void) {
    static phys_addr_t g_wc_mapped_page_phys = 0;
    static uint64_t g_wc_mapped_pages = 0;

    if (!g_kernel_pml4) return false;
    if (!g_main_surface.framebuffer_virt || !g_main_surface.framebuffer_phys) {
        return false;
    }

    uint64_t fb_size = (uint64_t)g_main_surface.pitch * g_main_surface.height;
    if (fb_size == 0) return false;

    phys_addr_t fb_phys = (phys_addr_t)g_main_surface.framebuffer_phys;
    if (fb_phys >= g_hhdm.hhdm_offset && g_hhdm.hhdm_offset > 0) {
        fb_phys -= g_hhdm.hhdm_offset;
    }

    /*
     * Do not remap the Limine-provided HHDM address in place. Bootloaders often
     * cover HHDM with 1 GiB or 2 MiB pages, and vmm_map_page() cannot change a
     * leaf attribute without first splitting that mapping. A private WC window
     * avoids the conflict and makes framebuffer visibility deterministic on
     * both legacy IGP and modern discrete graphics.
     */
    const virt_addr_t wc_base = 0xFFFF900000000000ULL;
    uint64_t page_offset = fb_phys & (PAGE_SIZE - 1);
    phys_addr_t page_phys = fb_phys & PAGE_MASK;
    uint64_t fb_pages =
        (fb_size + page_offset + PAGE_SIZE - 1) / PAGE_SIZE;

    if (g_wc_mapped_pages >= fb_pages && g_wc_mapped_page_phys == page_phys) {
        g_main_surface.framebuffer_virt = (void*)(wc_base + page_offset);
        return true;
    }

    uint64_t wc_flags =
        PTE_PRESENT | PTE_WRITABLE | PTE_PWT | PTE_NX;

    bool phys_changed = (g_wc_mapped_pages > 0 && g_wc_mapped_page_phys != page_phys);
    uint64_t start_page = phys_changed ? 0 : g_wc_mapped_pages;

    for (uint64_t p = start_page; p < fb_pages; p++) {
        if (!vmm_map_page(g_kernel_pml4, wc_base + p * PAGE_SIZE,
                          page_phys + p * PAGE_SIZE, wc_flags)) {
            log_printf("[VMM] Failed to map framebuffer WC window at page %llu\n",
                       (unsigned long long)p);
            return false;
        }
        if (phys_changed && p < g_wc_mapped_pages) {
            vmm_tlb_shootdown(g_kernel_pml4, wc_base + p * PAGE_SIZE);
        }
    }

    g_wc_mapped_page_phys = page_phys;
    if (phys_changed || fb_pages > g_wc_mapped_pages) {
        g_wc_mapped_pages = fb_pages;
    }
    g_main_surface.framebuffer_virt = (void*)(wc_base + page_offset);
    __asm__ volatile ("mfence" : : : "memory");
    log_printf("[VMM] Framebuffer (%llu KB, %llu pages) mapped to dedicated PAT Write-Combining window @ %p!\n",
               fb_size / 1024, fb_pages, g_main_surface.framebuffer_virt);
    return true;
}

