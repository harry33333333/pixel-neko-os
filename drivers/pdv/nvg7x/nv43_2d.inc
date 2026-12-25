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

    /* NV43 PGRAPH pipe startup values from X.Org nv. Mirror both tile
     * banks without modifying PFB or the display engine. */
    static const uint32_t graph[][2] = {
        {0x0080, 0xFFFFFFFF}, {0x0080, 0},
        {0x0140, 0}, {0x0100, 0xFFFFFFFF}, {0x0144, 0x10010100},
        {0x0714, 0xFFFFFFFF}, {0x0084, 0x401287C0}, {0x008C, 0x60DE8051},
        {0x0090, 0x00008000}, {0x0610, 0x00BE3C5F},
        {0x0820, 0x83280EFF}, {0x0824, 0x000000A0},
        {0x0828, 0x0072CB77}, {0x082C, 0x00000108},
        {0x0B38, 0x2FFFF800}, {0x0B3C, 0x00006000},
        {0x032C, 0x01000000}, {0x0220, NV43_DMA_VRAM_INST},
        {0x0840, 0}, {0x0844, 0}, {0x0B20, 0}, {0x0B04, 0xFFFFFFFF},
        {0x053C, 0}, {0x0540, 0}, {0x0544, 0x7FFF}, {0x0548, 0x7FFF},
    };
    for (unsigned int i = 0; i < sizeof(graph) / sizeof(graph[0]); ++i)
        nv43_write(0x400000U + graph[i][0], graph[i][1]);

    /* NV43 (chipset 0x43) PGRAPH 3D context defaults (public Nouveau
     * ctxnv40.c values).  Because this driver runs a single channel without
     * a hardware ctxprog, leaving these internal 3D pipeline registers at
     * their post-reset zeroes wedges the NV43 texture/shader/ROP pipe on
     * the first textured 3D draw. */
    static const uint32_t graph_3d[][2] = {
        {0x00A4, 0x00000008}, {0x0314, 0x00000000},
        {0x0514, 0x00040000}, {0x0524, 0x55555555}, {0x0528, 0x55555555},
        {0x052C, 0x55555555}, {0x0530, 0x55555555},
        {0x0568, 0x0000FFFF}, {0x056C, 0x0000FFFF},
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
    nv43_write(0x400710U, (nv43_read(0x400710U) & 0x0007FF00U) | 0x00020100U);
    nv43_write(0x400BC4U, nv43_read(0x400BC4U) | 0x8000U);
    uint32_t units = nv43_read(0x1540U) & 0xFFU;
    if (units) {
        unsigned int first = 0;
        while (!(units & (1U << first))) ++first;
        nv43_write(0x405000U, first);
    }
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
