/* Included by nvg7x.c after its MMIO and CRTC helpers. The NV43 driver
 * owns PFIFO channel 0; SMP callers (compositor vs modeset) are serialized
 * by g_nv43_lock. */
static volatile int g_nv43_lock;

static void nv43_lock(void) {
    while (__atomic_test_and_set(&g_nv43_lock, __ATOMIC_ACQUIRE)) {
        __asm__ __volatile__("pause");
    }
}

static void nv43_unlock(void) {
    __atomic_clear(&g_nv43_lock, __ATOMIC_RELEASE);
}

static uint32_t nv43_read(uint32_t reg) {
    return pdv_mmio_read32(g_regs + reg);
}

static void nv43_write(uint32_t reg, uint32_t value) {
    pdv_mmio_write32(g_regs + reg, value);
}

static void nv43_update_status(void) {
    if (g_nv43.mode_bpp) {
        g_status = g_nv43.cursor_ready ? "NV43 Hardware 2D + HW Cursor active"
                                       : "NV43 Hardware 2D active";
    } else if (g_nv43.faulted) {
        g_status = g_nv43.cursor_ready ? "NV43 2D fault: CPU LFB + HW Cursor"
                                       : "NV43 2D fault: CPU LFB fallback";
    } else if (g_nv43.cursor_ready) {
        g_status = "NV43 CPU LFB + HW Cursor active";
    }
}

static void nv43_2d_fault(const char* reason) {
    if (g_nv43.faulted) return;
    uint32_t get = pdv_mmio_read32(g_nv43.user + NV43_USER_GET);
    uint32_t stat = nv43_read(NV43_PGRAPH_STATUS);
    uint32_t cache = nv43_read(NV43_PFIFO_CACHE_STATUS);
    uint32_t graph_irq = nv43_read(NV43_PGRAPH_INTR);
    uint32_t fifo_irq = nv43_read(NV43_PFIFO_INTR);

    /* A stopped pusher can leave writes in PGRAPH. Hold both engines in
     * reset before permitting CPU fallback; scanout is a separate engine. */
    nv43_write(NV43_PFIFO_CACHES, 0);
    nv43_write(NV43_PFIFO_PUSH, 0);
    nv43_write(NV43_PFIFO_DMA_PUSH, 0);
    nv43_write(NV43_PFIFO_PULL, 0);
    nv43_write(NV43_PGRAPH_FIFO, 0);
    nv43_write(NV43_PMC_ENABLE, nv43_read(NV43_PMC_ENABLE) & ~NV43_2D_ENGINES);
    (void)nv43_read(NV43_PMC_ENABLE);
    g_nv43.mode_bpp = 0;
    g_nv43.engine_ready = 0;
    g_nv43.pending = 0;
    g_nv43.faulted = 1; /* Do not retry a failed engine at every modeset. */
    nv43_update_status();
    klog_info("[NV43] 2D disabled (%s): GET=%08x PUT=%08x CACHE=%08x PGRAPH=%08x IRQ=%08x/%08x",
              reason, get, g_nv43.put * 4U, cache, stat, graph_irq, fifo_irq);
}

static int nv43_wait_idle(void) {
    if (!g_nv43.pending) return !g_nv43.faulted;
    for (unsigned int i = 0; i < 100000U; ++i) {
        uint32_t get = pdv_mmio_read32(g_nv43.user + NV43_USER_GET);
        if ((get & 3U) || get >= NV43_CMD_BYTES) {
            nv43_2d_fault("invalid DMA_GET");
            return 0;
        }
        if (nv43_read(NV43_PFIFO_INTR) || nv43_read(NV43_PGRAPH_INTR)) {
            nv43_2d_fault("PFIFO/PGRAPH interrupt");
            return 0;
        }
        /* DMA_GET means fetched, not executed. Wait for the cache and the
         * graphics engine, in that order, before allowing CPU access. */
        if (get == g_nv43.put * 4U &&
            (nv43_read(NV43_PFIFO_CACHE_STATUS) & NV43_PFIFO_CACHE_EMPTY) &&
            nv43_read(NV43_PGRAPH_STATUS) == 0) {
            if (nv43_read(NV43_PFIFO_INTR) || nv43_read(NV43_PGRAPH_INTR)) {
                nv43_2d_fault("PFIFO/PGRAPH interrupt");
                return 0;
            }
            g_nv43.pending = 0;
            return 1;
        }
        __asm__ __volatile__("pause");
    }
    nv43_2d_fault("idle timeout");
    return 0;
}

static void nv43_publish_put(uint32_t put) {
    g_kapi->fb_flush(); /* Drain CPU WC LFB stores before GPU reads/writes. */
    /* Read back BAR1 to drain posted command writes before ringing BAR0. */
    (void)pdv_mmio_read32(g_nv43.ring);
    pdv_mmio_write32(g_nv43.user + NV43_USER_PUT, put * 4U);
    g_nv43.put = put;
    g_nv43.pending = 1;
}

static int nv43_submit(const uint32_t* words, uint32_t count) {
    if (g_nv43.faulted || count == 0 || count >= NV43_CMD_WORDS - NV43_CMD_PAD)
        return 0;
    if (count >= NV43_CMD_WORDS - g_nv43.put) {
        /* Drain before reusing the head. Leave room for the jump and stop
         * in NOP padding: jumping directly to PUT races on NV4x VRAM. */
        if (!nv43_wait_idle()) return 0;
        pdv_mmio_write32(g_nv43.ring + g_nv43.put, 0x20000000U); /* jump to 0 */
        nv43_publish_put(NV43_CMD_PAD);
        if (!nv43_wait_idle()) return 0;
    }
    for (uint32_t i = 0; i < count; ++i)
        pdv_mmio_write32(g_nv43.ring + g_nv43.put + i, words[i]);
    nv43_publish_put(g_nv43.put + count);
    return 1;
}

#define NV43_SUBMIT(...) nv43_submit((const uint32_t[]){__VA_ARGS__}, \
    (uint32_t)(sizeof((const uint32_t[]){__VA_ARGS__}) / sizeof(uint32_t)))

static int nv43_set_surface(uint32_t offset, uint32_t pitch, uint32_t format) {
    if (offset == g_nv43.surface_off && pitch == g_nv43.surface_pitch &&
        format == g_nv43.surface_format) return 1;
    if (!NV43_SUBMIT(NV43_PACKET(NV43_SUB_SURF, 0x0300U, 4U),
                     format, pitch | (pitch << 16), offset, offset)) return 0;
    g_nv43.surface_off = offset;
    g_nv43.surface_pitch = pitch;
    g_nv43.surface_format = format;
    return 1;
}

static int nv43_emit_fill(int x, int y, int w, int h, uint32_t color) {
    return NV43_SUBMIT(NV43_PACKET(NV43_SUB_GDI, 0x03FCU, 3U), color,
                       ((uint32_t)x << 16) | (uint32_t)y,
                       ((uint32_t)w << 16) | (uint32_t)h);
}

static int nv43_emit_blt(int sx, int sy, int dx, int dy, int w, int h) {
    return NV43_SUBMIT(NV43_PACKET(NV43_SUB_BLT, 0x0300U, 3U),
                       ((uint32_t)sy << 16) | (uint32_t)sx,
                       ((uint32_t)dy << 16) | (uint32_t)dx,
                       ((uint32_t)h << 16) | (uint32_t)w);
}

static int nv43_set_gdi_format(int bpp) {
    return NV43_SUBMIT(NV43_PACKET(NV43_SUB_GDI, 0x0300U, 1U), bpp == 16 ? 1U : 3U);
}

