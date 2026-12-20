/* Host-side regression tests for NV43 software logic.
 *
 * Mock MMIO does not model PGRAPH rendering by itself; the NV40_3D tests
 * below include a tiny transaction-level model of the exact 2D-in-3D command
 * subset the driver emits (object bind, DMA binds, RT setup, vertex streams,
 * VB_VERTEX_BATCH, fp_solid / fp_tex_tint) so that the pushed command stream,
 * the integer IEEE-754 vertex encoding and the off-screen self-test can be
 * verified end to end without hardware.  Pixel correctness on a real NV43
 * GeForce 6600LE is still confirmed at boot by the same self-test. */
#include <assert.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <pdv/ddk.h>

static void test_write32(volatile void* address, uint32_t value);
static void test_write8(volatile void* address, uint8_t value);
static uint8_t test_read8(const volatile void* address);
#define pdv_mmio_write32 test_write32
#define pdv_mmio_write8 test_write8
#define pdv_mmio_read8 test_read8
#include "../drivers/pdv/nvg7x/nvg7x.c"
#undef pdv_mmio_read8
#undef pdv_mmio_write8
#undef pdv_mmio_write32

static uint32_t regs[0x700000U / 4U];
static uint8_t crtc[2][256];
static uint8_t crtc_index[2];
static uint32_t user[0x1000U / 4U];
static uint32_t pramin[NV43_PRAMIN_MAP_SIZE / 4U];
static uint32_t work[NV43_WORK_BYTES / 4U];
static uint32_t pixels[32 * 8];             /* legacy 2D LFB mock (1 KiB) */
static uint8_t vram[3U * 1024U * 1024U];    /* model VRAM for DWM offsets < 3 MiB */
static pdv_fb_surface_t surface;
static pdv_pci_device_t pci;
static uint32_t put_history[8];
static unsigned int nputs, map_count, flush_count, set_surface_count;
static char log_buf[8192];
static size_t log_len;

/* ------------------------------------------------------------------------- */
/* NV40_3D command stream model                                              */
/* ------------------------------------------------------------------------- */
static struct {
    int enabled;
    uint32_t parsed_word;
    int obj_bound;
    unsigned int obj_binds;
    uint32_t dma_notify, dma_tex0, dma_tex1, dma_col0, dma_zeta, dma_vtx0;
    uint32_t fp;
    uint32_t fp_control;
    uint32_t color0_off, color0_pitch, rt_fmt, rt_w, rt_h;
    uint32_t tex_off, tex_fmt, tex_en, tex_swz, tex_size1, tex_filter, tex_npot;
    uint32_t vtxbuf[3], vtxfmt[16];
    uint32_t prim, blend, blend_src, blend_dst;
    uint32_t vp_attrib_en, vp_result_en, vp_start, vp_upload_id, vp_upload_slot;
    uint32_t vp_words[3][4];
    unsigned int draws, tex_draws, blend_draws;
} emu;

static float emu_f32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void emu_method(uint32_t method, const uint32_t* data, uint32_t count) {
    uint32_t v = count ? data[0] : 0U;
    switch (method) {
        case NV43_3D_M_DMA_NOTIFY: emu.dma_notify = v; break;
        case NV43_3D_M_DMA_TEXTURE0: emu.dma_tex0 = v; break;
        case NV43_3D_M_DMA_TEXTURE1: emu.dma_tex1 = v; break;
        case NV43_3D_M_DMA_COLOR0: emu.dma_col0 = v; break;
        case NV43_3D_M_DMA_ZETA: emu.dma_zeta = v; break;
        case NV43_3D_M_DMA_VTXBUF0: emu.dma_vtx0 = v; break;
        case NV43_3D_M_RT_HORIZ: emu.rt_w = v >> 16; break;
        case NV43_3D_M_RT_VERT: emu.rt_h = v >> 16; break;
        case NV43_3D_M_RT_FORMAT: emu.rt_fmt = v; break;
        case NV43_3D_M_COLOR0_PITCH: emu.color0_pitch = v; break;
        case NV43_3D_M_COLOR0_OFFSET: emu.color0_off = v; break;
        case NV43_3D_M_FP_ACTIVE_PROGRAM: emu.fp = v; break;
        case NV43_3D_M_FP_CONTROL: emu.fp_control = v; break;
        case NV43_3D_M_TEX_OFFSET0: emu.tex_off = v; break;
        case NV43_3D_M_TEX_FORMAT0: emu.tex_fmt = v; break;
        case NV43_3D_M_TEX_ENABLE0: emu.tex_en = v; break;
        case NV43_3D_M_TEX_SWIZZLE0: emu.tex_swz = v; break;
        case NV43_3D_M_TEX_FILTER0: emu.tex_filter = v; break;
        case NV43_3D_M_TEX_NPOT_SIZE0: emu.tex_npot = v; break;
        case NV43_3D_M_TEX_SIZE1_0: emu.tex_size1 = v; break;
        case NV43_3D_M_BLEND_FUNC_ENABLE: emu.blend = v; break;
        case NV43_3D_M_BLEND_FUNC_SRC: emu.blend_src = v; break;
        case NV43_3D_M_BLEND_FUNC_DST: emu.blend_dst = v; break;
        case NV43_3D_M_VP_ATTRIB_EN: emu.vp_attrib_en = v; break;
        case NV43_3D_M_VP_RESULT_EN: emu.vp_result_en = v; break;
        case NV43_3D_M_VP_START_FROM_ID: emu.vp_start = v; break;
        case NV43_3D_M_VP_UPLOAD_FROM_ID:
            emu.vp_upload_id = v;
            emu.vp_upload_slot = v;
            break;
        case NV43_3D_M_VERTEX_BEGIN_END: emu.prim = v; break;
        default: break;
    }
    if (method >= NV43_3D_M_VTXBUF0 && method < NV43_3D_M_VTXBUF0 + 12U) {
        emu.vtxbuf[(method - NV43_3D_M_VTXBUF0) / 4U] = v;
    } else if (method >= NV43_3D_M_VTXFMT0 && method < NV43_3D_M_VTXFMT0 + 64U) {
        emu.vtxfmt[(method - NV43_3D_M_VTXFMT0) / 4U] = v;
    }
}

