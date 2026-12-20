#include "panic.h"
#include "idt.h"
#include "apic.h"
#include "smp.h"
#include "boot_framebuffer.h"
#include "log.h"
#include "port.h"
#include "mm.h"
#include "vmm.h"
#include <stdint.h>
#include <stdbool.h>

/* Kernel image virtual window (see link64.ld).  Only addresses inside this
 * window are safe to peek at from the panic path. */
#define PANIC_KERNEL_IMAGE_BASE 0xFFFFFFFF80000000ULL
#define PANIC_KERNEL_IMAGE_SIZE 0x00200000ULL   /* 2 MiB: .text + .rodata */

static bool panic_addr_is_kernel_image(uint64_t addr) {
    return addr >= PANIC_KERNEL_IMAGE_BASE &&
           addr < (PANIC_KERNEL_IMAGE_BASE + PANIC_KERNEL_IMAGE_SIZE);
}

/* Read up to max_bytes from addr only if every touched page can be resolved.
 * Returns the number of bytes actually fetched (0 when unsafe). */
static int panic_safe_read(const void* addr, uint8_t* out, int max_bytes) {
    if (!addr || !out || max_bytes <= 0) return 0;
    uint64_t va = (uint64_t)(uintptr_t)addr;
    pagetable_t pml4 = vmm_get_kernel_pml4();
    if (!pml4) return 0;
    int done = 0;
    while (done < max_bytes) {
        uint64_t cur = va + (uint64_t)done;
        phys_addr_t phys = 0;
        if (!vmm_virt_to_phys(pml4, cur & PAGE_MASK, &phys)) return done;
        uint64_t page_off = cur & (PAGE_SIZE - 1);
        int step = (int)(PAGE_SIZE - page_off);
        if (step > max_bytes - done) step = max_bytes - done;
        const uint8_t* src = (const uint8_t*)phys_to_virt(phys);
        if (!src) return done;
        for (int i = 0; i < step; i++) out[done + i] = src[page_off + (uint64_t)i];
        done += step;
    }
    return done;
}

// 24x24 Classic Mac OS Burning Bomb Pixel Art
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

static void hex64_to_str(uint64_t val, char* out) {
    const char hex[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < 16; i++) {
        out[2 + i] = hex[(val >> ((15 - i) * 4)) & 0xF];
    }
    out[18] = '\0';
}

/* Fixed-width hex with the most-significant digits dropped so the low-order
 * nibbles (the value that matters for CS / error codes) stay visible. */
static void hex_low_to_str(uint64_t val, int digits, char* out) {
    const char hex[] = "0123456789ABCDEF";
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < digits; i++) {
        out[2 + i] = hex[(val >> ((digits - 1 - i) * 4)) & 0xF];
    }
    out[2 + digits] = '\0';
}

static void sys_reboot_8042(void) {
    log_printf("[PANIC] User triggered reboot from bomb window. Resetting CPU...\n");
    log_disk_shutdown();
    // Pulse reset line via keyboard controller
    uint8_t temp;
    do {
        temp = inb(0x64);
        if (temp & 1) (void)inb(0x60);
    } while (temp & 2);
    outb(0x64, 0xFE);
    for (;;) { __asm__ volatile ("hlt"); }
}