static int nv43_scratch_check(int bpp, unsigned int x, unsigned int y,
                              uint32_t expected) {
    unsigned int word = y * 64U + (bpp == 16 ? x / 2U : x);
    uint32_t actual = pdv_mmio_read32(g_nv43.scratch + word);
    if (bpp == 16) actual = (actual >> (16U * (x & 1U))) & 0xFFFFU;
    if (actual == expected) return 1;
    klog_info("[NV43] VRAM test %dbpp (%u,%u): got %08x, expected %08x",
              bpp, x, y, actual, expected);
    return 0;
}

static uint32_t nv43_test_pattern(int bpp, unsigned int x, unsigned int y) {
    uint32_t i = y * (bpp == 16 ? 128U : 64U) + x;
    return bpp == 16 ? (i * 31U) ^ 0xAC35U : (i * 0x003D9529U) ^ 0xDA72B65AU;
}

static int nv43_selftest(int bpp) {
    unsigned int width = bpp == 16 ? 128U : 64U;
    uint32_t a = bpp == 16 ? 0xA55AU : 0x00A55A3CU;
    uint32_t b = bpp == 16 ? 0x196BU : 0x00123456U;
    for (unsigned int i = 0; i < NV43_SCRATCH_BYTES / 4U; ++i)
        pdv_mmio_write32(g_nv43.scratch + i, 0xC3ADC3ADU);
    if (!nv43_set_surface(g_nv43.work_off, 256U,
                          bpp == 16 ? NV43_SURF_RGB565 : NV43_SURF_XRGB8888) ||
        !nv43_set_gdi_format(bpp) || !nv43_emit_fill(2, 1, 5, 2, a) ||
        !nv43_emit_fill(7, 1, 7, 2, b) || !nv43_wait_idle()) return 0;
    for (unsigned int y = 0; y < 16; ++y) {
        for (unsigned int x = 0; x < width; ++x) {
            uint32_t expected = bpp == 16 ? 0xC3ADU : 0xC3ADC3ADU;
            if (y >= 1 && y <= 2 && x >= 2 && x < 14) expected = x < 7 ? a : b;
            if (!nv43_scratch_check(bpp, x, y, expected)) return 0;
        }
    }

    /* Seed independent source pixels, including the high byte at 32bpp.
     * Verify the entire page after each copy, not just the final overlap. */
    for (unsigned int y = 0; y < 16; ++y) {
        for (unsigned int x = 0; x < width; x += bpp == 16 ? 2U : 1U) {
            uint32_t value = nv43_test_pattern(bpp, x, y);
            if (bpp == 16) value |= nv43_test_pattern(bpp, x + 1U, y) << 16;
            pdv_mmio_write32(g_nv43.scratch + y * 64U + (bpp == 16 ? x / 2U : x), value);
        }
    }
    if (!nv43_set_surface(g_nv43.work_off, 256U,
                          bpp == 16 ? NV43_SURF_RGB565 : NV43_SURF_ARGB8888)) return 0;
    static const unsigned char copies[][4] = {
        {2, 1, 20, 5},  /* disjoint */
        {20, 5, 24, 5}, /* right */
        {24, 5, 23, 6}, /* down/left */
        {23, 6, 21, 6}, /* left */
        {21, 6, 21, 5}, /* up */
    };
    for (unsigned int i = 0; i < sizeof(copies) / sizeof(copies[0]); ++i) {
        if (!nv43_emit_blt(copies[i][0], copies[i][1], copies[i][2], copies[i][3], 12, 3) ||
            !nv43_wait_idle()) return 0;
        for (unsigned int y = 0; y < 16; ++y) {
            for (unsigned int x = 0; x < width; ++x) {
                unsigned int sx = x, sy = y;
                for (int j = (int)i; j >= 0; --j) {
                    unsigned int dx = copies[j][2], dy = copies[j][3];
                    if (sx >= dx && sx < dx + 12 && sy >= dy && sy < dy + 3) {
                        sx = sx - dx + copies[j][0];
                        sy = sy - dy + copies[j][1];
                    }
                }
                if (!nv43_scratch_check(bpp, x, y, nv43_test_pattern(bpp, sx, sy))) return 0;
            }
        }
    }
    return 1;
}

static int nv43_range_is_linear(uint64_t start, uint64_t bytes) {
    for (unsigned int i = 0; i < NV43_PFB_TILE_COUNT; ++i) {
        uint32_t reg = NV43_PFB_TILE + i * 16U;
        uint32_t base = nv43_read(reg);
        if ((base & 1U) && start <= (nv43_read(reg + 4U) | 0xFFFFU) &&
            start + bytes > (base & 0xFFFF0000U)) return 0;
    }
    return 1;
}

static int nv43_scanout_fits(uint64_t offset, uint64_t bytes, uint64_t limit) {
    return bytes && offset < limit && bytes <= limit - offset;
}

static uint32_t nv43_vram_limit(void) {
    if (g_nv43.vram_bytes <= NV43_RAMIN_RESERVE || !g_bar1) return 0;
    uint64_t usable = g_nv43.vram_bytes - NV43_RAMIN_RESERVE;
    /* Unlike g_bar1_size, the PCI aperture here must not be a guessed size. */
    if (usable > g_pci->bar[1].size) usable = g_pci->bar[1].size;
    return (uint32_t)(usable & ~0xFFFULL);
}

static int nv43_scanout_allowed(uint64_t offset, uint64_t bytes) {
    if (!g_nv43.eligible) return 1;
    uint32_t limit = g_nv43.scratch ? g_nv43.work_off : nv43_vram_limit();
    /* Keep the firmware fallback available when actual VRAM is unknown. */
    return !limit || nv43_scanout_fits(offset, bytes, limit);
}

static int nv43_prepare_vram(const pdv_fb_surface_t* surf) {
    uint32_t usable = nv43_vram_limit();
    if (usable <= NV43_WORK_BYTES || surf->framebuffer_phys < g_bar1) return 0;
    uint32_t work_off = usable - NV43_WORK_BYTES;
    uint64_t offset = surf->framebuffer_phys - g_bar1;
    uint64_t bytes = (uint64_t)surf->pitch * surf->height;
    uint32_t scanout = nvidia_pcrtc_read(NV_CRTC_START_REG);
    if (!nv43_scanout_fits(offset, bytes, work_off) ||
        !nv43_scanout_fits(scanout, bytes, work_off) ||
        !nv43_range_is_linear(work_off, NV43_WORK_BYTES)) return 0;
    if (!g_nv43.scratch) {
        volatile uint8_t* work = g_kapi->mmio_map_uc(g_bar1 + work_off, NV43_WORK_BYTES);
        if (!work) return 0;
        g_nv43.work_off = work_off;
        g_nv43.scratch = (volatile uint32_t*)work;
        g_nv43.cursor = (volatile uint32_t*)(work + NV43_SCRATCH_BYTES);
        g_nv43.ring = (volatile uint32_t*)(work + NV43_SCRATCH_BYTES + NV43_CURSOR_BYTES);
    }
    return 1;
}

static void nv43_cursor_position(int x, int y) {
    nvidia_ramdac_write(NV43_RAMDAC_CURSOR_POS, ((uint32_t)y << 16) | (uint16_t)x);
    g_nv43.cursor_x = x;
    g_nv43.cursor_y = y;
}

