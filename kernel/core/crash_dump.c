#include "crash_dump.h"
#include "fat.h"
#include "gfx_accel.h"
#include "log.h"
#include "mm.h"
#include "pdv.h"
#include "percpu.h"
#include "pmm.h"
#include "process.h"
#include "pxe.h"
#include "settings.h"
#include "string.h"
#include "symtab.h"
#include "version.h"
#include "vfs.h"
#include "vmm.h"

#define CRASH_DUMP_BUF_SIZE 16384u

static char g_dump_buf[CRASH_DUMP_BUF_SIZE];
static char g_klog_lines[64][160];

typedef struct {
    char*  buf;
    size_t pos;
    size_t cap;
} dump_writer_t;

static void dw_puts(dump_writer_t* w, const char* s) {
    if (!w || !s) return;
    while (*s && w->pos + 1 < w->cap) {
        w->buf[w->pos++] = *s++;
    }
    if (w->pos < w->cap) w->buf[w->pos] = '\0';
}

static void dw_putc(dump_writer_t* w, char c) {
    if (!w || w->pos + 1 >= w->cap) return;
    w->buf[w->pos++] = c;
    w->buf[w->pos] = '\0';
}

static void dw_put_u64_dec(dump_writer_t* w, uint64_t val, int min_digits) {
    char tmp[24];
    int n = 0;
    if (val == 0) tmp[n++] = '0';
    while (val > 0 && n < 22) {
        tmp[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    }
    while (n < min_digits && n < 22) tmp[n++] = '0';
    while (n > 0) dw_putc(w, tmp[--n]);
}

static void dw_put_hex(dump_writer_t* w, uint64_t val, int digits) {
    static const char hex[] = "0123456789abcdef";
    dw_puts(w, "0x");
    for (int i = digits - 1; i >= 0; i--) {
        dw_putc(w, hex[(val >> (i * 4)) & 0xFULL]);
    }
}

void crash_decode_pf_error(uint64_t err, char* out, size_t cap) {
    if (!out || cap == 0) return;
    dump_writer_t w = { out, 0, cap };
    out[0] = '\0';
    dw_puts(&w, (err & 4ULL) ? "R3" : "R0");
    dw_puts(&w, (err & 2ULL) ? " WRITE" : " READ");
    dw_puts(&w, (err & 1ULL) ? " PROT" : " NOT-PRESENT");
    if (err & 16ULL) dw_puts(&w, " IFETCH");
    if (err & 8ULL)  dw_puts(&w, " RSVD");
}

static char cd_tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static void sanitize_app_tag(const char* app_name, char* out, size_t cap) {
    if (!out || cap < 2) return;
    size_t pos = 0;
    if (app_name) {
        for (size_t i = 0; app_name[i] && pos + 1 < cap && pos < 16; i++) {
            char c = app_name[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-') {
                out[pos++] = cd_tolower(c);
            } else if (c == '.') {
                break;
            }
        }
    }
    if (pos == 0) {
        out[pos++] = 'a'; out[pos++] = 'p'; out[pos++] = 'p';
    }
    out[pos] = '\0';
}

static void format_rtc_ymd(char ymd[9], pxe_rtc_time_t* out_rtc) {
    pxe_rtc_time_t rtc;
    memset(&rtc, 0, sizeof(rtc));
    uint32_t y = 2026, m = 1, d = 1;
    if (pxe_kern_get_rtc(&rtc) == 0 &&
        rtc.year >= 2000 && rtc.year <= 2099 &&
        rtc.month >= 1 && rtc.month <= 12 &&
        rtc.day >= 1 && rtc.day <= 31) {
        y = rtc.year; m = rtc.month; d = rtc.day;
    }
    if (out_rtc) *out_rtc = rtc;
    dump_writer_t w = { ymd, 0, 9 };
    dw_put_u64_dec(&w, y, 4);
    dw_put_u64_dec(&w, m, 2);
    dw_put_u64_dec(&w, d, 2);
}

static bool pick_crash_dump_path(char drive, const char* prefix, const char ymd[9],
                                 char* out_path, size_t cap) {
    char dir_path[16];
    dir_path[0] = drive; dir_path[1] = ':'; dir_path[2] = '\\';
    dir_path[3] = 'l'; dir_path[4] = 'o'; dir_path[5] = 'g'; dir_path[6] = '\0';

    vfs_dirent_t ent;
    if (vfs_find_file(dir_path, &ent) == VFS_OK) {
        if (!ent.is_dir) return false;
    } else {
        if (vfs_mkdir(dir_path) != VFS_OK) return false;
    }

    for (uint32_t seq = 1; seq <= 99; seq++) {
        dump_writer_t w = { out_path, 0, cap };
        out_path[0] = '\0';
        dw_puts(&w, dir_path);
        dw_putc(&w, '\\');
        dw_puts(&w, prefix);
        dw_puts(&w, ymd);
        dw_putc(&w, '-');
        dw_put_u64_dec(&w, seq, 1);
        dw_puts(&w, ".dmp");
        if (vfs_find_file(out_path, &ent) != VFS_OK) {
            return true;
        }
    }
    return false;
}

static char get_writable_system_drive(void) {
    if (settings_get_boot_mode() != SETTINGS_BOOT_LOCAL || !settings_storage_available()) {
        return 0;
    }
    char drive = settings_get_system_drive();
    if (drive < 'C' || drive > 'Z') return 0;
    vfs_drive_t* drv = vfs_get_drive(drive);
    if (!drv || !drv->present || !drv->mounted || drv->is_readonly || !drv->dev) {
        return 0;
    }
    return drive;
}

static bool write_text_file(const char* path, const char* data, size_t len) {
    vfs_stream_t st;
    memset(&st, 0, sizeof(st));
    if (vfs_stream_create(path, &st) != 0) return false;
    size_t written = 0;
    while (written < len) {
        unsigned int chunk = (unsigned int)((len - written > 4096u) ? 4096u : (len - written));
        int rc = vfs_stream_write(&st, data + written, chunk);
        if (rc <= 0) {
            vfs_stream_close(&st);
            return false;
        }
        written += (size_t)rc;
    }
    (void)vfs_stream_sync(&st);
    vfs_stream_close(&st);
    fat_flush_all();
    return true;
}

static void append_common_header(dump_writer_t* w, const char* kind,
                                 const pxe_rtc_time_t* rtc,
                                 uint32_t cpu_id, uint32_t pid, uint64_t tid,
                                 const char* proc_name, const char* exe_path) {
    dw_puts(w, "[HEADER]\r\n");
    dw_puts(w, "type="); dw_puts(w, kind); dw_puts(w, "\r\n");
    dw_puts(w, "os="); dw_puts(w, OS_FULL_STRING); dw_puts(w, "\r\n");
    dw_puts(w, "build="); dw_puts(w, OS_BUILD); dw_puts(w, "\r\n");
    dw_puts(w, "rtc=");
    dw_put_u64_dec(w, rtc->year ? rtc->year : 2026, 4); dw_putc(w, '-');
    dw_put_u64_dec(w, rtc->month ? rtc->month : 1, 2); dw_putc(w, '-');
    dw_put_u64_dec(w, rtc->day ? rtc->day : 1, 2); dw_putc(w, ' ');
    dw_put_u64_dec(w, rtc->hour, 2); dw_putc(w, ':');
    dw_put_u64_dec(w, rtc->minute, 2); dw_putc(w, ':');
    dw_put_u64_dec(w, rtc->second, 2); dw_puts(w, "\r\n");
    dw_puts(w, "cpu_id="); dw_put_u64_dec(w, cpu_id, 1); dw_puts(w, "\r\n");
    dw_puts(w, "mem_total_mb="); dw_put_u64_dec(w, g_hhdm.total_memory_bytes / (1024ULL * 1024ULL), 1);
    dw_puts(w, " mem_free_mb="); dw_put_u64_dec(w, (pmm_get_free_page_count() * PAGE_SIZE) / (1024ULL * 1024ULL), 1);
    dw_puts(w, "\r\n");
    dw_puts(w, "pid="); dw_put_u64_dec(w, pid, 1);
    dw_puts(w, " tid="); dw_put_u64_dec(w, tid, 1);
    dw_puts(w, " name="); dw_puts(w, (proc_name && proc_name[0]) ? proc_name : "<kernel>");
    dw_puts(w, "\r\n");
    if (exe_path && exe_path[0]) {
        dw_puts(w, "exe_path="); dw_puts(w, exe_path); dw_puts(w, "\r\n");
    }
    dw_puts(w, "display="); dw_puts(w, gfx_accel_get_name());
    dw_puts(w, " ("); dw_puts(w, gfx_accel_get_status()); dw_puts(w, ")\r\n");
    dw_puts(w, "symbols_loaded="); dw_put_u64_dec(w, symtab_get_count(), 1); dw_puts(w, "\r\n");

    int pdv_cnt = pdv_get_loaded_count();
    dw_puts(w, "loaded_pdvs="); dw_put_u64_dec(w, (uint64_t)(pdv_cnt > 0 ? pdv_cnt : 0), 1);
    dw_puts(w, "\r\n");
    for (int i = 0; i < pdv_cnt; i++) {
        const pdv_module_info_t* m = pdv_get_loaded_info(i);
        if (!m) continue;
        size_t total_pages = m->rx_pages + m->ro_pages + m->rw_pages;
        dw_puts(w, "  pdv="); dw_puts(w, m->filename);
        dw_puts(w, " base="); dw_put_hex(w, m->base_virt, 16);
        dw_puts(w, " size="); dw_put_hex(w, (uint64_t)total_pages * PAGE_SIZE, 6);
        dw_puts(w, "\r\n");
    }
    dw_puts(w, "\r\n");
}

static void append_exception_section(dump_writer_t* w, const struct trap_frame* frame,
                                     const char* name, const char* user_app_name,
                                     uint64_t cr0, uint64_t cr2, uint64_t cr3, uint64_t cr4,
                                     const uint8_t* insn, int insn_bytes) {
    dw_puts(w, "[EXCEPTION]\r\n");
    dw_puts(w, "name="); dw_puts(w, name ? name : "FATAL EXCEPTION"); dw_puts(w, "\r\n");
    if (frame) {
        dw_puts(w, "vector="); dw_put_u64_dec(w, frame->int_no, 1);
        dw_puts(w, " err="); dw_put_hex(w, frame->err_code, 8);
        if (frame->int_no == 14) {
            char pf_dec[64];
            crash_decode_pf_error(frame->err_code, pf_dec, sizeof(pf_dec));
            dw_puts(w, " ("); dw_puts(w, pf_dec); dw_putc(w, ')');
        }
        dw_puts(w, "\r\n");

        sym_result_t sr;
        char sym_buf[144];
        symtab_resolve(frame->rip, user_app_name, &sr);
        symtab_format(&sr, sym_buf, sizeof(sym_buf));

        dw_puts(w, "RIP="); dw_put_hex(w, frame->rip, 16);
        dw_puts(w, " ("); dw_puts(w, sym_buf); dw_puts(w, ")\r\n");
        dw_puts(w, "CS="); dw_put_hex(w, frame->cs & 0xFFFFULL, 4);
        dw_puts(w, " SS="); dw_put_hex(w, frame->ss & 0xFFFFULL, 4);
        dw_puts(w, " RFLAGS="); dw_put_hex(w, frame->rflags, 16); dw_puts(w, "\r\n");
        dw_puts(w, "RSP="); dw_put_hex(w, frame->rsp, 16);
        dw_puts(w, " RBP="); dw_put_hex(w, frame->rbp, 16); dw_puts(w, "\r\n");
        dw_puts(w, "CR0="); dw_put_hex(w, cr0, 16);
        dw_puts(w, " CR2="); dw_put_hex(w, cr2, 16); dw_puts(w, "\r\n");
        dw_puts(w, "CR3="); dw_put_hex(w, cr3, 16);
        dw_puts(w, " CR4="); dw_put_hex(w, cr4, 16); dw_puts(w, "\r\n");

        dw_puts(w, "RAX="); dw_put_hex(w, frame->rax, 16);
        dw_puts(w, " RBX="); dw_put_hex(w, frame->rbx, 16);
        dw_puts(w, " RCX="); dw_put_hex(w, frame->rcx, 16);
        dw_puts(w, " RDX="); dw_put_hex(w, frame->rdx, 16); dw_puts(w, "\r\n");

        dw_puts(w, "RSI="); dw_put_hex(w, frame->rsi, 16);
        dw_puts(w, " RDI="); dw_put_hex(w, frame->rdi, 16);
        dw_puts(w, " R8 ="); dw_put_hex(w, frame->r8, 16);
        dw_puts(w, " R9 ="); dw_put_hex(w, frame->r9, 16); dw_puts(w, "\r\n");

        dw_puts(w, "R10="); dw_put_hex(w, frame->r10, 16);
        dw_puts(w, " R11="); dw_put_hex(w, frame->r11, 16);
        dw_puts(w, " R12="); dw_put_hex(w, frame->r12, 16);
        dw_puts(w, " R13="); dw_put_hex(w, frame->r13, 16); dw_puts(w, "\r\n");

        dw_puts(w, "R14="); dw_put_hex(w, frame->r14, 16);
        dw_puts(w, " R15="); dw_put_hex(w, frame->r15, 16); dw_puts(w, "\r\n");

        if (insn && insn_bytes > 0) {
            static const char hex[] = "0123456789abcdef";
            dw_puts(w, "OP@RIP=");
            for (int i = 0; i < insn_bytes; i++) {
                if (i > 0) dw_putc(w, ' ');
                dw_putc(w, hex[(insn[i] >> 4) & 0xF]);
                dw_putc(w, hex[insn[i] & 0xF]);
            }
            dw_puts(w, "\r\n");
        }
    }
    dw_puts(w, "\r\n");
}

static void append_backtrace_and_stack(dump_writer_t* w,
                                       const uint64_t* bt_addrs, int bt_count,
                                       const char* user_app_name,
                                       pagetable_t pml4, uint64_t rsp) {
    dw_puts(w, "[BACKTRACE]\r\n");
    for (int i = 0; i < bt_count; i++) {
        sym_result_t sr;
        char sym_buf[144];
        symtab_resolve(bt_addrs[i], user_app_name, &sr);
        symtab_format(&sr, sym_buf, sizeof(sym_buf));
        dw_puts(w, "#");
        dw_put_u64_dec(w, (uint64_t)i, 2);
        dw_puts(w, "  ");
        dw_put_hex(w, bt_addrs[i], 16);
        dw_puts(w, "  ");
        dw_puts(w, sym_buf);
        dw_puts(w, "\r\n");
    }
    dw_puts(w, "\r\n[STACK]\r\n");
    if (pml4 && rsp) {
        uint64_t words[32];
        int nb = panic_safe_read_pml4(pml4, rsp, (uint8_t*)words, sizeof(words));
        int nw = nb / (int)sizeof(uint64_t);
        for (int i = 0; i < nw; i += 2) {
            dw_puts(w, "+");
            dw_put_hex(w, (uint64_t)(i * 8), 2);
            dw_puts(w, ": ");
            dw_put_hex(w, words[i], 16);
            if (i + 1 < nw) {
                dw_puts(w, "  ");
                dw_put_hex(w, words[i + 1], 16);
            }
            dw_puts(w, "\r\n");
        }
    }
    dw_puts(w, "\r\n");
}

static void append_recent_klog(dump_writer_t* w) {
    dw_puts(w, "[RECENT_KLOG]\r\n");
    int n = log_ring_peek_tail_lines(g_klog_lines, 64);
    for (int i = 0; i < n; i++) {
        dw_puts(w, g_klog_lines[i]);
        size_t len = strlen(g_klog_lines[i]);
        if (len == 0 || g_klog_lines[i][len - 1] != '\n') {
            dw_puts(w, "\r\n");
        }
    }
}

bool crash_dump_write_kernel_panic(const struct trap_frame* frame,
                                   const char* name,
                                   uint64_t cr0, uint64_t cr2,
                                   uint64_t cr3, uint64_t cr4,
                                   const uint64_t* bt_addrs, int bt_count,
                                   const uint8_t* insn, int insn_bytes,
                                   char* out_status, size_t status_cap) {
    if (out_status && status_cap > 0) out_status[0] = '\0';

    if (vfs_is_locked() || log_disk_is_flushing()) {
        if (out_status) {
            dump_writer_t sw = { out_status, 0, status_cap };
            dw_puts(&sw, "Disk busy (VFS locked), dumped to COM1");
        }
        return false;
    }

    char drive = get_writable_system_drive();
    if (!drive) {
        if (out_status) {
            dump_writer_t sw = { out_status, 0, status_cap };
            dw_puts(&sw, "Live/Read-only media: COM1 serial only");
        }
        return false;
    }

    pxe_rtc_time_t rtc;
    char ymd[9];
    format_rtc_ymd(ymd, &rtc);

    char path[96];
    if (!pick_crash_dump_path(drive, "crash-", ymd, path, sizeof(path))) {
        if (out_status) {
            dump_writer_t sw = { out_status, 0, status_cap };
            dw_puts(&sw, "Unable to allocate crash dump file");
        }
        return false;
    }

    process_t* cur_p = process_current();
    thread_t* cur_t = process_current_thread();
    uint32_t cpu_id = this_cpu() ? this_cpu()->cpu_id : 0;

    dump_writer_t w = { g_dump_buf, 0, sizeof(g_dump_buf) };
    g_dump_buf[0] = '\0';
    append_common_header(&w, "KERNEL_PANIC", &rtc, cpu_id,
                         cur_p ? cur_p->pid : 0, cur_t ? cur_t->tid : 0,
                         cur_p ? cur_p->name : "kernel",
                         cur_p ? cur_p->exe_path : "");
    append_exception_section(&w, frame, name, NULL, cr0, cr2, cr3, cr4, insn, insn_bytes);
    append_backtrace_and_stack(&w, bt_addrs, bt_count, NULL,
                               vmm_get_kernel_pml4(), frame ? frame->rsp : 0);
    append_recent_klog(&w);

    if (!write_text_file(path, g_dump_buf, w.pos)) {
        if (out_status) {
            dump_writer_t sw = { out_status, 0, status_cap };
            dw_puts(&sw, "Crash dump write failed (COM1 only)");
        }
        return false;
    }

    if (out_status) {
        dump_writer_t sw = { out_status, 0, status_cap };
        dw_puts(&sw, "Crash dump saved: ");
        dw_puts(&sw, path);
    }
    return true;
}

bool crash_dump_write_user_fault(const struct trap_frame* frame,
                                 const char* exc_name,
                                 uint32_t pid, uint64_t tid,
                                 const char* app_name,
                                 const char* exe_path,
                                 uint64_t cr2,
                                 const uint64_t* bt_addrs, int bt_count,
                                 char* out_path, size_t path_cap) {
    if (out_path && path_cap > 0) out_path[0] = '\0';

    char drive = get_writable_system_drive();
    if (!drive) return false;

    pxe_rtc_time_t rtc;
    char ymd[9];
    format_rtc_ymd(ymd, &rtc);

    char tag[20];
    sanitize_app_tag(app_name, tag, sizeof(tag));

    char prefix[36];
    dump_writer_t pw = { prefix, 0, sizeof(prefix) };
    prefix[0] = '\0';
    dw_puts(&pw, "crash-r3-");
    dw_puts(&pw, tag);
    dw_putc(&pw, '-');

    char path[112];
    if (!pick_crash_dump_path(drive, prefix, ymd, path, sizeof(path))) {
        return false;
    }

    uint64_t cr0 = 0, cr3 = 0, cr4 = 0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));

    process_t* cur_p = process_current();
    pagetable_t pml4 = (cur_p && cur_p->pml4) ? cur_p->pml4 : vmm_get_kernel_pml4();
    uint8_t insn[16];
    int insn_bytes = frame ? panic_safe_read_pml4(pml4, frame->rip, insn, sizeof(insn)) : 0;

    uint32_t cpu_id = this_cpu() ? this_cpu()->cpu_id : 0;

    dump_writer_t w = { g_dump_buf, 0, sizeof(g_dump_buf) };
    g_dump_buf[0] = '\0';
    append_common_header(&w, "USER_RING3_FAULT", &rtc, cpu_id, pid, tid, app_name, exe_path);
    append_exception_section(&w, frame, exc_name, app_name, cr0, cr2, cr3, cr4, insn, insn_bytes);
    append_backtrace_and_stack(&w, bt_addrs, bt_count, app_name, pml4, frame ? frame->rsp : 0);
    append_recent_klog(&w);

    if (!write_text_file(path, g_dump_buf, w.pos)) {
        return false;
    }
    if (out_path && path_cap > 0) {
        dump_writer_t ow = { out_path, 0, path_cap };
        dw_puts(&ow, path);
    }
    return true;
}