static void emu_draw_quad(void) {
    emu.draws++;
    if (emu.color0_pitch == 0U || emu.rt_w == 0U) return;
    uint32_t stride = (emu.vtxfmt[0] >> 8) & 0xFFU;
    if (stride < 48U || (emu.vtxfmt[0] & 0xFU) != NV43_3D_VTXFMT_V32_FLOAT) return;
    float pos[4][2], uv[4][2], col[4][4];
    for (int v = 0; v < 4; ++v) {
        uint32_t base = emu.vtxbuf[0] + (uint32_t)v * stride;
        uint32_t cb = emu.vtxbuf[1] + (uint32_t)v * stride;
        uint32_t tb = emu.vtxbuf[2] + (uint32_t)v * stride;
        const uint32_t* p = (const uint32_t*)(vram + base);
        const uint32_t* c = (const uint32_t*)(vram + cb);
        const uint32_t* t = (const uint32_t*)(vram + tb);
        pos[v][0] = emu_f32(p[0]);
        pos[v][1] = emu_f32(p[1]);
        for (int k = 0; k < 4; ++k) col[v][k] = emu_f32(c[k]);
        uv[v][0] = emu_f32(t[0]);
        uv[v][1] = emu_f32(t[1]);
    }
    int x0 = (int)(pos[0][0] + 0.5f), y0 = (int)(pos[0][1] + 0.5f);
    int x1 = (int)(pos[1][0] + 0.5f), y1 = (int)(pos[2][1] + 0.5f);
    if (x1 <= x0 || y1 <= y0) return;
    int textured = ((emu.fp & ~3U) == g_nv43_3d.atlas_off + NV43_3D_AT_FP_TEX);
    int tw = 0, th = 0;
    if (textured) {
        int fmt_ok = (emu.tex_fmt & NV43_3D_TEXFMT_RECT) &&
                     (emu.tex_fmt & NV43_3D_TEXFMT_LINEAR) &&
                     (emu.tex_fmt & NV43_3D_TEXFMT_DMA0) &&
                     ((emu.tex_fmt & 0x1F00U) == NV43_3D_TEXFMT_FORMAT_A8R8G8B8);
        if (!fmt_ok || !(emu.tex_en & NV43_3D_TEXEN_ENABLE)) return;
        if ((emu.fp & 3U) != NV43_3D_FP_DMA0) return;
        tw = (int)(emu.tex_npot >> 16);
        th = (int)(emu.tex_npot & 0xFFFFU);
        if (tw <= 0 || th <= 0) return;
        emu.tex_draws++;
    }
    if (emu.blend) emu.blend_draws++;
    uint32_t tpitch = emu.tex_size1 & 0xFFFFFU;
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            if (px < 0 || py < 0 || px >= (int)emu.rt_w || py >= (int)emu.rt_h) continue;
            float r = col[0][0], g = col[0][1], b = col[0][2], a = col[0][3];
            if (textured) {
                float fu = uv[0][0] +
                           ((float)(px - x0) + 0.5f) * (uv[1][0] - uv[0][0]) / (float)(x1 - x0);
                float fv = uv[0][1] +
                           ((float)(py - y0) + 0.5f) * (uv[2][1] - uv[0][1]) / (float)(y1 - y0);
                int tx = (int)fu, ty = (int)fv;
                if (tx < 0) tx = 0;
                if (tx >= tw) tx = tw - 1;
                if (ty < 0) ty = 0;
                if (ty >= th) ty = th - 1;
                const uint32_t* tp = (const uint32_t*)(vram + emu.tex_off +
                                                       (uint32_t)ty * tpitch +
                                                       (uint32_t)tx * 4U);
                uint32_t texel = *tp;
                r *= (float)((texel >> 16) & 0xFFU) / 255.0f;
                g *= (float)((texel >> 8) & 0xFFU) / 255.0f;
                b *= (float)(texel & 0xFFU) / 255.0f;
                a *= (float)((texel >> 24) & 0xFFU) / 255.0f;
            }
            int R = (int)(r * 255.0f + 0.5f);
            int G = (int)(g * 255.0f + 0.5f);
            int B = (int)(b * 255.0f + 0.5f);
            int A = (int)(a * 255.0f + 0.5f);
            if (R < 0) R = 0;
            if (R > 255) R = 255;
            if (G < 0) G = 0;
            if (G > 255) G = 255;
            if (B < 0) B = 0;
            if (B > 255) B = 255;
            if (A < 0) A = 0;
            if (A > 255) A = 255;
            uint32_t* dst = (uint32_t*)(vram + emu.color0_off +
                                        (uint32_t)py * emu.color0_pitch +
                                        (uint32_t)px * 4U);
            if (emu.blend) {
                uint32_t d = *dst;
                uint32_t dr = (d >> 16) & 0xFFU, dg = (d >> 8) & 0xFFU, db = d & 0xFFU;
                uint32_t inv = 255U - (uint32_t)A;
                R = (int)((uint32_t)R * (uint32_t)A + dr * inv + 127U) / 255;
                G = (int)((uint32_t)G * (uint32_t)A + dg * inv + 127U) / 255;
                B = (int)((uint32_t)B * (uint32_t)A + db * inv + 127U) / 255;
            }
            *dst = ((uint32_t)A << 24) | ((uint32_t)R << 16) |
                   ((uint32_t)G << 8) | (uint32_t)B;
        }
    }
}

static void emu_process(uint32_t from, uint32_t to) {
    const uint32_t* ring = (const uint32_t*)(const void*)g_nv43.ring;
    if (!ring || to > NV43_CMD_WORDS) return;
    if (from > to) from = 0U;
    uint32_t i = from;
    while (i < to) {
        uint32_t hdr = ring[i];
        if (hdr == 0x20000000U) break; /* jump packet: wrap marker */
        uint32_t count = (hdr >> 18) & 0x7FFU;
        uint32_t sub = (hdr >> 13) & 7U;
        uint32_t method = hdr & 0x1FFFU;
        if (i + 1U + count > to) break;
        if (sub == NV43_SUB_3D) {
            if (method == 0U && count == 1U) {
                emu.obj_binds++;
                emu.obj_bound = (ring[i + 1U] == NV43_HANDLE_3D);
            } else if (emu.obj_bound) {
                if (method == NV43_3D_M_VP_UPLOAD_INST0 && count >= 4U) {
                    /* The VP instruction window auto-advances one 4-dword
                     * instruction per upload packet. */
                    if (emu.vp_upload_slot < 3U)
                        for (uint32_t k = 0; k < 4U; ++k)
                            emu.vp_words[emu.vp_upload_slot][k] = ring[i + 1U + k];
                    emu.vp_upload_slot++;
                } else {
                    for (uint32_t k = 0; k < count; ++k)
                        emu_method(method + 4U * k, &ring[i + 1U + k], 1U);
                }
                if (method == NV43_3D_M_VB_VERTEX_BATCH &&
                    emu.prim == NV43_3D_BEGIN_END_TRI_STRIP) {
                    emu_draw_quad();
                }
            }
        }
        i += 1U + count;
    }
}

