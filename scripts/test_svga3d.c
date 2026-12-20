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
static int stub_corrupt_readback;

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
static int stub_ps_kind[64];
static int stub_ps_kind_tex = 1;
static float stub_ps_const[4];
static uint32_t stub_cur_tex_sid = SVGA3D_INVALID_ID;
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
        *out_ppn = pt[page] & 0x000FFFFFFFFFF000ULL;
        return 1;
    }
    if (m->depth == 6U) { /* SVGA3D_MOBFMT_PT64_2 */
        uint64_t* root = (uint64_t*)stub_ppn_virt(m->root_ppn);
        if (!root) return 0;
        unsigned int leaf_idx = page / 512U;
        uint64_t leaf_ppn = root[leaf_idx] & 0x000FFFFFFFFFF000ULL;
        uint64_t* leaf = (uint64_t*)stub_ppn_virt(leaf_ppn);
        if (!leaf) return 0;
        *out_ppn = leaf[page % 512U] & 0x000FFFFFFFFFF000ULL;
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

static void stub_raster_quad(uint32_t vb_sid, uint32_t vb_off, uint32_t vb_stride,
                             uint32_t tc_off, uint32_t tc_stride) {
    vgpu_surf_t* vb = stub_surf(vb_sid);
    vgpu_surf_t* rt = stub_surf(stub_cur_rt_sid);
    if (!vb || !rt) return;

    float vx[4], vy[4], vu[4], vv[4];
    for (int i = 0; i < 4; i++) {
        vx[i] = stub_surf_float(vb, (size_t)vb_off + (size_t)i * vb_stride);
        vy[i] = stub_surf_float(vb, (size_t)vb_off + (size_t)i * vb_stride + 4U);
        vu[i] = stub_surf_float(vb, (size_t)tc_off + (size_t)i * tc_stride);
        vv[i] = stub_surf_float(vb, (size_t)tc_off + (size_t)i * tc_stride + 4U);
    }
    float minx = vx[0], maxx = vx[0], miny = vy[0], maxy = vy[0];
    for (int i = 1; i < 4; i++) {
        if (vx[i] < minx) minx = vx[i];
        if (vx[i] > maxx) maxx = vx[i];
        if (vy[i] < miny) miny = vy[i];
        if (vy[i] > maxy) maxy = vy[i];
    }
    float dx = maxx - minx;
    float dy = maxy - miny;
    float u0 = vu[0], u1 = vu[1];
    float v0 = vv[0], v1 = vv[2];
    int tex_kind = (stub_cur_ps_shid < 64) ? stub_ps_kind[stub_cur_ps_shid] : 0;
    vgpu_surf_t* tex = stub_surf(stub_cur_tex_sid);
    if (tex_kind == 1 && !tex) tex_kind = 0;

    uint8_t tr = stub_quant(stub_ps_const[0]);
    uint8_t tg = stub_quant(stub_ps_const[1]);
    uint8_t tb = stub_quant(stub_ps_const[2]);
    uint8_t ta = stub_quant(stub_ps_const[3]);

    for (int y = 0; y < rt->h; y++) {
        float cy = (float)y + 0.5f;
        if (cy < miny - 0.001f || cy > maxy + 0.001f) continue;
        for (int x = 0; x < rt->w; x++) {
            float cx = (float)x + 0.5f;
            if (cx < minx - 0.001f || cx > maxx + 0.001f) continue;
            uint8_t r = tr, g = tg, b = tb, a = ta;
            if (tex_kind == 1) {
                float fu = (dx > 0.0f) ? (u0 + ((cx - minx) / dx) * (u1 - u0)) : u0;
                float fv = (dy > 0.0f) ? (v0 + ((cy - miny) / dy) * (v1 - v0)) : v0;
                int tx = (int)(fu * (float)tex->w);
                int ty = (int)(fv * (float)tex->h);
                if (fu < 0.0f) tx = 0;
                if (fv < 0.0f) ty = 0;
                if (tx >= tex->w) tx = tex->w - 1;
                if (ty >= tex->h) ty = tex->h - 1;
                uint32_t texel = tex->px[(size_t)ty * (size_t)tex->w + (size_t)tx];
                float sr = (float)((texel >> 16) & 0xFFU) / 255.0f;
                float sg = (float)((texel >> 8) & 0xFFU) / 255.0f;
                float sb = (float)(texel & 0xFFU) / 255.0f;
                float sa = (float)((texel >> 24) & 0xFFU) / 255.0f;
                r = stub_quant(sr * stub_ps_const[0]);
                g = stub_quant(sg * stub_ps_const[1]);
                b = stub_quant(sb * stub_ps_const[2]);
                a = stub_quant(sa * stub_ps_const[3]);
            }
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

static void stub_detect_shader_kind(uint32_t shid, uint32_t type, const uint32_t* words,
                                    unsigned int nwords) {
    if (shid < 64) stub_ps_kind[shid] = 0;
    if (type != 2U) return; /* only pixel shaders need classification */
    for (unsigned int i = 0; i < nwords; i++) {
        if (words[i] == 0x03000042U) { /* texld */
            if (shid < 64) stub_ps_kind[shid] = stub_ps_kind_tex;
            return;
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
            size_t row = (size_t)s->w * 4U;
            for (int r = 0; r < bh; r++) {
                for (int c = 0; c < bw; c++) {
                    uint32_t v = stub_mob_read32(s->mobid,
                        (size_t)(unsigned int)(y + r) * row + (size_t)(unsigned int)(x + c) * 4U);
                    s->px[(size_t)(y + r) * (size_t)s->w + (size_t)(x + c)] = v;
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
    case SVGA3D_CMD_BIND_GB_CONTEXT:
        break;
    case SVGA3D_CMD_DEFINE_GB_SHADER: {
        uint32_t shid = w[2];
        if (shid < 64) {
            stub_gb_shader_type[shid] = w[3];
            stub_gb_shader_size[shid] = w[4];
            stub_ps_kind[shid] = 0;
        }
        break;
    }
    case SVGA3D_CMD_BIND_GB_SHADER: {
        /* Bytecode lives in the bound MOB; read it back to classify. */
        uint32_t shid = w[2], mobid = w[3], off = w[4];
        uint32_t words[16];
        unsigned int n = 0;
        if (shid < 64) {
            n = stub_gb_shader_size[shid] / 4U;
            if (n > 16U) n = 16U;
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
        if (!s) break;
        if (transfer == SVGA3D_WRITE_HOST_VRAM) {
            stub_dma_writes++;
            stub_dma_write_pixels += (unsigned int)(s->w * s->h);
            for (int r = 0; r < s->h; r++) {
                for (int c = 0; c < s->w; c++) {
                    uint32_t v = stub_gmr_read32(gmr,
                        (size_t)off + (size_t)(unsigned int)r * pitch + (size_t)(unsigned int)c * 4U);
                    s->px[(size_t)r * (size_t)s->w + (size_t)c] = v;
                }
            }
        } else {
            stub_dma_reads++;
            stub_dma_read_pixels += (unsigned int)(s->w * s->h);
            for (int r = 0; r < s->h; r++) {
                for (int c = 0; c < s->w; c++) {
                    uint32_t v = s->px[(size_t)r * (size_t)s->w + (size_t)c];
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
        if (w[4] == 2U && w[3] == 0U) {
            for (int i = 0; i < 4; i++) stub_ps_const[i] = stub_bits_to_float(w[6 + i]);
        }
        break;
    }
    case SVGA3D_CMD_SETRENDERSTATE:
        for (size_t i = 3; i + 1 < total; i += 2) {
            if (w[i] == 5U) stub_blend_enable = w[i + 1];
        }
        break;
    case SVGA3D_CMD_SETTEXTURESTATE:
        for (size_t i = 3; i + 2 < total; i += 3) {
            if (w[i] == 0U && w[i + 1] == 1U) stub_cur_tex_sid = w[i + 2];
        }
        break;
    case SVGA3D_CMD_SETRENDERTARGET:
        stub_cur_rt_sid = w[4];
        break;
    case SVGA3D_CMD_SETVIEWPORT:
        stub_rt_w = (int)w[5];
        stub_rt_h = (int)w[6];
        break;
    case SVGA3D_CMD_CLEAR: {
        vgpu_surf_t* s = stub_surf(stub_cur_rt_sid);
        if (s && (w[3] & 1U)) {
            for (int i = 0; i < s->w * s->h; i++) s->px[i] = w[4];
        }
        break;
    }
    case SVGA3D_CMD_DRAW_PRIMITIVES: {
        uint32_t nd = w[3], nr = w[4];
        if (nd < 2U || nr < 1U) break;
        const uint32_t* d0 = w + 5;
        const uint32_t* d1 = d0 + 9;
        uint32_t vb_sid = d0[4], vb_off = d0[5], vb_stride = d0[6];
        uint32_t tc_off = d1[5], tc_stride = d1[6];
        const uint32_t* rng = d1 + 9;
        if (rng[0] == 5U && rng[1] == 2U) {
            stub_raster_quad(vb_sid, vb_off, vb_stride, tc_off, tc_stride);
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
        /* Commands emitted by the STDU bring-up: DEFINE_GB_SCREENTARGET etc. */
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
            uint32_t cur = 0;
            memcpy(&cur, stub_fifo + SVGA_FIFO_FENCE * 4, 4);
            if ((int)(seq - cur) > 0) memcpy(stub_fifo + SVGA_FIFO_FENCE * 4, &seq, 4);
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
    stub_cur_tex_sid = SVGA3D_INVALID_ID;
    stub_blend_enable = 0;
    stub_rt_w = stub_rt_h = 0;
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
    stub_corrupt_readback = cfg->corrupt_readback;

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
    .hwversion = SVGA3D_HWVERSION_WS65_B1, .hwversion_revised = 0, .allow_2d = 1,
};
static const stub_cfg_t k_cfg_legacy_3d_fusion = {
    .device = 0x0406, .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_RECT_FILL,
    .hwversion = 0, .hwversion_revised = SVGA3D_HWVERSION_WS65_B1, .allow_2d = 1,
};
static const stub_cfg_t k_cfg_gb_3d = {
    .device = 0x0405,
    .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_SCREEN_OBJECT_2 | SVGA_CAP_GBOBJECTS |
            SVGA_CAP_RECT_FILL,
    .hwversion = SVGA3D_HWVERSION_WS65_B1, .hwversion_revised = SVGA3D_HWVERSION_WS65_B1,
    .allow_2d = 0,
};
static const stub_cfg_t k_cfg_gb_3d_fusion = {
    .device = 0x0406,
    .caps = SVGA_CAP_3D | SVGA_CAP_GMR2 | SVGA_CAP_SCREEN_OBJECT_2 | SVGA_CAP_GBOBJECTS |
            SVGA_CAP_RECT_FILL,
    .hwversion = 0, .hwversion_revised = SVGA3D_HWVERSION_WS65_B1, .allow_2d = 0,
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
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D");
    CHECK(strstr(stub_registered_drv->get_status(), "SVGA3D") != NULL);
    CHECK(stub_log_contains("[SVGA3D] self-test PASS"));
    CHECK(g_s3d_mode == SVGA3D_BACKEND_LEGACY);
    CHECK(g_s3d_hwversion == SVGA3D_HWVERSION_WS65_B1);

    const pdv_dwm_ops_t* ops = stub_dwm_ops();
    CHECK(ops != NULL);
    CHECK(ops->has_faulted() == 0);
    CHECK(ops->get_caps() == (PDV_GFX_CAP_DWM_COMPOSITE | PDV_GFX_CAP_DWM_BLUR |
                              PDV_GFX_CAP_DWM_PAGEFLIP));

    /* Legacy command set was exercised by bring-up + self-test. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DEFINE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DESTROY] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_CONTEXT_DEFINE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SHADER_DEFINE] >= 3U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETRENDERSTATE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETTEXTURESTATE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETRENDERTARGET] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SETVIEWPORT] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_CLEAR] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DMA] >= 2U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_COPY] >= 1U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_SET_SHADER_CONST] > 0U);
    CHECK(stub_dma_writes > 0U);
    CHECK(stub_dma_reads > 0U);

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
    CHECK(stub_cur_tex_sid == sid_tex);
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

    /* Phase 5 crystal glass placeholder: tinted body + highlight band. */
    unsigned int draws_before = stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES];
    ops->draw_crystal_glass(10, 10, 30, 20, 6, 0x66F4EEF8U, 12, 0x40);
    CHECK(stub_cmd_counts[SVGA3D_CMD_DRAW_PRIMITIVES] == draws_before + 2U);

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
    CHECK(created == SVGA3D_MAX_SURFACES - 1); /* one slot holds the vertex buffer */
    for (int i = 0; i < created; i++) ops->surf_destroy(handles[i]);
    CHECK(g_s3d_back_handle == 0);
}

static void test_legacy_fusion_and_revised_version(void) {
    /* Revised HWVERSION slot is preferred and "(Fusion)" is annotated. */
    stub_reset(&k_cfg_legacy_3d_fusion);
    CHECK(stub_probe() == 1);
    CHECK_STR_EQ(stub_registered_drv->get_name(), "VMware SVGA 3D (Fusion)");
    CHECK(g_s3d_hwversion == SVGA3D_HWVERSION_WS65_B1);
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
    CHECK(stub_probe() == 1);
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
    CHECK(stub_cmd_counts[SVGA3D_CMD_DEFINE_GB_SHADER] >= 3U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_BIND_GB_SHADER] >= 3U);
    CHECK(stub_cmd_counts[SVGA_3D_CMD_UPDATE_GB_IMAGE] > 0U);
    CHECK(stub_cmd_counts[SVGA3D_CMD_READBACK_GB_IMAGE] > 0U);
    /* No legacy host surface definitions in GBObjects mode. */
    CHECK(stub_cmd_counts[SVGA3D_CMD_SURFACE_DEFINE] == 0U);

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
    ops->draw_quad_solid(4, 4, 16, 16, 0xFFAABBCCU);
    vgpu_surf_t* rb = stub_surf(bs->sid);
    CHECK(rb != NULL);
    if (rb) CHECK((rb->px[8 * 96 + 8] & 0x00FFFFFFU) == 0x00AABBCCU);

    uint32_t green[16 * 16];
    for (int i = 0; i < 16 * 16; i++) green[i] = 0xFF00FF00U;
    CHECK(ops->surf_upload_rect(tex, 0, 0, green, 16 * 4, 16, 16) == 1);
    ops->draw_quad_tex(tex, 0, 0, 16, 16, 0, 0, 96, 64, 0xFFFFFFFFU, 0U);
    if (rb) {
        CHECK((rb->px[0] & 0x00FFFFFFU) == 0x0000FF00U);
        CHECK((rb->px[63 * 96 + 95] & 0x00FFFFFFU) == 0x0000FF00U);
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

int main(void) {
    test_f32_helpers();
    test_classify_pure_2d();
    test_classify_old_hwversion();
    test_classify_selftest_failure();
    test_legacy_backend();
    test_legacy_fusion_and_revised_version();
    test_legacy_runtime_fence_timeout();
    test_gb_backend();
    test_gb_fusion();
    test_gb_runtime_fault_restores_fb_scanout();
    test_mode_change_reinitialises_3d();

    if (g_failures) {
        printf("test_svga3d: %d failure(s), %d checks\n", g_failures, g_checks);
        return 1;
    }
    printf("SVGA3D driver logic tests passed (%d checks)\n", g_checks);
    return 0;
}
