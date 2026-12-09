/* Host-side regression tests for NV43 software logic. Mock MMIO does not
 * model PGRAPH rendering; pixel correctness on real NV43 is tested at boot. */
#include <assert.h>
#include <limits.h>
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
static uint32_t pixels[32 * 8];
static pdv_fb_surface_t surface;
static pdv_pci_device_t pci;
static uint32_t put_history[8];
static unsigned int nputs, map_count, flush_count, set_surface_count;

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
    (void)phys;
    (void)bytes;
    return pixels;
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
            .width = 1280, .height = 1024, .refresh_hz = 60, .pixel_clock_khz = 108000,
            .h_display = 1280, .h_sync_start = 1328, .h_sync_end = 1440, .h_total = 1688,
            .v_display = 1024, .v_sync_start = 1025, .v_sync_end = 1028, .v_total = 1066,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    if (w == 1280 && h == 720) {
        *out = (pdv_display_timing_t){
            .width = 1280, .height = 720, .refresh_hz = 60, .pixel_clock_khz = 74250,
            .h_display = 1280, .h_sync_start = 1390, .h_sync_end = 1430, .h_total = 1650,
            .v_display = 720, .v_sync_start = 725, .v_sync_end = 730, .v_total = 750,
            .h_sync_positive = 1, .v_sync_positive = 1,
        };
        return 1;
    }
    return 0;
}
static void test_flush(void) { flush_count++; }
static void test_log(const char* fmt, ...) { (void)fmt; }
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
    g_nv43 = (nv43_state_t){0};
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

int main(void) {
    test_mapping_and_cursor();
    test_ring();
    test_mode_rebind();
    test_failed_readback_and_cpu_fallback();
    test_nv43_modeset();
    printf("NV43 driver logic tests passed\n");
    return 0;
}