static void test_write32(volatile void* address, uint32_t value) {
    if (address == regs + NV43_PFIFO_INTR / 4U ||
        address == regs + NV43_PGRAPH_INTR / 4U) {
        *(volatile uint32_t*)address &= ~value; /* write to clear */
        return;
    }
    *(volatile uint32_t*)address = value;
    if (address == user + NV43_USER_PUT / 4U) {
        if (nputs < sizeof(put_history) / sizeof(put_history[0])) put_history[nputs] = value;
        nputs++;
        if (emu.enabled) {
            emu_process(emu.parsed_word, value / 4U);
            emu.parsed_word = value / 4U;
        }
        user[NV43_USER_GET / 4U] = value;
    }
}

static void test_write8(volatile void* address, uint8_t value) {
    for (int head = 0; head < 2; ++head) {
        volatile uint8_t* port = (uint8_t*)regs + NV_PCIO_BASE + head * NV_PCIO_HEAD_STRIDE + 0x03D4U;
        if (address == port) {
            crtc_index[head] = value;
            return;
        }
        if (address == port + 1) {
            crtc[head][crtc_index[head]] = value;
            return;
        }
    }
    *(volatile uint8_t*)address = value;
}

static uint8_t test_read8(const volatile void* address) {
    for (int head = 0; head < 2; ++head) {
        const uint8_t* port = (uint8_t*)regs + NV_PCIO_BASE + head * NV_PCIO_HEAD_STRIDE + 0x03D4U;
        if (address == port + 1) return crtc[head][crtc_index[head]];
    }
    return *(const volatile uint8_t*)address;
}

static volatile void* test_map(uint64_t phys, size_t bytes) {
    map_count++;
    if (phys == g_bar0 + NV43_PRAMIN && bytes == sizeof(pramin)) return pramin;
    if (phys == g_bar0 + NV43_USER && bytes == sizeof(user)) return user;
    uint64_t usable = (uint64_t)g_nv43.vram_bytes - NV43_RAMIN_RESERVE;
    if (usable > pci.bar[1].size) usable = pci.bar[1].size;
    if (phys == g_bar1 + (usable & ~0xFFFULL) - sizeof(work) && bytes == sizeof(work))
        return work;
    return NULL;
}

static volatile void* test_map_wc(uint64_t phys, size_t bytes) {
    uint64_t off = phys >= g_bar1 ? phys - g_bar1 : 0;
    if (off == 0) return pixels; /* legacy 2D LFB mock (offset 0 window) */
    if (off + bytes <= sizeof(vram)) return vram + off;
    return NULL;
}
static void test_sleep_ms(int ms) { (void)ms; }
static void test_set_surface(const pdv_fb_surface_t* surf, unsigned char* new_lfb) {
    (void)new_lfb;
    surface = *surf;
    set_surface_count++;
}
static int test_get_timing_ex(int w, int h, int refresh_hz, pdv_display_timing_t* out) {
    (void)refresh_hz;
    if (w == 1280 && h == 1024) {
        *out = (pdv_display_timing_t){
            .h_display = 1280, .h_total = 1688, .h_sync_start = 1328, .h_sync_end = 1440,
            .v_display = 1024, .v_total = 1066, .v_sync_start = 1025, .v_sync_end = 1028,
            .pixel_clock_khz = 108000, .refresh_hz = 60,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    if (w == 1280 && h == 720) {
        *out = (pdv_display_timing_t){
            .h_display = 1280, .h_total = 1650, .h_sync_start = 1390, .h_sync_end = 1430,
            .v_display = 720, .v_total = 750, .v_sync_start = 725, .v_sync_end = 730,
            .pixel_clock_khz = 74250, .refresh_hz = 60,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    return 0;
}
static void test_flush(void) { flush_count++; }
static void test_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(log_buf + log_len, sizeof(log_buf) - log_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        log_len += (size_t)n;
        if (log_len >= sizeof(log_buf)) log_len = sizeof(log_buf) - 1U;
    }
}
static unsigned char* test_get_lfb(void) { return (unsigned char*)pixels; }
static void test_get_surface(pdv_fb_surface_t* out) { *out = surface; }
static void test_get_mode(int* w, int* h, int* bpp) {
    *w = (int)surface.width;
    *h = (int)surface.height;
    *bpp = (int)surface.bpp;
}

static const pdv_kernel_api_t api = {
    .mmio_map_uc = test_map,
    .mmio_map_wc = test_map_wc,
    .sleep_ms = test_sleep_ms,
    .log_printf = test_log,
    .fb_flush = test_flush,
    .fb_get_lfb = test_get_lfb,
    .fb_get_surface = test_get_surface,
    .fb_set_surface = test_set_surface,
    .fb_get_desktop_mode = test_get_mode,
    .display_get_mode_timing_ex = test_get_timing_ex,
};

static void setup(void) {
    memset(regs, 0, sizeof(regs));
    memset(crtc, 0, sizeof(crtc));
    memset(crtc_index, 0, sizeof(crtc_index));
    memset(user, 0, sizeof(user));
    memset(pramin, 0, sizeof(pramin));
    memset(work, 0, sizeof(work));
    memset(pixels, 0, sizeof(pixels));
    memset(vram, 0, sizeof(vram));
    memset(&emu, 0, sizeof(emu));
    log_len = 0;
    log_buf[0] = 0;
    g_nv43 = (nv43_state_t){0};
    g_nv43_3d = (nv43_3d_state_t){0};
    g_nv43.eligible = 1;
    g_nv43.vram_bytes = 128U << 20;
    g_head = g_nv43_digital = g_nv43_tv = 0;
    g_nv43_pll_single_stage = 0;
    g_nv43_pll_stage2 = NV43_PLL_STAGE2_X4;
    g_nv_mode_count = 0;
    g_has_boot_vpll = 0;
    g_crystal_khz = 27000U;
    g_vpll_ref_khz = 108000U;
    g_max_pclk_khz = 165000U;
    g_vram_size = 128U << 20;
    g_active = 1;
    g_regs = (volatile unsigned char*)regs;
    g_kapi = &api;
    g_bar0 = 0xD0000000U;
    g_bar1 = 0xE0000000U;
    g_bar1_size = 128U << 20;
    pci.bar[0].size = 16U << 20;
    pci.bar[1].size = 64U << 20; /* BAR1 can be smaller than physical VRAM. */
    g_pci = &pci;
    surface = (pdv_fb_surface_t){
        .framebuffer_phys = g_bar1, .width = 32, .height = 8, .pitch = 128, .bpp = 32,
        .red_mask_size = 8, .red_mask_shift = 16, .green_mask_size = 8,
        .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0,
    };
    g_cur_h = (int)surface.height;
    g_cur_pitch = (int)surface.pitch;
    nputs = map_count = flush_count = set_surface_count = 0;
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = NV43_PFIFO_CACHE_EMPTY;
}

/* ------------------------------------------------------------------------- */
/* Legacy 2D / modeset tests (unchanged behaviour)                           */
/* ------------------------------------------------------------------------- */
static void test_mapping_and_cursor(void) {
    setup();
    g_nv43.eligible = 0;
    nv43_configure_mode(&surface);
    assert(map_count == 0 && !nvidia_g7x_is_2d_active() && !nvidia_g7x_has_hw_cursor());
    g_nv43.eligible = 1;

    uint32_t end = (uint32_t)pci.bar[1].size - NV43_WORK_BYTES;
    const uint32_t fb_bytes = surface.pitch * surface.height;
    surface.bpp = 24;
    surface.framebuffer_phys = g_bar1 + end - fb_bytes + 1;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* One byte into the work area is not allowed. */
    surface.framebuffer_phys--;
    regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] = end;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* Hardware scanout also must not overlap. */
    regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] = 0;
    regs[NV43_PFB_TILE / 4U] = (end & 0xFFFF0000U) | 1U;
    regs[NV43_PFB_TILE / 4U + 1] = 0x03FF0000U;
    nv43_configure_mode(&surface);
    assert(map_count == 0); /* Work area intersects a tiled region. */
    regs[NV43_PFB_TILE / 4U] = 0;
    nv43_configure_mode(&surface);
    assert(map_count == 1 && g_nv43.work_off == end);
    assert(nvidia_g7x_has_hw_cursor() && !nvidia_g7x_is_2d_active());
    assert(g_nv43.cursor[0] == 0xFF000000U && g_nv43.cursor[2 * 64 + 1] == 0xFFFFFFFFU);
    assert(g_nv43.cursor[64 * 64 - 1] == 0);
    assert(nvidia_g7x_set_cursor(9, 13, 1));
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x000D0009U);
    assert(nvidia_g7x_flip_scanout(end - fb_bytes));
    assert(!nvidia_g7x_flip_scanout(end - fb_bytes + 1));
}

