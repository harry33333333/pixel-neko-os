#ifndef _SYMTAB_H
#define _SYMTAB_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define NEKO_SYMTAB_MAGIC   0x59534B4EU /* 'NKSY' */
#define NEKO_SYMTAB_VERSION 1U
#define NEKO_SYMTAB_MAX_BACKTRACE 16

typedef struct __attribute__((packed)) {
    uint32_t magic;       /* 'NKSY' (0x59534B4E) */
    uint16_t version;     /* 1 */
    uint16_t flags;
    uint32_t entry_count; /* Sorted ascending by addr */
    uint32_t strtab_size;
} neko_symtab_hdr_t;

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint32_t name_off;
    uint32_t size;
} neko_symtab_entry_t;

typedef enum {
    SYM_KIND_UNKNOWN = 0,
    SYM_KIND_KERNEL  = 1,
    SYM_KIND_PDV     = 2,
    SYM_KIND_USER    = 3
} sym_kind_t;

typedef struct {
    sym_kind_t kind;
    char       module[48];
    char       symbol[96];
    uint64_t   offset;
    uint64_t   base_addr;
    bool       found;
} sym_result_t;

/* Initialize from an in-memory KERNEL.SYM buffer (e.g. Limine boot module).
 * The buffer must remain resident for the lifetime of the kernel. */
bool symtab_init_from_buffer(const void* data, size_t size);

/* Fallback loader from VFS after storage mount (C:\boot\KERNEL.SYM or boot CD). */
bool symtab_init_from_vfs(void);

uint32_t symtab_get_count(void);
bool     symtab_is_loaded(void);

/* Pure read-only, lock-free, zero-allocation symbol resolution (panic-safe). */
bool symtab_resolve(uint64_t addr, const char* user_app_name, sym_result_t* out);

/* Format a resolved symbol into "<module>!<sym>+0x<off>" or "<sym>+0x<off>". */
void symtab_format(const sym_result_t* res, char* out, size_t cap);

/* Kernel-only safe stack unwinding (uses page tables so it never faults). */
#ifndef NEKO_SYMTAB_HOST_TEST
#include "vmm.h"
int panic_unwind_frames(uint64_t rip, uint64_t rbp, uint64_t rsp,
                        pagetable_t pml4, bool is_user,
                        uint64_t* out_addrs, int max_frames);
int panic_safe_read_pml4(pagetable_t pml4, uint64_t va, uint8_t* out, int max_bytes);
#endif

#endif /* _SYMTAB_H */

