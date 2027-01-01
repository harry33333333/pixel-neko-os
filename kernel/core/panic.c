#include "panic.h"
#include "acpi.h"
#include "apic.h"
#include "boot_framebuffer.h"
#include "crash_dump.h"
#include "gfx_accel.h"
#include "idt.h"
#include "log.h"
#include "mm.h"
#include "percpu.h"
#include "port.h"
#include "process.h"
#include "smp.h"
#include "string.h"
#include "symtab.h"
#include "version.h"
#include "vfs.h"
#include "vmm.h"
#include <stdbool.h>
#include <stdint.h>

/* 24x24 Classic Mac OS Burning Bomb Pixel Art */
static const char* bomb_art[24] = {
    "            * *         ",
    "           *   *        ",
    "            ***         ",
    "             |          ",
    "           --+--        ",
    "          |     |       ",
    "        XX.......XX     ",
    "       X...........X    ",
    "      X..XX.........X   ",
    "     X..X  X.........X  ",
    "    X...X  X..........X ",
    "    X....XX...........X ",
    "    X.................X ",
    "    X.................X ",
    "    X.................X ",
    "     X...............X  ",
    "      X.............X   ",
    "       X...........X    ",
    "        XX.......XX     ",
    "          XXXXXXX       ",
    "                        ",
    "                        ",
    "                        ",
    "                        "
};

static size_t p_append_str(char* dst, size_t pos, size_t cap, const char* s) {
    if (!dst || !s || cap == 0) return pos;
    while (*s && pos + 1 < cap) dst[pos++] = *s++;
    dst[pos] = '\0';
    return pos;
}