static void test_ring(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.put = NV43_CMD_WORDS - 3U;
    g_nv43.pending = 1;
    user[NV43_USER_GET / 4U] = g_nv43.put * 4;
    assert(nv43_emit_fill(1, 2, 3, 4, 0x00AA3300U));
    assert(g_nv43.ring[NV43_CMD_WORDS - 3] == 0x20000000U);
    assert(nputs == 2 && flush_count == 2 && put_history[0] == 32 && put_history[1] == 48);
    assert(g_nv43.ring[8] == 0x000CC3FCU && g_nv43.ring[9] == 0x00AA3300U);
    assert(g_nv43.ring[10] == 0x00010002U && g_nv43.ring[11] == 0x00030004U);
    assert(nv43_wait_idle());

    /* GET can reach PUT while the cache is still nonempty: do not return
     * success or leave active PGRAPH behind when that state times out. */
    assert(nv43_emit_blt(1, 2, 3, 4, 5, 6));
    regs[NV43_PMC_ENABLE / 4U] = (1U << 24) | NV43_2D_ENGINES;
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = 0;
    assert(!nv43_wait_idle());
    assert(g_nv43.faulted && !g_nv43.pending);
    assert(regs[NV43_PMC_ENABLE / 4U] == (1U << 24));
    assert(!nv43_emit_blt(1, 2, 3, 4, 5, 6));
}

static void test_mode_rebind(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1; /* Emulate an engine that passed the VRAM test. */
    nv43_configure_mode(&surface);
    assert(nvidia_g7x_is_2d_active() && g_nv43.surface_format == NV43_SURF_XRGB8888);
    nvidia_g7x_screen_blt(0, 0, 2, 0, 5, 1);
    assert(g_nv43.pending && g_nv43.surface_format == NV43_SURF_ARGB8888);
    nvidia_g7x_sync();
    assert(!g_nv43.pending);
    assert(nvidia_g7x_set_cursor(3, 4, 1));

    surface.bpp = 24;
    nv43_configure_mode(&surface);
    assert(!nvidia_g7x_is_2d_active() && g_nv43.cursor_visible);
    surface.bpp = 16;
    surface.pitch = 64;
    surface.red_mask_size = surface.blue_mask_size = 5;
    surface.red_mask_shift = 11;
    surface.green_mask_size = 6;
    surface.green_mask_shift = 5;
    nv43_configure_mode(&surface);
    assert(nvidia_g7x_is_2d_active() && g_nv43.surface_format == NV43_SURF_RGB565);
    assert(g_nv43.surface_pitch == 64 && g_nv43.cursor_visible && map_count == 1);
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x00040003U);
}

static void test_failed_readback_and_cpu_fallback(void) {
    setup();
    nv43_configure_mode(&surface); /* GET advances, but no pixels change. */
    assert(g_nv43.faulted && !nvidia_g7x_is_2d_active() && nvidia_g7x_has_hw_cursor());
    for (unsigned int i = 0; i < sizeof(pixels) / sizeof(pixels[0]); ++i) assert(pixels[i] == 0);
    unsigned int before = nputs;
    nv43_configure_mode(&surface);
    assert(nputs == before); /* A modeset must not retry a faulted engine. */

    for (unsigned int i = 0; i < 32; ++i) pixels[i] = i | 0xFE000000U;
    nvidia_g7x_screen_blt(0, 0, 3, 0, 12, 1);
    for (unsigned int i = 0; i < 12; ++i) assert(pixels[3 + i] == (i | 0xFE000000U));
    nvidia_g7x_fill_rect(INT_MIN, 0, INT_MAX, 1, 0);
    assert(pixels[0] == 0xFE000000U);
    nvidia_g7x_fill_rect(-1, 0, 3, 1, 0x12345678U);
    assert(pixels[0] == 0x12345678U && pixels[1] == 0x12345678U && pixels[2] == 0xFE000002U);
}

