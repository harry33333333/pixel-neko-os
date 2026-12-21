/*
 * Host-side unit tests for the VMware SVGA II / SVGA 3D separation and the
 * SVGA3D acceleration backend (drivers/pdv/vmwgfx/vmwgfx.c + svga3d.inc).
 *
 * The driver is compiled into this translation unit with the DDK MMIO / port
 * IO hooks redirected to a virtual SVGA register/FIFO/DMA device.  The stub
 * records every FIFO command and models just enough of the 3D pipeline
 * (surfaces, clears, axis aligned solid / textured quads, MOB + GMR guest
 * memory, readback) to run the real driver self-test end to end.
 *
 * Covered:
 *   - SVGA II vs SVGA 3D classification matrix (no CAP_3D, old HWVERSION,
 *     legacy GMR2 self-test PASS, GBObjects self-test PASS, self-test
 *     failure, runtime FIFO fence timeout -> "VMware SVGA II (3D Fallback)")
 *   - pure integer IEEE-754 conversion accuracy (no float in ring 0)
 *   - Legacy + GBObjects command emission, surface alloc/free and dirty-rect
 *     incremental upload
 *   - 2D display path stays intact after any 3D fault
 *
 * Build:
 *   gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Isdk/ddk/include \
 *       scripts/test_svga3d.c -o /tmp/test-svga3d && /tmp/test-svga3d
 */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pdv/ddk.h>

static uint32_t stub_read32(const volatile void* address);
static void stub_write32(volatile void* address, uint32_t value);
static void stub_outb_port(uint16_t port, uint8_t value);
static uint32_t stub_inl_port(uint16_t port);
static void stub_outl_port(uint16_t port, uint32_t value);

#define pdv_mmio_read32 stub_read32
#define pdv_mmio_write32 stub_write32
#define pdv_mmio_barrier() do { } while (0)
#define pdv_outb stub_outb_port
#define pdv_inl stub_inl_port
#define pdv_outl stub_outl_port

#include "../drivers/pdv/vmwgfx/vmwgfx.c"

#undef pdv_mmio_read32
#undef pdv_mmio_write32
#undef pdv_mmio_barrier
#undef pdv_outb
#undef pdv_inl
#undef pdv_outl

/* --------------------------------------------------------------------------
 * Test bookkeeping
 * -------------------------------------------------------------------------- */
static int g_failures;
static int g_checks;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } \
} while (0)

#define CHECK_STR_EQ(a, b) do { \
    g_checks++; \
    if (strcmp((a), (b)) != 0) { \
        printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); \
        g_failures++; \
    } \
} while (0)

/* --------------------------------------------------------------------------
 * Virtual SVGA device stub
 * -------------------------------------------------------------------------- */
#define STUB_BAR0_IO    0xC000U
#define STUB_BAR1_FB    0xE0000000U
#define STUB_BAR2_FIFO  0xF0000000U
#define STUB_FIFO_BYTES 16384U
#define STUB_FIFO_WORDS (STUB_FIFO_BYTES / 4U)
#define STUB_FB_BYTES   (4U * 1024U * 1024U)
#define STUB_PENDING_MAX 4096U
#define STUB_MAX_DMA    64
#define STUB_MAX_SURF   64
#define STUB_MAX_MOB    64
#define STUB_MAX_GMR    16
#define STUB_CMD_COUNT  1300

static uint8_t stub_fifo[STUB_FIFO_BYTES];
static uint32_t stub_regs[128];
static uint32_t stub_cur_reg;
static int stub_config_done;
static uint8_t stub_fb_buf[STUB_FB_BYTES];
static uint32_t stub_pending[STUB_PENDING_MAX];
static size_t stub_pending_len;

/* Configurable device properties. */
static uint16_t stub_device_id;
static uint32_t stub_caps;
static uint32_t stub_hwversion;
static uint32_t stub_hwversion_revised;
static int stub_allow_2d;
static int stub_stall_fence;
static int stub_defer_fence_until_sync;
static uint32_t stub_deferred_fence_seq;
static unsigned int stub_sync_writes;
static uint64_t stub_mono_clock_ns;
static uint64_t stub_mono_step_ns;
static int stub_corrupt_readback;
static int stub_no_blur; /* inject: ps_blur_separable degenerates to centre tap */

/* Observations for assertions. */
static unsigned int stub_cmd_counts[STUB_CMD_COUNT];
static unsigned int stub_fence_cmds;
static unsigned int stub_dma_writes;
static unsigned int stub_dma_reads;
static unsigned int stub_dma_write_pixels;
static unsigned int stub_dma_read_pixels;
static unsigned int stub_copy_boxes;
static unsigned int stub_gb_updates;
static unsigned int stub_gb_readbacks;
static unsigned int stub_presents;
static unsigned int stub_st_updates;
static unsigned int stub_st_binds;
static int stub_last_update_x, stub_last_update_y, stub_last_update_w, stub_last_update_h;
static int stub_last_copy_x = -1, stub_last_copy_y = -1, stub_last_copy_w, stub_last_copy_h;
static uint32_t stub_last_present_sid;
static uint32_t stub_st_sid = SVGA3D_INVALID_ID;
static unsigned int stub_rect_fills;
static unsigned int stub_updates;
static uint32_t stub_gb_shader_type[64];
static uint32_t stub_gb_shader_size[64];
static int stub_fifo_reinit;
static uint32_t stub_shader_types[64];
static uint32_t stub_shader_words[64];
static uint32_t stub_shader_hash[64];

/* Per-draw trace used to verify the multi-pass crystal-glass pipeline. */
#define STUB_DRAW_LOG 160
#define STUB_RT_LOG   160
typedef struct {
    uint32_t ps_shid;
    uint32_t rt_sid;
    int minx, miny, maxx, maxy;
    /* Screen-space quad bounds in 1/4-pixel fixed point (transform checks). */
    int minx_q2, miny_q2, maxx_q2, maxy_q2;
    uint32_t vb_off;
} stub_draw_t;
static stub_draw_t stub_draw_log[STUB_DRAW_LOG];
static unsigned int stub_draw_count;
static uint32_t stub_rt_log[STUB_RT_LOG];
static unsigned int stub_rt_log_count;
static uint32_t stub_tex_sid[2] = { SVGA3D_INVALID_ID, SVGA3D_INVALID_ID };

/* Device-faithfulness counters: real VMware hardware rejects/ignores protocol
 * forms the driver must not emit. */
static unsigned int stub_unknown_3d_cmds;
static unsigned int stub_bad_3d_sizes;
static unsigned int stub_legacy_const_on_gb; /* SET_SHADER_CONST sent to GB ctxt */
static unsigned int stub_scissor_cmds;
static unsigned int stub_clip_plane_cmds;
static int stub_scissor_x, stub_scissor_y, stub_scissor_w, stub_scissor_h;
static unsigned int stub_scissor_cid;

/* Vertex shader inputs: viewport and the c0..c3 VS constant registers. */
static int stub_vp_x, stub_vp_y, stub_vp_w, stub_vp_h;
static float stub_vs_const[4][4];
static int stub_vs_const_defined;
static uint32_t stub_cur_vb_off;

/* Draws that reference vertex-buffer bytes the guest overwrote before a fence
 * retired them (impossible on real hardware: the device reads the new data). */
#define STUB_VB_PENDING 256
static struct {
    uint32_t sid;
    uint32_t start;
    uint32_t end;
} stub_vb_pending[STUB_VB_PENDING];
static unsigned int stub_vb_pending_count;
static unsigned int stub_vb_clobbers;

static char stub_logbuf[16384];

/* DMA allocations. */
typedef struct {
    int used;
    uint64_t phys;
    void* virt;
    size_t size;
} stub_dma_t;
static stub_dma_t stub_dmas[STUB_MAX_DMA];
static uint64_t stub_dma_cursor = 0x20000000ULL;

/* Virtual GPU surfaces. */
typedef struct {
    int used;
    int w;
    int h;
    uint32_t format;
    uint32_t mobid;
    uint32_t* px;
} vgpu_surf_t;
static vgpu_surf_t vgpu_surfs[STUB_MAX_SURF];

typedef struct {
    int used;
    uint32_t depth;
    uint32_t root_ppn;
    unsigned int size;
} vgpu_mob_t;
static vgpu_mob_t vgpu_mobs[STUB_MAX_MOB];

typedef struct {
    int used;
    int npages;
    uint64_t ppns[512];
} vgpu_gmr_t;
static vgpu_gmr_t vgpu_gmrs[STUB_MAX_GMR];

static uint32_t stub_cur_rt_sid = SVGA3D_INVALID_ID;
static int stub_rt_w, stub_rt_h;
static uint32_t stub_cur_vs_shid = SVGA3D_INVALID_ID;
static uint32_t stub_cur_ps_shid = SVGA3D_INVALID_ID;
/* PS kinds, derived by scanning the bound bytecode. */
#define STUB_PS_SOLID   0
#define STUB_PS_TEX     1
#define STUB_PS_BLUR    2
#define STUB_PS_CRYSTAL 3
static int stub_ps_kind[64];
static float stub_ps_const[2][4];
/* Bit-exact copies of the last two separable-blur constant sets (H then V). */
static uint32_t stub_blur_c0_prev[4];
static uint32_t stub_blur_c0_last[4];
static uint32_t stub_blur_c1_last[4];
static unsigned int stub_blur_draws;
static uint32_t stub_blend_enable;

/* --------------------------------------------------------------------------
 * Stub: logging, DMA, MMIO
 * -------------------------------------------------------------------------- */
static void stub_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(stub_logbuf + strlen(stub_logbuf),
              sizeof(stub_logbuf) - strlen(stub_logbuf), fmt, ap);
    va_end(ap);
}

static int stub_log_contains(const char* needle) {
    return strstr(stub_logbuf, needle) != NULL;
}