static size_t p_append_u64(char* dst, size_t pos, size_t cap, uint64_t val) {
    char tmp[24];
    int n = 0;
    if (val == 0) tmp[n++] = '0';
    while (val > 0 && n < 22) {
        tmp[n++] = (char)('0' + (val % 10ULL));
        val /= 10ULL;
    }
    while (n > 0 && pos + 1 < cap) dst[pos++] = tmp[--n];
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static size_t p_append_hex(char* dst, size_t pos, size_t cap, uint64_t val, int digits) {
    static const char hex[] = "0123456789ABCDEF";
    pos = p_append_str(dst, pos, cap, "0x");
    for (int i = digits - 1; i >= 0 && pos + 1 < cap; i--) {
        dst[pos++] = hex[(val >> (i * 4)) & 0xFULL];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static void draw_clipped_str(int x, int y, int max_chars, const char* s,
                             uint32_t fg, uint32_t bg) {
    if (!s || max_chars <= 0) return;
    char tmp[128];
    if (max_chars > 127) max_chars = 127;
    int i = 0;
    while (s[i] && i < max_chars) {
        tmp[i] = s[i];
        i++;
    }
    tmp[i] = '\0';
    boot_framebuffer_draw_string(x, y, tmp, fg, bg);
}

static void sys_reboot_safe(void) {
    log_printf("[PANIC] User triggered reboot from diagnostic screen.\n");
    if (!vfs_is_locked() && !log_disk_is_flushing()) {
        log_disk_shutdown();
    }
    /* Primary: 8042 keyboard controller CPU reset pulse */
    for (int tries = 0; tries < 10000; tries++) {
        uint8_t st = inb(0x64);
        if (st & 1) (void)inb(0x60);
        if (!(st & 2)) break;
    }
    outb(0x64, 0xFE);
    /* Fallback: CF9 PCI reset */
    outb(0xCF9, 0x06);
    /* Ultimate fallback: load null IDT and trigger #UD -> triple fault */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) null_idtr = { 0, 0 };
    __asm__ volatile ("lidt %0; int3" : : "m"(null_idtr));
    for (;;) { __asm__ volatile ("hlt"); }
}

static void draw_status_bar(int bx, int by, int win_w, int win_h,
                            const char* status_text) {
    uint32_t c_black = boot_framebuffer_make_color(0, 0, 0);
    uint32_t c_white = boot_framebuffer_make_color(255, 255, 255);
    uint32_t c_bar   = boot_framebuffer_make_color(44, 48, 56);
    uint32_t c_btn   = boot_framebuffer_make_color(204, 204, 204);

    int bar_h = 34;
    int bar_y = by + win_h - bar_h - 6;
    boot_framebuffer_fill_rect(bx + 6, bar_y, win_w - 12, bar_h, c_bar);

    int btn_w = 186;
    int btn_h = 24;
    int btn_x = bx + win_w - btn_w - 14;
    int btn_y = bar_y + 5;

    int max_status_chars = (btn_x - (bx + 14)) / 8;
    if (max_status_chars > 4) {
        draw_clipped_str(bx + 14, bar_y + 9, max_status_chars,
                         status_text ? status_text : "", c_white, c_bar);
    }

    boot_framebuffer_fill_rect(btn_x, btn_y, btn_w, btn_h, c_btn);
    boot_framebuffer_fill_rect(btn_x, btn_y, btn_w, 2, c_white);
    boot_framebuffer_fill_rect(btn_x, btn_y, 2, btn_h, c_white);
    boot_framebuffer_fill_rect(btn_x + btn_w - 2, btn_y, 2, btn_h, c_black);
    boot_framebuffer_fill_rect(btn_x, btn_y + btn_h - 2, btn_w, 2, c_black);
    boot_framebuffer_draw_string(btn_x + 10, btn_y + 5, "[R / Enter] Restart", c_black, c_btn);
}

void panic_show_exception(struct trap_frame* frame, const char* name) {
    /* 1. Freeze interrupts and halt AP cores immediately. */
    __asm__ volatile ("cli");
    if (smp_get_online_cpus() > 1) {
        lapic_broadcast_ipi_others(VEC_IPI_PANIC_HALT);
    }

    log_dump_recent(16);

    uint64_t cr0 = 0, cr2 = 0, cr3 = 0, cr4 = 0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    if (frame && frame->int_no == 14) {
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    }

    pagetable_t kpml4 = vmm_get_kernel_pml4();
    uint8_t insn[16];
    int insn_bytes = 0;
    if (frame && kpml4) {
        insn_bytes = panic_safe_read_pml4(kpml4, frame->rip, insn, (int)sizeof(insn));
    }

    uint64_t bt_addrs[NEKO_SYMTAB_MAX_BACKTRACE];
    int bt_count = 0;
    if (frame) {
        bt_count = panic_unwind_frames(frame->rip, frame->rbp, frame->rsp,
                                       kpml4, false, bt_addrs, NEKO_SYMTAB_MAX_BACKTRACE);
    } else {
        uint64_t cur_rbp = 0, cur_rsp = 0;
        __asm__ volatile ("mov %%rbp, %0; mov %%rsp, %1" : "=r"(cur_rbp), "=r"(cur_rsp));
        bt_count = panic_unwind_frames((uint64_t)(uintptr_t)&panic_show_exception,
                                       cur_rbp, cur_rsp, kpml4, false,
                                       bt_addrs, NEKO_SYMTAB_MAX_BACKTRACE);
    }

    process_t* cur_p = process_current();
    thread_t* cur_t = process_current_thread();
    uint32_t cpu_id = this_cpu() ? this_cpu()->cpu_id : 0;

    /* 2. Emit rich symbolic diagnostic report to COM1 first. */
    log_printf("\n!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");
    log_printf("  *** KERNEL PANIC: %s ***\n", name ? name : "FATAL EXCEPTION");
    log_printf("  Build: %s | CPU#%u | PID=%u TID=%llu (%s)\n",
               OS_BUILD, cpu_id,
               cur_p ? cur_p->pid : 0,
               (unsigned long long)(cur_t ? cur_t->tid : 0),
               (cur_p && cur_p->name[0]) ? cur_p->name : "kernel");
    if (frame) {
        sym_result_t rip_sym;
        char rip_str[144];
        symtab_resolve(frame->rip, NULL, &rip_sym);
        symtab_format(&rip_sym, rip_str, sizeof(rip_str));

        char pf_dec[64];
        pf_dec[0] = '\0';
        if (frame->int_no == 14) {
            crash_decode_pf_error(frame->err_code, pf_dec, sizeof(pf_dec));
        }

        log_printf("  Vector: %llu, ErrorCode: 0x%llx %s\n",
                   (unsigned long long)frame->int_no,
                   (unsigned long long)frame->err_code,
                   pf_dec);
        log_printf("  RIP: 0x%016llx (%s)\n", (unsigned long long)frame->rip, rip_str);
        log_printf("  CS: 0x%04llx  SS: 0x%04llx  RFLAGS: 0x%016llx\n",
                   (unsigned long long)(frame->cs & 0xFFFFULL),
                   (unsigned long long)(frame->ss & 0xFFFFULL),
                   (unsigned long long)frame->rflags);
        log_printf("  RSP: 0x%016llx  RBP: 0x%016llx  CR2: 0x%016llx\n",
                   (unsigned long long)frame->rsp,
                   (unsigned long long)frame->rbp,
                   (unsigned long long)cr2);
        log_printf("  CR0: 0x%016llx  CR3: 0x%016llx  CR4: 0x%016llx\n",
                   (unsigned long long)cr0, (unsigned long long)cr3, (unsigned long long)cr4);
        log_printf("  RAX: 0x%016llx  RBX: 0x%016llx  RCX: 0x%016llx\n",
                   (unsigned long long)frame->rax, (unsigned long long)frame->rbx, (unsigned long long)frame->rcx);
        log_printf("  RDX: 0x%016llx  RSI: 0x%016llx  RDI: 0x%016llx\n",
                   (unsigned long long)frame->rdx, (unsigned long long)frame->rsi, (unsigned long long)frame->rdi);
        log_printf("  R8 : 0x%016llx  R9 : 0x%016llx  R10: 0x%016llx\n",
                   (unsigned long long)frame->r8, (unsigned long long)frame->r9, (unsigned long long)frame->r10);
        log_printf("  R11: 0x%016llx  R12: 0x%016llx  R13: 0x%016llx\n",
                   (unsigned long long)frame->r11, (unsigned long long)frame->r12, (unsigned long long)frame->r13);
        log_printf("  R14: 0x%016llx  R15: 0x%016llx\n",
                   (unsigned long long)frame->r14, (unsigned long long)frame->r15);
        if (insn_bytes > 0) {
            static const char hexd[] = "0123456789abcdef";
            char oline[96];
            size_t op = p_append_str(oline, 0, sizeof(oline), "  OP @RIP:");
            for (int i = 0; i < insn_bytes && op + 4 < sizeof(oline); i++) {
                oline[op++] = ' ';
                oline[op++] = hexd[(insn[i] >> 4) & 0xF];
                oline[op++] = hexd[insn[i] & 0xF];
            }
            oline[op] = '\0';
            log_printf("%s\n", oline);
        }
    }
    log_printf("  BACKTRACE (%d frames):\n", bt_count);
    for (int i = 0; i < bt_count; i++) {
        sym_result_t sr;
        char sbuf[144];
        symtab_resolve(bt_addrs[i], NULL, &sr);
        symtab_format(&sr, sbuf, sizeof(sbuf));
        log_printf("    #%02d  0x%016llx  %s\n", i, (unsigned long long)bt_addrs[i], sbuf);
    }
    log_printf("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");

    /* 3. Restore visible LFB scanout (critical for Tier 2 GPU / NV43 / SVGA3D). */
    gfx_accel_panic_restore();

    /* 4. Render high-density graphical diagnostic screen BEFORE touching disk. */
    int scr_w = (int)g_main_surface.width;
    int scr_h = (int)g_main_surface.height;
    int win_w = 0, win_h = 0, bx = 0, by = 0;

    if (g_main_surface.framebuffer_virt && scr_w >= 320 && scr_h >= 240) {
        uint32_t c_black   = boot_framebuffer_make_color(0, 0, 0);
        uint32_t c_white   = boot_framebuffer_make_color(255, 255, 255);
        uint32_t c_plat    = boot_framebuffer_make_color(224, 224, 228);
        uint32_t c_dgray   = boot_framebuffer_make_color(96, 96, 104);
        uint32_t c_panel   = boot_framebuffer_make_color(244, 244, 248);
        uint32_t c_orange  = boot_framebuffer_make_color(255, 136, 0);
        uint32_t c_red     = boot_framebuffer_make_color(176, 20, 20);
        uint32_t c_darkred = boot_framebuffer_make_color(128, 12, 16);
        uint32_t c_navy    = boot_framebuffer_make_color(20, 48, 112);

        win_w = scr_w - 40;
        if (win_w > 840) win_w = 840;
        if (win_w < 580 && scr_w >= 600) win_w = scr_w - 20;
        win_h = scr_h - 40;
        if (win_h > 560) win_h = 560;
        if (win_h < 420 && scr_h >= 440) win_h = scr_h - 20;

        bx = (scr_w - win_w) / 2;
        by = (scr_h - win_h) / 2;
        if (bx < 0) bx = 0;
        if (by < 0) by = 0;

        /* Drop shadow & platinum frame */
        boot_framebuffer_fill_rect(bx + 8, by + 8, win_w, win_h, c_dgray);
        boot_framebuffer_fill_rect(bx, by, win_w, win_h, c_plat);

        /* Classic Mac double outline */
        boot_framebuffer_fill_rect(bx, by, win_w, 2, c_black);
        boot_framebuffer_fill_rect(bx, by + win_h - 2, win_w, 2, c_black);
        boot_framebuffer_fill_rect(bx, by, 2, win_h, c_black);
        boot_framebuffer_fill_rect(bx + win_w - 2, by, 2, win_h, c_black);
        boot_framebuffer_fill_rect(bx + 4, by + 4, win_w - 8, 1, c_black);
        boot_framebuffer_fill_rect(bx + 4, by + win_h - 5, win_w - 8, 1, c_black);
        boot_framebuffer_fill_rect(bx + 4, by + 4, 1, win_h - 8, c_black);
        boot_framebuffer_fill_rect(bx + win_w - 5, by + 4, 1, win_h - 8, c_black);

        /* Top red diagnostic title bar */
        int hdr_h = 34;
        boot_framebuffer_fill_rect(bx + 6, by + 6, win_w - 12, hdr_h, c_red);
        boot_framebuffer_fill_rect(bx + 6, by + 6 + hdr_h - 2, win_w - 12, 2, c_darkred);

        /* 24x24 Burning Bomb icon inside header/upper-left */
        int ix = bx + 14;
        int iy = by + 11;
        for (int r = 0; r < 22; r++) {
            for (int c = 0; c < 24; c++) {
                char ch = bomb_art[r][c];
                if (ch == '*') boot_framebuffer_putpixel((uint32_t)(ix + c), (uint32_t)(iy + r), c_orange);
                else if (ch == '|') boot_framebuffer_putpixel((uint32_t)(ix + c), (uint32_t)(iy + r), c_white);
                else if (ch == '+' || ch == 'X' || ch == '.') {
                    boot_framebuffer_putpixel((uint32_t)(ix + c), (uint32_t)(iy + r), c_black);
                }
            }
        }
        boot_framebuffer_putpixel((uint32_t)(ix + 8), (uint32_t)(iy + 9), c_white);
        boot_framebuffer_putpixel((uint32_t)(ix + 9), (uint32_t)(iy + 9), c_white);

        int max_hdr_chars = (win_w - 60) / 8;
        char hdr_line[128];
        size_t hp = 0;
        hdr_line[0] = '\0';
        hp = p_append_str(hdr_line, hp, sizeof(hdr_line), "KERNEL PANIC - ");
        hp = p_append_str(hdr_line, hp, sizeof(hdr_line), OS_FULL_STRING);
        draw_clipped_str(bx + 46, by + 14, max_hdr_chars, hdr_line, c_white, c_red);

        int y = by + 6 + hdr_h + 8;
        int tx = bx + 14;
        int max_cols = (win_w - 28) / 8;

        /* Exception headline + CPU/PID/TID */
        char line[144];
        size_t p = 0;
        line[0] = '\0';
        p = p_append_str(line, p, sizeof(line), name ? name : "Fatal Kernel Exception");
        p = p_append_str(line, p, sizeof(line), "  | CPU#");
        p = p_append_u64(line, p, sizeof(line), cpu_id);
        p = p_append_str(line, p, sizeof(line), " PID=");
        p = p_append_u64(line, p, sizeof(line), cur_p ? cur_p->pid : 0);
        p = p_append_str(line, p, sizeof(line), " TID=");
        p = p_append_u64(line, p, sizeof(line), cur_t ? cur_t->tid : 0);
        p = p_append_str(line, p, sizeof(line), " (");
        p = p_append_str(line, p, sizeof(line), (cur_p && cur_p->name[0]) ? cur_p->name : "kernel");
        p = p_append_str(line, p, sizeof(line), ")");
        draw_clipped_str(tx, y, max_cols, line, c_red, c_plat);
        y += 18;

        if (frame) {
            sym_result_t sr;
            char sbuf[112];
            symtab_resolve(frame->rip, NULL, &sr);
            symtab_format(&sr, sbuf, sizeof(sbuf));

            p = 0; line[0] = '\0';
            p = p_append_str(line, p, sizeof(line), "RIP: ");
            p = p_append_hex(line, p, sizeof(line), frame->rip, 16);
            p = p_append_str(line, p, sizeof(line), "  ");
            p = p_append_str(line, p, sizeof(line), sbuf);
            draw_clipped_str(tx, y, max_cols, line, c_navy, c_plat);
            y += 16;

            p = 0; line[0] = '\0';
            p = p_append_str(line, p, sizeof(line), "VEC: ");
            p = p_append_u64(line, p, sizeof(line), frame->int_no);
            p = p_append_str(line, p, sizeof(line), "  ERR: ");
            p = p_append_hex(line, p, sizeof(line), frame->err_code & 0xFFFFFFFFULL, 8);
            if (frame->int_no == 14) {
                char pf_dec[64];
                crash_decode_pf_error(frame->err_code, pf_dec, sizeof(pf_dec));
                p = p_append_str(line, p, sizeof(line), " [");
                p = p_append_str(line, p, sizeof(line), pf_dec);
                p = p_append_str(line, p, sizeof(line), "]  CR2: ");
                p = p_append_hex(line, p, sizeof(line), cr2, 16);
            } else {
                p = p_append_str(line, p, sizeof(line), "  CR3: ");
                p = p_append_hex(line, p, sizeof(line), cr3, 16);
            }
            draw_clipped_str(tx, y, max_cols, line, c_black, c_plat);
            y += 16;

            p = 0; line[0] = '\0';
            p = p_append_str(line, p, sizeof(line), "RSP: ");
            p = p_append_hex(line, p, sizeof(line), frame->rsp, 16);
            p = p_append_str(line, p, sizeof(line), "  RBP: ");
            p = p_append_hex(line, p, sizeof(line), frame->rbp, 16);
            p = p_append_str(line, p, sizeof(line), "  FLG: ");
            p = p_append_hex(line, p, sizeof(line), frame->rflags & 0xFFFFFFFFULL, 8);
            draw_clipped_str(tx, y, max_cols, line, c_black, c_plat);
            y += 18;

            /* Registers box (dual-column compact grid) */
            int reg_h = 88;
            boot_framebuffer_fill_rect(tx, y, win_w - 28, reg_h, c_panel);
            boot_framebuffer_fill_rect(tx, y, win_w - 28, 1, c_dgray);
            boot_framebuffer_fill_rect(tx, y + reg_h - 1, win_w - 28, 1, c_white);

            struct { const char* l1; uint64_t v1; const char* l2; uint64_t v2; const char* l3; uint64_t v3; } rows[5] = {
                { "RAX ", frame->rax, "RBX ", frame->rbx, "RCX ", frame->rcx },
                { "RDX ", frame->rdx, "RSI ", frame->rsi, "RDI ", frame->rdi },
                { "R8  ", frame->r8,  "R9  ", frame->r9,  "R10 ", frame->r10 },
                { "R11 ", frame->r11, "R12 ", frame->r12, "R13 ", frame->r13 },
                { "R14 ", frame->r14, "R15 ", frame->r15, "CR3 ", cr3        },
            };
            int ry = y + 4;
            int col_step = (win_w - 40) / 3;
            for (int r = 0; r < 5; r++) {
                if (col_step >= 184) {
                    p = 0; line[0] = '\0';
                    p = p_append_str(line, p, sizeof(line), rows[r].l1);
                    p = p_append_hex(line, p, sizeof(line), rows[r].v1, 16);
                    boot_framebuffer_draw_string(tx + 6, ry, line, c_black, c_panel);

                    p = 0; line[0] = '\0';
                    p = p_append_str(line, p, sizeof(line), rows[r].l2);
                    p = p_append_hex(line, p, sizeof(line), rows[r].v2, 16);
                    boot_framebuffer_draw_string(tx + 6 + col_step, ry, line, c_black, c_panel);

                    p = 0; line[0] = '\0';
                    p = p_append_str(line, p, sizeof(line), rows[r].l3);
                    p = p_append_hex(line, p, sizeof(line), rows[r].v3, 16);
                    boot_framebuffer_draw_string(tx + 6 + col_step * 2, ry, line, c_black, c_panel);
                } else {
                    p = 0; line[0] = '\0';
                    p = p_append_str(line, p, sizeof(line), rows[r].l1);
                    p = p_append_hex(line, p, sizeof(line), rows[r].v1, 16);
                    p = p_append_str(line, p, sizeof(line), "  ");
                    p = p_append_str(line, p, sizeof(line), rows[r].l2);
                    p = p_append_hex(line, p, sizeof(line), rows[r].v2, 16);
                    draw_clipped_str(tx + 6, ry, max_cols - 2, line, c_black, c_panel);
                }
                ry += 16;
            }
            y += reg_h + 4;

            if (insn_bytes > 0) {
                static const char hexd[] = "0123456789ABCDEF";
                p = 0; line[0] = '\0';
                p = p_append_str(line, p, sizeof(line), "OP @RIP:");
                for (int i = 0; i < insn_bytes && i < 16; i++) {
                    line[p++] = ' ';
                    line[p++] = hexd[(insn[i] >> 4) & 0xF];
                    line[p++] = hexd[insn[i] & 0xF];
                }
                line[p] = '\0';
                draw_clipped_str(tx, y, max_cols, line, c_dgray, c_plat);
                y += 16;
            }
        }

        /* Backtrace section */
        int bar_top = by + win_h - 44;
        int bt_box_h = bar_top - y - 6;
        if (bt_box_h >= 40) {
            boot_framebuffer_fill_rect(tx, y, win_w - 28, bt_box_h, c_panel);
            boot_framebuffer_fill_rect(tx, y, win_w - 28, 1, c_dgray);
            boot_framebuffer_fill_rect(tx, y + bt_box_h - 1, win_w - 28, 1, c_white);

            int bty = y + 4;
            boot_framebuffer_draw_string(tx + 6, bty, "Call Stack Backtrace:", c_navy, c_panel);
            bty += 16;

            int max_rows = (y + bt_box_h - 4 - bty) / 15;
            if (max_rows > 12) max_rows = 12;
            if (max_rows > bt_count) max_rows = bt_count;
            for (int i = 0; i < max_rows; i++) {
                sym_result_t sr;
                char sbuf[112];
                symtab_resolve(bt_addrs[i], NULL, &sr);
                symtab_format(&sr, sbuf, sizeof(sbuf));

                p = 0; line[0] = '\0';
                p = p_append_str(line, p, sizeof(line), "#");
                if (i < 10) p = p_append_str(line, p, sizeof(line), "0");
                p = p_append_u64(line, p, sizeof(line), (uint64_t)i);
                p = p_append_str(line, p, sizeof(line), "  ");
                p = p_append_hex(line, p, sizeof(line), bt_addrs[i], 16);
                p = p_append_str(line, p, sizeof(line), "  ");
                p = p_append_str(line, p, sizeof(line), sbuf);
                uint32_t fg = (sr.kind == SYM_KIND_PDV) ? c_red : c_black;
                draw_clipped_str(tx + 6, bty, max_cols - 2, line, fg, c_panel);
                bty += 15;
            }
        }

        draw_status_bar(bx, by, win_w, win_h, "Saving crash dump...");
        gfx_accel_panic_flush();
    }

    /* 5. Safely attempt disk crash dump + log flush AFTER the screen is drawn. */
    char dump_status[112];
    dump_status[0] = '\0';
    bool saved = crash_dump_write_kernel_panic(frame, name, cr0, cr2, cr3, cr4,
                                               bt_addrs, bt_count,
                                               insn, insn_bytes,
                                               dump_status, sizeof(dump_status));
    if (saved) {
        log_printf("[PANIC] %s\n", dump_status);
    } else if (dump_status[0]) {
        log_printf("[PANIC] Crash dump skipped: %s\n", dump_status);
    }
    if (!vfs_is_locked() && !log_disk_is_flushing()) {
        log_disk_flush();
    }

    if (g_main_surface.framebuffer_virt && win_w > 0 && win_h > 0) {
        draw_status_bar(bx, by, win_w, win_h, dump_status);
        gfx_accel_panic_flush();
    }

    /* 6. Wait for 'R' (0x13) or 'Enter' (0x1C) scancode to reboot cleanly. */
    for (;;) {
        if (inb(0x64) & 1) {
            uint8_t sc = inb(0x60);
            if (sc == 0x13 || sc == 0x1C) {
                sys_reboot_safe();
            }
        }
        __asm__ volatile ("pause");
    }
}

void panic_halt(const char* message) {
    panic_show_exception(NULL, message);
}