static void test_nv43_modeset(void) {
    setup();
    int single = 0;
    uint32_t stage2 = 0;
    assert(nv43_clock_reference(27000U, 0U, NV43_PLL_STAGE2_X4, 0, &single, &stage2) == 108000U);
    assert(!single && stage2 == NV43_PLL_STAGE2_X4);
    assert(nv43_clock_reference(27000U, 1U << 8, NV43_PLL_STAGE2_X4, 0, &single, &stage2) == 27000U);
    assert(single);
    assert(nv43_clock_reference(27000U, 0U, 0x00000401U, 0, &single, &stage2) == 27000U);
    assert(single);

    g_nv43_digital = 1;
    ((uint8_t*)regs)[NV_PVIO_BASE + 0x03CCU] = 0x2BU;
    regs[(NV_PRAMDAC_BASE + NV43_FP_DEBUG1) / 4U] = 0x10001000U;
    regs[(NV_PRAMDAC_BASE + NV43_FP_TG_CONTROL) / 4U] = 0x00000000U;

    assert(nvidia_g7x_set_mode_ex(1280, 1024, 32, 60, NULL));
    assert(set_surface_count == 1 && surface.width == 1280 && surface.height == 1024);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ) / 4U] == 1279U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ + 4U) / 4U] == 1687U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT) / 4U] == 1023U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT + 4U) / 4U] == 1065U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_DEBUG1) / 4U] == 0U);
    assert((regs[(NV_PRAMDAC_BASE + NV43_FP_TG_CONTROL) / 4U] &
            (NV43_FP_MODE_MASK | NV43_FP_DISPEN_MASK | NV43_FP_POLARITY_MASK)) ==
           (NV43_FP_MODE_CENTER | NV43_FP_DISPEN_POS | (1U << 4) | 1U));
    assert((regs[(NV_PCRTC_BASE + NV_CRTC_CONFIG_REG) / 4U] & NV_CRTC_CONFIG_MMIO_START) != 0U);

    assert(nvidia_g7x_set_mode_ex(1280, 720, 32, 60, NULL));
    assert(set_surface_count == 2 && surface.width == 1280 && surface.height == 720);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ) / 4U] == 1279U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_HORIZ + 4U) / 4U] == 1649U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT) / 4U] == 719U);
    assert(regs[(NV_PRAMDAC_BASE + NV43_FP_VERT + 4U) / 4U] == 749U);
}

/* ------------------------------------------------------------------------- */
/* Phase 5: integer IEEE-754 helpers                                          */
/* ------------------------------------------------------------------------- */
static float f32_from_bits(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void test_f32_helpers(void) {
    assert(nv43_f32_from_i32(0) == 0x00000000U);
    assert(nv43_f32_from_i32(1) == 0x3F800000U);
    assert(nv43_f32_from_i32(-1) == 0xBF800000U);
    assert(nv43_f32_from_i32(2) == 0x40000000U);
    assert(nv43_f32_from_i32(INT32_MIN) == 0xCF000000U);
    assert(nv43_f32_from_i32(INT32_MAX) == 0x4F000000U); /* rounds up to 2^31 */
    /* Exhaustive-ish sweep of i32 against the host's own int -> float. */
    for (int32_t v = -70000; v <= 70000; v += 7) {
        float f = (float)v;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_i32(v) == want);
    }
    static const int32_t edge[] = {INT32_MIN, INT32_MIN + 1, -16777217, -16777216, -16777215,
                                   -65537, -65536, 65535, 65536, 16777215, 16777216,
                                   16777217, INT32_MAX - 1, INT32_MAX};
    for (unsigned int i = 0; i < sizeof(edge) / sizeof(edge[0]); ++i) {
        float f = (float)edge[i];
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_i32(edge[i]) == want);
    }
    /* Q16.16 -> float, exact power-of-two scaling of the integer input. */
    assert(nv43_f32_from_q16(0) == 0x00000000U);
    assert(nv43_f32_from_q16(1 << 16) == 0x3F800000U);
    assert(nv43_f32_from_q16(1 << 15) == 0x3F000000U);
    assert(nv43_f32_from_q16(-(1 << 16)) == 0xBF800000U);
    for (int32_t q = -200000; q <= 200000; q += 13) {
        double d = (double)q / 65536.0;
        float f = (float)d;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_q16(q) == want);
    }
    /* 8-bit UNORM -> float matches IEC 60559 single precision c/255 exactly. */
    for (int c = 0; c < 256; ++c) {
        float f = (float)c / 255.0f;
        uint32_t want;
        memcpy(&want, &f, 4);
        assert(nv43_f32_from_u8_norm((uint8_t)c) == want);
        assert(f32_from_bits(want) >= 0.0f && f32_from_bits(want) <= 1.0f);
    }
}

