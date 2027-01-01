#ifndef _CRASH_DUMP_H
#define _CRASH_DUMP_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "idt.h"

/* Write structured crash dump for a Ring 0 kernel panic.
 * Safely checks VFS/disk-logger lock state before touching disk so it never
 * deadlocks. Returns true if saved and writes path/status into out_status. */
bool crash_dump_write_kernel_panic(const struct trap_frame* frame,
                                   const char* name,
                                   uint64_t cr0, uint64_t cr2,
                                   uint64_t cr3, uint64_t cr4,
                                   const uint64_t* bt_addrs, int bt_count,
                                   const uint8_t* insn, int insn_bytes,
                                   char* out_status, size_t status_cap);

/* Write structured crash dump for a Ring 3 process fault (safe VFS context). */
bool crash_dump_write_user_fault(const struct trap_frame* frame,
                                 const char* exc_name,
                                 uint32_t pid, uint64_t tid,
                                 const char* app_name,
                                 const char* exe_path,
                                 uint64_t cr2,
                                 const uint64_t* bt_addrs, int bt_count,
                                 char* out_path, size_t path_cap);

/* Decode x86-64 #PF error code bits into human-readable text. */
void crash_decode_pf_error(uint64_t err_code, char* out, size_t cap);

#endif /* _CRASH_DUMP_H */