static void nv43_program_cursor(void) {
    uint32_t off = g_nv43.work_off + NV43_SCRATCH_BYTES;
    nv43_write_owner(g_head ? 3U : 0U);
    nv_vga_write(0x1F, 0x57U);
    nv_vga_write(0x31, (uint8_t)((off >> 11) << 2)); /* disable while configuring */
    nv_vga_write(0x30, (uint8_t)(0x80U | (off >> 17)));
    nv_vga_write(0x2F, (uint8_t)(off >> 24));
    nvidia_pcrtc_write(NV43_PCRTC_CURSOR_CFG, NV43_CURSOR_ARGB64);
    nvidia_ramdac_write(NV_RAMDAC_GENERAL_REG,
                        nvidia_ramdac_read(NV_RAMDAC_GENERAL_REG) | (1U << 29));
    if (g_nv43.cursor_visible)
        nv_vga_write(0x31, (uint8_t)(((off >> 11) << 2) | 1U));
    /* NV4x latches the new enable state on a position write. */
    nv43_cursor_position(g_nv43.cursor_x, g_nv43.cursor_y);
}

static void nv43_init_cursor(void) {
    int first = !g_nv43.cursor_ready;
    if (first) {
        for (unsigned int y = 0; y < NV43_CURSOR_SIDE; ++y) {
            for (unsigned int x = 0; x < NV43_CURSOR_SIDE; ++x) {
                char pixel = y < CURSOR_H && x < CURSOR_W ? ui_cursor_shape[y][x] : 0;
                uint32_t color = pixel == 'X' ? 0xFF000000U : pixel == '.' ? 0xFFFFFFFFU : 0;
                pdv_mmio_write32(g_nv43.cursor + y * NV43_CURSOR_SIDE + x, color);
            }
        }
        (void)pdv_mmio_read32(g_nv43.cursor);
    }
    nv43_program_cursor();
    g_nv43.cursor_ready = 1;
    if (first) klog_info("[NV43] HW cursor ready: 64x64 ARGB8888 at VRAM 0x%x",
                         g_nv43.work_off + NV43_SCRATCH_BYTES);
}

static void nv43_instance_word(uint32_t inst, unsigned int word, uint32_t value) {
    /* Instance numbers are byte offsets from PRAMIN 0x700000, in 16B units. */
    pdv_mmio_write32(g_nv43.pramin + (inst - 0x1000U) * 4U + word, value);
}

static void nv43_init_objects(void) {
    static const struct {
        uint32_t handle, inst, class_word, flags, dma;
    } objects[] = {
        {NV43_HANDLE_SURF, 0x1202U, 0x02080062U, 0, NV43_DMA_VRAM_INST},
        {NV43_HANDLE_CLIP, 0x1208U, 0x02080019U, 0, 0},
        {NV43_HANDLE_BLT,  0x120CU, 0x0208009FU, 0, NV43_DMA_VRAM_INST},
        {NV43_HANDLE_GDI,  0x120EU, 0x0208004AU, 0x02000000U, 0},
    };
    /* The RAMHT and instance descriptors share the BAR0 mapping. */
    for (unsigned int i = 0; i < 1024; ++i) pdv_mmio_write32(g_nv43.pramin + i, 0);
    nv43_instance_word(NV43_DMA_VRAM_INST, 0, 0x00003000U);
    nv43_instance_word(NV43_DMA_VRAM_INST, 1, g_nv43.work_off + NV43_SCRATCH_BYTES - 1U);
    nv43_instance_word(NV43_DMA_VRAM_INST, 2, 2U);
    /* NV4x DMA objects repeat the frame/flags word in dwords 2 and 3
     * (nv04_dmaobj_bind writes flags2|offset to both).  Keep dword 3 equal
     * to dword 2 so the 16-byte DMA object has the canonical layout. */
    nv43_instance_word(NV43_DMA_VRAM_INST, 3, 2U);
    nv43_instance_word(NV43_DMA_RING_INST, 0, 0x00003002U);
    nv43_instance_word(NV43_DMA_RING_INST, 1, NV43_CMD_BYTES - 1U);
    uint32_t ring_addr =
        (g_nv43.work_off + NV43_SCRATCH_BYTES + NV43_CURSOR_BYTES) | 2U;
    nv43_instance_word(NV43_DMA_RING_INST, 2, ring_addr);
    nv43_instance_word(NV43_DMA_RING_INST, 3, ring_addr);
    for (unsigned int i = 0; i < sizeof(objects) / sizeof(objects[0]); ++i) {
        uint32_t h = objects[i].handle;
        uint32_t inst = objects[i].inst;
        uint32_t hash = (h ^ (h >> 9) ^ (h >> 18) ^ (h >> 27)) & 0x1FFU;
        pdv_mmio_write32(g_nv43.pramin + hash * 2U, h);
        pdv_mmio_write32(g_nv43.pramin + hash * 2U + 1U, 0x00100000U | inst);
        nv43_instance_word(inst, 0, objects[i].class_word);
        nv43_instance_word(inst, 1, objects[i].flags);
        nv43_instance_word(inst, 2, objects[i].dma);
        nv43_instance_word(inst, 3, objects[i].dma);
        nv43_instance_word(inst, 4, 0);
        nv43_instance_word(inst, 5, 0);
    }
}

/* NV43 (chipset 0x43) PGRAPH hardware context program (ctxprog) and context
 * buffer builder (clean-room MIT from public NV40 ctxprog instruction format
 * and Nouveau nv40_grctx_generate / nv40_gr_init).  Without running ctxprog
 * after a PMC_ENABLE PGRAPH reset, the non-MMIO 3D pipe RAM (0x800001) and
 * the three vertex-shader unit SRAM blocks (0x800041, containing default
 * vertex W=1.0 and internal VS pipe constants) stay uninitialized on real
 * NV43 silicon even when MMIO defaults are poked directly. */
#define NV43_CP_CTX                 0x00100000U
#define NV43_CP_CTX_COUNT_SHIFT     14U
#define NV43_CP_LOAD_SR             0x00200000U
#define NV43_CP_BRA                 0x00400000U
#define NV43_CP_BRA_IP_MASK         0x0000FF00U
#define NV43_CP_BRA_IP_SHIFT        8U
#define NV43_CP_BRA_IF_CLEAR        0x00000080U
#define NV43_CP_WAIT                0x00500000U
#define NV43_CP_WAIT_SET            0x00000080U
#define NV43_CP_SET                 0x00700000U
#define NV43_CP_SET_1               0x00000080U
#define NV43_CP_NEXT_TO_SWAP        0x00600007U
#define NV43_CP_NEXT_TO_CURRENT     0x00600009U
#define NV43_CP_SET_CTX_PTR         0x0060000AU
#define NV43_CP_END                 0x0060000EU
#define NV43_CP_LOAD_STATE3D_3      0x00800001U
#define NV43_CP_LOAD_NV40_VS        0x00800041U

#define NV43_CP_F_SWAP_DIR          0U
#define NV43_CP_F_USER_SAVE         5U
#define NV43_CP_F_USER_LOAD         6U
#define NV43_CP_F_STATUS            96U
#define NV43_CP_F_AUTO_SAVE         100U
#define NV43_CP_F_AUTO_LOAD         101U
#define NV43_CP_F_ALWAYS            104U
#define NV43_CP_F_UNK57             105U

#define NV43_CP_MAX_INSNS           160U

enum {
    NV43_LBL_CHECK_LOAD = 1,
    NV43_LBL_SETUP_AUTO_LOAD,
    NV43_LBL_SETUP_LOAD,
    NV43_LBL_SETUP_SAVE,
    NV43_LBL_SWAP_STATE,
    NV43_LBL_STATE3D_3_SAVE,
    NV43_LBL_EXIT,
};