/* ------------------------------------------------------------------------- */
/* Phase 5: VRAM layout + surface heap                                        */
/* ------------------------------------------------------------------------- */
static void test_3d_layout_and_heap(void) {
    setup();
    assert(nv43_prepare_vram(&surface));
    g_nv43.pramin = pramin;
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1;
    g_nv43.mode_bpp = 32;
    g_nv43.surface_off = 0;
    g_nv43.surface_pitch = 512;
    g_nv43.surface_format = NV43_SURF_XRGB8888;
    g_nv43.cursor_ready = 1;
    g_nv43.put = NV43_CMD_PAD;
    nv43_init_objects();

    surface.width = 128;
    surface.height = 64;
    surface.pitch = 512;
    surface.framebuffer_phys = g_bar1; /* LFB at VRAM offset 0 */

    /* Before configure: no layout, no surface can be created. */
    assert(nv43_3d_surf_create(8, 8, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(g_nv43_3d.atlas_off == 0);

    /* A mode whose LFB is not at offset 0 must not enable the 3D backend. */
    surface.framebuffer_phys = g_bar1 + 0x1000U;
    nv43_3d_configure(&surface);
    assert(!g_nv43_3d.layout_ready && !g_nv43_3d.active && !g_nv43_3d.faulted);
    assert(nv43_3d_get_caps() == 0U && nv43_3d_get_ops() != NULL);
    surface.framebuffer_phys = g_bar1;

    /* Non 32bpp / too small modes are declined without faulting. */
    surface.bpp = 16;
    nv43_3d_configure(&surface);
    assert(!g_nv43_3d.layout_ready && !g_nv43_3d.faulted);
    surface.bpp = 32;

    /* Pure layout check (no self-test): partition is 64B aligned in order. */
    uint32_t limit = g_nv43.work_off;
    assert(nv43_3d_layout(128, 64, 512, limit));
    assert(g_nv43_3d.front_off == 0U);
    assert(g_nv43_3d.back_off == 512U * 64U);
    assert(g_nv43_3d.blur_a_off == g_nv43_3d.back_off + 512U * 64U);
    assert(g_nv43_3d.blur_bytes == (64U * 32U * 4U));
    assert(g_nv43_3d.blur_b_off == g_nv43_3d.blur_a_off + g_nv43_3d.blur_bytes);
    assert(g_nv43_3d.atlas_off == g_nv43_3d.blur_b_off + g_nv43_3d.blur_bytes);
    assert(g_nv43_3d.heap_start == g_nv43_3d.atlas_off + NV43_3D_ATLAS_BYTES);
    assert(g_nv43_3d.heap_end == limit);
    assert((g_nv43_3d.atlas_off & 63U) == 0U && (g_nv43_3d.heap_start & 63U) == 0U);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].size == limit - g_nv43_3d.heap_start);

    /* Allocate / free / coalesce / reject out-of-range requests. */
    pdv_gpu_surf_t a = nv43_3d_surf_create(64, 32, PDV_DWM_FMT_ARGB8888);
    pdv_gpu_surf_t b = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_XRGB8888);
    pdv_gpu_surf_t c = nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(a && b && c && a != b && b != c);
    nv43_3d_surf_t* se = &g_nv43_3d.surf[a - 1U];
    assert(se->off == g_nv43_3d.heap_start && se->pitch == 256 && se->size == 256U * 32U);
    assert((se->off & 63U) == 0U && se->off + se->size <= limit);
    assert(g_nv43_3d.surf[b - 1U].off == se->off + se->size);
    assert(g_nv43_3d.surf[c - 1U].off == g_nv43_3d.surf[b - 1U].off + 128U * 32U);
    assert(g_nv43_3d.block_count == 4); /* a, b, c allocated + 1 tail free block */
    /* Handle validation. */
    assert(nv43_3d_surf_create(0, 4, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(4, 0, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(4, 4, 7U) == 0U);
    assert(nv43_3d_surf_create(99999, 4, PDV_DWM_FMT_XRGB8888) == 0U);
    assert(nv43_3d_surf_create(8192, 8192, PDV_DWM_FMT_XRGB8888) == 0U); /* > 64 MiB */
    /* Free middle then neighbours: handle reuse + coalescing. */
    uint32_t b_off = g_nv43_3d.surf[b - 1U].off;
    assert(nv43_3d_surf_upload_rect(c, -1, 0, vram, 16 * 4, 4, 4) == 0);
    assert(nv43_3d_surf_upload_rect(c, 0, 0, vram, 16 * 4, 17, 1) == 0);
    assert(nv43_3d_surf_upload_rect(c, 0, 0, vram, 16 * 4, 4, 4) == 1);
    nv43_3d_surf_destroy(b);
    assert(g_nv43_3d.surf[b - 1U].used == 0);
    /* Allocate a block that must reuse b's freed hole. */
    pdv_gpu_surf_t d = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_XRGB8888);
    assert(d == b && g_nv43_3d.surf[d - 1U].off == b_off);
    /* Free everything in an order that exercises both merge directions. */
    nv43_3d_surf_destroy(a);
    nv43_3d_surf_destroy(c);
    assert(g_nv43_3d.block_count >= 2);
    nv43_3d_surf_destroy(d);
    assert(g_nv43_3d.block_count == 1);
    assert(g_nv43_3d.block[0].off == g_nv43_3d.heap_start);
    assert(g_nv43_3d.block[0].size == limit - g_nv43_3d.heap_start);
    assert(g_nv43_3d.block[0].used == 0);

    /* All 64 handles, then the 65th must fail; out-of-range handle ignored. */
    pdv_gpu_surf_t h[64];
    for (int i = 0; i < 64; ++i) {
        h[i] = nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
        assert(h[i] == (pdv_gpu_surf_t)(i + 1));
    }
    assert(nv43_3d_surf_create(16, 16, PDV_DWM_FMT_ARGB8888) == 0U);
    nv43_3d_surf_destroy(0U);
    nv43_3d_surf_destroy(65U);
    assert(g_nv43_3d.surf[0].used == 1);
    for (int i = 0; i < 64; ++i) nv43_3d_surf_destroy(h[i]);
    assert(g_nv43_3d.block_count == 1);

    /* The block list always stays contiguous inside [heap_start, limit). */
    assert(g_nv43_3d.block[0].off + g_nv43_3d.block[0].size == limit);

    /* Mode change drops every handle and rebuilds the pool. */
    pdv_gpu_surf_t keep = nv43_3d_surf_create(32, 32, PDV_DWM_FMT_ARGB8888);
    assert(keep != 0U);
    assert(nv43_3d_layout(160, 80, 640, limit));
    for (int i = 0; i < NV43_3D_SURF_MAX; ++i) assert(g_nv43_3d.surf[i].used == 0);
    assert(g_nv43_3d.mode_w == 160 && g_nv43_3d.mode_h == 80);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
}

/* ------------------------------------------------------------------------- */
/* Phase 5: NV40_3D registration, command stream, self-test, present          */
/* ------------------------------------------------------------------------- */
static void setup_3d(int with_gpu) {
    setup();
    emu.enabled = with_gpu;
    surface = (pdv_fb_surface_t){
        .framebuffer_phys = g_bar1, .width = 128, .height = 64, .pitch = 512, .bpp = 32,
        .red_mask_size = 8, .red_mask_shift = 16, .green_mask_size = 8,
        .green_mask_shift = 8, .blue_mask_size = 8, .blue_mask_shift = 0,
    };
    g_cur_w = 128;
    g_cur_h = 64;
    g_cur_pitch = 512;
    assert(nv43_prepare_vram(&surface));
    g_nv43.pramin = pramin;
    g_nv43.user = (volatile uint8_t*)user;
    g_nv43.engine_ready = 1;
    g_nv43.mode_bpp = 32;
    g_nv43.surface_off = 0;
    g_nv43.surface_pitch = 512;
    g_nv43.surface_format = NV43_SURF_XRGB8888;
    g_nv43.cursor_ready = 1;
    for (unsigned int i = 0; i < NV43_CMD_PAD; ++i) g_nv43.ring[i] = 0;
    g_nv43.put = NV43_CMD_PAD;
    nv43_init_objects();
}