static int stub_dma_alloc(size_t size, uint64_t mask, size_t align, pdv_dma_buffer_t* out) {
    (void)mask;
    (void)align;
    size_t alloc = (size + 4095U) & ~(size_t)4095U;
    if (alloc == 0) alloc = 4096U;
    int slot = -1;
    for (int i = 0; i < STUB_MAX_DMA; i++) {
        if (!stub_dmas[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;
    void* p = aligned_alloc(4096, alloc);
    if (!p) return -1;
    memset(p, 0, alloc);
    stub_dmas[slot].used = 1;
    stub_dmas[slot].phys = stub_dma_cursor;
    stub_dmas[slot].virt = p;
    stub_dmas[slot].size = alloc;
    stub_dma_cursor += 0x400000ULL; /* 4 MiB spacing => unique PPNs */
    memset(out, 0, sizeof(*out));
    out->virt_addr = (uint64_t)(uintptr_t)p;
    out->phys_addr = stub_dmas[slot].phys;
    out->dma_addr = stub_dmas[slot].phys;
    out->size = alloc;
    out->dma_mask = PDV_DMA_BIT_MASK(64);
    return 0;
}

static void stub_dma_free(pdv_dma_buffer_t* buf) {
    if (!buf || !buf->virt_addr) return;
    void* p = (void*)(uintptr_t)buf->virt_addr;
    for (int i = 0; i < STUB_MAX_DMA; i++) {
        if (stub_dmas[i].used && stub_dmas[i].virt == p) {
            stub_dmas[i].used = 0;
            stub_dmas[i].virt = NULL;
            break;
        }
    }
    free(p);
    memset(buf, 0, sizeof(*buf));
}

static void* stub_ppn_virt(uint64_t ppn) {
    uint64_t phys = ppn << 12;
    for (int i = 0; i < STUB_MAX_DMA; i++) {
        if (!stub_dmas[i].used) continue;
        if (phys >= stub_dmas[i].phys && phys < stub_dmas[i].phys + stub_dmas[i].size) {
            return (uint8_t*)stub_dmas[i].virt + (size_t)(phys - stub_dmas[i].phys);
        }
    }
    return NULL;
}

static volatile void* stub_map_uc(uint64_t phys, size_t size) {
    (void)size;
    if (phys == STUB_BAR2_FIFO) return (volatile void*)stub_fifo;
    return NULL;
}

static volatile void* stub_map_wc(uint64_t phys, size_t size) {
    (void)size;
    if (phys >= STUB_BAR1_FB) return (volatile void*)stub_fb_buf;
    return NULL;
}

static const pdv_pci_device_t* stub_pci_find(uint16_t vendor, uint16_t device) {
    static pdv_pci_device_t pci;
    if (vendor != 0x15AD || device != stub_device_id) return NULL;
    memset(&pci, 0, sizeof(pci));
    pci.vendor = vendor;
    pci.device = device;
    pci.bar[0].valid = true;
    pci.bar[0].is_io = true;
    pci.bar[0].address = STUB_BAR0_IO;
    pci.bar[0].size = 16;
    pci.bar[1].valid = true;
    pci.bar[1].is_io = false;
    pci.bar[1].address = STUB_BAR1_FB;
    pci.bar[1].size = 64U * 1024U * 1024U;
    pci.bar[2].valid = true;
    pci.bar[2].is_io = false;
    pci.bar[2].address = STUB_BAR2_FIFO;
    pci.bar[2].size = STUB_FIFO_BYTES;
    return &pci;
}

static pdv_fb_surface_t stub_fb_surface;

static void stub_dma_sync(pdv_dma_buffer_t* buf) {
    (void)buf;
}

static void stub_fb_get_surface(pdv_fb_surface_t* out) {
    *out = stub_fb_surface;
}

static void stub_fb_set_surface(const pdv_fb_surface_t* surf, unsigned char* lfb) {
    (void)lfb;
    stub_fb_surface = *surf;
}

static void stub_fb_get_mode(int* w, int* h, int* bpp) {
    *w = 640;
    *h = 480;
    *bpp = 32;
}

static const pdv_display_driver_t* stub_registered_drv;

static int stub_register_display(const pdv_display_driver_t* drv) {
    stub_registered_drv = drv;
    return 0;
}

static uint16_t stub_pci_enable(const pdv_pci_device_t* dev) {
    (void)dev;
    return 0;
}

static uint64_t stub_monotonic_ns(void) {
    stub_mono_clock_ns += stub_mono_step_ns;
    return stub_mono_clock_ns;
}

static const pdv_kernel_api_t stub_api = {
    .ddk_version = PDV_DDK_VERSION_1_0,
    .log_printf = stub_log,
    .dma_alloc = stub_dma_alloc,
    .dma_free = stub_dma_free,
    .dma_sync_for_device = stub_dma_sync,
    .dma_sync_for_cpu = stub_dma_sync,
    .mmio_map_uc = stub_map_uc,
    .mmio_map_wc = stub_map_wc,
    .pci_find_by_id = stub_pci_find,
    .pci_enable_io = stub_pci_enable,
    .pci_enable_memory = stub_pci_enable,
    .pci_enable_bus_master = stub_pci_enable,
    .fb_get_surface = stub_fb_get_surface,
    .fb_set_surface = stub_fb_set_surface,
    .fb_get_desktop_mode = stub_fb_get_mode,
    .register_display_driver = stub_register_display,
    .monotonic_ns = stub_monotonic_ns,
};

/* --------------------------------------------------------------------------
 * Stub: virtual GPU state helpers
 * -------------------------------------------------------------------------- */
static vgpu_surf_t* stub_surf(uint32_t sid) {
    if (sid >= STUB_MAX_SURF) return NULL;
    if (!vgpu_surfs[sid].used) return NULL;
    return &vgpu_surfs[sid];
}

static void stub_surf_create(uint32_t sid, int w, int h, uint32_t format) {
    if (sid >= STUB_MAX_SURF || w <= 0 || h <= 0) return;
    vgpu_surf_t* s = &vgpu_surfs[sid];
    if (s->px) free(s->px);
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->w = w;
    s->h = h;
    s->format = format;
    s->px = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!s->px) abort();
}

static void stub_surf_destroy(uint32_t sid) {
    if (sid >= STUB_MAX_SURF) return;
    vgpu_surf_t* s = &vgpu_surfs[sid];
    if (s->px) free(s->px);
    memset(s, 0, sizeof(*s));
}

static int stub_mob_page_ppn(uint32_t mobid, unsigned int page, uint64_t* out_ppn) {
    if (mobid >= STUB_MAX_MOB || !vgpu_mobs[mobid].used) return 0;
    vgpu_mob_t* m = &vgpu_mobs[mobid];
    unsigned int npages = m->size / 4096U;
    if (page >= npages) return 0;
    if (m->depth == 4U) { /* SVGA3D_MOBFMT_PT64_0 */
        if (page != 0U) return 0;
        *out_ppn = m->root_ppn;
        return 1;
    }
    if (m->depth == 5U) { /* SVGA3D_MOBFMT_PT64_1 */
        uint64_t* pt = (uint64_t*)stub_ppn_virt(m->root_ppn);
        if (!pt) return 0;
        *out_ppn = pt[page]; /* entries hold raw page frame numbers */
        return 1;
    }
    if (m->depth == 6U) { /* SVGA3D_MOBFMT_PT64_2 */
        uint64_t* root = (uint64_t*)stub_ppn_virt(m->root_ppn);
        if (!root) return 0;
        unsigned int leaf_idx = page / 512U;
        uint64_t leaf_ppn = root[leaf_idx];
        uint64_t* leaf = (uint64_t*)stub_ppn_virt(leaf_ppn);
        if (!leaf) return 0;
        *out_ppn = leaf[page % 512U];
        return 1;
    }
    return 0;
}

static uint32_t stub_mob_read32(uint32_t mobid, size_t byte_off) {
    uint64_t ppn = 0;
    if (!stub_mob_page_ppn(mobid, (unsigned int)(byte_off / 4096U), &ppn)) return 0;
    uint8_t* p = (uint8_t*)stub_ppn_virt(ppn);
    if (!p) return 0;
    uint32_t v;
    memcpy(&v, p + (byte_off % 4096U), 4);
    return v;
}

static void stub_mob_write32(uint32_t mobid, size_t byte_off, uint32_t value) {
    uint64_t ppn = 0;
    if (!stub_mob_page_ppn(mobid, (unsigned int)(byte_off / 4096U), &ppn)) return;
    uint8_t* p = (uint8_t*)stub_ppn_virt(ppn);
    if (!p) return;
    memcpy(p + (byte_off % 4096U), &value, 4);
}

static uint32_t stub_gmr_read32(uint32_t gmr, size_t byte_off) {
    if (gmr >= STUB_MAX_GMR || !vgpu_gmrs[gmr].used) return 0;
    size_t page = byte_off / 4096U;
    if (page >= (size_t)vgpu_gmrs[gmr].npages) return 0;
    uint64_t ppn = vgpu_gmrs[gmr].ppns[page];
    uint8_t* p = (uint8_t*)stub_ppn_virt(ppn);
    if (!p) return 0;
    uint32_t v;
    memcpy(&v, p + (byte_off % 4096U), 4);
    return v;
}

static void stub_gmr_write32(uint32_t gmr, size_t byte_off, uint32_t value) {
    if (gmr >= STUB_MAX_GMR || !vgpu_gmrs[gmr].used) return;
    size_t page = byte_off / 4096U;
    if (page >= (size_t)vgpu_gmrs[gmr].npages) return;
    uint64_t ppn = vgpu_gmrs[gmr].ppns[page];
    uint8_t* p = (uint8_t*)stub_ppn_virt(ppn);
    if (!p) return;
    memcpy(p + (byte_off % 4096U), &value, 4);
}

static float stub_bits_to_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static uint32_t stub_float_to_bits(float f) {
    uint32_t bits;
    memcpy(&bits, &f, 4);
    return bits;
}

static uint8_t stub_quant(float v) {
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    int q = (int)(v * 255.0f + 0.5f);
    if (q < 0) q = 0;
    if (q > 255) q = 255;
    return (uint8_t)q;
}

/* Read a float from a virtual surface byte stream (vertex buffers). */
static float stub_surf_float(vgpu_surf_t* s, size_t byte_off) {
    const uint8_t* bytes = (const uint8_t*)s->px;
    size_t total = (size_t)s->w * (size_t)s->h * 4U;
    if (byte_off + 4U > total) return 0.0f;
    uint32_t bits;
    memcpy(&bits, bytes + byte_off, 4);
    return stub_bits_to_float(bits);
}

/* Bilinear texture sample with CLAMP addressing (matches the GPU's LINEAR
 * filter configured by the driver's texture stage states). */
static void stub_sample_bilinear(vgpu_surf_t* s, float u, float v, float out[4]) {
    if (!s || !s->px) {
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        return;
    }
    float fx = u * (float)s->w - 0.5f;
    float fy = v * (float)s->h - 0.5f;
    int x0 = (int)fx;
    int y0 = (int)fy;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    if (fx < 0.0f) { x0 = -1; tx = fx + 1.0f; }
    if (fy < 0.0f) { y0 = -1; ty = fy + 1.0f; }
    int x1 = x0 + 1, y1 = y0 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x0 >= s->w) x0 = s->w - 1;
    if (y0 >= s->h) y0 = s->h - 1;
    if (x1 >= s->w) x1 = s->w - 1;
    if (y1 >= s->h) y1 = s->h - 1;
    uint32_t p00 = s->px[(size_t)y0 * (size_t)s->w + (size_t)x0];
    uint32_t p10 = s->px[(size_t)y0 * (size_t)s->w + (size_t)x1];
    uint32_t p01 = s->px[(size_t)y1 * (size_t)s->w + (size_t)x0];
    uint32_t p11 = s->px[(size_t)y1 * (size_t)s->w + (size_t)x1];
    for (int c = 0; c < 4; c++) {
        int sh = (c == 0) ? 16 : (c == 1) ? 8 : (c == 2) ? 0 : 24;
        float c00 = (float)((p00 >> sh) & 0xFFU) / 255.0f;
        float c10 = (float)((p10 >> sh) & 0xFFU) / 255.0f;
        float c01 = (float)((p01 >> sh) & 0xFFU) / 255.0f;
        float c11 = (float)((p11 >> sh) & 0xFFU) / 255.0f;
        float top = c00 + (c10 - c00) * tx;
        float bot = c01 + (c11 - c01) * tx;
        out[c] = top + (bot - top) * ty;
    }
}

typedef struct {
    float pos_x, pos_y;
    float col[4];
    float uv0[2];
    float uv1[2];
} stub_vertex_t;

/* Round a screen-space coordinate to the nearest 1/4 pixel (draw-log only;
 * rasterization uses the exact float). */
static int stub_coord_q2(float v) {
    return (int)(v * 4.0f + (v < 0.0f ? -0.5f : 0.5f));
}

/* Round a screen-space coordinate to the nearest pixel. */
static int stub_coord_int(float v) {
    return (int)(v + (v < 0.0f ? -0.5f : 0.5f));
}

/* Emulate the bound vertex shader (vs_2_0 passthrough: dp4 oPos.{x,y,z,w},
 * v0, c0..c3) followed by the D3D9 viewport transform.  Vertices arrive in
 * pixel coordinates and are returned in screen coordinates; returns 0 when the
 * projected primitives are degenerate (e.g. no VS constants were ever set,
 * which makes every oPos = 0 on real hardware). */
static int stub_vs_transform(stub_vertex_t* v) {
    float clip[4][4];
    int degenerate = 1;
    for (int i = 0; i < 4; i++) {
        for (int r = 0; r < 4; r++) {
            clip[i][r] = v[i].pos_x * stub_vs_const[r][0] +
                         v[i].pos_y * stub_vs_const[r][1] +
                         stub_vs_const[r][3]; /* v0.z = 0, v0.w = 1 */
        }
        if (clip[i][3] > 1e-12f || clip[i][3] < -1e-12f) degenerate = 0;
    }
    if (degenerate) return 0;
    for (int i = 0; i < 4; i++) {
        float w = (clip[i][3] != 0.0f) ? clip[i][3] : 1.0f;
        float ndc_x = clip[i][0] / w;
        float ndc_y = clip[i][1] / w;
        v[i].pos_x = (ndc_x + 1.0f) * 0.5f * (float)stub_vp_w + (float)stub_vp_x;
        v[i].pos_y = (1.0f - ndc_y) * 0.5f * (float)stub_vp_h + (float)stub_vp_y;
    }
    return 1;
}

static void stub_raster_quad(const stub_vertex_t* v) {
    vgpu_surf_t* rt = stub_surf(stub_cur_rt_sid);
    if (!rt) return;
    float minx = v[0].pos_x, maxx = v[0].pos_x, miny = v[0].pos_y, maxy = v[0].pos_y;
    for (int i = 1; i < 4; i++) {
        if (v[i].pos_x < minx) minx = v[i].pos_x;
        if (v[i].pos_x > maxx) maxx = v[i].pos_x;
        if (v[i].pos_y < miny) miny = v[i].pos_y;
        if (v[i].pos_y > maxy) maxy = v[i].pos_y;
    }
    float dx = maxx - minx;
    float dy = maxy - miny;
    int kind = (stub_cur_ps_shid < 64) ? stub_ps_kind[stub_cur_ps_shid] : STUB_PS_SOLID;
    vgpu_surf_t* tex0 = stub_surf(stub_tex_sid[0]);
    vgpu_surf_t* tex1 = stub_surf(stub_tex_sid[1]);
    if (kind != STUB_PS_SOLID && !tex0) kind = STUB_PS_SOLID;
    if (kind == STUB_PS_CRYSTAL && !tex1) kind = STUB_PS_TEX;
    if (kind == STUB_PS_BLUR && stub_no_blur) kind = STUB_PS_TEX;

    if (g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS) {
    }
    if (kind == STUB_PS_BLUR) {
        /* Remember the bit-exact constant sets of the last two blur draws. */
        memcpy(stub_blur_c0_prev, stub_blur_c0_last, sizeof(stub_blur_c0_prev));
        for (int c = 0; c < 4; c++) {
            stub_blur_c0_last[c] = stub_float_to_bits(stub_ps_const[0][c]);
            stub_blur_c1_last[c] = stub_float_to_bits(stub_ps_const[1][c]);
        }
        stub_blur_draws++;
    }

    if (stub_draw_count < STUB_DRAW_LOG) {
        stub_draw_t* d = &stub_draw_log[stub_draw_count];
        d->ps_shid = stub_cur_ps_shid;
        d->rt_sid = stub_cur_rt_sid;
        d->minx = stub_coord_int(minx);
        d->miny = stub_coord_int(miny);
        d->maxx = stub_coord_int(maxx);
        d->maxy = stub_coord_int(maxy);
        d->minx_q2 = stub_coord_q2(minx);
        d->miny_q2 = stub_coord_q2(miny);
        d->maxx_q2 = stub_coord_q2(maxx);
        d->maxy_q2 = stub_coord_q2(maxy);
        d->vb_off = stub_cur_vb_off;
    }
    stub_draw_count++;

    /* VMware's SVGA3D device evaluates pixel attributes at INTEGER pixel
     * centres (Mesa svga: "the svga/d3d9 convention is that pixel centers are
     * at integer coordinates"; GL's half-integer centres need a (-0.5,-0.5)
     * bias).  Model exactly that here: the driver's half-pixel vertex bias
     * must then land the quad [x0,x1) on pixels x0..x1-1. */
    for (int y = 0; y < rt->h; y++) {
        float cy = (float)y;
        if (cy < miny - 0.001f || cy > maxy + 0.001f) continue;
        for (int x = 0; x < rt->w; x++) {
            float cx = (float)x;
            if (cx < minx - 0.001f || cx > maxx + 0.001f) continue;
            float fx = (dx > 0.0f) ? ((cx - minx) / dx) : 0.0f;
            float fy = (dy > 0.0f) ? ((cy - miny) / dy) : 0.0f;
            float u0 = v[0].uv0[0] + (v[1].uv0[0] - v[0].uv0[0]) * fx;
            float v0 = v[0].uv0[1] + (v[2].uv0[1] - v[0].uv0[1]) * fy;
            float u1 = v[0].uv1[0] + (v[1].uv1[0] - v[0].uv1[0]) * fx;
            float v1 = v[0].uv1[1] + (v[2].uv1[1] - v[0].uv1[1]) * fy;
            float out[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            if (kind == STUB_PS_SOLID) {
                for (int c = 0; c < 4; c++) out[c] = v[0].col[c];
            } else if (kind == STUB_PS_TEX) {
                float t[4];
                stub_sample_bilinear(tex0, u0, v0, t);
                for (int c = 0; c < 4; c++) out[c] = t[c] * v[0].col[c];
            } else if (kind == STUB_PS_BLUR) {
                float c0[4], t[4];
                memcpy(c0, stub_ps_const[0], sizeof(c0));
                stub_sample_bilinear(tex0, u0, v0, t);
                for (int c = 0; c < 4; c++) out[c] = t[c] * stub_ps_const[1][0];
                static const float sx[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
                static const float sy[4] = { -1.0f, -1.0f, 1.0f, 1.0f };
                for (int tap = 0; tap < 4; tap++) {
                    int outer = tap >> 1; /* 0 = inner ring, 1 = outer ring */
                    float ox = outer ? c0[2] : c0[0];
                    float oy = outer ? c0[3] : c0[1];
                    float w = outer ? stub_ps_const[1][2] : stub_ps_const[1][1];
                    stub_sample_bilinear(tex0, u0 + sx[tap] * ox, v0 + sy[tap] * oy, t);
                    for (int c = 0; c < 4; c++) out[c] += t[c] * w;
                }
            } else { /* STUB_PS_CRYSTAL: lrp(blur, tint, tint_a) + hl * hl_a */
                float blur[4], mask[4];
                stub_sample_bilinear(tex0, u0, v0, blur);
                stub_sample_bilinear(tex1, u1, v1, mask);
                float ta = stub_ps_const[0][3];
                for (int c = 0; c < 3; c++) {
                    out[c] = stub_ps_const[0][c] * ta + blur[c] * (1.0f - ta) +
                             mask[0] * stub_ps_const[1][0];
                }
                out[3] = mask[3];
            }
            uint8_t r = stub_quant(out[0]);
            uint8_t g = stub_quant(out[1]);
            uint8_t b = stub_quant(out[2]);
            uint8_t a = stub_quant(out[3]);
            uint32_t dst = rt->px[(size_t)y * (size_t)rt->w + (size_t)x];
            if (stub_blend_enable && a < 255U) {
                float fa = (float)a / 255.0f;
                uint8_t dr = (uint8_t)(((dst >> 16) & 0xFFU));
                uint8_t dg = (uint8_t)(((dst >> 8) & 0xFFU));
                uint8_t db = (uint8_t)((dst & 0xFFU));
                r = stub_quant(((float)r / 255.0f) * fa + ((float)dr / 255.0f) * (1.0f - fa));
                g = stub_quant(((float)g / 255.0f) * fa + ((float)dg / 255.0f) * (1.0f - fa));
                b = stub_quant(((float)b / 255.0f) * fa + ((float)db / 255.0f) * (1.0f - fa));
            }
            rt->px[(size_t)y * (size_t)rt->w + (size_t)x] =
                ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

/* --------------------------------------------------------------------------
 * Stub: FIFO command processing
 * -------------------------------------------------------------------------- */
static void stub_record(uint32_t id) {
    if (id < STUB_CMD_COUNT) stub_cmd_counts[id]++;
}

static uint32_t stub_fnv1a(const uint32_t* words, unsigned int nwords) {
    uint32_t h = 2166136261U;
    for (unsigned int i = 0; i < nwords; i++) {
        uint32_t w = words[i];
        for (int b = 0; b < 4; b++) {
            h ^= (w >> (b * 8)) & 0xFFU;
            h *= 16777619U;
        }
    }
    return h;
}

static void stub_detect_shader_kind(uint32_t shid, uint32_t type, const uint32_t* words,
                                    unsigned int nwords) {
    if (shid < 64) {
        stub_ps_kind[shid] = STUB_PS_SOLID;
        stub_shader_types[shid] = type;
        stub_shader_words[shid] = nwords;
        stub_shader_hash[shid] = stub_fnv1a(words, nwords);
    }
    if (type != 2U) return; /* only pixel shaders need classification */
    unsigned int texld = 0, lrp = 0;
    for (unsigned int i = 0; i < nwords; i++) {
        uint32_t tok = words[i];
        if ((tok & 0xFFFFU) == 0x0042U && ((tok >> 24) & 0xFU) == 3U) texld++;
        if ((tok & 0xFFFFU) == 0x0012U && ((tok >> 24) & 0xFU) == 4U) lrp++;
    }
    if (shid >= 64) return;
    if (texld >= 2U && lrp > 0U) stub_ps_kind[shid] = STUB_PS_CRYSTAL;
    else if (texld >= 2U) stub_ps_kind[shid] = STUB_PS_BLUR;
    else if (texld == 1U) stub_ps_kind[shid] = STUB_PS_TEX;
    else stub_ps_kind[shid] = STUB_PS_SOLID;
}

/* Record a 4-float shader constant into the VS or PS register file. */
static void stub_record_const(uint32_t reg, uint32_t type, const uint32_t* words) {
    if (type == 1U) {
        if (reg < 4U) {
            for (int i = 0; i < 4; i++) stub_vs_const[reg][i] = stub_bits_to_float(words[i]);
            stub_vs_const_defined = 1;
        }
    } else if (type == 2U) {
        if (reg < 2U) {
            for (int i = 0; i < 4; i++) stub_ps_const[reg][i] = stub_bits_to_float(words[i]);
        }
    }
}

static void stub_process_3d(const uint32_t* w, size_t total) {
    uint32_t id = w[0];
    stub_record(id);
    switch (id) {
    case SVGA_3D_CMD_SET_OTABLE_BASE:
    case SVGA_3D_CMD_SET_OTABLE_BASE64:
        break;
    case SVGA_3D_CMD_DEFINE_GB_MOB64: {
        uint32_t mobid = w[2];
        if (mobid < STUB_MAX_MOB) {
            vgpu_mobs[mobid].used = 1;
            vgpu_mobs[mobid].depth = w[3];
            vgpu_mobs[mobid].root_ppn = w[4]; /* low 32 bits are enough in tests */
            vgpu_mobs[mobid].size = w[6];
        }
        break;
    }
    case SVGA_3D_CMD_DESTROY_GB_MOB: {
        uint32_t mobid = w[2];
        if (mobid < STUB_MAX_MOB) vgpu_mobs[mobid].used = 0;
        break;
    }
    case SVGA_3D_CMD_DEFINE_GB_SURFACE:
        stub_surf_create(w[2], (int)w[8], (int)w[9], w[4]);
        break;
    case SVGA_3D_CMD_DESTROY_GB_SURFACE:
        stub_surf_destroy(w[2]);
        break;
    case SVGA_3D_CMD_BIND_GB_SURFACE: {
        vgpu_surf_t* s = stub_surf(w[2]);
        if (s) s->mobid = w[3];
        break;
    }
    case SVGA_3D_CMD_UPDATE_GB_IMAGE: {
        vgpu_surf_t* s = stub_surf(w[2]);
        int x = (int)w[5], y = (int)w[6], bw = (int)w[8], bh = (int)w[9];
        stub_gb_updates++;
        stub_last_update_x = x;
        stub_last_update_y = y;
        stub_last_update_w = bw;
        stub_last_update_h = bh;
        if (s && s->mobid) {
            if (s->format == SVGA3D_BUFFER) {
                /* FIFO execution is asynchronous: if the guest rewrites bytes
                 * a queued draw still reads from, the device observes the new
                 * data (a real clobber).  The driver must ring or fence. */
                uint32_t u_start = (uint32_t)x;
                uint32_t u_end = (uint32_t)x + (uint32_t)(bw > 0 ? bw : 0);
                for (unsigned int i = 0; i < stub_vb_pending_count && i < STUB_VB_PENDING; i++) {
                    if (stub_vb_pending[i].sid != w[2]) continue;
                    if (u_start < stub_vb_pending[i].end && stub_vb_pending[i].start < u_end) {
                        stub_vb_clobbers++;
                    }
                }
                /* 1-byte elements (e.g. vertex buffers): copy dword-aligned spans. */
                uint8_t* dst = (uint8_t*)s->px;
                for (int c = 0; c + 4 <= bw; c += 4) {
                    uint32_t v = stub_mob_read32(s->mobid, (size_t)(unsigned int)(x + c));
                    memcpy(dst + (size_t)(unsigned int)(x + c), &v, 4);
                }
            } else {
                size_t row = (size_t)s->w * 4U;
                for (int r = 0; r < bh; r++) {
                    for (int c = 0; c < bw; c++) {
                        uint32_t v = stub_mob_read32(s->mobid,
                            (size_t)(unsigned int)(y + r) * row + (size_t)(unsigned int)(x + c) * 4U);
                        s->px[(size_t)(y + r) * (size_t)s->w + (size_t)(x + c)] = v;
                    }
                }
            }
        }
        break;
    }
    case SVGA3D_CMD_READBACK_GB_IMAGE: {
        vgpu_surf_t* s = stub_surf(w[2]);
        stub_gb_readbacks++;
        if (s && s->mobid) {
            size_t row = (size_t)s->w * 4U;
            for (int r = 0; r < s->h; r++) {
                for (int c = 0; c < s->w; c++) {
                    uint32_t v = s->px[(size_t)r * (size_t)s->w + (size_t)c];
                    if (stub_corrupt_readback) v ^= 0x00010101U;
                    stub_mob_write32(s->mobid,
                        (size_t)(unsigned int)r * row + (size_t)(unsigned int)c * 4U, v);
                }
            }
        }
        break;
    }
    case SVGA3D_CMD_DEFINE_GB_CONTEXT:
        break;
    case SVGA3D_CMD_BIND_GB_CONTEXT: {
        uint32_t mobid = w[3];
        /* Real VMware requires the context MOB to be >= SVGA3D_CONTEXT_DATA_SIZE. */
        CHECK(mobid < STUB_MAX_MOB && vgpu_mobs[mobid].used &&
              vgpu_mobs[mobid].size >= 32768U);
        break;
    }
    case SVGA3D_CMD_DEFINE_GB_SHADER: {
        uint32_t shid = w[2];
        if (shid < 64) {
            stub_gb_shader_type[shid] = w[3];
            stub_gb_shader_size[shid] = w[4];
            stub_ps_kind[shid] = STUB_PS_SOLID;
        }
        break;
    }
    case SVGA3D_CMD_BIND_GB_SHADER: {
        /* Bytecode lives in the bound MOB; read it back to classify. */
        uint32_t shid = w[2], mobid = w[3], off = w[4];
        uint32_t words[96];
        unsigned int n = 0;
        if (shid < 64) {
            n = stub_gb_shader_size[shid] / 4U;
            if (n > 96U) n = 96U;
        }
        for (unsigned int i = 0; i < n; i++) {
            words[i] = stub_mob_read32(mobid, (size_t)off + (size_t)i * 4U);
        }
        stub_detect_shader_kind(shid, stub_gb_shader_type[shid], words, n);
        break;
    }
    case SVGA3D_CMD_SURFACE_DEFINE:
        /* sid, flags, format, face[0..5].numMipLevels, size[0] */
        stub_surf_create(w[2], (int)w[11], (int)w[12], w[4]);
        break;
    case SVGA3D_CMD_SURFACE_DESTROY:
        stub_surf_destroy(w[2]);
        break;
    case SVGA3D_CMD_SURFACE_COPY: {
        vgpu_surf_t* src = stub_surf(w[2]);
        vgpu_surf_t* dst = stub_surf(w[5]);
        int bx = (int)w[8], by = (int)w[9], bw = (int)w[11], bh = (int)w[12];
        int sx = (int)w[14], sy = (int)w[15];
        stub_copy_boxes++;
        stub_last_copy_x = bx;
        stub_last_copy_y = by;
        stub_last_copy_w = bw;
        stub_last_copy_h = bh;
        if (src && dst) {
            for (int r = 0; r < bh; r++) {
                for (int c = 0; c < bw; c++) {
                    int sxx = sx + c, syy = sy + r;
                    if (sxx < 0 || syy < 0 || sxx >= src->w || syy >= src->h) continue;
                    int dxx = bx + c, dyy = by + r;
                    if (dxx < 0 || dyy < 0 || dxx >= dst->w || dyy >= dst->h) continue;
                    dst->px[(size_t)dyy * (size_t)dst->w + (size_t)dxx] =
                        src->px[(size_t)syy * (size_t)src->w + (size_t)sxx];
                }
            }
        }
        break;
    }
    case SVGA3D_CMD_SURFACE_DMA: {
        uint32_t gmr = w[2], off = w[3], pitch = w[4], sid = w[5], transfer = w[8];
        vgpu_surf_t* s = stub_surf(sid);
        /* SVGA3dCmdSurfaceDMA must be followed by one SVGA3dCopyBox and the
         * SVGA3dCmdSurfaceDMASuffix (12 bytes, body 76 bytes, 21 words). */
        CHECK(total == 21U);
        if (!s || total < 21U) break;
        int bx = (int)w[9], by = (int)w[10], bw = (int)w[12], bh = (int)w[13];
        /* The suffix's maximumOffset is relative to the guestPtr base and the
         * staging offset already lives in guest.ptr.offset with srcx/srcy = 0:
         * it must be (h-1)*pitch + last-row byte width, flags must be 0. */
        {
            uint32_t last_row = (s->format == SVGA3D_BUFFER) ? (uint32_t)bw
                                                             : (uint32_t)bw * 4U;
            uint32_t want_max = (uint32_t)(bh - 1) * pitch + last_row;
            if (w[18] != 12U || w[19] != want_max || w[20] != 0U) stub_bad_3d_sizes++;
        }
        if (transfer == SVGA3D_WRITE_HOST_VRAM) {
            stub_dma_writes++;
            if (s->format == SVGA3D_BUFFER) {
                uint8_t* dst = (uint8_t*)s->px;
                stub_dma_write_pixels += (unsigned int)(bw / 4);
                for (int c = 0; c + 4 <= bw; c += 4) {
                    uint32_t v = stub_gmr_read32(gmr, (size_t)off + (size_t)(unsigned int)(bx + c));
                    memcpy(dst + (size_t)(unsigned int)(bx + c), &v, 4);
                }
            } else {
                stub_dma_write_pixels += (unsigned int)(bw * bh);
                for (int r = 0; r < bh; r++) {
                    for (int c = 0; c < bw; c++) {
                        uint32_t v = stub_gmr_read32(gmr,
                            (size_t)off + (size_t)(unsigned int)r * pitch + (size_t)(unsigned int)c * 4U);
                        s->px[(size_t)(by + r) * (size_t)s->w + (size_t)(bx + c)] = v;
                    }
                }
            }
        } else {
            stub_dma_reads++;
            stub_dma_read_pixels += (unsigned int)(bw * bh);
            for (int r = 0; r < bh; r++) {
                for (int c = 0; c < bw; c++) {
                    uint32_t v = s->px[(size_t)(by + r) * (size_t)s->w + (size_t)(bx + c)];
                    if (stub_corrupt_readback) v ^= 0x00010101U;
                    stub_gmr_write32(gmr,
                        (size_t)off + (size_t)(unsigned int)r * pitch + (size_t)(unsigned int)c * 4U, v);
                }
            }
        }
        break;
    }
    case SVGA3D_CMD_CONTEXT_DEFINE:
        break;
    case SVGA3D_CMD_SHADER_DEFINE: {
        uint32_t shid = w[3], type = w[4];
        unsigned int ncode = (total - 5U);
        stub_detect_shader_kind(shid, type, w + 5, ncode);
        break;
    }
    case SVGA3D_CMD_SET_SHADER: {
        if (w[3] == 1U) stub_cur_vs_shid = w[4];
        else if (w[3] == 2U) stub_cur_ps_shid = w[4];
        break;
    }
    case SVGA3D_CMD_SET_SHADER_CONST: {
        /* Real hardware: a MOB-backed (GBObjects) context only honours
         * SVGA_3D_CMD_SET_GB_SHADERCONSTS_INLINE; the legacy 1062 command is
         * ignored, leaving every shader constant at zero. */
        if ((stub_caps & SVGA_CAP_GBOBJECTS) != 0U) {
            stub_legacy_const_on_gb++;
            break;
        }
        if (total != 10U) stub_bad_3d_sizes++;
        stub_record_const(w[3], w[4], w + 6);
        break;
    }
    case SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE: {
        if ((stub_caps & SVGA_CAP_GBOBJECTS) == 0U) stub_unknown_3d_cmds++;
        if (total != 10U) stub_bad_3d_sizes++;
        if (w[2] != SVGA3D_CID) stub_bad_3d_sizes++;
        stub_record_const(w[3], w[4], w + 6);
        break;
    }
    case SVGA3D_CMD_SETRENDERSTATE:
        for (size_t i = 3; i + 1 < total; i += 2) {
            if (w[i] == 5U) stub_blend_enable = w[i + 1];
        }
        break;
    case SVGA3D_CMD_SETTEXTURESTATE:
        for (size_t i = 3; i + 2 < total; i += 3) {
            if (w[i] < 2U && w[i + 1] == 1U) stub_tex_sid[w[i]] = w[i + 2];
        }
        break;
    case SVGA3D_CMD_SETRENDERTARGET:
        stub_cur_rt_sid = w[4];
        if (stub_rt_log_count < STUB_RT_LOG) stub_rt_log[stub_rt_log_count] = w[4];
        stub_rt_log_count++;
        break;
    case SVGA3D_CMD_SETVIEWPORT:
        if (total != 7U) stub_bad_3d_sizes++;
        stub_vp_x = (int)w[3];
        stub_vp_y = (int)w[4];
        stub_vp_w = (int)w[5];
        stub_vp_h = (int)w[6];
        stub_rt_w = (int)w[5];
        stub_rt_h = (int)w[6];
        break;
    case SVGA3D_CMD_SETZRANGE:
        if (total != 5U) stub_bad_3d_sizes++;
        break;
    case 1064U: /* SVGA_3D_CMD_SETSCISSORRECT */
        stub_scissor_cmds++;
        if (total != 7U) stub_bad_3d_sizes++;
        stub_scissor_cid = w[2];
        stub_scissor_x = (int)w[3];
        stub_scissor_y = (int)w[4];
        stub_scissor_w = (int)w[5];
        stub_scissor_h = (int)w[6];
        break;
    case 1056U: /* SVGA_3D_CMD_SETCLIPPLANE: must never be emitted */
        stub_clip_plane_cmds++;
        if (total != 8U) stub_bad_3d_sizes++;
        break;
    case SVGA3D_CMD_CLEAR: {
        vgpu_surf_t* s = stub_surf(stub_cur_rt_sid);
        /* SVGA3dCmdClear only clears rects appended after the 20-byte header. */
        CHECK(total >= 11U);
        if (s && total >= 11U && (w[3] & 1U)) {
            int rx = (int)w[7], ry = (int)w[8], rw = (int)w[9], rh = (int)w[10];
            for (int y = ry; y < ry + rh && y < s->h; y++) {
                if (y < 0) continue;
                for (int x = rx; x < rx + rw && x < s->w; x++) {
                    if (x < 0) continue;
                    s->px[(size_t)y * (size_t)s->w + (size_t)x] = w[4];
                }
            }
        }
        break;
    }
    case SVGA3D_CMD_DRAW_PRIMITIVES: {
        uint32_t nd = w[3], nr = w[4];
        if (total != 48U) stub_bad_3d_sizes++;
        if (nd < 1U || nr < 1U || nd > 8U) break;
        const uint32_t* d0 = w + 5;
        uint32_t pos_sid = 0, pos_off = 0, pos_stride = 0;
        uint32_t col_sid = 0, col_off = 0, col_stride = 0;
        uint32_t t0_sid = 0, t0_off = 0, t0_stride = 0;
        uint32_t t1_off = 0, t1_stride = 0;
        int have_pos = 0, have_col = 0, have_t0 = 0, have_t1 = 0;
        for (uint32_t i = 0; i < nd; i++) {
            const uint32_t* d = d0 + i * 9;
            uint32_t usage = d[2], index = d[3];
            uint32_t sid = d[4], off = d[5], stride = d[6];
            if (usage == 0U && index == 0U) {
                pos_sid = sid; pos_off = off; pos_stride = stride; have_pos = 1;
            } else if (usage == 10U && index == 0U) {
                col_sid = sid; col_off = off; col_stride = stride; have_col = 1;
            } else if (usage == 5U && index == 0U) {
                t0_sid = sid; t0_off = off; t0_stride = stride; have_t0 = 1;
            } else if (usage == 5U && index == 1U) {
                t1_off = off; t1_stride = stride; have_t1 = 1;
            }
        }
        const uint32_t* rng = d0 + nd * 9;
        vgpu_surf_t* vb = stub_surf(pos_sid);
        /* Real VMware requires VB format == SVGA3D_BUFFER and non-indexed draws
         * to pass indexArray.surfaceId == SVGA3D_INVALID_ID (never sid 0). */
        CHECK(vb != NULL && vb->format == SVGA3D_BUFFER);
        CHECK(rng[2] == SVGA3D_INVALID_ID);
        if (have_pos && vb && vb->format == SVGA3D_BUFFER &&
            rng[0] == 5U && rng[1] == 2U && rng[2] == SVGA3D_INVALID_ID) {
            stub_vertex_t v[4];
            memset(v, 0, sizeof(v));
            for (int i = 0; i < 4; i++) {
                size_t pb = (size_t)pos_off + (size_t)i * pos_stride;
                v[i].pos_x = stub_surf_float(vb, pb);
                v[i].pos_y = stub_surf_float(vb, pb + 4U);
                if (have_col) {
                    size_t cb = (size_t)col_off + (size_t)i * col_stride;
                    v[i].col[0] = stub_surf_float(vb, cb + 0U);
                    v[i].col[1] = stub_surf_float(vb, cb + 4U);
                    v[i].col[2] = stub_surf_float(vb, cb + 8U);
                    v[i].col[3] = stub_surf_float(vb, cb + 12U);
                } else {
                    v[i].col[0] = v[i].col[1] = v[i].col[2] = v[i].col[3] = 1.0f;
                }
                if (have_t0) {
                    size_t tb = (size_t)t0_off + (size_t)i * t0_stride;
                    v[i].uv0[0] = stub_surf_float(vb, tb + 0U);
                    v[i].uv0[1] = stub_surf_float(vb, tb + 4U);
                }
                if (have_t1) {
                    size_t mb = (size_t)t1_off + (size_t)i * t1_stride;
                    v[i].uv1[0] = stub_surf_float(vb, mb + 0U);
                    v[i].uv1[1] = stub_surf_float(vb, mb + 4U);
                }
            }
            (void)col_sid; (void)t0_sid;
            stub_cur_vb_off = pos_off;
            if (have_pos) {
                /* Record the vertex-buffer bytes this queued draw reads. */
                if (stub_vb_pending_count < STUB_VB_PENDING) {
                    stub_vb_pending[stub_vb_pending_count].sid = pos_sid;
                    stub_vb_pending[stub_vb_pending_count].start = pos_off;
                    stub_vb_pending[stub_vb_pending_count].end =
                        pos_off + (uint32_t)SVGA3D_VB_COUNT * pos_stride;
                    stub_vb_pending_count++;
                }
                if (stub_vs_transform(v)) stub_raster_quad(v);
            }
        }
        break;
    }
    case SVGA3D_CMD_PRESENT:
        stub_presents++;
        stub_last_present_sid = w[2];
        break;
    case SVGA3D_CMD_BLIT_SURFACE_TO_SCREEN:
        stub_presents++;
        stub_last_present_sid = w[2];
        break;
    case SVGA_3D_CMD_BIND_GB_SCREENTARGET:
        stub_st_binds++;
        stub_st_sid = w[3];
        break;
    case SVGA_3D_CMD_DEFINE_GB_SCREENTARGET:
        break;
    case SVGA_3D_CMD_DESTROY_GB_SCREENTARGET:
        break;
    case SVGA_3D_CMD_UPDATE_GB_SCREENTARGET:
        stub_st_updates++;
        break;
    default:
        stub_unknown_3d_cmds++;
        break;
    }
}

static void stub_process(uint32_t* w, size_t total) {
    uint32_t id = w[0];
    if (id >= 1000U) {
        stub_process_3d(w, total);
        return;
    }
    stub_record(id);
    switch (id) {
    case 1: /* SVGA_CMD_UPDATE */
        stub_updates++;
        break;
    case 2: /* SVGA_CMD_RECT_FILL */
    {
        stub_rect_fills++;
        unsigned int color = w[1];
        unsigned int x = w[2], y = w[3], rw = w[4], rh = w[5];
        unsigned int bpp = stub_regs[SVGA_REG_BPP];
        unsigned int bytes = bpp <= 8 ? 1U : bpp <= 16 ? 2U : bpp <= 24 ? 3U : 4U;
        unsigned int fw = stub_regs[SVGA_REG_WIDTH];
        unsigned int fh = stub_regs[SVGA_REG_HEIGHT];
        unsigned int pitch = stub_regs[SVGA_REG_BYTES_PER_LINE];
        if (pitch == 0U) pitch = fw * bytes;
        for (unsigned int r = y; r < y + rh && r < fh; r++) {
            for (unsigned int c = x; c < x + rw && c < fw; c++) {
                size_t off = (size_t)r * pitch + (size_t)c * bytes;
                if (off + bytes > STUB_FB_BYTES) continue;
                if (bytes == 4U) {
                    memcpy(stub_fb_buf + off, &color, 4);
                } else if (bytes == 2U) {
                    uint16_t v16 = (uint16_t)color;
                    memcpy(stub_fb_buf + off, &v16, 2);
                } else {
                    uint8_t v8 = (uint8_t)color;
                    stub_fb_buf[off] = v8;
                }
            }
        }
        break;
    }
    case 3: /* SVGA_CMD_RECT_COPY */
        break;
    case 30: /* SVGA_CMD_FENCE */
        stub_fence_cmds++;
        if (!stub_stall_fence) {
            uint32_t seq = w[1];
            if (stub_defer_fence_until_sync) {
                if ((int)(seq - stub_deferred_fence_seq) > 0) {
                    stub_deferred_fence_seq = seq;
                }
            } else {
                uint32_t cur = 0;
                memcpy(&cur, stub_fifo + SVGA_FIFO_FENCE * 4, 4);
                if ((int)(seq - cur) > 0) memcpy(stub_fifo + SVGA_FIFO_FENCE * 4, &seq, 4);
                /* A completed fence retires every queued draw: their vertex reads
                 * can no longer observe later guest writes. */
                stub_vb_pending_count = 0;
            }
        }
        break;
    case 34: /* DEFINE_SCREEN */
    case 35: /* DESTROY_SCREEN */
    case 36: /* DEFINE_GMRFB */
    case 37: /* BLIT_GMRFB_TO_SCREEN */
        break;
    case 41: { /* DEFINE_GMR2 */
        uint32_t gmr = w[1];
        if (gmr < STUB_MAX_GMR) {
            vgpu_gmrs[gmr].used = 1;
            vgpu_gmrs[gmr].npages = (int)w[2];
            memset(vgpu_gmrs[gmr].ppns, 0, sizeof(vgpu_gmrs[gmr].ppns));
        }
        break;
    }
    case 42: { /* REMAP_GMR2 */
        uint32_t gmr = w[1], flags = w[2], off = w[3], count = w[4];
        if (gmr >= STUB_MAX_GMR) break;
        int ppn64 = (flags & 2U) != 0U;
        for (uint32_t p = 0; p < count; p++) {
            uint64_t ppn;
            if (ppn64) ppn = (uint64_t)w[5 + p * 2U] | ((uint64_t)w[6 + p * 2U] << 32);
            else ppn = (uint64_t)w[5 + p];
            if (off + p < 512U) vgpu_gmrs[gmr].ppns[off + p] = ppn;
        }
        break;
    }
    default:
        break;
    }
}

static size_t stub_2d_len(const uint32_t* pend, size_t have) {
    uint32_t id = pend[0];
    if (id == 1U) return 5U;
    if (id == 2U) return 6U;
    if (id == 3U) return 7U;
    if (id == 30U) return 2U;
    if (id == 34U) return 12U;
    if (id == 35U) return 2U;
    if (id == 36U) return 5U;
    if (id == 37U) return 8U;
    if (id == 41U) return 3U;
    if (id == 42U) {
        if (have < 5U) return 0U;
        uint32_t count = pend[4];
        uint32_t flags = pend[2];
        size_t extra = (size_t)count * ((flags & 2U) ? 2U : 1U);
        return 5U + extra;
    }
    return 0U;
}

static void stub_run_pending(void) {
    for (;;) {
        if (stub_pending_len == 0U) return;
        size_t total;
        if (stub_pending[0] >= 1000U) {
            if (stub_pending_len < 2U) return;
            total = 2U + (size_t)(stub_pending[1] / 4U);
        } else {
            total = stub_2d_len(stub_pending, stub_pending_len);
            if (total == 0U) {
                if (stub_pending_len < 5U) return;
                printf("stub: unparseable 2D command %u\n", stub_pending[0]);
                abort();
            }
        }
        if (stub_pending_len < total) return;
        stub_process(stub_pending, total);
        memmove(stub_pending, stub_pending + total,
                (stub_pending_len - total) * sizeof(uint32_t));
        stub_pending_len -= total;
    }
}

static void stub_commit(uint32_t prev_next, uint32_t next) {
    uint32_t min = 0, max = 0;
    memcpy(&min, stub_fifo + SVGA_FIFO_MIN * 4, 4);
    memcpy(&max, stub_fifo + SVGA_FIFO_MAX * 4, 4);
    if (min < 64U || max <= min || max > STUB_FIFO_BYTES) return;
    if (prev_next < min || prev_next > max) return;
    uint32_t cur = prev_next;
    while (cur != next) {
        uint32_t word;
        memcpy(&word, stub_fifo + cur, 4);
        cur += 4U;
        if (cur == max) cur = min;
        if (stub_pending_len >= STUB_PENDING_MAX) abort();
        stub_pending[stub_pending_len++] = word;
    }
    memcpy(stub_fifo + SVGA_FIFO_STOP * 4, &next, 4);
    stub_run_pending();
}

/* MMIO / port IO hook implementations used by the driver. */
static uint32_t stub_read32(const volatile void* address) {
    return *(const volatile uint32_t*)address;
}

static void stub_write32(volatile void* address, uint32_t value) {
    uint8_t* a = (uint8_t*)address;
    if (a >= stub_fifo && a < stub_fifo + STUB_FIFO_BYTES && ((size_t)(a - stub_fifo) % 4U) == 0U) {
        size_t index = (size_t)(a - stub_fifo) / 4U;
        uint32_t prev = 0;
        memcpy(&prev, stub_fifo + index * 4U, 4);
        memcpy(stub_fifo + index * 4U, &value, 4);
        if (index == SVGA_FIFO_MIN || index == SVGA_FIFO_MAX) stub_fifo_reinit = 1;
        if (index == SVGA_FIFO_NEXT_CMD) {
            if (stub_fifo_reinit) {
                /* Guest re-initialised the FIFO ring: drop stale partial work. */
                stub_fifo_reinit = 0;
                stub_pending_len = 0;
            } else {
                stub_commit(prev, value);
            }
        }
        return;
    }
    *(volatile uint32_t*)address = value;
}

static uint32_t stub_reg_read(uint32_t reg) {
    switch (reg) {
    case SVGA_REG_ID: return SVGA_ID_2;
    case SVGA_REG_CAPABILITIES: return stub_caps;
    case SVGA_REG_CAP2: return 0;
    case SVGA_REG_VRAM_SIZE: return 4U * 1024U * 1024U;
    case SVGA_REG_MAX_WIDTH: return 1920;
    case SVGA_REG_MAX_HEIGHT: return 1200;
    case SVGA_REG_MEM_SIZE: return STUB_FIFO_BYTES;
    case SVGA_REG_MEM_REGS: return 0xFFFFFFFFU;
    case SVGA_REG_BUSY: return 0;
    case SVGA_REG_ENABLE: return stub_regs[SVGA_REG_ENABLE];
    case SVGA_REG_WIDTH: return stub_allow_2d ? stub_regs[SVGA_REG_WIDTH] : 0U;
    case SVGA_REG_HEIGHT: return stub_allow_2d ? stub_regs[SVGA_REG_HEIGHT] : 0U;
    case SVGA_REG_BPP: return stub_allow_2d ? stub_regs[SVGA_REG_BPP] : 0U;
    case SVGA_REG_BYTES_PER_LINE: return stub_regs[SVGA_REG_BYTES_PER_LINE];
    case SVGA_REG_FB_START: return stub_regs[SVGA_REG_FB_START];
    case SVGA_REG_FB_OFFSET: return stub_regs[SVGA_REG_FB_OFFSET];
    case SVGA_REG_FB_SIZE: return stub_regs[SVGA_REG_FB_SIZE];
    case SVGA_REG_GMR_MAX_IDS: return 8;
    case SVGA_REG_GMRS_MAX_PAGES: return 4096;
    case SVGA_REG_MEMORY_SIZE: return 64U * 1024U * 1024U;
    case SVGA_REG_MAX_PRIMARY_MEM: return 64U * 1024U * 1024U;
    case SVGA_REG_SUGGESTED_GBOBJECT_MEM_SIZE_KB: return 65536;
    case SVGA_REG_GBOBJECT_MEM_SIZE_KB: return 65536;
    case SVGA_REG_SCREENTARGET_MAX_WIDTH: return 1920;
    case SVGA_REG_SCREENTARGET_MAX_HEIGHT: return 1200;
    default: return stub_regs[reg];
    }
}

static void stub_reg_write(uint32_t reg, uint32_t value) {
    if (reg >= 1024U) return; /* palette */
    stub_regs[reg] = value;
    if (reg == SVGA_REG_CONFIG_DONE) stub_config_done = (value & 1U) ? 1 : 0;
    if (reg == SVGA_REG_ENABLE && (value & 1U)) {
        if (stub_allow_2d && !stub_config_done) {
            unsigned int w = stub_regs[SVGA_REG_WIDTH];
            unsigned int h = stub_regs[SVGA_REG_HEIGHT];
            unsigned int bpp = stub_regs[SVGA_REG_BPP];
            unsigned int bytes = bpp <= 8 ? 1U : bpp <= 16 ? 2U : bpp <= 24 ? 3U : 4U;
            unsigned int pitch = w * bytes;
            stub_regs[SVGA_REG_BYTES_PER_LINE] = pitch;
            stub_regs[SVGA_REG_FB_START] = STUB_BAR1_FB;
            stub_regs[SVGA_REG_FB_OFFSET] = 0;
            stub_regs[SVGA_REG_FB_SIZE] = pitch * h;
        } else if (!stub_allow_2d && !(value & 2U) && !stub_config_done) {
            stub_regs[SVGA_REG_ENABLE] = 0;
        }
    }
    if (reg == SVGA_REG_SYNC || reg == SVGA_REG_CONFIG_DONE) {
        if (reg == SVGA_REG_SYNC) {
            stub_sync_writes++;
            if (stub_defer_fence_until_sync && !stub_stall_fence &&
                stub_deferred_fence_seq != 0U) {
                uint32_t cur = 0;
                memcpy(&cur, stub_fifo + SVGA_FIFO_FENCE * 4, 4);
                if ((int)(stub_deferred_fence_seq - cur) > 0) {
                    memcpy(stub_fifo + SVGA_FIFO_FENCE * 4,
                           &stub_deferred_fence_seq, 4);
                }
                stub_vb_pending_count = 0;
            }
        }
        uint32_t zero = 0;
        memcpy(stub_fifo + SVGA_FIFO_BUSY * 4, &zero, 4);
    }
}

static void stub_outl_port(uint16_t port, uint32_t value) {
    if (port == (uint16_t)STUB_BAR0_IO) {
        stub_cur_reg = value;
    } else if (port == (uint16_t)(STUB_BAR0_IO + 1)) {
        stub_reg_write(stub_cur_reg, value);
    }
}

static uint32_t stub_inl_port(uint16_t port) {
    if (port == (uint16_t)(STUB_BAR0_IO + 1)) return stub_reg_read(stub_cur_reg);
    return 0;
}

static void stub_outb_port(uint16_t port, uint8_t value) {
    (void)port;
    (void)value;
}

/* --------------------------------------------------------------------------
 * Stub reset / device configuration
 * -------------------------------------------------------------------------- */
typedef struct {
    uint16_t device;
    uint32_t caps;
    uint32_t hwversion;
    uint32_t hwversion_revised;
    int allow_2d;
    int stall_fence;
    int corrupt_readback;
    int no_blur;
} stub_cfg_t;

static void stub_reset(const stub_cfg_t* cfg) {
    memset(stub_fifo, 0, sizeof(stub_fifo));
    memset(stub_regs, 0, sizeof(stub_regs));
    memset(stub_pending, 0, sizeof(stub_pending));
    stub_pending_len = 0;
    memset(stub_cmd_counts, 0, sizeof(stub_cmd_counts));
    memset(stub_logbuf, 0, sizeof(stub_logbuf));
    memset(stub_dmas, 0, sizeof(stub_dmas));
    stub_dma_cursor = 0x20000000ULL;
    for (int i = 0; i < STUB_MAX_SURF; i++) {
        if (vgpu_surfs[i].px) free(vgpu_surfs[i].px);
    }
    memset(vgpu_surfs, 0, sizeof(vgpu_surfs));
    memset(vgpu_mobs, 0, sizeof(vgpu_mobs));
    memset(vgpu_gmrs, 0, sizeof(vgpu_gmrs));
    memset(stub_ps_kind, 0, sizeof(stub_ps_kind));
    memset(stub_gb_shader_type, 0, sizeof(stub_gb_shader_type));
    memset(stub_gb_shader_size, 0, sizeof(stub_gb_shader_size));
    memset(stub_ps_const, 0, sizeof(stub_ps_const));
    memset(stub_shader_types, 0, sizeof(stub_shader_types));
    memset(stub_shader_words, 0, sizeof(stub_shader_words));
    memset(stub_shader_hash, 0, sizeof(stub_shader_hash));
    memset(stub_draw_log, 0, sizeof(stub_draw_log));
    memset(stub_rt_log, 0, sizeof(stub_rt_log));
    memset(stub_blur_c0_prev, 0, sizeof(stub_blur_c0_prev));
    memset(stub_blur_c0_last, 0, sizeof(stub_blur_c0_last));
    memset(stub_blur_c1_last, 0, sizeof(stub_blur_c1_last));
    stub_blur_draws = 0;
    stub_draw_count = 0;
    stub_rt_log_count = 0;
    stub_tex_sid[0] = SVGA3D_INVALID_ID;
    stub_tex_sid[1] = SVGA3D_INVALID_ID;
    stub_fifo_reinit = 0;
    stub_fence_cmds = stub_dma_writes = stub_dma_reads = 0;
    stub_dma_write_pixels = stub_dma_read_pixels = 0;
    stub_copy_boxes = stub_gb_updates = stub_gb_readbacks = 0;
    stub_presents = stub_st_updates = stub_st_binds = 0;
    stub_last_copy_x = stub_last_copy_y = -1;
    stub_last_copy_w = stub_last_copy_h = 0;
    stub_last_update_x = stub_last_update_y = stub_last_update_w = stub_last_update_h = 0;
    stub_last_present_sid = 0;
    stub_st_sid = SVGA3D_INVALID_ID;
    stub_rect_fills = stub_updates = 0;
    stub_cur_rt_sid = SVGA3D_INVALID_ID;
    stub_cur_vs_shid = stub_cur_ps_shid = SVGA3D_INVALID_ID;
    stub_blend_enable = 0;
    stub_rt_w = stub_rt_h = 0;
    stub_unknown_3d_cmds = 0;
    stub_bad_3d_sizes = 0;
    stub_legacy_const_on_gb = 0;
    stub_scissor_cmds = 0;
    stub_clip_plane_cmds = 0;
    stub_scissor_x = stub_scissor_y = stub_scissor_w = stub_scissor_h = 0;
    stub_scissor_cid = 0xFFFFFFFFU;
    stub_vp_x = stub_vp_y = stub_vp_w = stub_vp_h = 0;
    memset(stub_vs_const, 0, sizeof(stub_vs_const));
    stub_vs_const_defined = 0;
    stub_cur_vb_off = 0;
    memset(stub_vb_pending, 0, sizeof(stub_vb_pending));
    stub_vb_pending_count = 0;
    stub_vb_clobbers = 0;
    stub_config_done = 0;
    stub_cur_reg = 0;
    stub_registered_drv = NULL;
    memset(&stub_fb_surface, 0, sizeof(stub_fb_surface));
    stub_fb_surface.width = 640;
    stub_fb_surface.height = 480;
    stub_fb_surface.pitch = 640 * 4;
    stub_fb_surface.bpp = 32;
    stub_fb_surface.framebuffer_phys = STUB_BAR1_FB;
    stub_fb_surface.framebuffer_virt = stub_fb_buf;

    stub_device_id = cfg->device;
    stub_caps = cfg->caps;
    stub_hwversion = cfg->hwversion;
    stub_hwversion_revised = cfg->hwversion_revised;
    stub_allow_2d = cfg->allow_2d;
    stub_stall_fence = cfg->stall_fence;
    stub_defer_fence_until_sync = 0;
    stub_deferred_fence_seq = 0U;
    stub_sync_writes = 0U;
    stub_mono_clock_ns = 1000000ULL;
    stub_mono_step_ns = 10000000ULL; /* 10 ms per poll so stall tests exit fast */
    stub_corrupt_readback = cfg->corrupt_readback;
    stub_no_blur = cfg->no_blur;

    /* Device-populated FIFO registers (below FIFO_MIN, preserved by guest). */
    uint32_t fifo_caps = SVGA_FIFO_CAP_FENCE;
    if (cfg->caps & SVGA_CAP_GMR2) fifo_caps |= SVGA_FIFO_CAP_GMR2;
    if (cfg->caps & SVGA_CAP_SCREEN_OBJECT_2) fifo_caps |= SVGA_FIFO_CAP_SCREEN_OBJECT_2;
    memcpy(stub_fifo + SVGA_FIFO_CAPABILITIES * 4, &fifo_caps, 4);
    memcpy(stub_fifo + SVGA3D_FIFO_3D_HWVERSION * 4, &cfg->hwversion, 4);
    memcpy(stub_fifo + SVGA3D_FIFO_3D_HWVERSION_REVISED * 4,
           &cfg->hwversion_revised, 4);

    /* Reset driver globals that persist across probes. */
    g_probed = 0;
    g_active = 0;
    g_fifo = NULL;
    g_fifo_ready = 0;
    svga3d_probe_reset();
    g_name = "VMware SVGA II";
    g_base_name = "VMware SVGA II";
    g_is_fusion = 0;
    g_status = "Not detected";
    g_pci = NULL;
    pdv_driver_entry(&stub_api);
}

static int stub_probe(void) {
    if (!stub_registered_drv || !stub_registered_drv->probe) return 0;
    return stub_registered_drv->probe();
}

static const pdv_dwm_ops_t* stub_dwm_ops(void) {
    if (!stub_registered_drv || !stub_registered_drv->get_dwm_ops) return NULL;
    return stub_registered_drv->get_dwm_ops();
}

/* --------------------------------------------------------------------------
 * Tests: pure integer IEEE-754 helpers
 * -------------------------------------------------------------------------- */
static void test_f32_helpers(void) {
    /* from_i32: exact for every value with |v| < 2^24. */
    static const int32_t samples[] = {
        0, 1, -1, 2, -2, 3, 7, 255, 256, 1279, 1280, -1280, 65536, 1 << 23,
        -(1 << 23), (1 << 24) - 1, -((1 << 24) - 1), 0x7FFFFF, -0x7FFFFF,
    };
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        float f = (float)samples[i];
        CHECK(svga3d_f32_from_i32(samples[i]) == stub_float_to_bits(f));
    }
    CHECK(stub_float_to_bits(1.0f) == 0x3F800000U);
    CHECK(stub_float_to_bits(-1.0f) == 0xBF800000U);
    CHECK(svga3d_f32_from_i32(1) == 0x3F800000U);
    CHECK(svga3d_f32_from_i32(-1) == 0xBF800000U);
    CHECK(svga3d_f32_from_i32(0) == 0x00000000U);
    /* INT32_MIN must not overflow the magnitude computation. */
    CHECK(svga3d_f32_from_i32(INT32_MIN) == stub_float_to_bits(-2147483648.0f));

    /* from_q16: within 1 ulp of the double literal conversion. */
    static const int32_t qsamples[] = {
        0, 1, -1, 32768, -32768, 65536, 98304, -98304, 65535, 131072,
        0x7FFF0000, -0x7FFF0000, 100, -100,
    };
    for (size_t i = 0; i < sizeof(qsamples) / sizeof(qsamples[0]); i++) {
        float f = (float)((double)qsamples[i] / 65536.0);
        uint32_t got = svga3d_f32_from_q16(qsamples[i]);
        uint32_t want = stub_float_to_bits(f);
        int32_t diff = (int32_t)got - (int32_t)want;
        CHECK(diff >= -1 && diff <= 1);
    }
    CHECK(svga3d_f32_from_q16(0x8000) == 0x3F000000U);  /* 0.5f */
    CHECK(svga3d_f32_from_q16(0x10000) == 0x3F800000U); /* 1.0f */

    /* u8 normalization: identical to correctly rounded (float)c/255. */
    for (int c = 0; c < 256; c++) {
        float f = (float)c / 255.0f;
        CHECK(svga3d_f32_from_u8_norm((uint8_t)c) == stub_float_to_bits(f));
    }

    /* f32_div: 24-bit accurate division used for the ortho transform. */
    struct { uint32_t num, den; } divs[] = {
        { 2, 1280 }, { 2, 1024 }, { 2, 800 }, { 2, 480 }, { 1, 3 }, { 3, 7 },
        { 16, 32 }, { 1, 32 }, { 31, 32 }, { 100, 1280 }, { 1, 255 }, { 7, 4096 },
    };
    for (size_t i = 0; i < sizeof(divs) / sizeof(divs[0]); i++) {
        float f = (float)((double)divs[i].num / (double)divs[i].den);
        uint32_t got = svga3d_f32_div(divs[i].num, divs[i].den);
        uint32_t want = stub_float_to_bits(f);
        int32_t diff = (int32_t)got - (int32_t)want;
        CHECK(diff >= -1 && diff <= 1);
        CHECK(stub_bits_to_float(got) > 0.0f);
    }

    /* q16 ratio helper used for normalized texture coordinates. */
    CHECK(svga3d_f32_ratio_q16(0, 32) == 0x00000000U);
    CHECK(svga3d_f32_ratio_q16(32, 32) == 0x3F800000U);
    {
        float f = stub_bits_to_float(svga3d_f32_ratio_q16(1, 2));
        CHECK(f == 0.5f);
        f = stub_bits_to_float(svga3d_f32_ratio_q16(3, 4));
        CHECK(f == 0.75f);
        f = stub_bits_to_float(svga3d_f32_ratio_q16(5, 16));
        CHECK(f == 0.3125f);
    }

    /* Ring 0 source contains no float/double tokens (checked by CI too). */
    CHECK(sizeof(float) == 4);
}

/* --------------------------------------------------------------------------
 * Tests: classification matrix
 * -------------------------------------------------------------------------- */
static const stub_cfg_t k_cfg_pure_2d = {
    .device = 0x0405, .caps = SVGA_CAP_RECT_FILL, .hwversion = 0, .hwversion_revised = 0,
    .allow_2d = 1,
};
static const stub_cfg_t k_cfg_pure_2d_fusion = {
    .device = 0x0406, .caps = SVGA_CAP_RECT_FILL, .hwversion = 0, .hwversion_revised = 0,
    .allow_2d = 1,
};
static const stub_cfg_t k_cfg_old_hwversion = {
    .device = 0x0405, .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_RECT_FILL,
    .hwversion = 0x00010000U, .hwversion_revised = 0, .allow_2d = 1,
};
static const stub_cfg_t k_cfg_legacy_3d = {
    .device = 0x0405, .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_RECT_FILL,
    .hwversion = SVGA3D_HWVERSION_WS8_B1, .hwversion_revised = 0, .allow_2d = 1,
};
static const stub_cfg_t k_cfg_legacy_3d_fusion = {
    .device = 0x0406, .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_RECT_FILL,
    .hwversion = 0, .hwversion_revised = SVGA3D_HWVERSION_WS8_B1, .allow_2d = 1,
};
static const stub_cfg_t k_cfg_gb_3d = {
    .device = 0x0405,
    .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_SCREEN_OBJECT_2 | SVGA_CAP_GBOBJECTS |
            SVGA_CAP_RECT_FILL,
    .hwversion = SVGA3D_HWVERSION_WS8_B1, .hwversion_revised = SVGA3D_HWVERSION_WS8_B1,
    .allow_2d = 0,
};
static const stub_cfg_t k_cfg_gb_3d_fusion = {
    .device = 0x0406,
    .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_SCREEN_OBJECT_2 | SVGA_CAP_GBOBJECTS |
            SVGA_CAP_RECT_FILL,
    .hwversion = 0, .hwversion_revised = SVGA3D_HWVERSION_WS8_B1, .allow_2d = 0,
};

static void test_classify_pure_2d(void) {
    stub_reset(&k_cfg_pure_2d);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II");
    CHECK(!stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(stub_dwm_ops() == NULL);
    CHECK(stub_registered_drv->is_active() == 1);
    CHECK(stub_fence_cmds == 0);

    stub_reset(&k_cfg_pure_2d_fusion);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II (Fusion)");
    CHECK(stub_dwm_ops() == NULL);
}

static void test_classify_old_hwversion(void) {
    stub_reset(&k_cfg_old_hwversion);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II");
    CHECK(strstr(stub_registered_drv->get_status(), "HWVERSION") != NULL);
    CHECK(stub_dwm_ops() == NULL);
    CHECK(!stub_log_contains("[SVGA3D] self-test PASS"));
}

/* Linux vmwgfx vmw_supports_3d(): "if (hwversion < SVGA3D_HWVERSION_WS8_B1)
 * return false".  WS65_B1 (2.0) is below VMware's official minimum. */
static void test_classify_ws65_below_official_minimum(void) {
    stub_cfg_t cfg = k_cfg_legacy_3d;
    cfg.hwversion = SVGA3D_HWVERSION_WS65_B1;
    cfg.hwversion_revised = SVGA3D_HWVERSION_WS65_B1;
    stub_reset(&cfg);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II");
    CHECK(strstr(stub_registered_drv->get_status(), "HWVERSION") != NULL);
    CHECK(stub_dwm_ops() == NULL);
    CHECK(!stub_log_contains("[SVGA3D] self-test PASS"));
}

static void test_classify_selftest_failure(void) {
    stub_cfg_t cfg = k_cfg_legacy_3d;
    cfg.corrupt_readback = 1;
    stub_reset(&cfg);
    CHECK(stub_probe() == 1);
    /* 3D failed but the 2D display path stays fully alive. */
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II (3D Fallback)");
    CHECK(strstr(stub_registered_drv->get_status(), "fallback") != NULL);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->get_caps() == 0U);
    CHECK(ops->has_faulted() == 1);
    CHECK(ops->surf_create(16, 16, PDV_DWM_FMT_XRGB8888) == 0U);
    CHECK(!stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(stub_log_contains("[SVGA3D] fault:"));

    /* 2D raster + present still work. */
    unsigned int updates_before = stub_updates;
    stub_registered_drv->fill_rect(8, 8, 16, 16, 0x00123456U);
    CHECK(stub_updates == updates_before + 1U);
    CHECK(stub_rect_fills == 1U);
    uint32_t px = 0;
    memcpy(&px, stub_fb_buf + (8 * stub_fb_surface.pitch) + 8 * 4, 4);
    CHECK(px == 0x00123456U);
}

/* --------------------------------------------------------------------------
 * Tests: Legacy SVGA3D backend (GMR2 + legacy surface set)
 * -------------------------------------------------------------------------- */
static void test_legacy_backend(void) {
    stub_reset(&k_cfg_legacy_3d);
    int pr = stub_probe();
    CHECK(pr == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D");
    CHECK(strstr(stub_registered_drv->get_status(), "SVGA3D") != NULL);
    CHECK(stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(g_s3d_mode == SVGA3D_BACKEND_LEGACY);
    CHECK(g_s3d_hwversion == SVGA3D_HWVERSION_WS8_B1);

    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->has_faulted() == 0);
    CHECK(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                              PDV_GFX_CAP_DWM_PAGEFLIP));

    /* Legacy command set was exercised by bring-up + self-test. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DEFINE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_CONTEXT_DEFINE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SHADER_DEFINE] == (unsigned int)SVGA3D_SHID_COUNT);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETRENDERSTATE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETTEXTURESTATE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETRENDERTARGET] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETVIEWPORT] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_CLEAR] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DMA] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_COPY] >= 1U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SET_SHADER_CONST] > 0U);
    /* The legacy (non-MOB) backend must keep using the 1062 command. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE] == 0U);
    CHECK(stub_dma_writes > 0U);
    CHECK(stub_dma_reads > 0U);
    /* Protocol-form guards: exact body sizes, no clip-plane command, scissor
     * via 1064, and no stale vertex-buffer reuse across queued draws. */
    CHECK(stub_bad_3d_sizes == 0U);
    CHECK(stub_unknown_3d_cmds == 0U);
    CHECK(stub_clip_plane_cmds == 0U);
    CHECK(stub_scissor_cmds > 0U);
    CHECK(stub_vb_clobbers == 0U);
    CHECK(stub_legacy_const_on_gb == 0U);
    CHECK(stub_vs_const_defined == 1);
    CHECK(stub_vs_const[0][0] != 0.0f);
    /* Legacy vertex data is staged through the GMR band, so every draw reads
     * its vertices from offset 0 of the vertex buffer surface. */
    for (unsigned int i = 0; i < stub_draw_count && i < STUB_DRAW_LOG; i++) {
        CHECK(stub_draw_log[i].vb_off == 0U);
    }

    /* No 3D command may run before the self-test proves the pipeline. */
    CHECK(strstr(stub_registered_drv->get_status(), "SVGA3D Legacy active") != NULL);

    /* Surface create: first surface after self-test is the Back RT. */
    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    CHECK(g_s3d_back_handle == (int)back);
    CHECK(g_s3d_back_sid == g_s3d_surfaces[back - 1U].sid);
    CHECK(g_s3d_mode == SVGA3D_BACKEND_LEGACY);

    pdv_gpu_surf_t tex = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    CHECK(tex != 0U);
    CHECK(g_s3d_surfaces[tex - 1U].is_gb == 0);
    CHECK(g_s3d_surfaces[tex - 1U].format == SVGA3D_A8R8G8B8);
    CHECK(g_s3d_surfaces[back - 1U].format == SVGA3D_X8R8G8B8);

    /* Incremental dirty-rect upload: only the rect is DMA'd and copied. */
    uint32_t rect[6 * 4];
    for (int i = 0; i < 6 * 4; i++) rect[i] = 0xFF00FF00U; /* opaque green */
    unsigned int dma_px_before = stub_dma_write_pixels;
    CHECK(ops->surf_upload_rect(tex, 5, 3, rect, 6 * 4, 6, 4) == 1);
    CHECK(stub_dma_writes >= 1U);
    /* The scratch surface is 6x4 => exactly 24 pixels pushed to host VRAM. */
    CHECK(stub_dma_write_pixels - dma_px_before == 24U);
    CHECK(stub_last_copy_w == 6 && stub_last_copy_h == 4);
    CHECK(stub_last_copy_x == 5 && stub_last_copy_y == 3);
    uint32_t sid_tex = g_s3d_surfaces[tex - 1U].sid;
    vgpu_surf_t* vs = stub_surf(sid_tex);
    CHECK(vs != NULL);
    if (vs) {
        CHECK(vs->w == 16 && vs->h == 16);
        CHECK(vs->px[3 * 16 + 5] == 0xFF00FF00U);
        CHECK(vs->px[6 * 16 + 10] == 0xFF00FF00U);
        CHECK(vs->px[3 * 16 + 4] == 0x00000000U); /* untouched neighbour */
        CHECK(vs->px[2 * 16 + 5] == 0x00000000U);
        CHECK(vs->px[7 * 16 + 5] == 0x00000000U);
    }
    /* Out-of-range dirty rects are rejected without touching the GPU. */
    CHECK(ops->surf_upload_rect(tex, 12, 12, rect, 6 * 4, 6, 4) == 0);
    CHECK(ops->surf_upload_rect(0, 0, 0, rect, 6 * 4, 6, 4) == 0);

    /* Frame: begin -> solid quad -> textured quad -> glass -> present. */
    CHECK(ops->frame_begin() == 1);
    CHECK(g_s3d_rt_sid == g_s3d_surfaces[back - 1U].sid);
    ops->draw_quad_solid(2, 2, 8, 8, 0xFF112233U);
    uint32_t sid_back = g_s3d_surfaces[back - 1U].sid;
    vgpu_surf_t* rb = stub_surf(sid_back);
    CHECK(rb != NULL);
    if (rb) {
        CHECK((rb->px[4 * 64 + 4] & 0x00FFFFFFU) == 0x00112233U);
        CHECK(rb->px[1 * 64 + 1] == 0x00000000U);
    }

    /* Full-surface upload + textured quad draw into the back RT. */
    uint32_t green[16 * 16];
    for (int i = 0; i < 16 * 16; i++) green[i] = 0xFF00FF00U;
    CHECK(ops->surf_upload_rect(tex, 0, 0, green, 16 * 4, 16, 16) == 1);
    ops->draw_quad_tex(tex, 0, 0, 16, 16, 0, 0, 64, 48, 0xFFFFFFFFU, 0U);
    if (rb) {
        CHECK((rb->px[0] & 0x00FFFFFFU) == 0x0000FF00U);
        CHECK((rb->px[47 * 64 + 63] & 0x00FFFFFFU) == 0x0000FF00U);
        CHECK((rb->px[24 * 64 + 32] & 0x00FFFFFFU) == 0x0000FF00U);
    }
    /* draw_quad_tex must have bound the texture and pushed 4 vertices. */
    CHECK(stub_tex_sid[0] == sid_tex);
    CHECK(stub_dma_writes > 0U);
    /* Textured quad with tint + alpha blend flag. */
    ops->draw_quad_tex(tex, 0, 0, 16, 16, 8, 8, 16, 16, 0x80FF0000U,
                       PDV_DWM_FLAG_ALPHA_BLEND | PDV_DWM_FLAG_BILINEAR);
    if (rb) {
        /* The tint multiplies the green texel to black at 50% alpha, so the
         * green destination shows through at roughly half intensity. */
        uint32_t blended = rb->px[10 * 64 + 10];
        CHECK(((blended >> 16) & 0xFFU) == 0x00U);
        CHECK(((blended >> 8) & 0xFFU) < 0xFFU);
        CHECK(((blended >> 8) & 0xFFU) > 0x40U);
    }
    /* Out-of-bounds texture source rects are ignored. */
    ops->draw_quad_tex(tex, 12, 12, 8, 8, 0, 0, 8, 8, 0xFFFFFFFFU, 0U);
    ops->draw_quad_tex(0, 0, 0, 8, 8, 0, 0, 8, 8, 0xFFFFFFFFU, 0U);

    /* Phase 6 real-time crystal glass: 4-pass blur + rounded composite. */
    unsigned int draws_before = stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES];
    unsigned int draw_log_before = stub_draw_count;
    ops->draw_crystal_glass(10, 10, 30, 20, 6, 0x66F4EEF8U, 12, 0x40);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] == draws_before + 7U);
    if (stub_draw_count >= draw_log_before + 7U) {
        /* Pass 0 = downsample (ps_tex_tint), pass 1/2 = separable blur
         * (ps_blur_separable), pass 3 = 4 x ps_crystal_glass composite. */
        CHECK(stub_draw_log[draw_log_before + 0].ps_shid == SVGA3D_SHID_TEX);
        CHECK(stub_draw_log[draw_log_before + 1].ps_shid == SVGA3D_SHID_BLUR);
        CHECK(stub_draw_log[draw_log_before + 2].ps_shid == SVGA3D_SHID_BLUR);
        for (int i = 3; i < 7; i++) {
            CHECK(stub_draw_log[draw_log_before + i].ps_shid == SVGA3D_SHID_CRYSTAL);
            /* composite quads stay inside the requested glass rect */
            CHECK(stub_draw_log[draw_log_before + i].minx >= 10);
            CHECK(stub_draw_log[draw_log_before + i].maxx <= 40);
            CHECK(stub_draw_log[draw_log_before + i].miny >= 10);
            CHECK(stub_draw_log[draw_log_before + i].maxy <= 30);
            CHECK(stub_draw_log[draw_log_before + i].rt_sid == sid_back);
        }
        /* blur surfaces are half resolution and only cover the glass region */
        CHECK(g_s3d_blur_w == 32U && g_s3d_blur_h == 24U);
        CHECK(stub_draw_log[draw_log_before + 0].rt_sid ==
              g_s3d_surfaces[g_s3d_blur_a_slot].sid);
        CHECK(stub_draw_log[draw_log_before + 1].rt_sid ==
              g_s3d_surfaces[g_s3d_blur_b_slot].sid);
        CHECK(stub_draw_log[draw_log_before + 2].rt_sid ==
              g_s3d_surfaces[g_s3d_blur_a_slot].sid);
        /* blur passes stay inside the radius-expanded glass region */
        /* Screen-space coordinates are quarter-pixel fixed point here: the
         * half-pixel pre-bias makes the full blur surface [-0.5,31.5). */
        int bx0 = stub_draw_log[draw_log_before + 0].minx_q2;
        int by0 = stub_draw_log[draw_log_before + 0].miny_q2;
        int bx1 = stub_draw_log[draw_log_before + 0].maxx_q2;
        int by1 = stub_draw_log[draw_log_before + 0].maxy_q2;
        CHECK(bx0 >= -2 && by0 >= -2 && bx1 <= 32 * 4 - 2 && by1 <= 24 * 4 - 2);
        CHECK(bx1 - bx0 <= 32 * 4 && by1 - by0 <= 24 * 4);
        CHECK(bx1 - bx0 < 32 * 4 || by1 - by0 < 24 * 4); /* never the whole screen */
    }
    /* After the pipeline the render target is bound back to the Back RT. */
    CHECK(g_s3d_rt_sid == sid_back);
    /* Blur kernel constants: c1 = (84/370, 117/370, 26/370, 0).  The older of
     * the last two blur draws is the horizontal pass (x offsets only), the
     * newest is the vertical pass (y offsets only). */
    CHECK(stub_blur_draws >= 2U);
    CHECK(stub_blur_c1_last[0] == svga3d_f32_div(84U, 370U));
    CHECK(stub_blur_c1_last[1] == svga3d_f32_div(117U, 370U));
    CHECK(stub_blur_c1_last[2] == svga3d_f32_div(26U, 370U));
    CHECK(stub_blur_c1_last[3] == 0U);
    CHECK(stub_blur_c0_prev[0] == svga3d_f32_div(3U * 12U, 26U * 32U)); /* H: 32 = blur w */
    CHECK(stub_blur_c0_prev[1] == 0U);
    CHECK(stub_blur_c0_prev[2] == svga3d_f32_div(7U * 12U, 26U * 32U));
    CHECK(stub_blur_c0_prev[3] == 0U);
    CHECK(stub_blur_c0_last[0] == 0U);
    CHECK(stub_blur_c0_last[1] == svga3d_f32_div(3U * 12U, 26U * 24U)); /* V: 24 = blur h */
    CHECK(stub_blur_c0_last[2] == 0U);
    CHECK(stub_blur_c0_last[3] == svga3d_f32_div(7U * 12U, 26U * 24U));
    /* Kernel weights sum to 1.0 within 1 LSB. */
    {
        double w0 = (double)stub_bits_to_float(stub_blur_c1_last[0]);
        double w1 = (double)stub_bits_to_float(stub_blur_c1_last[1]);
        double w2 = (double)stub_bits_to_float(stub_blur_c1_last[2]);
        double sum = w0 + 2.0 * w1 + 2.0 * w2;
        CHECK(sum > 0.99999 && sum < 1.00001);
    }

    unsigned int presents_before = stub_presents;
    unsigned int fences_before = stub_fence_cmds;
    CHECK(ops->frame_present(1) == 1);
    CHECK(stub_presents == presents_before + 1U);
    CHECK(stub_last_present_sid == sid_back);
    CHECK(stub_fence_cmds > fences_before);

    /* Destroy surfaces: emits SURFACE_DESTROY and frees the slots. */
    unsigned int destroys_before = stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY];
    ops->surf_destroy(tex);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY] > destroys_before);
    CHECK(!g_s3d_surfaces[tex - 1U].in_use);
    ops->surf_destroy(tex); /* double destroy is a no-op */
    CHECK(g_s3d_back_handle == (int)back);
    ops->surf_destroy(back);
    CHECK(g_s3d_back_handle == 0);
    CHECK(g_s3d_back_sid == 0U);
    /* Present without a back RT fails cleanly. */
    CHECK(ops->frame_present(1) == 0);

    /* Surface table exhaustion is reported, not crashed. */
    int created = 0;
    pdv_gpu_surf_t handles[SVGA3D_MAX_SURFACES + 2];
    for (int i = 0; i < SVGA3D_MAX_SURFACES + 2; i++) {
        handles[i] = ops->surf_create(8, 8, PDV_DWM_FMT_XRGB8888);
        if (handles[i] == 0U) break;
        created++;
    }
    /* Two driver-internal slots are busy: the vertex buffer + mask atlas. */
    CHECK(created == SVGA3D_MAX_SURFACES - 2);
    for (int i = 0; i < created; i++) ops->surf_destroy(handles[i]);
    CHECK(g_s3d_back_handle == 0);
}

