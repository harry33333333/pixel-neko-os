#include "symtab.h"
#ifndef NEKO_SYMTAB_HOST_TEST
#include "log.h"
#include "mm.h"
#include "pdv.h"
#include "pmm.h"
#include "settings.h"
#include "string.h"
#include "vfs.h"
#include "vmm.h"

extern uint8_t _kernel_start[];
extern uint8_t _kernel_text_end[];
extern uint8_t _kernel_end[];
#else
#include <string.h>
#endif

#define SYMTAB_KERNEL_BASE 0xFFFFFFFF80000000ULL
#define SYMTAB_KERNEL_MAX_FALLBACK 0xFFFFFFFF82000000ULL
#define SYMTAB_PDV_BASE    0xFFFFFFFF90000000ULL
#define SYMTAB_PDV_END     0xFFFFFFFFC0000000ULL
#define SYMTAB_USER_BASE   0x0000000000400000ULL
#define SYMTAB_USER_MAX    0x0000800000000000ULL

static const neko_symtab_entry_t* g_entries = NULL;
static uint32_t g_entry_count = 0;
static const char* g_strtab = NULL;
static uint32_t g_strtab_size = 0;

static void sym_copy_str(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static size_t sym_append_str(char* dst, size_t pos, size_t cap, const char* src) {
    if (!dst || !src || cap == 0) return pos;
    while (*src && pos + 1 < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t sym_append_hex(char* dst, size_t pos, size_t cap, uint64_t val) {
    static const char hex[] = "0123456789abcdef";
    char tmp[20];
    int n = 0;
    if (val == 0) {
        tmp[n++] = '0';
    } else {
        while (val > 0 && n < 16) {
            tmp[n++] = hex[val & 0xFULL];
            val >>= 4;
        }
    }
    pos = sym_append_str(dst, pos, cap, "0x");
    while (n > 0 && pos + 1 < cap) {
        dst[pos++] = tmp[--n];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static uint64_t sym_kernel_end_addr(void) {
#ifndef NEKO_SYMTAB_HOST_TEST
    uint64_t end = (uint64_t)(uintptr_t)_kernel_end;
    if (end > SYMTAB_KERNEL_BASE && end < SYMTAB_PDV_BASE) return end;
#endif
    return SYMTAB_KERNEL_MAX_FALLBACK;
}

#ifndef NEKO_SYMTAB_HOST_TEST
static uint64_t sym_kernel_text_end_addr(void) {
    uint64_t end = (uint64_t)(uintptr_t)_kernel_text_end;
    if (end > SYMTAB_KERNEL_BASE && end < SYMTAB_PDV_BASE) return end;
    return SYMTAB_KERNEL_MAX_FALLBACK;
}
#endif

bool symtab_init_from_buffer(const void* data, size_t size) {
    if (!data || size < sizeof(neko_symtab_hdr_t)) return false;

    const neko_symtab_hdr_t* hdr = (const neko_symtab_hdr_t*)data;
    if (hdr->magic != NEKO_SYMTAB_MAGIC || hdr->version != NEKO_SYMTAB_VERSION) {
        return false;
    }
    if (hdr->entry_count == 0 || hdr->entry_count > 200000U || hdr->strtab_size == 0) {
        return false;
    }

    uint64_t entries_bytes = (uint64_t)hdr->entry_count * sizeof(neko_symtab_entry_t);
    uint64_t total_needed = (uint64_t)sizeof(neko_symtab_hdr_t) + entries_bytes + (uint64_t)hdr->strtab_size;
    if (total_needed > (uint64_t)size) {
        return false;
    }

    const uint8_t* base = (const uint8_t*)data;
    const neko_symtab_entry_t* entries = (const neko_symtab_entry_t*)(base + sizeof(neko_symtab_hdr_t));
    const char* strtab = (const char*)(base + sizeof(neko_symtab_hdr_t) + entries_bytes);

    /* Ensure strtab terminates safely and entries are monotonic ascending. */
    if (strtab[hdr->strtab_size - 1U] != '\0') {
        return false;
    }
    for (uint32_t i = 1; i < hdr->entry_count; i++) {
        if (entries[i].addr < entries[i - 1U].addr) {
            return false;
        }
    }

    g_entries = entries;
    g_entry_count = hdr->entry_count;
    g_strtab = strtab;
    g_strtab_size = hdr->strtab_size;
    return true;
}

#ifndef NEKO_SYMTAB_HOST_TEST
static bool symtab_load_vfs_path(const char* path) {
    vfs_dirent_t ent;
    if (vfs_find_file(path, &ent) != VFS_OK || ent.is_dir ||
        ent.size < sizeof(neko_symtab_hdr_t) || ent.size > 4U * 1024U * 1024U) {
        return false;
    }
    size_t pages = ((size_t)ent.size + PAGE_SIZE - 1ULL) / PAGE_SIZE;
    phys_addr_t phys = pmm_alloc_pages(pages);
    if (!phys) return false;
    uint8_t* buf = (uint8_t*)phys_to_virt(phys);
    int rd = vfs_read_file(path, buf, (unsigned int)ent.size);
    if (rd != (int)ent.size || !symtab_init_from_buffer(buf, (size_t)ent.size)) {
        pmm_free_pages(phys, pages);
        return false;
    }
    log_printf("[SYM ] Loaded %u kernel symbols from %s (%llu bytes)\n",
               g_entry_count, path, (unsigned long long)ent.size);
    return true;
}

bool symtab_init_from_vfs(void) {
    if (g_entry_count > 0) return true;

    char path[32];
    char sys = settings_get_system_drive();
    if (sys >= 'A' && sys <= 'Z') {
        path[0] = sys; path[1] = ':';
        sym_copy_str(path + 2, sizeof(path) - 2, "\\boot\\KERNEL.SYM");
        if (symtab_load_vfs_path(path)) return true;
    }
    char cd = vfs_get_boot_cdrom_letter();
    if (cd >= 'A' && cd <= 'Z') {
        path[0] = cd; path[1] = ':';
        sym_copy_str(path + 2, sizeof(path) - 2, "\\boot\\KERNEL.SYM");
        if (symtab_load_vfs_path(path)) return true;
    }
    return false;
}
#else
bool symtab_init_from_vfs(void) {
    return g_entry_count > 0;
}
#endif

uint32_t symtab_get_count(void) {
    return g_entry_count;
}

bool symtab_is_loaded(void) {
    return g_entries != NULL && g_entry_count > 0 && g_strtab != NULL;
}

static bool symtab_lookup_kernel(uint64_t addr, sym_result_t* out) {
    if (!symtab_is_loaded()) return false;
    if (addr < g_entries[0].addr) return false;

    uint32_t lo = 0;
    uint32_t hi = g_entry_count;
    while (lo + 1U < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (g_entries[mid].addr <= addr) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const neko_symtab_entry_t* e = &g_entries[lo];
    if (addr < e->addr) return false;
    uint64_t off = addr - e->addr;
    /* Reject absurdly distant matches beyond the function/segment window. */
    uint64_t max_off = (e->size > 0) ? ((uint64_t)e->size + 0x1000ULL) : 0x20000ULL;
    if (off > max_off) return false;
    if (e->name_off >= g_strtab_size) return false;

    out->kind = SYM_KIND_KERNEL;
    sym_copy_str(out->module, sizeof(out->module), "kernel");
    sym_copy_str(out->symbol, sizeof(out->symbol), g_strtab + e->name_off);
    out->offset = off;
    out->base_addr = e->addr;
    out->found = true;
    return true;
}

bool symtab_resolve(uint64_t addr, const char* user_app_name, sym_result_t* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    if (addr >= SYMTAB_KERNEL_BASE && addr < sym_kernel_end_addr()) {
        if (symtab_lookup_kernel(addr, out)) {
            return true;
        }
        out->kind = SYM_KIND_KERNEL;
        sym_copy_str(out->module, sizeof(out->module), "kernel");
        out->symbol[0] = '\0';
        out->offset = addr - SYMTAB_KERNEL_BASE;
        out->base_addr = SYMTAB_KERNEL_BASE;
        out->found = false;
        return true;
    }

#ifndef NEKO_SYMTAB_HOST_TEST
    if (addr >= SYMTAB_PDV_BASE && addr < SYMTAB_PDV_END) {
        char pdv_name[48];
        uint64_t pdv_base = 0;
        if (pdv_find_by_addr_lockless(addr, pdv_name, sizeof(pdv_name), &pdv_base)) {
            out->kind = SYM_KIND_PDV;
            sym_copy_str(out->module, sizeof(out->module), pdv_name);
            out->symbol[0] = '\0';
            out->offset = addr - pdv_base;
            out->base_addr = pdv_base;
            out->found = true;
            return true;
        }
    }
#endif

    if (addr >= SYMTAB_USER_BASE && addr < SYMTAB_USER_MAX) {
        out->kind = SYM_KIND_USER;
        if (user_app_name && user_app_name[0]) {
            sym_copy_str(out->module, sizeof(out->module), user_app_name);
        } else {
            sym_copy_str(out->module, sizeof(out->module), "user.pxe");
        }
        out->symbol[0] = '\0';
        out->offset = addr - SYMTAB_USER_BASE;
        out->base_addr = SYMTAB_USER_BASE;
        out->found = true;
        return true;
    }

    return false;
}

void symtab_format(const sym_result_t* res, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (!res || res->kind == SYM_KIND_UNKNOWN) {
        sym_copy_str(out, cap, "<unknown>");
        return;
    }
    size_t pos = 0;
    out[0] = '\0';
    if (res->kind == SYM_KIND_KERNEL && res->symbol[0]) {
        pos = sym_append_str(out, pos, cap, res->symbol);
        if (res->offset > 0) {
            pos = sym_append_str(out, pos, cap, "+");
            pos = sym_append_hex(out, pos, cap, res->offset);
        }
    } else if (res->module[0]) {
        pos = sym_append_str(out, pos, cap, res->module);
        if (res->symbol[0]) {
            pos = sym_append_str(out, pos, cap, "!");
            pos = sym_append_str(out, pos, cap, res->symbol);
        }
        pos = sym_append_str(out, pos, cap, "+");
        pos = sym_append_hex(out, pos, cap, res->offset);
    } else {
        sym_copy_str(out, cap, "<unknown>");
    }
}

#ifndef NEKO_SYMTAB_HOST_TEST
int panic_safe_read_pml4(pagetable_t pml4, uint64_t va, uint8_t* out, int max_bytes) {
    if (!pml4 || !out || max_bytes <= 0) return 0;
    int done = 0;
    while (done < max_bytes) {
        uint64_t cur = va + (uint64_t)done;
        phys_addr_t phys = 0;
        if (!vmm_virt_to_phys(pml4, cur & PAGE_MASK, &phys)) return done;
        uint64_t page_off = cur & (PAGE_SIZE - 1ULL);
        int step = (int)(PAGE_SIZE - page_off);
        if (step > max_bytes - done) step = max_bytes - done;
        const uint8_t* src = (const uint8_t*)phys_to_virt(phys);
        if (!src) return done;
        for (int i = 0; i < step; i++) out[done + i] = src[page_off + (uint64_t)i];
        done += step;
    }
    return done;
}

static bool panic_addr_is_code_candidate(uint64_t addr, bool is_user) {
    if (is_user) {
        return addr >= SYMTAB_USER_BASE && addr < SYMTAB_USER_MAX;
    }
    if (addr >= SYMTAB_KERNEL_BASE && addr < sym_kernel_text_end_addr()) {
        return true;
    }
    if (addr >= SYMTAB_PDV_BASE && addr < SYMTAB_PDV_END) {
        char tmp[48];
        uint64_t base = 0;
        return pdv_find_by_addr_lockless(addr, tmp, sizeof(tmp), &base);
    }
    return false;
}

int panic_unwind_frames(uint64_t rip, uint64_t rbp, uint64_t rsp,
                        pagetable_t pml4, bool is_user,
                        uint64_t* out_addrs, int max_frames) {
    if (!out_addrs || max_frames <= 0) return 0;
    if (max_frames > NEKO_SYMTAB_MAX_BACKTRACE) max_frames = NEKO_SYMTAB_MAX_BACKTRACE;

    int count = 0;
    if (rip != 0) {
        out_addrs[count++] = rip;
    }
    if (!pml4) return count;

    /* Walk RBP frame pointer chain safely via page tables. */
    uint64_t cur_rbp = rbp;
    for (int depth = 0; depth < max_frames - 1 && count < max_frames; depth++) {
        if (cur_rbp == 0 || (cur_rbp & 7ULL) != 0) break;
        if (is_user) {
            if (cur_rbp < 0x10000ULL || cur_rbp >= SYMTAB_USER_MAX - 16ULL) break;
        } else {
            if (cur_rbp < 0xFFFF800000000000ULL) break;
        }

        uint64_t pair[2] = { 0, 0 };
        if (panic_safe_read_pml4(pml4, cur_rbp, (uint8_t*)pair, sizeof(pair)) != (int)sizeof(pair)) {
            break;
        }
        uint64_t next_rbp = pair[0];
        uint64_t ret_addr = pair[1];
        if (ret_addr == 0) break;

        if (!panic_addr_is_code_candidate(ret_addr, is_user)) {
            break;
        }
        out_addrs[count++] = ret_addr;

        if (next_rbp <= cur_rbp || (next_rbp - cur_rbp) > 65536ULL) {
            break;
        }
        cur_rbp = next_rbp;
    }

    /* Fallback: if frame pointers yielded <= 1 frame in kernel mode, scan top
     * stack words for kernel/PDV return-address candidates. */
    if (!is_user && count <= 1 && rsp >= 0xFFFF800000000000ULL) {
        uint64_t words[48];
        int nbytes = panic_safe_read_pml4(pml4, rsp, (uint8_t*)words, sizeof(words));
        int nwords = nbytes / (int)sizeof(uint64_t);
        for (int i = 0; i < nwords && count < max_frames; i++) {
            uint64_t w = words[i];
            if (!panic_addr_is_code_candidate(w, false)) continue;
            bool dup = false;
            for (int k = 0; k < count; k++) {
                if (out_addrs[k] == w) { dup = true; break; }
            }
            if (!dup) out_addrs[count++] = w;
        }
    }

    return count;
}
#endif