static void test_3d_object_and_selftest(void) {
    setup_3d(1);
    g_nv43_3d.flags = 0;
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && g_nv43_3d.selftest_done && !g_nv43_3d.faulted);
    assert(strstr(log_buf, "[NV43] 3D DWM self-test PASS") != NULL);
    assert(strstr(g_status, "3D DWM") != NULL);
    assert(nv43_3d_get_ops() != NULL);
    /* The DDK display driver exposes the DWM ops through get_dwm_ops(). */
    assert(g_nvg7x_drv.get_dwm_ops == nvidia_g7x_get_dwm_ops);
    assert(g_nvg7x_drv.get_dwm_ops() == nv43_3d_get_ops());
    g_nv43.eligible = 0;
    assert(nv43_3d_get_ops() == NULL); /* G7x / Pascal have no NV40_3D path */
    g_nv43.eligible = 1;
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_PAGEFLIP));
    assert(ops->has_faulted() == 0);
    assert(ops->surf_create && ops->surf_destroy && ops->surf_upload_rect &&
           ops->frame_begin && ops->draw_quad_solid && ops->draw_quad_tex &&
           ops->draw_crystal_glass && ops->frame_present);

    /* NV40_3D object registration: RAMHT entry + PRAMIN instance words. */
    uint32_t h = NV43_HANDLE_3D;
    uint32_t hash = (h ^ (h >> 9) ^ (h >> 18) ^ (h >> 27)) & 0x1FFU;
    assert(pramin[hash * 2U] == NV43_HANDLE_3D);
    assert(pramin[hash * 2U + 1U] == (0x00100000U | NV43_3D_INST));
    uint32_t base = (NV43_3D_INST - 0x1000U) * 4U;
    assert(pramin[base + 0U] == 0x02084097U);
    assert(pramin[base + 1U] == 0U);
    assert(pramin[base + 2U] == NV43_DMA_VRAM_INST);
    assert(pramin[base + 3U] == NV43_DMA_VRAM_INST);
    assert(pramin[base + 4U] == 0U && pramin[base + 5U] == 0U);
    /* The 2D objects must be untouched by the 3D registration. */
    uint32_t h2d = NV43_HANDLE_SURF;
    uint32_t hash2d = (h2d ^ (h2d >> 9) ^ (h2d >> 18) ^ (h2d >> 27)) & 0x1FFU;
    assert(pramin[hash2d * 2U] == NV43_HANDLE_SURF);

    /* Command stream: object bound on subchannel 7, all DMA slots on VRAM. */
    assert(emu.obj_bound && emu.obj_binds >= 1);
    assert(emu.dma_notify == NV43_DMA_VRAM_INST);
    assert(emu.dma_tex0 == NV43_DMA_VRAM_INST);
    assert(emu.dma_tex1 == NV43_DMA_VRAM_INST);
    assert(emu.dma_col0 == NV43_DMA_VRAM_INST);
    assert(emu.dma_zeta == NV43_DMA_VRAM_INST);
    assert(emu.dma_vtx0 == NV43_DMA_VRAM_INST);
    /* Pass-through vertex program + attribute/result enables. */
    assert(emu.vp_words[0][0] == 0x401F9C6CU);
    assert(emu.vp_words[0][3] == (0x6041FF80U | (0U << 2)));
    assert(emu.vp_words[1][3] == (0x6041FF80U | (1U << 2)));
    assert(emu.vp_words[2][3] == (0x6041FF80U | (7U << 2) | 1U));
    assert(emu.vp_attrib_en == 0x7U);
    assert(emu.vp_result_en == (NV43_3D_VP_RESULT_COL0 | NV43_3D_VP_RESULT_TEX0));
    assert(emu.vp_start == 0U && emu.vp_upload_id == 0U);
    assert(emu.vtxfmt[0] == NV43_3D_VTXFMT_F32X4 &&
           emu.vtxfmt[1] == NV43_3D_VTXFMT_F32X4 &&
           emu.vtxfmt[2] == NV43_3D_VTXFMT_F32X4);
    assert(NV43_3D_VTXFMT_F32X4 == 0x3042U);
    /* The self-test really issued a solid fill and a textured quad. */
    assert(emu.draws >= 2 && emu.tex_draws >= 1);
    /* The self-test RT was ARGB8888 + linear and reported no faults. */
    assert((emu.rt_fmt & 0x1FU) == NV43_3D_RT_FMT_COLOR_A8R8G8B8);
    assert(emu.rt_fmt & NV43_3D_RT_FMT_TYPE_LINEAR);
    assert(emu.fp_control == NV43_3D_FP_CONTROL_VAL);
    assert(nv43_3d_get_caps() & PDV_GFX_CAP_DWM_COMPOSITE);

    /* Blur capability stays a Phase 6 hook: not advertised yet. */
    assert((nv43_3d_get_caps() & PDV_GFX_CAP_DWM_BLUR) == 0U);
    g_nv43_3d.blur_ready = 1;
    assert((nv43_3d_get_caps() & PDV_GFX_CAP_DWM_BLUR) != 0U);
    g_nv43_3d.blur_ready = 0;

    /* No surfaces leaked by the self-test: heap is one free block again. */
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
}

static void test_3d_compose_and_present(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    uint32_t back = g_nv43_3d.back_off;
    assert(back == 512U * 64U);

    /* Window surface + upload + textured draw + glass placeholder + present. */
    pdv_gpu_surf_t win = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(win != 0U);
    uint32_t src[16 * 4];
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 16; ++x)
            src[y * 16 + x] = 0xFF000000U | ((uint32_t)(x * 16) << 16) |
                              ((uint32_t)(y * 48) << 8) | 0x40U;
    assert(ops->surf_upload_rect(win, 0, 0, src, 16 * 4, 16, 4) == 1);
    assert(ops->surf_upload_rect(win, 30, 0, src, 16 * 4, 4, 4) == 0); /* OOB */

    assert(ops->frame_begin() == 1);
    assert(ops->frame_begin() == 0); /* a frame is already open */
    ops->draw_quad_solid(0, 0, 128, 64, 0xFF102030U);
    ops->draw_quad_tex(win, 0, 0, 16, 4, 4, 4, 16, 4, 0xFFFFFFFFU, PDV_DWM_FLAG_BILINEAR);
    ops->draw_quad_solid(100, 0, 20, 10, 0x80112233U); /* half transparent -> blend */
    ops->draw_crystal_glass(40, 20, 32, 16, 5, 0x66F4EEF8U, 6, 0x80);
    (void)ops->draw_quad_tex(0U, 0, 0, 1, 1, 0, 0, 1, 1, 0xFFFFFFFFU, 0); /* invalid h: ignore */
    unsigned int pending_draws = emu.draws;
    assert(pending_draws >= 5);
    assert(ops->frame_present(0) == 1);
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == back);
    assert(g_nv43_3d.front_off == back && g_nv43_3d.back_off == 0U);
    assert(emu.blend_draws >= 1);
    assert(emu.tex_draws >= 2);
    /* Verify composed pixels in the presented buffer (format X8R8G8B8). */
    const uint32_t* fb = (const uint32_t*)(vram + back);
    assert((fb[0] & 0x00FFFFFFU) == 0x00102030U);
    /* Textured quad at (4,4): source pixel (x,y) maps to texel (x,y). */
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 16; ++x) {
            uint32_t got = fb[(4 + y) * 128 + (4 + x)] & 0x00FFFFFFU;
            uint32_t want = src[y * 16 + x] & 0x00FFFFFFU;
            assert(got == want);
        }
    }
    /* Nothing was drawn outside the combined quad area. */
    assert((fb[63 * 128 + 127] & 0x00FFFFFFU) == 0x00102030U);

    /* Second frame renders into the other buffer and flips back to offset 0. */
    assert(ops->frame_begin() == 1);
    assert(g_nv43_3d.rt_off == 0U);
    ops->draw_quad_solid(0, 0, 8, 8, 0xFF00FF00U);
    assert(ops->frame_present(0) == 1);
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
    assert(((const uint32_t*)vram)[0] == 0xFF00FF00U);
    assert(g_nv43_3d.front_off == 0U && g_nv43_3d.back_off == back);

    /* Clipping: a quad starting off-screen is clipped proportionally. */
    uint32_t clip_buf = g_nv43_3d.back_off;
    uint32_t stale = ((const uint32_t*)(vram + clip_buf))[2 * 128 + 0];
    assert(stale == 0xFF102030U); /* still holds the first frame's solid fill */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_tex(win, 0, 0, 16, 4, -8, -2, 16, 4, 0xFFFFFFFFU, 0);
    assert(ops->frame_present(0) == 1);
    assert(g_nv43_3d.front_off == clip_buf);
    const uint32_t* fb2 = (const uint32_t*)(vram + g_nv43_3d.front_off);
    /* dest (-8,-2,16,4) clips to (0,0,8,2) and source (0,0,16,4) clips to
     * (8,2,8,2): pixel (0,0) samples texel (8,2), pixel (7,1) texel (15,3). */
    assert(fb2[0] == (0xFF000000U | (128U << 16) | (96U << 8) | 0x40U));
    assert(fb2[1 * 128 + 7] == (0xFF000000U | (240U << 16) | (144U << 8) | 0x40U));
    assert(fb2[2 * 128 + 0] == stale); /* nothing drawn below the clipped height */

    /* Draws are ignored when no frame is open; fault-free. */
    ops->draw_quad_solid(0, 0, 4, 4, 0xFF000000U);
    assert(!g_nv43_3d.faulted);
    ops->surf_destroy(win);
    assert(g_nv43_3d.surf[win - 1U].used == 0);
    /* Mode switch rebuilds the pool and clears stale handles. */
    pdv_gpu_surf_t keep = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    assert(keep != 0U);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && g_nv43_3d.surf[keep - 1U].used == 0);
    assert(g_nv43_3d.block_count == 1 && g_nv43_3d.block[0].used == 0);
}