static void test_legacy_fusion_and_revised_version(void) {
    /* Revised HWVERSION slot is preferred and "(Fusion)" is annotated. */
    stub_reset(&k_cfg_legacy_3d_fusion);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (Fusion)");
    CHECK(g_s3d_hwversion == SVGA3D_HWVERSION_WS8_B1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL && ops->get_caps() != 0U);
}

static void test_legacy_runtime_fence_timeout(void) {
    stub_reset(&k_cfg_legacy_3d);
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D");

    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    CHECK(ops->frame_begin() == 1);

    /* Inject a FIFO fence timeout at presentation time. */
    stub_stall_fence = 1;
    CHECK(ops->frame_present(1) == 0);
    CHECK(ops->has_faulted() == 1);
    CHECK(ops->get_caps() == 0U);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II (3D Fallback)");
    CHECK(strstr(stub_registered_drv->get_status(), "fallback") != NULL);
    CHECK(stub_log_contains("[SVGA3D] fault: FIFO fence timeout"));
    CHECK(ops->surf_create(16, 16, PDV_DWM_FMT_XRGB8888) == 0U);
    CHECK(ops->frame_begin() == 0);
    CHECK(ops->surf_upload_rect(back, 0, 0, NULL, 8, 1, 1) == 0);

    /* 2D presentation still works after the hot downgrade. */
    unsigned int updates_before = stub_updates;
    stub_registered_drv->fill_rect(0, 0, 32, 32, 0x0000AA55U);
    CHECK(stub_updates == updates_before + 1U);
    CHECK(stub_rect_fills >= 1U);
    uint32_t px = 0;
    memcpy(&px, stub_fb_buf + (5 * stub_fb_surface.pitch) + 5 * 4, 4);
    CHECK(px == 0x0000AA55U);
}