typedef struct {
    int mode; /* 0 = emit ctxprog microcode, 1 = populate PRAMIN context buffer */
    uint32_t* ucode;
    volatile uint32_t* data;
    uint32_t len;
    uint32_t cur_reg;
    uint32_t vals_base;
    uint32_t vals_pos;
    uint32_t label[16];
} nv43_grctx_t;

static void nv43_cp_out(nv43_grctx_t* c, uint32_t insn) {
    if (c->mode == 0 && c->len < NV43_CP_MAX_INSNS) c->ucode[c->len++] = insn;
}

static void nv43_cp_lsr(nv43_grctx_t* c, uint32_t val) {
    nv43_cp_out(c, NV43_CP_LOAD_SR | (val & 0xFFFFFU));
}

static void nv43_cp_ctx(nv43_grctx_t* c, uint32_t reg, uint32_t count) {
    c->cur_reg = (reg - 0x400000U) >> 2;
    c->vals_base = c->vals_pos;
    c->vals_pos = c->vals_base + count;
    if (count > 0x3FU) {
        nv43_cp_lsr(c, count);
        count = 0U;
    }
    nv43_cp_out(c, NV43_CP_CTX | (count << NV43_CP_CTX_COUNT_SHIFT) | c->cur_reg);
}

static void nv43_cp_def(nv43_grctx_t* c, uint32_t reg, uint32_t val) {
    if (c->mode != 1 || !c->data) return;
    uint32_t idx = ((reg - 0x400000U) >> 2) - c->cur_reg + c->vals_base;
    if (idx < NV43_GRCTX_MAP_SIZE / 4U) pdv_mmio_write32(c->data + idx, val);
}

static void nv43_cp_pos(nv43_grctx_t* c, uint32_t dword_off) {
    c->vals_pos = dword_off;
    c->vals_base = dword_off;
    nv43_cp_lsr(c, dword_off);
    nv43_cp_out(c, NV43_CP_SET_CTX_PTR);
}

static void nv43_cp_name(nv43_grctx_t* c, uint32_t lbl) {
    if (c->mode != 0) return;
    c->label[lbl] = c->len;
    for (uint32_t i = 0; i < c->len; ++i) {
        if ((c->ucode[i] & 0xFFF00000U) != 0xFF400000U) continue;
        if ((c->ucode[i] & NV43_CP_BRA_IP_MASK) != (lbl << NV43_CP_BRA_IP_SHIFT))
            continue;
        c->ucode[i] = (c->ucode[i] & 0x00FF00FFU) | (c->len << NV43_CP_BRA_IP_SHIFT);
    }
}

static void nv43_cp_bra(nv43_grctx_t* c, uint32_t flag, int set, uint32_t lbl) {
    uint32_t ip = c->label[lbl] << NV43_CP_BRA_IP_SHIFT;
    if (ip == 0U) ip = 0xFF000000U | (lbl << NV43_CP_BRA_IP_SHIFT);
    nv43_cp_out(c, NV43_CP_BRA | ip | flag | (set ? 0U : NV43_CP_BRA_IF_CLEAR));
}

static void nv43_cp_wait(nv43_grctx_t* c, uint32_t flag, int set) {
    nv43_cp_out(c, NV43_CP_WAIT | flag | (set ? NV43_CP_WAIT_SET : 0U));
}

static void nv43_cp_set(nv43_grctx_t* c, uint32_t flag, int set) {
    nv43_cp_out(c, NV43_CP_SET | flag | (set ? NV43_CP_SET_1 : 0U));
}