void panic_show_exception(struct trap_frame* frame, const char* name) {
    // Disable interrupts unconditionally and freeze all other SMP cores
    __asm__ volatile ("cli");
    if (smp_get_online_cpus() > 1) {
        lapic_broadcast_ipi_others(VEC_IPI_PANIC_HALT);
    }

    /* Re-emit the tail of the boot log on COM1 first: an early crash (before
     * log_disk_init) has no persisted log file, and this keeps the last lines
     * of context next to the register dump below. */
    log_dump_recent(16);

    uint64_t cr2 = 0;
    if (frame && frame->int_no == 14) {
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    }
    uint64_t cr0 = 0, cr3 = 0, cr4 = 0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));

    uint8_t insn[16];
    int insn_bytes = 0;
    if (frame && panic_addr_is_kernel_image(frame->rip)) {
        insn_bytes = panic_safe_read((const void*)(uintptr_t)frame->rip, insn, (int)sizeof(insn));
    }

    log_printf("\n!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");
    log_printf("  *** KERNEL PANIC: %s ***\n", name ? name : "FATAL EXCEPTION");
    if (frame) {
        log_printf("  Vector: %llu, ErrorCode: 0x%llx\n", frame->int_no, frame->err_code);
        log_printf("  RIP: 0x%016llx, CS: 0x%04llx, RFLAGS: 0x%016llx\n",
                   frame->rip, frame->cs & 0xFFFFULL, frame->rflags);
        log_printf("  RSP: 0x%016llx, SS: 0x%04llx, CR2: 0x%016llx\n",
                   frame->rsp, frame->ss & 0xFFFFULL, cr2);
        log_printf("  CR0: 0x%016llx, CR3: 0x%016llx, CR4: 0x%016llx\n", cr0, cr3, cr4);
        log_printf("  RAX: 0x%016llx, RBX: 0x%016llx, RCX: 0x%016llx\n", frame->rax, frame->rbx, frame->rcx);
        log_printf("  RDX: 0x%016llx, RSI: 0x%016llx, RDI: 0x%016llx\n", frame->rdx, frame->rsi, frame->rdi);
        log_printf("  RBP: 0x%016llx, R8:  0x%016llx, R9:  0x%016llx\n", frame->rbp, frame->r8, frame->r9);
        log_printf("  R10: 0x%016llx, R11: 0x%016llx, R12: 0x%016llx\n", frame->r10, frame->r11, frame->r12);
        log_printf("  R13: 0x%016llx, R14: 0x%016llx, R15: 0x%016llx\n", frame->r13, frame->r14, frame->r15);
        if (insn_bytes > 0) {
            char line[96];
            int p = 0;
            const char* label = "  OP @RIP:";
            while (*label) line[p++] = *label++;
            const char hexd[] = "0123456789abcdef";
            for (int i = 0; i < insn_bytes && p + 4 < (int)sizeof(line); i++) {
                line[p++] = ' ';
                line[p++] = hexd[(insn[i] >> 4) & 0xF];
                line[p++] = hexd[insn[i] & 0xF];
            }
            line[p] = '\0';
            log_printf("%s\n", line);
        } else {
            log_printf("  OP @RIP: <unreadable>\n");
        }
        /* Safe stack scan: only words that are already on the (resolvable)
         * fault stack are fetched, never arbitrary pointers. */
        if (vmm_get_kernel_pml4() != 0) {
            uint64_t stack_words[24];
            int word_count = panic_safe_read((const void*)(uintptr_t)frame->rsp,
                                             (uint8_t*)stack_words,
                                             (int)sizeof(stack_words)) /
                             (int)sizeof(uint64_t);
            if (word_count > 0) {
                log_printf("  STACK @0x%016llx (%d words, <K> = kernel image):\n",
                           frame->rsp, word_count);
                for (int i = 0; i < word_count; i += 2) {
                    if (i + 1 < word_count) {
                        log_printf("    +0x%02x: 0x%016llx%s  0x%016llx%s\n", i * 8,
                                   stack_words[i],
                                   panic_addr_is_kernel_image(stack_words[i]) ? "<K>" : "  ",
                                   stack_words[i + 1],
                                   panic_addr_is_kernel_image(stack_words[i + 1]) ? "<K>" : "  ");
                    } else {
                        log_printf("    +0x%02x: 0x%016llx%s\n", i * 8, stack_words[i],
                                   panic_addr_is_kernel_image(stack_words[i]) ? "<K>" : "  ");
                    }
                }
            }
        }
    }
    log_printf("!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!\n");
    log_disk_flush();

    if (!g_main_surface.framebuffer_virt) {
        for (;;) { __asm__ volatile ("pause"); }
    }

    uint32_t c_black  = boot_framebuffer_make_color(0, 0, 0);
    uint32_t c_white  = boot_framebuffer_make_color(255, 255, 255);
    uint32_t c_gray   = boot_framebuffer_make_color(200, 200, 200);
    uint32_t c_dgray  = boot_framebuffer_make_color(100, 100, 100);
    uint32_t c_orange = boot_framebuffer_make_color(255, 128, 0);
    uint32_t c_red    = boot_framebuffer_make_color(180, 0, 0);

    int win_w = 560;
    int win_h = 240;
    int bx = ((int)g_main_surface.width - win_w) / 2;
    int by = ((int)g_main_surface.height - win_h) / 2;

    // Drop Shadow
    boot_framebuffer_fill_rect(bx + 8, by + 8, win_w, win_h, c_dgray);

    // Box body (Classic Mac Platinum Light Gray)
    boot_framebuffer_fill_rect(bx, by, win_w, win_h, c_gray);

    // Classic Mac Double Outline (Black)
    boot_framebuffer_fill_rect(bx, by, win_w, 2, c_black);
    boot_framebuffer_fill_rect(bx, by + win_h - 2, win_w, 2, c_black);
    boot_framebuffer_fill_rect(bx, by, 2, win_h, c_black);
    boot_framebuffer_fill_rect(bx + win_w - 2, by, 2, win_h, c_black);

    boot_framebuffer_fill_rect(bx + 4, by + 4, win_w - 8, 1, c_black);
    boot_framebuffer_fill_rect(bx + 4, by + win_h - 5, win_w - 8, 1, c_black);
    boot_framebuffer_fill_rect(bx + 4, by + 4, 1, win_h - 8, c_black);
    boot_framebuffer_fill_rect(bx + win_w - 5, by + 4, 1, win_h - 8, c_black);

    // Draw 24x24 Burning Bomb Icon
    int ix = bx + 20, iy = by + 20;
    for (int r = 0; r < 20; r++) {
        for (int c = 0; c < 24; c++) {
            char ch = bomb_art[r][c];
            if (ch == '*') boot_framebuffer_putpixel(ix + c, iy + r, c_orange);
            else if (ch == '|') boot_framebuffer_putpixel(ix + c, iy + r, c_dgray);
            else if (ch == '+') boot_framebuffer_putpixel(ix + c, iy + r, c_black);
            else if (ch == 'X' || ch == '.') boot_framebuffer_putpixel(ix + c, iy + r, c_black);
        }
    }
    // Bomb shine reflection highlight
    boot_framebuffer_putpixel(ix + 8, iy + 9, c_white);
    boot_framebuffer_putpixel(ix + 9, iy + 9, c_white);
    boot_framebuffer_putpixel(ix + 8, iy + 10, c_white);

    // Error text lines
    int tx = bx + 64;
    int ty = by + 20;
    boot_framebuffer_draw_string(tx, ty, "Sorry, a system error occurred.", c_black, c_gray);
    ty += 20;

    boot_framebuffer_draw_string(tx, ty, name ? name : "Fatal Exception Encountered", c_red, c_gray);
    ty += 24;

    char hbuf[32];
    char line[96];

    if (frame) {
        hex64_to_str(frame->rip, hbuf);
        int p = 0;
        const char* l1 = "RIP: ";
        while (*l1) line[p++] = *l1++;
        for (int i = 0; hbuf[i]; i++) line[p++] = hbuf[i];
        line[p++] = ' '; line[p++] = 'C'; line[p++] = 'S'; line[p++] = ':'; line[p++] = ' ';
        hex_low_to_str(frame->cs & 0xFFFFULL, 4, hbuf);
        for (int i = 0; hbuf[i]; i++) line[p++] = hbuf[i];
        line[p] = '\0';
        boot_framebuffer_draw_string(tx, ty, line, c_black, c_gray);
        ty += 18;

        hex64_to_str(frame->rsp, hbuf);
        p = 0;
        const char* l2 = "RSP: ";
        while (*l2) line[p++] = *l2++;
        for (int i = 0; hbuf[i]; i++) line[p++] = hbuf[i];
        line[p++] = ' '; line[p++] = 'E'; line[p++] = 'r'; line[p++] = 'r'; line[p++] = ':'; line[p++] = ' ';
        hex_low_to_str(frame->err_code & 0xFFFFFFFFULL, 8, hbuf);
        for (int i = 0; hbuf[i]; i++) line[p++] = hbuf[i];
        line[p] = '\0';
        boot_framebuffer_draw_string(tx, ty, line, c_black, c_gray);
        ty += 18;

        if (insn_bytes > 0) {
            const char hexd[] = "0123456789ABCDEF";
            p = 0;
            const char* l4 = "OP @RIP:";
            while (*l4) line[p++] = *l4++;
            for (int i = 0; i < 8 && i < insn_bytes; i++) {
                line[p++] = ' ';
                line[p++] = hexd[(insn[i] >> 4) & 0xF];
                line[p++] = hexd[insn[i] & 0xF];
            }
            line[p] = '\0';
            boot_framebuffer_draw_string(tx, ty, line, c_black, c_gray);
            ty += 18;
        }

        if (frame->int_no == 14) {
            hex64_to_str(cr2, hbuf);
            p = 0;
            const char* l3 = "CR2 (Page Fault Linear Target): ";
            while (*l3) line[p++] = *l3++;
            for (int i = 0; hbuf[i]; i++) line[p++] = hbuf[i];
            line[p] = '\0';
            boot_framebuffer_draw_string(tx, ty, line, c_red, c_gray);
            ty += 18;
        }
    }

    // [ Restart Computer ] 3D Button
    int btn_w = 170;
    int btn_h = 26;
    int btn_x = bx + (win_w - btn_w) / 2;
    int btn_y = by + win_h - 40;

    boot_framebuffer_fill_rect(btn_x, btn_y, btn_w, btn_h, c_gray);
    boot_framebuffer_fill_rect(btn_x, btn_y, btn_w, 2, c_white);
    boot_framebuffer_fill_rect(btn_x, btn_y, 2, btn_h, c_white);
    boot_framebuffer_fill_rect(btn_x + btn_w - 2, btn_y, 2, btn_h, c_black);
    boot_framebuffer_fill_rect(btn_x, btn_y + btn_h - 2, btn_w, 2, c_black);
    boot_framebuffer_draw_string(btn_x + 14, btn_y + 5, "Restart Computer", c_black, c_gray);

    // Halt spin loop and listen for any keyboard press to trigger safe reboot
    for (;;) {
        if (inb(0x64) & 1) {
            (void)inb(0x60);
            sys_reboot_8042();
        }
        __asm__ volatile ("pause");
    }
}

void panic_halt(const char* message) {
    panic_show_exception(NULL, message);
}