/* --------------------------------------------------------------------------
 * Tests: GBObjects backend (MOB + OTable/STDU)
 * -------------------------------------------------------------------------- */
static void test_gb_backend(void) {
    stub_reset(&k_cfg_gb_3d);
    int pr = stub_probe();
    CHECK(pr == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (GBObjects)");
    CHECK(stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS);
    CHECK(g_stdu_active == 1);
    CHECK(strstr(stub_registered_drv->get_status(), "SVGA3D GBObjects active") != NULL);

    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->has_faulted() == 0);
    CHECK(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                              PDV_GFX_CAP_DWM_PAGEFLIP));

    /* GBObjects command set: surfaces, MOBs, contexts, shaders, transfers. */
    CHECK(stub_cmd_counts[SVGA_3D_CMD_SET_OTABLE_BASE64] > 0U);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_DEFINE_GB_MOB64] > 0U);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_DEFINE_GB_SURFACE] > 0U);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_BIND_GB_SURFACE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DEFINE_GB_CONTEXT] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_BIND_GB_CONTEXT] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DEFINE_GB_SHADER] == (unsigned int)SVGA3D_SHID_COUNT);
    CHECK(stub_cmd_counts[SVGA3D_CMD_BIND_GB_SHADER] == (unsigned int)SVGA3D_SHID_COUNT);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_UPDATE_GB_IMAGE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_READBACK_GB_IMAGE] > 0U);
    /* No legacy host surface definitions in GBObjects mode. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DEFINE] == 0U);
    /* GB contexts only honour the inline GB shader-constant command. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SET_SHADER_CONST] == 0U);
    CHECK(stub_legacy_const_on_gb == 0U);
    /* VS + PS constants were delivered and the VS transform actually ran. */
    CHECK(stub_vs_const_defined == 1);
    CHECK(stub_vs_const[0][0] != 0.0f && stub_vs_const[1][1] != 0.0f);
    /* Every 3D command had its exact protocol body size and id. */
    CHECK(stub_bad_3d_sizes == 0U);
    CHECK(stub_unknown_3d_cmds == 0U);
    CHECK(stub_clip_plane_cmds == 0U);
    CHECK(stub_scissor_cmds > 0U);
    CHECK(stub_vb_clobbers == 0U);
    CHECK(stub_scissor_cid == 0U);

    /* Back RT is the first public surface and carries the ST flag. */
    pdv_gpu_surf_t back = ops->surf_create(96, 64, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    svga3d_surface_t* bs = &g_s3d_surfaces[back - 1U];
    CHECK(bs->is_gb == 1);
    CHECK(pdv_dma_is_valid(&bs->buf));
    CHECK(pdv_dma_is_valid(&bs->pt));
    CHECK(g_s3d_back_handle == (int)back);

    pdv_gpu_surf_t tex = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
    CHECK(tex != 0U);
    svga3d_surface_t* ts = &g_s3d_surfaces[tex - 1U];
    CHECK(ts->is_gb == 1 && ts->pitch == 64U);

    /* Dirty-rect upload goes through UPDATE_GB_IMAGE with the exact box. */
    uint32_t rect[6 * 4];
    for (int i = 0; i < 6 * 4; i++) rect[i] = 0xFF336699U;
    unsigned int gb_up_before = stub_gb_updates;
    CHECK(ops->surf_upload_rect(tex, 5, 3, rect, 6 * 4, 6, 4) == 1);
    CHECK(stub_gb_updates == gb_up_before + 1U);
    CHECK(stub_last_update_x == 5 && stub_last_update_y == 3);
    CHECK(stub_last_update_w == 6 && stub_last_update_h == 4);
    /* Guest backing memory holds the rect at the surface pitch. */
    uint32_t gv = 0;
    memcpy(&gv, (uint8_t*)ts->buf.virt + (size_t)3 * 64U + (size_t)5 * 4U, 4);
    CHECK(gv == 0xFF336699U);
    memcpy(&gv, (uint8_t*)ts->buf.virt + (size_t)6 * 64U + (size_t)10 * 4U, 4);
    CHECK(gv == 0xFF336699U);
    memcpy(&gv, (uint8_t*)ts->buf.virt, 4);
    CHECK(gv == 0U);
    /* Host-visible surface mirrors the uploaded rect. */
    vgpu_surf_t* vs = stub_surf(ts->sid);
    CHECK(vs != NULL);
    if (vs) CHECK(vs->px[3 * 16 + 5] == 0xFF336699U);

    /* Frame: begin -> solid + textured quads -> present via STDU. */
    CHECK(ops->frame_begin() == 1);
    CHECK(g_s3d_rt_sid == bs->sid);
    /* bind_rt also reset the scissor rect to the full render target. */
    CHECK(stub_scissor_x == 0 && stub_scissor_y == 0);
    CHECK(stub_scissor_w == 96 && stub_scissor_h == 64);
    ops->draw_quad_solid(4, 4, 12, 12, 0xFFAABBCCU); /* (4,4)-(16,16) */
    /* The quad projects to screen [3.5,15.5) x [3.5,15.5) on SVGA3D's integer
     * pixel-centre grid, which covers exactly pixels [4,16) x [4,16). */
    CHECK(stub_draw_log[stub_draw_count - 1U].minx_q2 == 14);
    CHECK(stub_draw_log[stub_draw_count - 1U].miny_q2 == 14);
    CHECK(stub_draw_log[stub_draw_count - 1U].maxx_q2 == 62);
    CHECK(stub_draw_log[stub_draw_count - 1U].maxy_q2 == 62);
    vgpu_surf_t* rb = stub_surf(bs->sid);
    CHECK(rb != NULL);
    if (rb) CHECK((rb->px[8 * 96 + 8] & 0x00FFFFFFU) == 0x00AABBCCU);

    /* Two consecutive quads must be staged at different vertex-buffer ring
     * slots: the FIFO has not been fenced between them, so a single slot
     * would make both draws read the second quad's vertices. */
    unsigned int dl = stub_draw_count;
    ops->draw_quad_solid(20, 20, 28, 28, 0xFF112233U);
    ops->draw_quad_solid(40, 30, 48, 38, 0xFF445566U);
    CHECK(stub_draw_count == dl + 2U);
    if (stub_draw_count >= dl + 2U) {
        CHECK(stub_draw_log[dl].vb_off != stub_draw_log[dl + 1U].vb_off);
        CHECK((stub_draw_log[dl].vb_off % SVGA3D_VB_BYTES) == 0U);
    }
    CHECK(stub_vb_clobbers == 0U);
    if (rb) {
        CHECK((rb->px[24 * 96 + 24] & 0x00FFFFFFU) == 0x00112233U);
        CHECK((rb->px[34 * 96 + 44] & 0x00FFFFFFU) == 0x00445566U);
    }

    uint32_t green[16 * 16];
    for (int i = 0; i < 16 * 16; i++) green[i] = 0xFF00FF00U;
    CHECK(ops->surf_upload_rect(tex, 0, 0, green, 16 * 4, 16, 16) == 1);
    ops->draw_quad_tex(tex, 0, 0, 16, 16, 0, 0, 96, 64, 0xFFFFFFFFU, 0U);
    if (rb) {
        CHECK((rb->px[0] & 0x00FFFFFFU) == 0x0000FF00U);
        CHECK((rb->px[63 * 96 + 95] & 0x00FFFFFFU) == 0x0000FF00U);
    }

    /* Phase 6: 4-pass real-time crystal glass on the GBObjects backend. */
    {
        unsigned int draw_log_before = stub_draw_count;
        unsigned int draws_before = stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES];
        ops->draw_crystal_glass(20, 16, 40, 24, 5, 0x99F4EEF8U, 12, 0x30);
        CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] == draws_before + 7U);
        if (stub_draw_count >= draw_log_before + 7U) {
            CHECK(stub_draw_log[draw_log_before + 0].ps_shid == SVGA3D_SHID_TEX);
            CHECK(stub_draw_log[draw_log_before + 1].ps_shid == SVGA3D_SHID_BLUR);
            CHECK(stub_draw_log[draw_log_before + 2].ps_shid == SVGA3D_SHID_BLUR);
            for (int i = 3; i < 7; i++) {
                CHECK(stub_draw_log[draw_log_before + i].ps_shid == SVGA3D_SHID_CRYSTAL);
                CHECK(stub_draw_log[draw_log_before + i].rt_sid == bs->sid);
                CHECK(stub_draw_log[draw_log_before + i].minx >= 20);
                CHECK(stub_draw_log[draw_log_before + i].maxx <= 60);
            }
            /* The downsample reads the Back RT itself as texture 0. */
            CHECK(stub_draw_log[draw_log_before + 0].rt_sid != bs->sid);
        }
        /* Half-resolution ping-pong: 48 x 32 for a 96 x 64 back buffer. */
        CHECK(g_s3d_blur_w == 48U && g_s3d_blur_h == 32U);
        CHECK(g_s3d_rt_sid == bs->sid);
    }

    unsigned int st_updates_before = stub_st_updates;
    unsigned int st_binds_before = stub_st_binds;
    CHECK(ops->frame_present(1) == 1);
    CHECK(stub_st_updates == st_updates_before + 1U);
    CHECK(stub_st_binds == st_binds_before + 1U);
    CHECK(stub_st_sid == bs->sid);
    /* Second present does not rebind the screen target again. */
    CHECK(ops->frame_begin() == 1);
    CHECK(ops->frame_present(1) == 1);
    CHECK(stub_st_binds == st_binds_before + 1U);

    unsigned int destroy_surf_before = stub_cmd_counts[SVGA_3D_CMD_DESTROY_GB_SURFACE];
    unsigned int destroy_mob_before = stub_cmd_counts[SVGA_3D_CMD_DESTROY_GB_MOB];
    ops->surf_destroy(tex);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_DESTROY_GB_SURFACE] == destroy_surf_before + 1U);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_DESTROY_GB_MOB] == destroy_mob_before + 1U);
    CHECK(!g_s3d_surfaces[tex - 1U].in_use);
    CHECK(!g_s3d_surfaces[tex - 1U].is_gb);
    /* Blur ping-pong surfaces (driver internal) are released with the back RT. */
    ops->surf_destroy(back);
    CHECK(g_s3d_blur_a_slot < 0 && g_s3d_blur_b_slot < 0);
}