static void nv43_grctx_generate(nv43_grctx_t* c) {
    /* Dispatch save vs load; single-channel NV43 always loads full 3D + VS
     * state unconditionally so USER_LOAD initializes every 3D pipe SRAM. */
    nv43_cp_bra(c, NV43_CP_F_AUTO_SAVE, 1, NV43_LBL_SETUP_SAVE);
    nv43_cp_bra(c, NV43_CP_F_USER_SAVE, 1, NV43_LBL_SETUP_SAVE);
    nv43_cp_name(c, NV43_LBL_CHECK_LOAD);
    nv43_cp_bra(c, NV43_CP_F_AUTO_LOAD, 1, NV43_LBL_SETUP_AUTO_LOAD);
    nv43_cp_bra(c, NV43_CP_F_USER_LOAD, 1, NV43_LBL_SETUP_LOAD);
    nv43_cp_bra(c, NV43_CP_F_ALWAYS, 1, NV43_LBL_EXIT);

    nv43_cp_name(c, NV43_LBL_SETUP_AUTO_LOAD);
    nv43_cp_wait(c, NV43_CP_F_STATUS, 0);
    nv43_cp_out(c, NV43_CP_NEXT_TO_SWAP);
    nv43_cp_name(c, NV43_LBL_SETUP_LOAD);
    nv43_cp_wait(c, NV43_CP_F_STATUS, 0);
    nv43_cp_set(c, NV43_CP_F_SWAP_DIR, 0);
    nv43_cp_out(c, 0x00910880U);
    nv43_cp_out(c, 0x00901FFEU);
    nv43_cp_out(c, 0x01940000U);
    nv43_cp_lsr(c, 0x20U);
    nv43_cp_out(c, 0x0060000BU);
    nv43_cp_wait(c, NV43_CP_F_UNK57, 0);
    nv43_cp_out(c, 0x0060000CU);
    nv43_cp_bra(c, NV43_CP_F_ALWAYS, 1, NV43_LBL_SWAP_STATE);

    nv43_cp_name(c, NV43_LBL_SETUP_SAVE);
    nv43_cp_set(c, NV43_CP_F_SWAP_DIR, 1);

    /* General PGRAPH state (NV43 / chipset 0x43). */
    nv43_cp_name(c, NV43_LBL_SWAP_STATE);
    nv43_cp_pos(c, 0x20U / 4U);
    nv43_cp_ctx(c, 0x4000A4U, 1U);  nv43_cp_def(c, 0x4000A4U, 0x00000008U);
    nv43_cp_ctx(c, 0x400144U, 58U); nv43_cp_def(c, 0x400144U, 0x00000001U);
    nv43_cp_ctx(c, 0x400314U, 1U);  nv43_cp_def(c, 0x400314U, 0x00000000U);
    nv43_cp_ctx(c, 0x400400U, 10U);
    nv43_cp_ctx(c, 0x400480U, 10U);
    nv43_cp_ctx(c, 0x400500U, 19U);
    nv43_cp_def(c, 0x400514U, 0x00040000U);
    nv43_cp_def(c, 0x400524U, 0x55555555U);
    nv43_cp_def(c, 0x400528U, 0x55555555U);
    nv43_cp_def(c, 0x40052CU, 0x55555555U);
    nv43_cp_def(c, 0x400530U, 0x55555555U);
    nv43_cp_ctx(c, 0x400560U, 6U);
    nv43_cp_def(c, 0x400568U, 0x0000FFFFU);
    nv43_cp_def(c, 0x40056CU, 0x0000FFFFU);
    nv43_cp_ctx(c, 0x40057CU, 5U);
    nv43_cp_ctx(c, 0x400710U, 3U);
    nv43_cp_def(c, 0x400710U, 0x20010001U);
    nv43_cp_def(c, 0x400714U, 0x0F73EF00U);
    nv43_cp_ctx(c, 0x400724U, 1U);  nv43_cp_def(c, 0x400724U, 0x02008821U);
    nv43_cp_ctx(c, 0x400770U, 3U);
    nv43_cp_ctx(c, 0x400840U, 20U);
    nv43_cp_def(c, 0x400880U, 0x00000040U);
    nv43_cp_def(c, 0x400884U, 0x00000040U);
    nv43_cp_def(c, 0x400888U, 0x00000040U);
    nv43_cp_ctx(c, 0x400894U, 11U);
    nv43_cp_def(c, 0x400894U, 0x00000040U);
    for (uint32_t i = 0; i < 8U; ++i) nv43_cp_def(c, 0x4008A0U + i * 4U, 0x80000000U);
    nv43_cp_ctx(c, 0x4008E0U, 2U);
    nv43_cp_ctx(c, 0x4008F8U, 2U);
    nv43_cp_ctx(c, 0x400A00U, 73U); nv43_cp_def(c, 0x400B0CU, 0x0B0B0B0CU);
    nv43_cp_ctx(c, 0x401000U, 4U);
    nv43_cp_ctx(c, 0x405004U, 1U);
    nv43_cp_ctx(c, 0x403440U, 1U);  nv43_cp_def(c, 0x403440U, 0x00001010U);
    nv43_cp_wait(c, NV43_CP_F_STATUS, 0);

    /* 3D state, block 1 (NV43 / chipset 0x43). */
    nv43_cp_ctx(c, 0x40194CU, 18U);
    nv43_cp_def(c, 0x401954U, 0x00000111U);
    nv43_cp_def(c, 0x401958U, 0x00080060U);
    nv43_cp_def(c, 0x401974U, 0x00000080U);
    nv43_cp_def(c, 0x401978U, 0xFFFF0000U);
    nv43_cp_def(c, 0x40197CU, 0x00000001U);
    nv43_cp_def(c, 0x401990U, 0x46400000U);
    nv43_cp_ctx(c, 0x4019A0U, 1U);
    nv43_cp_ctx(c, 0x4019B4U, 3U);  nv43_cp_def(c, 0x4019BCU, 0xFFFF0000U);
    nv43_cp_ctx(c, 0x401A08U, 8U);
    nv43_cp_def(c, 0x401A10U, 0x0FFF0000U);
    nv43_cp_def(c, 0x401A14U, 0x0FFF0000U);
    nv43_cp_def(c, 0x401A1CU, 0x00011100U);
    nv43_cp_ctx(c, 0x401A2CU, 4U);
    nv43_cp_ctx(c, 0x401A44U, 26U);
    for (uint32_t i = 0; i < 16U; ++i) nv43_cp_def(c, 0x401A44U + i * 4U, 0x07FF0000U);
    nv43_cp_def(c, 0x401A8CU, 0x4B7FFFFFU);
    nv43_cp_ctx(c, 0x401AB8U, 1U);
    nv43_cp_ctx(c, 0x401AC0U, 1U);
    nv43_cp_ctx(c, 0x401AD0U, 8U);
    nv43_cp_def(c, 0x401AD0U, 0x30201000U);
    nv43_cp_def(c, 0x401AD4U, 0x70605040U);
    nv43_cp_def(c, 0x401AD8U, 0xB8A89888U);
    nv43_cp_def(c, 0x401ADCU, 0xF8E8D8C8U);
    nv43_cp_ctx(c, 0x401B10U, 1U);  nv43_cp_def(c, 0x401B10U, 0x40100000U);
    nv43_cp_ctx(c, 0x401B18U, 5U);  nv43_cp_def(c, 0x401B28U, 0x00000000U);
    nv43_cp_ctx(c, 0x401B30U, 25U);
    nv43_cp_def(c, 0x401B34U, 0x0000FFFFU);
    nv43_cp_def(c, 0x401B68U, 0x435185D6U);
    nv43_cp_def(c, 0x401B6CU, 0x2155B699U);
    nv43_cp_def(c, 0x401B70U, 0xFEDCBA98U);
    nv43_cp_def(c, 0x401B74U, 0x00000098U);
    nv43_cp_def(c, 0x401B84U, 0xFFFFFFFFU);
    nv43_cp_def(c, 0x401B88U, 0x00FF7000U);
    nv43_cp_def(c, 0x401B8CU, 0x0000FFFFU);
    nv43_cp_ctx(c, 0x401B94U, 1U);
    nv43_cp_ctx(c, 0x401B98U, 8U);  nv43_cp_def(c, 0x401B9CU, 0x00FF0000U);
    nv43_cp_ctx(c, 0x401BC0U, 9U);  nv43_cp_def(c, 0x401BE0U, 0x00FFFF00U);
    nv43_cp_ctx(c, 0x401C00U, 192U);
    for (uint32_t i = 0; i < 16U; ++i) {
        nv43_cp_def(c, 0x401C40U + i * 4U, 0x00018488U);
        nv43_cp_def(c, 0x401C80U + i * 4U, 0x00028202U);
        nv43_cp_def(c, 0x401D00U + i * 4U, 0x0000AAE4U);
        nv43_cp_def(c, 0x401D40U + i * 4U, 0x01012000U);
        nv43_cp_def(c, 0x401D80U + i * 4U, 0x00080008U);
        nv43_cp_def(c, 0x401E00U + i * 4U, 0x00100008U);
    }
    for (uint32_t i = 0; i < 4U; ++i) {
        nv43_cp_def(c, 0x401E90U + i * 4U, 0x0001BC80U);
        nv43_cp_def(c, 0x401EA0U + i * 4U, 0x00000202U);
        nv43_cp_def(c, 0x401EC0U + i * 4U, 0x00000008U);
        nv43_cp_def(c, 0x401EE0U + i * 4U, 0x00080008U);
    }
    nv43_cp_ctx(c, 0x400F5CU, 3U);  nv43_cp_def(c, 0x400F5CU, 0x00000002U);
    nv43_cp_ctx(c, 0x400F84U, 1U);
    nv43_cp_wait(c, NV43_CP_F_STATUS, 0);

    /* 3D state, block 2 (NV43 / chipset 0x43). */
    nv43_cp_ctx(c, 0x402000U, 1U);
    nv43_cp_ctx(c, 0x402404U, 2U);
    nv43_cp_def(c, 0x402404U, 0x00000021U);
    nv43_cp_def(c, 0x402408U, 0x030C30C3U);
    nv43_cp_ctx(c, 0x402480U, 9U);
    nv43_cp_def(c, 0x402488U, 0x3E020200U);
    nv43_cp_def(c, 0x40248CU, 0x00FFFFFFU);
    nv43_cp_def(c, 0x402490U, 0x0C103F00U);
    nv43_cp_def(c, 0x40249CU, 0x00020000U);
    nv43_cp_ctx(c, 0x402500U, 31U); nv43_cp_def(c, 0x402530U, 0x00008100U);
    nv43_cp_ctx(c, 0x402594U, 16U);
    nv43_cp_ctx(c, 0x402800U, 17U); nv43_cp_def(c, 0x402800U, 0x00000001U);
    nv43_cp_ctx(c, 0x402844U, 1U);  nv43_cp_def(c, 0x402844U, 0x00001001U);
    nv43_cp_ctx(c, 0x402850U, 2U);  nv43_cp_def(c, 0x402854U, 0x00000003U);
    nv43_cp_ctx(c, 0x402C00U, 4U);  nv43_cp_def(c, 0x402C00U, 0x00888001U);
    nv43_cp_ctx(c, 0x402C10U, 4U);
    nv43_cp_ctx(c, 0x402C20U, 16U);
    nv43_cp_ctx(c, 0x402CB0U, 13U);
    nv43_cp_def(c, 0x402CD4U, 0x00000005U);
    nv43_cp_def(c, 0x402CE0U, 0x0000FFFFU);
    nv43_cp_ctx(c, 0x403400U, 3U);
    nv43_cp_ctx(c, 0x403410U, 3U);
    nv43_cp_ctx(c, 0x403420U, 3U);
    for (uint32_t i = 0; i < 3U; ++i) nv43_cp_def(c, 0x403420U + i * 4U, 0x00005555U);
    nv43_cp_ctx(c, 0x403600U, 1U);  nv43_cp_def(c, 0x403600U, 0x00000001U);
    nv43_cp_ctx(c, 0x403800U, 1U);
    nv43_cp_ctx(c, 0x403C18U, 1U);  nv43_cp_def(c, 0x403C18U, 0x00000001U);
    nv43_cp_ctx(c, 0x405800U, 11U);
    nv43_cp_ctx(c, 0x407000U, 1U);

    /* 3D state, block 3 (NV40_3D non-MMIO internal state: 0x684 dwords). */
    nv43_cp_out(c, 0x00300000U);
    nv43_cp_lsr(c, 0x0684U - 4U);
    nv43_cp_bra(c, NV43_CP_F_SWAP_DIR, 1, NV43_LBL_STATE3D_3_SAVE);
    nv43_cp_lsr(c, 0x0684U);
    nv43_cp_name(c, NV43_LBL_STATE3D_3_SAVE);
    nv43_cp_out(c, NV43_CP_LOAD_STATE3D_3);
    c->vals_pos += 0x0684U;

    /* Per-vertex-shader internal state: NV43 has 3 VS units, each 0x4A40 B. */
    nv43_cp_pos(c, c->vals_pos);
    {
        const uint32_t vs_nr = 3U;
        const uint32_t vs_len = 0x4A40U / 4U;
        const uint32_t b0_off = 0x1D40U / 4U;
        const uint32_t b1_off = 0x3F40U / 4U;
        uint32_t off = c->vals_pos;
        nv43_cp_lsr(c, vs_len * vs_nr + 0x0300U / 4U);
        nv43_cp_out(c, NV43_CP_LOAD_NV40_VS);
        c->vals_pos += 0x0300U / 4U + vs_nr * vs_len;
        if (c->mode == 1 && c->data) {
            off += 0x0280U / 4U;
            for (uint32_t i = 0; i < 16U; ++i, off += 2U)
                pdv_mmio_write32(c->data + off, 0x3F800000U); /* default W=1.0f */
            for (uint32_t vs = 0; vs < vs_nr; ++vs, off += vs_len) {
                for (uint32_t i = 0; i < 363U * 6U; i += 6U)
                    pdv_mmio_write32(c->data + off + b0_off + i, 0x00000001U);
                for (uint32_t i = 0; i < 64U * 4U; i += 4U)
                    pdv_mmio_write32(c->data + off + b1_off + i, 0x3F800000U);
            }
        }
    }

    nv43_cp_bra(c, NV43_CP_F_SWAP_DIR, 1, NV43_LBL_CHECK_LOAD);
    nv43_cp_bra(c, NV43_CP_F_USER_SAVE, 1, NV43_LBL_EXIT);
    nv43_cp_out(c, NV43_CP_NEXT_TO_CURRENT);

    nv43_cp_name(c, NV43_LBL_EXIT);
    nv43_cp_set(c, NV43_CP_F_USER_SAVE, 0);
    nv43_cp_set(c, NV43_CP_F_USER_LOAD, 0);
    nv43_cp_out(c, NV43_CP_END);
}