/* Self-test failure path: the GPU does not render (no emulator), so the CPU
 * readback mismatches and the 3D backend must fault while 2D stays alive. */
static void test_3d_selftest_failure(void) {
    setup_3d(0);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted);
    assert(!g_nv43_3d.active && !g_nv43_3d.selftest_done);
    assert(nv43_3d_get_caps() == 0U);
    assert(nv43_3d_get_ops()->has_faulted() == 1);
    assert(nv43_3d_get_ops()->frame_begin() == 0);
    assert(nv43_3d_surf_create(8, 8, PDV_DWM_FMT_ARGB8888) == 0U);
    assert(strstr(log_buf, "3D DWM self-test FAIL") != NULL);
    assert(strstr(log_buf, "[NV43] 3D DWM self-test PASS") == NULL);
    /* 2D engine, scanout and cursor are untouched. */
    assert(!g_nv43.faulted && g_nv43.engine_ready && nvidia_g7x_is_2d_active());
    assert(nvidia_g7x_has_hw_cursor());
    /* A later modeset must not retry the faulted 3D engine. */
    unsigned int before = emu.obj_binds;
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted && emu.obj_binds == before);
}

/* Fault injection: a PGRAPH/FIFO stall during frame_present must clear the
 * DWM capabilities, restore the scanout to Front FB 0x00000000 and leave the
 * 2D fill path fully operational. */
static void test_3d_timeout_fault_isolation(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.active && !g_nv43_3d.faulted);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 16, 16, 0xFF223344U);
    assert(ops->frame_present(0) == 1);
    uint32_t presented = regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U];
    assert(presented == g_nv43_3d.front_off && presented != 0U);

    /* Inject a stalled engine: cache never drains -> idle timeout. */
    assert(ops->frame_begin() == 1);
    ops->draw_quad_solid(0, 0, 16, 16, 0xFF445566U);
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = 0U;
    assert(ops->frame_present(1) == 0);
    assert(ops->has_faulted() == 1);
    assert(ops->get_caps() == 0U);
    assert(!g_nv43_3d.active && !g_nv43_3d.layout_ready);
    /* Scanout restored to the DWM Front FB at VRAM offset 0x00000000. */
    assert(regs[(NV_PCRTC_BASE + NV_CRTC_START_REG) / 4U] == 0U);
    assert(ops->frame_begin() == 0);
    assert(ops->surf_create(8, 8, PDV_DWM_FMT_ARGB8888) == 0U);
    assert(strstr(log_buf, "3D DWM disabled") != NULL);
    assert(strstr(g_status, "3D DWM fault") != NULL);
    /* 2D is still alive: the engine never faulted and cursor keeps working. */
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
    regs[NV43_PFIFO_CACHE_STATUS / 4U] = NV43_PFIFO_CACHE_EMPTY;
    assert(nv43_wait_idle());
    unsigned int puts_before = nputs;
    nvidia_g7x_fill_rect(0, 0, 4, 4, 0x00123456U);
    assert(nputs > puts_before);
    assert(nv43_wait_idle());
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
    assert(nvidia_g7x_set_cursor(5, 6, 1));
    assert(regs[(NV_PRAMDAC_BASE + NV43_RAMDAC_CURSOR_POS) / 4U] == 0x00060005U);
    /* A second modeset after a fault keeps the 3D backend disabled. */
    nv43_3d_configure(&surface);
    assert(g_nv43_3d.faulted && ops->get_caps() == 0U);
}

/* Interrupt-driven 3D fault (PGRAPH_INTR) must also isolate cleanly. */
static void test_3d_interrupt_fault(void) {
    setup_3d(1);
    nv43_3d_configure(&surface);
    const pdv_dwm_ops_t* ops = nv43_3d_get_ops();
    assert(ops->frame_begin() == 1);
    regs[NV43_PGRAPH_INTR / 4U] = 0x00000004U;
    assert(ops->frame_present(0) == 0);
    assert(ops->has_faulted() == 1 && ops->get_caps() == 0U);
    /* The interrupt bit is acknowledged so the 2D path is not blocked. */
    assert(regs[NV43_PGRAPH_INTR / 4U] == 0U);
    assert(regs[NV43_PFIFO_INTR / 4U] == 0U);
    assert(!g_nv43.faulted && nvidia_g7x_is_2d_active());
}

int main(void) {
    test_mapping_and_cursor();
    test_ring();
    test_mode_rebind();
    test_failed_readback_and_cpu_fallback();
    test_nv43_modeset();
    test_f32_helpers();
    test_3d_layout_and_heap();
    test_3d_object_and_selftest();
    test_3d_compose_and_present();
    test_3d_selftest_failure();
    test_3d_timeout_fault_isolation();
    test_3d_interrupt_fault();
    printf("NV43 driver logic tests passed\n");
    return 0;
}