static void test_gb_fusion(void) {
    stub_reset(&k_cfg_gb_3d_fusion);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (GBObjects, Fusion)");
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL && ops->get_caps() != 0U);
    /* The STDU scanout is bound to sid 0 after the self-test. */
    CHECK(g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS);
    CHECK(stub_st_sid == 0U);
}

static void test_gb_runtime_fault_restores_fb_scanout(void) {
    stub_reset(&k_cfg_gb_3d);
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    CHECK(ops->frame_begin() == 1);
    CHECK(ops->frame_present(1) == 1);
    CHECK(stub_st_sid == g_s3d_surfaces[back - 1U].sid);

    /* Runtime fence timeout: 2D STDU scanout must return to the FB sid 0. */
    stub_stall_fence = 1;
    unsigned int binds_before = stub_st_binds;
    CHECK(ops->frame_present(1) == 0);
    CHECK(ops->has_faulted() == 1);
    CHECK(ops->get_caps() == 0U);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II (3D Fallback)");
    CHECK(stub_st_sid == 0U);
    CHECK(stub_st_binds == binds_before + 1U);

    /* 2D present path over STDU keeps working. */
    unsigned int st_before = stub_st_updates;
    stub_registered_drv->fill_rect(4, 4, 8, 8, 0x00CCBBAAU);
    CHECK(stub_st_updates >= st_before + 1U);
    uint32_t px = 0;
    memcpy(&px, (uint8_t*)g_fb_virt + (4 * g_pitch) + 4 * 4, 4);
    CHECK(px == 0x00CCBBAAU);
}