static int nv43_load_grctx(int verbose) {
    if (!g_nv43.grctx) return 0;
    uint32_t ucode[NV43_CP_MAX_INSNS];
    nv43_grctx_t gen = {0};
    gen.mode = 0;
    gen.ucode = ucode;
    nv43_grctx_generate(&gen);
    if (gen.len == 0U || gen.len >= NV43_CP_MAX_INSNS ||
        gen.vals_pos * 4U > NV43_GRCTX_MAP_SIZE)
        return 0;

    for (uint32_t i = 0; i < gen.vals_pos; ++i) pdv_mmio_write32(g_nv43.grctx + i, 0U);
    nv43_grctx_t fill = {0};
    fill.mode = 1;
    fill.data = g_nv43.grctx;
    nv43_grctx_generate(&fill);
    pdv_mmio_write32(g_nv43.grctx, NV43_GRCTX_INST);
    (void)pdv_mmio_read32(g_nv43.grctx);

    nv43_write(0x400324U, 0U);
    for (uint32_t i = 0; i < gen.len; ++i) nv43_write(0x400328U, ucode[i]);

    uint32_t inst = 0x01000000U | NV43_GRCTX_INST;
    nv43_write(0x40032CU, 0U);
    nv43_write(0x400330U, inst);
    nv43_write(0x400784U, inst);
    nv43_write(0x400310U, nv43_read(0x400310U) | 0x00000040U); /* USER_LOAD */
    nv43_write(0x400304U, nv43_read(0x400304U) | 0x00000001U); /* XFER_CTX  */
    for (unsigned int i = 0; i < 200000U; ++i) {
        if (!(nv43_read(0x400300U) & 1U)) {
            if (verbose)
                klog_info("[NV43] PGRAPH ctxprog loaded inst=0x%x size=%u insns=%u cur=%08x",
                          NV43_GRCTX_INST, gen.vals_pos * 4U, gen.len,
                          nv43_read(0x40032CU));
            return 1;
        }
        __asm__ __volatile__("pause");
    }
    if (verbose)
        klog_info("[NV43] PGRAPH ctxprog timeout stat=%08x ucode=%08x cur=%08x",
                  nv43_read(0x400300U), nv43_read(0x400308U), nv43_read(0x40032CU));
    return 0;
}