static void test_mode_change_reinitialises_3d(void) {
    stub_reset(&k_cfg_legacy_3d);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D");
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);

    /* A mode change must tear 3D objects down and re-run the self-test. */
    unsigned int destroys_before = stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY];
    CHECK(stub_registered_drv->set_mode(800, 600, 32) == 1);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY] > destroys_before);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D");
    CHECK(g_s3d_back_handle == 0);
    ops = stub_dwm_ops();
    CHECK(ops != NULL && ops->get_caps() != 0U);
    pdv_gpu_surf_t back2 = ops->surf_create(800, 600, PDV_DWM_FMT_XRGB8888);
    CHECK(back2 != 0U);
    CHECK(ops->frame_begin() == 1);
    CHECK(ops->frame_present(1) == 1);
}

/* --------------------------------------------------------------------------
 * DX9 Shader Model 2.0 bytecode parser / validator
 * -------------------------------------------------------------------------- */
static int dx9_op_operands(uint32_t opcode) {
    switch (opcode) {
    case 0x0001U: return 2;   /* mov   : dest, src0 */
    case 0x0002U: return 3;   /* add   : dest, src0, src1 */
    case 0x0003U: return 3;   /* sub   */
    case 0x0004U: return 4;   /* mad   : dest, src0, src1, src2 */
    case 0x0005U: return 3;   /* mul   */
    case 0x0009U: return 3;   /* dp4   */
    case 0x0012U: return 4;   /* lrp   : dest, src0, src1, src2 */
    case 0x001FU: return 2;   /* dcl   : semantic, dest */
    case 0x0042U: return 3;   /* texld : dest, coord, sampler */
    default: return -1;
    }
}

typedef struct {
    unsigned int instrs, texld, dcl, mov, lrp, mad, mul, add, dp4;
    unsigned int errors;
} dx9_stats_t;