static void nv43_init_engines(void) {
    /* Quiesce PFIFO/PGRAPH before toggling PMC_ENABLE so a recovery reset
     * after a stalled 3D command never resets PGRAPH under active DMA. */
    nv43_write(NV43_PFIFO_CACHES, 0);
    nv43_write(NV43_PFIFO_PUSH, 0);
    nv43_write(NV43_PFIFO_DMA_PUSH, 0);
    nv43_write(NV43_PFIFO_PULL, 0);
    nv43_write(NV43_PGRAPH_FIFO, 0);
    uint32_t enable = nv43_read(NV43_PMC_ENABLE);
    nv43_write(NV43_PMC_ENABLE, enable & ~NV43_2D_ENGINES);
    (void)nv43_read(NV43_PMC_ENABLE);
    nv43_write(NV43_PMC_ENABLE, enable | NV43_2D_ENGINES);
    (void)nv43_read(NV43_PMC_ENABLE);
    nv43_write(NV43_PFIFO_CACHES, 0);
    nv43_write(NV43_PGRAPH_FIFO, 0);
    nv43_init_objects();

    /* NV43 PGRAPH global startup values (Nouveau nv40_gr_init / X.Org nv). */
    static const uint32_t graph[][2] = {
        {0x032C, 0},
        {0x0080, 0xFFFFFFFF}, {0x0080, 0},
        {0x0140, 0}, {0x0100, 0xFFFFFFFF}, {0x0144, 0x10010100},
        {0x0714, 0xFFFFFFFF}, {0x0084, 0x401287C0}, {0x008C, 0xE0DE8055},
        {0x0090, 0x00008000}, {0x0610, 0x00BE3C5F},
        {0x0820, 0x83280EFF}, {0x0824, 0x000000A0},
        {0x0828, 0x0072CB77}, {0x082C, 0x00000108},
        {0x0B38, 0x2FFFF800}, {0x0B3C, 0x00006000},
        {0x0840, 0}, {0x0844, 0}, {0x0B20, 0}, {0x0B04, 0xFFFFFFFF},
        {0x053C, 0}, {0x0540, 0}, {0x0544, 0x7FFF}, {0x0548, 0x7FFF},
    };
    for (unsigned int i = 0; i < sizeof(graph) / sizeof(graph[0]); ++i)
        nv43_write(0x400000U + graph[i][0], graph[i][1]);

    /* NV43 (chipset 0x43) PGRAPH 3D context defaults (also mirrored into
     * MMIO as a fallback when ctxprog is not mapped in unit tests). */
    static const uint32_t graph_3d[][2] = {
        {0x00A4, 0x00000008}, {0x0314, 0x00000000},
        {0x0514, 0x00040000}, {0x0524, 0x55555555}, {0x0528, 0x55555555},
        {0x052C, 0x55555555}, {0x0530, 0x55555555},
        {0x0568, 0x0000FFFF}, {0x056C, 0x0000FFFF},
        {0x0710, 0x20010001}, {0x0714, 0x0F73EF00},
        {0x0724, 0x02008821},
        {0x0880, 0x00000040}, {0x0884, 0x00000040},
        {0x0888, 0x00000040}, {0x0894, 0x00000040},
        {0x08A8, 0x80000000}, {0x08AC, 0x80000000},
        {0x08B0, 0x80000000}, {0x08B4, 0x80000000},
        {0x08B8, 0x80000000}, {0x08BC, 0x80000000},
        {0x0B0C, 0x0B0B0B0C}, {0x0F5C, 0x00000002},
        {0x1954, 0x00000111}, {0x1958, 0x00080060},
        {0x1974, 0x00000080}, {0x1978, 0xFFFF0000},
        {0x197C, 0x00000001}, {0x1990, 0x46400000},
        {0x19BC, 0xFFFF0000},
        {0x1A10, 0x0FFF0000}, {0x1A14, 0x0FFF0000}, {0x1A1C, 0x00011100},
        {0x1A8C, 0x4B7FFFFF},
        {0x1AD0, 0x30201000}, {0x1AD4, 0x70605040},
        {0x1AD8, 0xB8A89888}, {0x1ADC, 0xF8E8D8C8},
        {0x1B10, 0x40100000}, {0x1B34, 0x0000FFFF},
        {0x1B68, 0x435185D6}, {0x1B6C, 0x2155B699},
        {0x1B70, 0xFEDCBA98}, {0x1B74, 0x00000098},
        {0x1B84, 0xFFFFFFFF}, {0x1B88, 0x00FF7000}, {0x1B8C, 0x0000FFFF},
        {0x1B9C, 0x00FF0000}, {0x1BE0, 0x00FFFF00},
        {0x2404, 0x00000021}, {0x2408, 0x030C30C3},
        {0x2488, 0x3E020200}, {0x248C, 0x00FFFFFF},
        {0x2490, 0x0C103F00}, {0x249C, 0x00020000},
        {0x2530, 0x00008100},
        {0x2800, 0x00000001}, {0x2844, 0x00001001}, {0x2854, 0x00000003},
        {0x2C00, 0x00888001}, {0x2CD4, 0x00000005}, {0x2CE0, 0x0000FFFF},
        {0x3420, 0x00005555}, {0x3424, 0x00005555}, {0x3428, 0x00005555},
        {0x3440, 0x00001010},
        {0x3600, 0x00000001}, {0x3C18, 0x00000001},
    };
    for (unsigned int i = 0; i < sizeof(graph_3d) / sizeof(graph_3d[0]); ++i)
        nv43_write(0x400000U + graph_3d[i][0], graph_3d[i][1]);
    for (unsigned int i = 0; i < 16U; ++i) {
        nv43_write(0x401A44U + i * 4U, 0x07FF0000U);
        /* Default fragment texture unit state (units 0..15). */
        nv43_write(0x401C40U + i * 4U, 0x00018488U);
        nv43_write(0x401C80U + i * 4U, 0x00028202U);
        nv43_write(0x401D00U + i * 4U, 0x0000AAE4U);
        nv43_write(0x401D40U + i * 4U, 0x01012000U);
        nv43_write(0x401D80U + i * 4U, 0x00080008U);
        nv43_write(0x401E00U + i * 4U, 0x00100008U);
    }
    for (unsigned int i = 0; i < 4U; ++i) {
        /* Default vertex texture unit state (units 0..3). */
        nv43_write(0x401E90U + i * 4U, 0x0001BC80U);
        nv43_write(0x401EA0U + i * 4U, 0x00000202U);
        nv43_write(0x401EC0U + i * 4U, 0x00000008U);
        nv43_write(0x401EE0U + i * 4U, 0x00080008U);
    }
    uint32_t units = nv43_read(0x1540U) & 0xFFU;
    if (units) {
        unsigned int first = 0;
        while (!(units & (1U << first))) ++first;
        nv43_write(0x405000U, first);
    }
    /* Execute the NV43 hardware ctxprog USER_LOAD to initialize non-MMIO 3D
     * pipeline RAMs and all three vertex shader units. */
    g_nv43.grctx_loaded = nv43_load_grctx(!g_nv43.engine_ready);
    if (!g_nv43.grctx_loaded) {
        nv43_write(0x40032CU, 0x01000000U);
    }
    /* Restore channel-active control, 2D defaults, tiles and VRAM limits
     * after ctxprog load (ctxprog loads 0x80000000 into 0x4008A0/A4 and 0
     * into 0x400220 / 0x400544-548). */
    nv43_write(0x400144U, 0x10010100U);
    nv43_write(0x400220U, NV43_DMA_VRAM_INST);
    nv43_write(0x40053CU, 0U);
    nv43_write(0x400540U, 0U);
    nv43_write(0x400544U, 0x7FFFU);
    nv43_write(0x400548U, 0x7FFFU);
    nv43_write(0x400840U, 0U);
    nv43_write(0x400844U, 0U);
    for (unsigned int i = 0; i < NV43_PFB_TILE_COUNT * 16U; i += 4U) {
        uint32_t tile = nv43_read(NV43_PFB_TILE + i);
        nv43_write(0x400900U + i, tile);
        nv43_write(0x406900U + i, tile);
    }
    for (unsigned int i = 0; i < 8; i += 4) {
        uint32_t cfg = nv43_read(0x100200U + i);
        nv43_write(0x4009F0U + i, cfg);
        nv43_write(0x4069F0U + i, cfg);
        nv43_write(0x4008A0U + i, g_nv43.work_off + NV43_SCRATCH_BYTES - 1U);
    }
    nv43_write(NV43_PGRAPH_FIFO, 1U);

    static const uint32_t fifo[][2] = {
        {0x2140, 0}, {NV43_PFIFO_INTR, 0xFFFFFFFF},
        {NV43_PFIFO_PUSH, 0}, {NV43_PFIFO_PULL, 0}, {NV43_PFIFO_DMA_PUSH, 0},
        {0x2504, 1},  /* channel 0 in DMA mode */
        {0x3204, 1U << 16}, /* NV40 CACHE1_PUSH1.MODE, not NV04 bit 8 */
        {0x3240, 0}, {0x3244, 0}, {0x3210, 0}, {0x3270, 0},
        {0x322C, NV43_DMA_RING_INST},
        {0x3000, 0}, {0x3050, 0},
        {0x2210, 0x03000100}, {0x2214, 0x00000110}, {0x2218, 0x00000112},
        {0x250C, 0x0000FFFF}, {0x3258, 0x0000FFFF},
        {0x2420, 0}, {0x2410, 0}, {0x2508, 0},
        {0x3054, 1}, {0x3230, 0}, {0x3228, 0}, {0x3280, 0},
        {0x3224, 0x000F0078},
    };
    for (unsigned int i = 0; i < sizeof(fifo) / sizeof(fifo[0]); ++i)
        nv43_write(fifo[i][0], fifo[i][1]);
    nv43_write(0x32E0U, g_nv43.grctx_loaded ? NV43_GRCTX_INST : 0U);
    for (unsigned int i = 0; i < NV43_CMD_PAD; ++i) pdv_mmio_write32(g_nv43.ring + i, 0);
    g_nv43.put = NV43_CMD_PAD; /* GET starts at 0 and reads the initialized NOPs. */
    g_nv43.pending = 0;
    (void)pdv_mmio_read32(g_nv43.ring);
    nv43_write(NV43_PFIFO_DMA_PUSH, 1U);
    nv43_write(NV43_PFIFO_PUSH, 1U);
    nv43_write(NV43_PFIFO_PULL, 1U);
    nv43_write(0x3254U, 1U);
    nv43_write(NV43_PFIFO_CACHES, 1U);
}