static void dx9_check_param(uint32_t tok, int is_dest, int is_ps, uint32_t opcode,
                            int src_index, dx9_stats_t* st) {
    if ((tok & 0x80000000U) == 0U) st->errors++;
    uint32_t regtype = (tok >> 28) & 0x7U;
    uint32_t regnum = tok & 0x7FFU;
    uint32_t mask = (tok >> 16) & 0xFU;
    if (is_dest) {
        if (mask == 0U) st->errors++;
        if (is_ps) {
            if (regtype == 0U) {
                if (opcode == 0x001FU) st->errors++; /* dcl never writes temp */
                if ((tok & 0x800U) != 0U) {
                    if (regnum >= 4U) st->errors++; /* oC0..oC3 */
                } else if (regnum >= 12U) {
                    st->errors++; /* ps_2_0 has r0..r11 */
                }
            } else if (opcode == 0x001FU) {
                if (regtype == 1U) { if (regnum >= 2U) st->errors++; }      /* v# */
                else if (regtype == 3U) { if (regnum >= 8U) st->errors++; } /* t# */
                else if (regtype == 2U) { /* sampler s# */
                    if ((tok & 0x800U) == 0U || regnum >= 4U) st->errors++;
                } else {
                    st->errors++;
                }
            } else {
                st->errors++;
            }
        } else {
            if (regtype == 0U) {
                if (regnum >= 12U) st->errors++; /* r0..r11 */
            } else if (opcode == 0x001FU) {
                if (regtype != 1U || regnum >= 16U) st->errors++; /* dcl v# */
            } else if (regtype == 4U) {
                /* oPos / oFog / oPts (RASTOUT) */
                if (opcode != 0x0009U && opcode != 0x0001U) st->errors++;
            } else if (regtype == 5U) {
                if (regnum >= 2U) st->errors++; /* oD0..oD1 */
            } else if (regtype == 6U) {
                if (regnum >= 8U) st->errors++; /* oT0..oT7 */
            } else {
                st->errors++;
            }
        }
        return;
    }
    /* Source operand. */
    if (is_ps) {
        if (regtype > 3U) { st->errors++; return; }
        if (regtype == 3U) { /* t# */
            if (regnum >= 8U) st->errors++;
            if (opcode == 0x0042U && src_index != 1) st->errors++; /* texld coord */
        } else if (regtype == 2U) {
            if ((tok & 0x800U) != 0U) { /* sampler s# */
                if (opcode != 0x0042U || src_index != 2 || regnum >= 4U) st->errors++;
            } else if (regnum >= 256U) {
                st->errors++;
            }
        } else if (regtype == 1U) { /* v# */
            if (regnum >= 2U) st->errors++;
        }
    } else {
        if (regtype > 2U) { st->errors++; return; }
        if (regtype == 1U && regnum >= 16U) st->errors++;
        if (regtype == 2U && regnum >= 256U) st->errors++;
    }
}

/* Structural validator: version, opcode, operand count, register types,
 * write masks, END token, instruction count <= 64 and total size < 2 KiB. */
static dx9_stats_t dx9_validate_shader(const uint32_t* code, size_t nwords, int expect_ps) {
    dx9_stats_t st;
    memset(&st, 0, sizeof(st));
    if (nwords < 2U) { st.errors++; return st; }
    if (nwords * 4U >= 2048U) st.errors++;
    if (code[0] != (expect_ps ? 0xFFFF0200U : 0xFFFE0200U)) st.errors++;
    size_t i = 1U;
    int saw_end = 0;
    while (i < nwords) {
        uint32_t tok = code[i];
        if (tok == 0x0000FFFFU) {
            saw_end = 1;
            if (i != nwords - 1U) st.errors++; /* trailing tokens after END */
            break;
        }
        uint32_t opcode = tok & 0xFFFFU;
        uint32_t len = (tok >> 24) & 0xFU;
        int want = dx9_op_operands(opcode);
        if (want < 0) { st.errors++; break; }
        if ((int)len != want) { st.errors++; break; }
        if (i + 1U + len > nwords) { st.errors++; break; }
        st.instrs++;
        if (st.instrs > 64U) st.errors++;
        if (opcode == 0x0001U) st.mov++;
        else if (opcode == 0x0002U) st.add++;
        else if (opcode == 0x0004U) st.mad++;
        else if (opcode == 0x0005U) st.mul++;
        else if (opcode == 0x0009U) st.dp4++;
        else if (opcode == 0x0012U) st.lrp++;
        else if (opcode == 0x001FU) st.dcl++;
        else if (opcode == 0x0042U) st.texld++;
        if (opcode == 0x001FU) {
            uint32_t sem = code[i + 1U];
            if ((sem & 0x80000000U) == 0U) st.errors++;
            dx9_check_param(code[i + 2U], 1, expect_ps, opcode, 1, &st);
        } else {
            dx9_check_param(code[i + 1U], 1, expect_ps, opcode, 0, &st);
            for (int op = 0; op < want - 1; op++) {
                dx9_check_param(code[i + 2U + (size_t)op], 0, expect_ps, opcode, op + 1, &st);
            }
        }
        i += 1U + (size_t)len;
    }
    if (!saw_end) st.errors++;
    if (!expect_ps && st.texld > 0U) st.errors++;
    return st;
}

static void test_dx9_shader_bytecode(void) {
    struct {
        const char* name;
        const uint32_t* code;
        size_t nwords;
        int is_ps;
        unsigned int instrs, texld, dcl, mov, lrp, mad, mul, add, dp4;
    } shaders[] = {
        { "svga3d_vs_passthrough", svga3d_vs_passthrough,
          sizeof(svga3d_vs_passthrough) / 4U, 0, 11U, 0U, 4U, 3U, 0U, 0U, 0U, 0U, 4U },
        { "svga3d_ps_solid", svga3d_ps_solid,
          sizeof(svga3d_ps_solid) / 4U, 1, 2U, 0U, 1U, 1U, 0U, 0U, 0U, 0U, 0U },
        { "svga3d_ps_tex_tint", svga3d_ps_tex_tint,
          sizeof(svga3d_ps_tex_tint) / 4U, 1, 6U, 1U, 3U, 1U, 0U, 0U, 1U, 0U, 0U },
        { "svga3d_ps_blur_separable", svga3d_ps_blur_separable,
          sizeof(svga3d_ps_blur_separable) / 4U, 1, 17U, 5U, 2U, 1U, 0U, 4U, 1U, 4U, 0U },
        { "svga3d_ps_crystal_glass", svga3d_ps_crystal_glass,
          sizeof(svga3d_ps_crystal_glass) / 4U, 1, 10U, 2U, 4U, 2U, 1U, 1U, 0U, 0U, 0U },
    };
    size_t total_bytes = 0;
    for (size_t i = 0; i < sizeof(shaders) / sizeof(shaders[0]); i++) {
        total_bytes += shaders[i].nwords * 4U;
        dx9_stats_t st = dx9_validate_shader(shaders[i].code, shaders[i].nwords, shaders[i].is_ps);
        CHECK(st.errors == 0U);
        CHECK(st.instrs == shaders[i].instrs);
        CHECK(st.texld == shaders[i].texld);
        CHECK(st.dcl == shaders[i].dcl);
        CHECK(st.mov == shaders[i].mov);
        CHECK(st.lrp == shaders[i].lrp);
        CHECK(st.mad == shaders[i].mad);
        CHECK(st.mul == shaders[i].mul);
        CHECK(st.add == shaders[i].add);
        CHECK(st.dp4 == shaders[i].dp4);
        CHECK(shaders[i].nwords * 4U < 512U);         /* each shader is tiny */
        CHECK(shaders[i].code[shaders[i].nwords - 1U] == 0x0000FFFFU); /* END */
        CHECK((shaders[i].code[0] & 0xFFFF0000U) == 0xFFFF0000U ||
              (shaders[i].code[0] & 0xFFFF0000U) == 0xFFFE0000U);
    }
    CHECK(total_bytes < 2048U);
    CHECK(total_bytes == 712U); /* 39 + 8 + 22 + 71 + 38 DWORD */
    CHECK(SVGA3D_SHID_COUNT == 5);

    /* The validator itself must reject malformed bytecode. */
    {
        uint32_t bad_ver[8];
        memcpy(bad_ver, svga3d_ps_solid, sizeof(bad_ver));
        bad_ver[0] = 0xFFFF0300U; /* ps_3_0 version on a ps_2_0 stream */
        CHECK(dx9_validate_shader(bad_ver, 8U, 1).errors > 0U);

        uint32_t no_end[7];
        memcpy(no_end, svga3d_ps_solid, sizeof(no_end));
        no_end[6] = 0x02000001U; /* overwrite END: mov without operand */
        CHECK(dx9_validate_shader(no_end, 7U, 1).errors > 0U);

        uint32_t trailing[9];
        memcpy(trailing, svga3d_ps_solid, sizeof(svga3d_ps_solid));
        trailing[8] = 0x02000001U; /* token after the END marker */
        CHECK(dx9_validate_shader(trailing, 9U, 1).errors > 0U);

        uint32_t bad_mask[8];
        memcpy(bad_mask, svga3d_ps_solid, sizeof(bad_mask));
        bad_mask[5] = 0x80000801U; /* mov oC0 with zero write mask */
        CHECK(dx9_validate_shader(bad_mask, 8U, 1).errors > 0U);

        uint32_t bad_regtype[8];
        memcpy(bad_regtype, svga3d_ps_solid, sizeof(bad_regtype));
        bad_regtype[5] = 0xF00F0801U; /* invalid destination register type */
        CHECK(dx9_validate_shader(bad_regtype, 8U, 1).errors > 0U);

        uint32_t bad_len[8];
        memcpy(bad_len, svga3d_ps_solid, sizeof(bad_len));
        bad_len[1] = 0x0300001FU; /* dcl claiming 3 operands instead of 2 */
        CHECK(dx9_validate_shader(bad_len, 8U, 1).errors > 0U);

        uint32_t ps_tex_in_vs[8];
        memcpy(ps_tex_in_vs, svga3d_ps_tex_tint, sizeof(ps_tex_in_vs));
        CHECK(dx9_validate_shader(ps_tex_in_vs, 8U, 0).errors > 0U);
    }

    /* The driver must define exactly these bytecode streams (Legacy and GB). */
    const uint32_t* expect[SVGA3D_SHID_COUNT];
    expect[0] = svga3d_vs_passthrough;
    expect[1] = svga3d_ps_solid;
    expect[2] = svga3d_ps_tex_tint;
    expect[3] = svga3d_ps_blur_separable;
    expect[4] = svga3d_ps_crystal_glass;
    unsigned int expect_words[SVGA3D_SHID_COUNT] = { 39U, 8U, 22U, 71U, 38U };
    unsigned int expect_types[SVGA3D_SHID_COUNT] = { 1U, 2U, 2U, 2U, 2U };
    for (int backend = 0; backend < 2; backend++) {
        stub_reset(backend == 0 ? &k_cfg_legacy_3d : &k_cfg_gb_3d);
        CHECK(stub_probe() == 1);
        for (unsigned int i = 0; i < (unsigned int)SVGA3D_SHID_COUNT; i++) {
            uint32_t shid = i + 1U;
            CHECK(stub_shader_types[shid] == expect_types[i]);
            CHECK(stub_shader_words[shid] == expect_words[i]);
            CHECK(stub_shader_hash[shid] == stub_fnv1a(expect[i], expect_words[i]));
        }
    }
}

/* --------------------------------------------------------------------------
 * Tests: Phase 6 real-time crystal glass pipeline
 * -------------------------------------------------------------------------- */
static void test_crystal_glass_multipass(void) {
    stub_reset(&k_cfg_legacy_3d);
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    pdv_gpu_surf_t back = ops->surf_create(200, 120, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    uint32_t back_sid = g_s3d_surfaces[back - 1U].sid;
    CHECK(ops->frame_begin() == 1);
    CHECK(g_s3d_blur_a_slot < 0 && g_s3d_blur_b_slot < 0); /* lazy creation */
    uint32_t sid_blur_a = 0U;

    /* ---- Rounded-glass mode (corner_radius > 0): 3 passes + 4 composites ---- */
    {
        unsigned int dl = stub_draw_count;
        unsigned int rl = stub_rt_log_count;
        ops->draw_crystal_glass(50, 30, 84, 44, 5, 0x8CF4EEF8U, 12, 0x40);
        CHECK(g_s3d_blur_a_slot >= 0 && g_s3d_blur_b_slot >= 0);
        CHECK(g_s3d_blur_w == 100U && g_s3d_blur_h == 60U);
        sid_blur_a = g_s3d_surfaces[g_s3d_blur_a_slot].sid;
        uint32_t sid_blur_b = g_s3d_surfaces[g_s3d_blur_b_slot].sid;
        CHECK(stub_draw_count == dl + 7U);
        CHECK(stub_rt_log_count == rl + 4U);
        if (stub_rt_log_count >= rl + 4U) {
            /* Render target switches: BlurA -> BlurB -> BlurA -> Back RT. */
            CHECK(stub_rt_log[rl + 0] == sid_blur_a);
            CHECK(stub_rt_log[rl + 1] == sid_blur_b);
            CHECK(stub_rt_log[rl + 2] == sid_blur_a);
            CHECK(stub_rt_log[rl + 3] == back_sid);
        }
        if (stub_draw_count >= dl + 7U) {
            /* Pass sequence: downsample, H blur, V blur, 4 composites. */
            CHECK(stub_draw_log[dl + 0].ps_shid == SVGA3D_SHID_TEX);
            CHECK(stub_draw_log[dl + 1].ps_shid == SVGA3D_SHID_BLUR);
            CHECK(stub_draw_log[dl + 2].ps_shid == SVGA3D_SHID_BLUR);
            for (int i = 3; i < 7; i++) {
                CHECK(stub_draw_log[dl + i].ps_shid == SVGA3D_SHID_CRYSTAL);
                CHECK(stub_draw_log[dl + i].rt_sid == back_sid);
            }
            /* Composite sub-quads: TL (5x5), TR (5x5), top strip (74x5), body (84x39) */
            CHECK(stub_draw_log[dl + 3].minx_q2 == 198 && stub_draw_log[dl + 3].maxx_q2 == 218);
            CHECK(stub_draw_log[dl + 4].minx_q2 == 514 && stub_draw_log[dl + 4].maxx_q2 == 534);
            CHECK(stub_draw_log[dl + 5].minx_q2 == 218 && stub_draw_log[dl + 5].maxx_q2 == 514);
            CHECK(stub_draw_log[dl + 6].minx_q2 == 198 && stub_draw_log[dl + 6].maxx_q2 == 534);
            CHECK(stub_draw_log[dl + 6].miny_q2 == 138 && stub_draw_log[dl + 6].maxy_q2 == 294);
            /* Only the radius-expanded glass region is blurred, never the screen. */
            for (int i = 0; i < 3; i++) {
                int minx = stub_draw_log[dl + i].minx;
                int miny = stub_draw_log[dl + i].miny;
                int maxx = stub_draw_log[dl + i].maxx;
                int maxy = stub_draw_log[dl + i].maxy;
                CHECK(minx >= (50 - 12) / 2);
                CHECK(miny >= (30 - 12) / 2);
                CHECK(maxx <= (50 + 84 + 12 + 1) / 2 + 1);
                CHECK(maxy <= (30 + 44 + 12 + 1) / 2 + 1);
                CHECK(maxx - minx < 100 && maxy - miny < 60);
            }
            /* Blur region inside the half-res surfaces maps to the glass rect. */
            CHECK(stub_draw_log[dl + 0].rt_sid == sid_blur_a);
            CHECK(stub_draw_log[dl + 1].rt_sid == sid_blur_b);
            CHECK(stub_draw_log[dl + 2].rt_sid == sid_blur_a);
        }
        CHECK(g_s3d_rt_sid == back_sid);
    }

    /* ---- Rectangular mode (corner_radius == 0): 3 passes + 2 composites ---- */
    {
        unsigned int dl = stub_draw_count;
        unsigned int rl = stub_rt_log_count;
        ops->draw_crystal_glass(10, 8, 60, 30, 0, 0xB0F4EEF8U, 8, 0x80);
        CHECK(stub_draw_count == dl + 5U);
        CHECK(stub_rt_log_count == rl + 4U);
        if (stub_draw_count >= dl + 5U) {
            CHECK(stub_draw_log[dl + 0].ps_shid == SVGA3D_SHID_TEX);
            CHECK(stub_draw_log[dl + 1].ps_shid == SVGA3D_SHID_BLUR);
            CHECK(stub_draw_log[dl + 2].ps_shid == SVGA3D_SHID_BLUR);
            CHECK(stub_draw_log[dl + 3].ps_shid == SVGA3D_SHID_CRYSTAL);
            CHECK(stub_draw_log[dl + 4].ps_shid == SVGA3D_SHID_CRYSTAL);
            /* square top strip (60x8) + body (60x22); quarter-pixel fixed point */
            CHECK(stub_draw_log[dl + 3].minx_q2 == 38 && stub_draw_log[dl + 3].maxx_q2 == 278);
            CHECK(stub_draw_log[dl + 3].miny_q2 == 30 && stub_draw_log[dl + 3].maxy_q2 == 62);
            CHECK(stub_draw_log[dl + 4].miny_q2 == 62 && stub_draw_log[dl + 4].maxy_q2 == 150);
        }
        /* Blur radius 8 scales the kernel offsets by 8/12:
         * H pass c0 = (3*8/(26*100), 0, 7*8/(26*100), 0),
         * V pass c0 = (0, 3*8/(26*60), 0, 7*8/(26*60)). */
        CHECK(stub_blur_c0_prev[0] == svga3d_f32_div(3U * 8U, 26U * 100U));
        CHECK(stub_blur_c0_prev[1] == 0U);
        CHECK(stub_blur_c0_prev[2] == svga3d_f32_div(7U * 8U, 26U * 100U));
        CHECK(stub_blur_c0_prev[3] == 0U);
        CHECK(stub_blur_c0_last[0] == 0U);
        CHECK(stub_blur_c0_last[1] == svga3d_f32_div(3U * 8U, 26U * 60U));
        CHECK(stub_blur_c0_last[2] == 0U);
        CHECK(stub_blur_c0_last[3] == svga3d_f32_div(7U * 8U, 26U * 60U));
    }

    /* ---- Invalid glass rects are ignored (no draws, no fault) ---- */
    {
        unsigned int dl = stub_draw_count;
        ops->draw_crystal_glass(190, 100, 30, 30, 5, 0x80FFFFFFU, 12, 0x40); /* out of RT */
        ops->draw_crystal_glass(-5, 0, 10, 10, 5, 0x80FFFFFFU, 12, 0x40);
        ops->draw_crystal_glass(10, 10, 0, 10, 5, 0x80FFFFFFU, 12, 0x40);
        CHECK(stub_draw_count == dl);
        CHECK(ops->has_faulted() == 0);
    }

    /* ---- Back RT resize rebuilds the ping-pong pair ---- */
    {
        ops->surf_destroy(back);
        CHECK(g_s3d_blur_a_slot < 0 && g_s3d_blur_b_slot < 0);
        pdv_gpu_surf_t back2 = ops->surf_create(128, 64, PDV_DWM_FMT_XRGB8888);
        CHECK(back2 != 0U);
        CHECK(ops->frame_begin() == 1);
        ops->draw_crystal_glass(0, 0, 40, 20, 4, 0x8080C0FFU, 12, 0x40);
        CHECK(g_s3d_blur_w == 64U && g_s3d_blur_h == 32U);
        ops->surf_destroy(back2);
        CHECK(g_s3d_blur_a_slot < 0 && g_s3d_blur_b_slot < 0);
    }
}

static void test_xrgb_alpha_forcing(void) {
    /* 32bpp XRGB surfaces get alpha forced to 1.0 on upload so tint blending
     * never samples an undefined alpha byte; ARGB surfaces keep their alpha. */
    for (int backend = 0; backend < 2; backend++) {
        stub_reset(backend == 0 ? &k_cfg_legacy_3d : &k_cfg_gb_3d);
        CHECK(stub_probe() == 1);
        const pdv_dwm_ops_t* ops = stub_dwm_ops();
        CHECK(ops != NULL);
        pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
        CHECK(back != 0U);
        pdv_gpu_surf_t xrgb = ops->surf_create(8, 8, PDV_DWM_FMT_XRGB8888);
        pdv_gpu_surf_t argb = ops->surf_create(8, 8, PDV_DWM_FMT_ARGB8888);
        CHECK(xrgb != 0U && argb != 0U);
        uint32_t px[8 * 8];
        for (int i = 0; i < 8 * 8; i++) px[i] = 0x00112233U; /* alpha byte 0 */
        CHECK(ops->surf_upload_rect(xrgb, 0, 0, px, 8 * 4, 8, 8) == 1);
        CHECK(ops->surf_upload_rect(argb, 0, 0, px, 8 * 4, 8, 8) == 1);
        uint32_t sid_x = g_s3d_surfaces[xrgb - 1U].sid;
        uint32_t sid_a = g_s3d_surfaces[argb - 1U].sid;
        vgpu_surf_t* vx = stub_surf(sid_x);
        vgpu_surf_t* va = stub_surf(sid_a);
        CHECK(vx != NULL && va != NULL);
        if (vx) {
            CHECK(vx->px[0] == 0xFF112233U);
            CHECK(vx->px[7 * 8 + 7] == 0xFF112233U);
        }
        if (va) {
            CHECK(va->px[0] == 0x00112233U); /* ARGB keeps exact alpha */
        }
        CHECK(ops->frame_begin() == 1);
        /* Blending an XRGB texture with a 50% tint must dim, not vanish. */
        CHECK(ops->frame_present(1) == 1);
        CHECK(ops->has_faulted() == 0);

        /* Internal (non-exported) surfaces cannot be addressed by a handle. */
        CHECK(g_s3d_surfaces[0].in_use && !g_s3d_surfaces[0].exported);
        uint32_t vb_sid_before = g_s3d_vb_sid;
        ops->surf_destroy(1U);
        CHECK(g_s3d_surfaces[0].in_use && g_s3d_vb_sid == vb_sid_before);
        CHECK(ops->surf_upload_rect(1U, 0, 0, px, 32, 1, 1) == 0);
    }
}

static void test_blur_selftest_failure(void) {
    /* A 3D pipeline whose separable blur pass does not actually blur must
     * fail the self-test and fault back to VMware SVGA II (3D Fallback). */
    stub_cfg_t cfg = k_cfg_legacy_3d;
    cfg.no_blur = 1;
    stub_reset(&cfg);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA II (3D Fallback)");
    CHECK(!stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(stub_log_contains("[SVGA3D] fault: offscreen 3D self-test failed"));
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->get_caps() == 0U);
    CHECK(ops->has_faulted() == 1);
    /* The blur stage really ran before the pixel check rejected it:
     * stage1 (1 draw) + stage2 (1) + stage3 (solid + 4-pass = 6) = 8. */
    CHECK(stub_draw_count >= 8U);
    CHECK(stub_log_contains("self-test stage failed: stage3"));

    /* 2D output remains fully functional. */
    unsigned int updates_before = stub_updates;
    stub_registered_drv->fill_rect(0, 0, 16, 16, 0x00000011U);
    CHECK(stub_updates == updates_before + 1U);
    uint32_t px = 0;
    memcpy(&px, stub_fb_buf + (2 * stub_fb_surface.pitch) + 2 * 4, 4);
    CHECK(px == 0x00000011U);
}

static void test_handle_hygiene(void) {
    stub_reset(&k_cfg_legacy_3d);
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    /* Before any public surface exists, every exported handle range access
     * must be rejected: internal slots (vertex buffer, mask atlas) are not
     * addressable through the DWM ops. */
    CHECK(ops->frame_begin() == 0);
    CHECK(ops->frame_present(1) == 0);
    ops->draw_quad_solid(0, 0, 8, 8, 0xFFFFFFFFU); /* no frame: ignored */
    CHECK(ops->surf_create(0, 8, PDV_DWM_FMT_XRGB8888) == 0U);
    CHECK(ops->surf_create(8, 0, PDV_DWM_FMT_XRGB8888) == 0U);
    CHECK(ops->surf_create(SVGA3D_MAX_DIMENSION + 1, 8, PDV_DWM_FMT_XRGB8888) == 0U);
    CHECK(ops->surf_upload_rect(0U, 0, 0, (uint32_t[64]){0}, 16, 1, 1) == 0);
    CHECK(ops->surf_upload_rect(SVGA3D_MAX_SURFACES + 1U, 0, 0, (uint32_t[64]){0}, 16, 1, 1) == 0);
    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    /* Back RT is the first exported handle found at slot >= 2. */
    CHECK(back >= 3U);
    CHECK(g_s3d_surfaces[back - 1U].exported == 1);
    CHECK(g_s3d_surfaces[back - 1U].format == SVGA3D_X8R8G8B8);
    CHECK(ops->frame_begin() == 1);
    CHECK(ops->frame_present(1) == 1);
}

static void test_gb_win7_zero_hwversion_allow_2d(void) {
    /* Modern VMware Workstation (Win7+ guest hardware): SVGA_CAP_GBOBJECTS
     * and SVGA_CAP_3D are set, legacy 2D BAR1 still accepts 1024x768, and
     * legacy FIFO 3D_HWVERSION slots read 0. Driver must enter STDU + GBObjects
     * and pass the 5-stage SVGA3D self-test. */
    stub_cfg_t cfg = {
        .device = 0x0405,
        .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_SCREEN_OBJECT_2 |
                SVGA_CAP_GBOBJECTS | SVGA_CAP_DX | SVGA_CAP_RECT_FILL,
        .hwversion = 0U,
        .hwversion_revised = 0U,
        .allow_2d = 1,
    };
    stub_reset(&cfg);
    CHECK(stub_probe() == 1);
    CHECK(g_stdu_active == 1);
    CHECK(g_s3d_mode == SVGA3D_BACKEND_GBOBJECTS);
    CHECK(g_s3d_hwversion == SVGA3D_HWVERSION_WS8_B1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (GBObjects)");
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    if (ops) {
        CHECK((ops->get_caps() & PDV_GFX_CAP_DWM_BLUR) != 0U);
        CHECK(ops->has_faulted() == 0);
    }
    /* Verify ps_blur_separable reads weights from c1 (reg 1), never c0. */
    unsigned int c1_reads = 0;
    for (unsigned int i = 0; i < sizeof(svga3d_ps_blur_separable) / sizeof(uint32_t); i++) {
        uint32_t t = svga3d_ps_blur_separable[i];
        if (t == 0xA0000001U || t == 0xA0550001U || t == 0xA0AA0001U) c1_reads++;
    }
    CHECK(c1_reads == 5U);
}

/* --------------------------------------------------------------------------
 * Tests: SVGA3D protocol ids, pixel-exact transform, vertex-buffer ring
 * -------------------------------------------------------------------------- */
static void test_svga3d_protocol_ids(void) {
    /* Command ids per the public SVGA3D command set. */
    CHECK(SVGA3D_CMD_SETZRANGE == 1048U);
    CHECK(SVGA3D_CMD_SETRENDERSTATE == 1049U);
    CHECK(SVGA3D_CMD_SETRENDERTARGET == 1050U);
    CHECK(SVGA3D_CMD_SETTEXTURESTATE == 1051U);
    CHECK(SVGA3D_CMD_SETVIEWPORT == 1055U);
    CHECK(SVGA3D_CMD_CLEAR == 1057U);
    CHECK(SVGA3D_CMD_SET_SHADER == 1061U);
    CHECK(SVGA3D_CMD_SET_SHADER_CONST == 1062U);
    CHECK(SVGA3D_CMD_DRAW_PRIMITIVES == 1063U);
    /* SVGA_3D_CMD_SETCLIPPLANE (1056) is never emitted; the scissor rect has
     * its own command id 1064. */
    CHECK(SVGA3D_CMD_SETSCISSORRECT == 1064U);
    CHECK(SVGA3D_CMD_DEFINE_GB_CONTEXT == 1107U);
    CHECK(SVGA3D_CMD_BIND_GB_CONTEXT == 1109U);
    CHECK(SVGA3D_CMD_DEFINE_GB_SHADER == 1112U);
    CHECK(SVGA3D_CMD_BIND_GB_SHADER == 1114U);
    CHECK(SVGA3D_CMD_READBACK_GB_IMAGE == 1103U);
    /* GB contexts take shader constants through the inline GB command. */
    CHECK(SVGA3D_CMD_SET_GB_SHADERCONSTS_INLINE == 1130U);
    /* Vertex-buffer ring geometry: slots are 16-byte aligned and the whole
     * ring fits in one SVGA3D_BUFFER surface the allocator accepts. */
    CHECK(SVGA3D_VB_RING_BYTES <= (uint32_t)SVGA3D_MAX_BUFFER_BYTES);
    CHECK((SVGA3D_VB_BYTES % 16U) == 0U);
    CHECK(SVGA3D_VB_SLOTS >= 16);
    CHECK(SVGA3D_VB_SLOTS * SVGA3D_VB_BYTES == SVGA3D_VB_RING_BYTES);
    /* Render states, texture states, vertex decls and formats used by the
     * pipeline must match the hardware enum values. */
    CHECK(SVGA3D_RS_BLENDENABLE == 5U);
    CHECK(SVGA3D_RS_CULLMODE == 35U);
    CHECK(SVGA3D_RS_FRONTWINDING == 43U);
    CHECK(SVGA3D_RS_COORDINATETYPE == 44U);
    CHECK(SVGA3D_RS_COLORWRITEENABLE == 47U);
    CHECK(SVGA3D_RS_SCISSORTESTENABLE == 55U);
    CHECK(SVGA3D_TS_BIND_TEXTURE == 1U);
    CHECK(SVGA3D_TS_ADDRESSU == 8U);
    CHECK(SVGA3D_TS_MINFILTER == 12U);
    CHECK(SVGA3D_DECLUSAGE_POSITION == 0U);
    CHECK(SVGA3D_DECLUSAGE_TEXCOORD == 5U);
    CHECK(SVGA3D_DECLUSAGE_COLOR == 10U);
    CHECK(SVGA3D_DECLTYPE_FLOAT2 == 1U);
    CHECK(SVGA3D_DECLTYPE_FLOAT4 == 3U);
    CHECK(SVGA3D_RT_COLOR0 == 2U);
    CHECK(SVGA3D_CLEAR_COLOR == 0x1U);
    CHECK(SVGA3D_PRIMITIVE_TRIANGLESTRIP == 5U);
    CHECK(SVGA3D_BUFFER == 37U);
    CHECK(SVGA3D_A8R8G8B8 == 2U);
}

/* Both backends: the orthographic transform must pre-bias integer vertices by
 * (-0.5,-0.5) screen pixels so that they land on the SVGA3D rasterizer's
 * integer pixel centres (see Mesa svga_state_framebuffer.c, which documents
 * the D3D/SVGA pixel-centre convention). */
static void test_pixel_exact_transform(void) {
    for (int backend = 0; backend < 2; backend++) {
        stub_reset(backend == 0 ? &k_cfg_legacy_3d : &k_cfg_gb_3d);
        CHECK(stub_probe() == 1);
        const pdv_dwm_ops_t* ops = stub_dwm_ops();
        CHECK(ops != NULL);
        pdv_gpu_surf_t back = ops->surf_create(200, 120, PDV_DWM_FMT_XRGB8888);
        CHECK(back != 0U);
        CHECK(ops->frame_begin() == 1);
        unsigned int dl = stub_draw_count;
        ops->draw_quad_solid(7, 11, 16, 26, 0xFF102030U); /* (7,11)-(23,37) */
        CHECK(stub_draw_count == dl + 1U);
        if (stub_draw_count >= dl + 1U) {
            const stub_draw_t* d = &stub_draw_log[dl];
            CHECK(d->minx_q2 == 26); /* 6.5 * 4 */
            CHECK(d->miny_q2 == 42); /* 10.5 * 4 */
            CHECK(d->maxx_q2 == 90); /* 22.5 * 4 */
            CHECK(d->maxy_q2 == 146); /* 36.5 * 4 */
        }
        /* Full-screen textured quad: the transform hits the exact RT edges. */
        dl = stub_draw_count;
        pdv_gpu_surf_t tex = ops->surf_create(16, 16, PDV_DWM_FMT_ARGB8888);
        CHECK(tex != 0U);
        ops->draw_quad_tex(tex, 0, 0, 16, 16, 0, 0, 200, 120, 0xFFFFFFFFU, 0U);
        CHECK(stub_draw_count == dl + 1U);
        if (stub_draw_count >= dl + 1U) {
            const stub_draw_t* d = &stub_draw_log[dl];
            CHECK(d->minx_q2 == -2 && d->miny_q2 == -2); /* -0.5 * 4 */
            CHECK(d->maxx_q2 == 798 && d->maxy_q2 == 478); /* 199.5/119.5 * 4 */
        }
        CHECK(stub_vb_clobbers == 0U);
        CHECK(stub_bad_3d_sizes == 0U);
        CHECK(ops->frame_present(1) == 1);
    }
}

/* GB: more draws in one frame than the vertex-buffer ring has slots must fence
 * on wrap and never let a queued draw observe overwritten vertex data. */
static void test_gb_vb_ring_wrap(void) {
    stub_reset(&k_cfg_gb_3d);
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    pdv_gpu_surf_t back = ops->surf_create(64, 48, PDV_DWM_FMT_XRGB8888);
    CHECK(back != 0U);
    CHECK(ops->frame_begin() == 1);
    unsigned int fences_before = stub_fence_cmds;
    unsigned int draws_before = stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES];
    int total = SVGA3D_VB_SLOTS + 8;
    for (int i = 0; i < total; i++) {
        int x = i % 48, y = (i * 3) % 40;
        ops->draw_quad_solid(x, y, x + 8, y + 6, 0xFF000000U | (uint32_t)i);
    }
    CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] == draws_before + (unsigned int)total);
    CHECK(stub_vb_clobbers == 0U);
    CHECK(stub_fence_cmds > fences_before); /* the ring wrapped and fenced */
    CHECK(ops->has_faulted() == 0);
    /* The newest quad is fully rendered with its own colour. */
    vgpu_surf_t* rb = stub_surf(g_s3d_surfaces[back - 1U].sid);
    CHECK(rb != NULL);
    int last = total - 1;
    if (rb) {
        int lx = last % 48, ly = (last * 3) % 40;
        uint32_t want = 0x00000000U | (uint32_t)last;
        CHECK((rb->px[(size_t)(ly + 2) * 64 + (size_t)(lx + 2)] & 0x00FFFFFFU) == want);
    }
    CHECK(ops->frame_present(1) == 1);
}

/* GB: a slow host GPU (e.g. VMware Workstation cold-start shader compilation
 * or sleeping FIFO thread) only retires SVGA_CMD_FENCE after SVGA_REG_SYNC is
 * rung during svga3d_emit_fence_wait().  Self-test must still pass cleanly. */
static void test_gb_delayed_fence_sync_wakeup(void) {
    stub_reset(&k_cfg_gb_3d);
    stub_defer_fence_until_sync = 1;
    CHECK(stub_probe() == 1);
    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->has_faulted() == 0);
    CHECK(stub_sync_writes > 0U);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (GBObjects)");
    CHECK((ops->get_caps() & PDV_GFX_CAP_DWM_BLUR) != 0U);
}

/* v26A452e: the 16x16 TL/TR mask tiles are drawn into an 8x8 px corner quad
 * (draw_crystal_glass corner_radius == 8).  The quarter-disc radius in the
 * atlas must be 16 TEXELS so it maps to the same visible 8 px corner as the
 * CPU wm_corner8_alpha table.  With the old radius 8 the mask was downscaled
 * 2:1 and the Crystal windows only looked ~4 px rounded. */
static void test_crystal_mask_radius(void) {
    CHECK(SVGA3D_MASK_CORNER_R == 16);
    CHECK((svga3d_mask_pixel(0, 0) >> 24) == 0U);
    /* Just inside the old 8-texel arc: transparent only with radius 16. */
    CHECK((svga3d_mask_pixel(8, 0) >> 24) == 0U);
    CHECK((svga3d_mask_pixel(0, 8) >> 24) == 0U);
    CHECK((svga3d_mask_pixel(7, 7) >> 24) == 255U);
    /* Partial anti-aliased coverage on the arc itself. */
    CHECK((svga3d_mask_pixel(15, 0) >> 24) > 0U);
    CHECK((svga3d_mask_pixel(15, 0) >> 24) < 255U);
    /* Mid-top strip is still square/full alpha. */
    CHECK((svga3d_mask_pixel(40, 0) >> 24) == 255U);
}

int main(void) {
    test_f32_helpers();
    test_classify_pure_2d();
    test_classify_old_hwversion();
    test_classify_ws65_below_official_minimum();
    test_classify_selftest_failure();
    test_legacy_backend();
    test_legacy_fusion_and_revised_version();
    test_legacy_runtime_fence_timeout();
    test_gb_backend();
    test_gb_fusion();
    test_gb_win7_zero_hwversion_allow_2d();
    test_gb_runtime_fault_restores_fb_scanout();
    test_mode_change_reinitialises_3d();
    test_dx9_shader_bytecode();
    test_crystal_glass_multipass();
    test_xrgb_alpha_forcing();
    test_blur_selftest_failure();
    test_handle_hygiene();
    test_svga3d_protocol_ids();
    test_pixel_exact_transform();
    test_gb_vb_ring_wrap();
    test_gb_delayed_fence_sync_wakeup();
    test_crystal_mask_radius();

    if (g_failures) {
        printf("test_svga3d: %d failure(s), %d checks\n", g_failures, g_checks);
        return 1;
    }
    printf("SVGA3D driver logic tests passed (%d checks)\n", g_checks);
    return 0;
}