static int nv43_bind_2d_objects(void) {
    return NV43_SUBMIT(NV43_PACKET(NV43_SUB_SURF, 0, 1U), NV43_HANDLE_SURF,
                       NV43_PACKET(NV43_SUB_CLIP, 0, 1U), NV43_HANDLE_CLIP,
                       NV43_PACKET(NV43_SUB_CLIP, 0x0300U, 2U), 0, 0x7FFF7FFFU,
                       NV43_PACKET(NV43_SUB_GDI, 0, 1U), NV43_HANDLE_GDI,
                       NV43_PACKET(NV43_SUB_GDI, 0x0198U, 1U), NV43_HANDLE_SURF,
                       NV43_PACKET(NV43_SUB_GDI, 0x02FCU, 1U), 3U, /* SRCCOPY */
                       NV43_PACKET(NV43_SUB_BLT, 0, 1U), NV43_HANDLE_BLT,
                       NV43_PACKET(NV43_SUB_BLT, 0x0188U, 1U), NV43_HANDLE_CLIP,
                       NV43_PACKET(NV43_SUB_BLT, 0x019CU, 1U), NV43_HANDLE_SURF,
                       NV43_PACKET(NV43_SUB_BLT, 0x02FCU, 1U), 3U);
}

/* Re-initialize PFIFO + PGRAPH for 2D after a 3D fault so a stalled 3D
 * puller / CACHE1 error never leaves the shared 2D pushbuffer wedged. */
static void nv43_recover_2d_engine(void) {
    if (!g_regs || !g_nv43.engine_ready || g_nv43.faulted ||
        !g_nv43.pramin || !g_nv43.ring || !g_nv43.user) return;
    uint32_t old_off = g_nv43.surface_off;
    uint32_t old_pitch = g_nv43.surface_pitch;
    uint32_t old_fmt = g_nv43.surface_format;
    int old_bpp = g_nv43.mode_bpp;
    nv43_init_engines();
    g_nv43.surface_off = 0xFFFFFFFFU;
    g_nv43.surface_pitch = 0;
    g_nv43.surface_format = 0;
    if (!nv43_bind_2d_objects()) return;
    if (old_bpp && old_pitch) {
        (void)nv43_set_surface(old_off, old_pitch, old_fmt);
        (void)nv43_set_gdi_format(old_bpp);
    }
}

static int nv43_start_2d(void) {
    if (!g_nv43.pramin && g_pci->bar[0].size >= NV43_PRAMIN + NV43_PRAMIN_MAP_SIZE)
        g_nv43.pramin = g_kapi->mmio_map_uc(g_bar0 + NV43_PRAMIN, NV43_PRAMIN_MAP_SIZE);
    if (!g_nv43.grctx && g_pci->bar[0].size >= NV43_GRCTX_BAR0_OFF + NV43_GRCTX_MAP_SIZE)
        g_nv43.grctx = g_kapi->mmio_map_uc(g_bar0 + NV43_GRCTX_BAR0_OFF, NV43_GRCTX_MAP_SIZE);
    if (!g_nv43.user && g_pci->bar[0].size >= NV43_USER + 0x1000U)
        g_nv43.user = g_kapi->mmio_map_uc(g_bar0 + NV43_USER, 0x1000U);
    if (!g_nv43.pramin || !g_nv43.user) return 0;
    nv43_init_engines();
    if (!nv43_bind_2d_objects() ||
        !nv43_selftest(16) || !nv43_selftest(32)) {
        if (!g_nv43.faulted) nv43_2d_fault("off-screen pixel readback failed");
        return 0;
    }
    g_nv43.engine_ready = 1;
    klog_info("[NV43] 2D self-test PASS (RGB565/XRGB8888 fill, raw blt + overlap)");
    return 1;
}

static int nv43_surface_bpp(const pdv_fb_surface_t* surf) {
    if (surf->blue_mask_shift != 0) return 0;
    if (surf->bpp == 16 && surf->red_mask_size == 5 && surf->red_mask_shift == 11 &&
        surf->green_mask_size == 6 && surf->green_mask_shift == 5 &&
        surf->blue_mask_size == 5) return 16;
    if (surf->bpp == 32 && surf->red_mask_size == 8 && surf->red_mask_shift == 16 &&
        surf->green_mask_size == 8 && surf->green_mask_shift == 8 &&
        surf->blue_mask_size == 8) return 32;
    return 0;
}

static void nv43_configure_mode(const pdv_fb_surface_t* surf) {
    if (!g_nv43.eligible) return;
    nv43_lock();
    g_nv43.mode_bpp = 0;
    if (!nv43_prepare_vram(surf)) {
        nv43_unlock();
        return;
    }
    nv43_init_cursor();
    uint64_t off = surf->framebuffer_phys - g_bar1;
    int bpp = nv43_surface_bpp(surf);
    if (bpp && surf->width && surf->width <= 0x7FFFU && surf->height <= 0x7FFFU &&
        !(off & 63U) && !(surf->pitch & 63U) && surf->pitch <= 0xFFFFU &&
        surf->pitch >= surf->width * (uint32_t)(bpp / 8) &&
        nv43_range_is_linear(off, (uint64_t)surf->pitch * surf->height) &&
        !g_nv43.faulted && (g_nv43.engine_ready || nv43_start_2d()) &&
        nv43_set_surface((uint32_t)off, surf->pitch,
                         bpp == 16 ? NV43_SURF_RGB565 : NV43_SURF_XRGB8888) &&
        nv43_set_gdi_format(bpp) && nv43_wait_idle()) {
        g_nv43.mode_bpp = bpp;
    }
    nv43_update_status();
    nv43_unlock();
}

static int nv43_draw_layout_matches(const pdv_fb_surface_t* surf, int w, int h, int bpp) {
    return g_nv43.mode_bpp && bpp == g_nv43.mode_bpp &&
           nv43_surface_bpp(surf) == bpp && (uint32_t)w <= surf->width &&
           (uint32_t)h <= surf->height && surf->pitch == g_nv43.surface_pitch &&
           surf->framebuffer_phys == g_bar1 + g_nv43.surface_off &&
           nv43_scanout_fits(g_nv43.surface_off, (uint64_t)surf->pitch * surf->height,
                             g_nv43.work_off);
}
