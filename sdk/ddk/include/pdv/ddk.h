#ifndef PDV_DDK_H
#define PDV_DDK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "format.h"

#ifndef NULL
#define NULL ((void*)0)
#endif

#define PDV_PAGE_SIZE       4096ULL
#define PDV_DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1ULL))

/* --------------------------------------------------------------------------
 * Ring-0 Inline Port I/O & MMIO Helpers
 * -------------------------------------------------------------------------- */
static inline void pdv_mmio_barrier(void) {
    __asm__ __volatile__("" : : : "memory");
}

static inline uint8_t pdv_mmio_read8(volatile const void* address) {
    pdv_mmio_barrier();
    uint8_t value = *(volatile const uint8_t*)address;
    pdv_mmio_barrier();
    return value;
}

static inline uint16_t pdv_mmio_read16(volatile const void* address) {
    pdv_mmio_barrier();
    uint16_t value = *(volatile const uint16_t*)address;
    pdv_mmio_barrier();
    return value;
}

static inline uint32_t pdv_mmio_read32(volatile const void* address) {
    pdv_mmio_barrier();
    uint32_t value = *(volatile const uint32_t*)address;
    pdv_mmio_barrier();
    return value;
}

static inline void pdv_mmio_write8(volatile void* address, uint8_t value) {
    pdv_mmio_barrier();
    *(volatile uint8_t*)address = value;
    pdv_mmio_barrier();
}

static inline void pdv_mmio_write16(volatile void* address, uint16_t value) {
    pdv_mmio_barrier();
    *(volatile uint16_t*)address = value;
    pdv_mmio_barrier();
}

static inline void pdv_mmio_write32(volatile void* address, uint32_t value) {
    pdv_mmio_barrier();
    *(volatile uint32_t*)address = value;
    pdv_mmio_barrier();
}

static inline uint8_t pdv_mmio_read8_offset(volatile const void* base, uintptr_t offset) {
    return pdv_mmio_read8((volatile const uint8_t*)base + offset);
}

static inline uint16_t pdv_mmio_read16_offset(volatile const void* base, uintptr_t offset) {
    return pdv_mmio_read16((volatile const uint8_t*)base + offset);
}

static inline uint32_t pdv_mmio_read32_offset(volatile const void* base, uintptr_t offset) {
    return pdv_mmio_read32((volatile const uint8_t*)base + offset);
}

static inline void pdv_mmio_write8_offset(volatile void* base, uintptr_t offset, uint8_t value) {
    pdv_mmio_write8((volatile uint8_t*)base + offset, value);
}

static inline void pdv_mmio_write16_offset(volatile void* base, uintptr_t offset, uint16_t value) {
    pdv_mmio_write16((volatile uint8_t*)base + offset, value);
}

static inline void pdv_mmio_write32_offset(volatile void* base, uintptr_t offset, uint32_t value) {
    pdv_mmio_write32((volatile uint8_t*)base + offset, value);
}

static inline void pdv_outb(uint16_t port, uint8_t value) {
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t pdv_inb(uint16_t port) {
    uint8_t value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint16_t pdv_inw(uint16_t port) {
    uint16_t value;
    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void pdv_outw(uint16_t port, uint16_t value) {
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t pdv_inl(uint16_t port) {
    uint32_t value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void pdv_outl(uint16_t port, uint32_t value) {
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

/* --------------------------------------------------------------------------
 * PCI, DMA, Framebuffer & Block Structures (ABI-identical to kernel structs)
 * -------------------------------------------------------------------------- */
#define PDV_PCI_BAR_COUNT 6

typedef struct {
    uint64_t address;
    uint64_t size;
    uint8_t  index;
    bool     is_io;
    bool     is_64bit;
    bool     prefetchable;
    bool     valid;
    bool     resource_conflict;
} pdv_pci_bar_t;

typedef struct {
    uint16_t      segment;
    uint8_t       bus;
    uint8_t       slot;
    uint8_t       function;
    uint16_t      vendor;
    uint16_t      device;
    uint16_t      subsystem_vendor;
    uint16_t      subsystem_device;
    uint8_t       revision;
    uint8_t       prog_if;
    uint8_t       subclass;
    uint8_t       class_code;
    uint8_t       header_type;
    uint8_t       irq_line;
    uint8_t       irq_pin;
    uint16_t      command;
    pdv_pci_bar_t bar[PDV_PCI_BAR_COUNT];
} pdv_pci_device_t;

typedef struct {
    union {
        uint64_t virt_addr;
        void*    virt;
    };
    union {
        uint64_t  phys_addr;
        uintptr_t phys;
    };
    uint64_t dma_addr;
    size_t   size;
    uint64_t dma_mask;
    size_t   alignment;
    int      is_coherent;
} pdv_dma_buffer_t;

typedef enum {
    PDV_PIXEL_FORMAT_RGB888 = 0,
    PDV_PIXEL_FORMAT_BGR888,
    PDV_PIXEL_FORMAT_RGBA8888,
    PDV_PIXEL_FORMAT_BGRA8888,
    PDV_PIXEL_FORMAT_RGB565,
    PDV_PIXEL_FORMAT_UNKNOWN
} pdv_pixel_format_t;

typedef struct {
    uint64_t           framebuffer_phys;
    void*              framebuffer_virt;
    uint32_t           width;
    uint32_t           height;
    uint32_t           pitch;
    uint32_t           bpp;
    pdv_pixel_format_t format;
    uint8_t            red_mask_size;
    uint8_t            red_mask_shift;
    uint8_t            green_mask_size;
    uint8_t            green_mask_shift;
    uint8_t            blue_mask_size;
    uint8_t            blue_mask_shift;
} pdv_fb_surface_t;

typedef enum {
    PDV_BLK_TYPE_NONE = 0,
    PDV_BLK_TYPE_FLOPPY,
    PDV_BLK_TYPE_ATA,
    PDV_BLK_TYPE_ATAPI,
    PDV_BLK_TYPE_AHCI,
    PDV_BLK_TYPE_USB,
    PDV_BLK_TYPE_MEMORY
} pdv_blk_type_t;

typedef enum {
    PDV_MEDIA_UNKNOWN = 0,
    PDV_MEDIA_PRESENT,
    PDV_MEDIA_ABSENT,
    PDV_MEDIA_ERROR
} pdv_media_state_t;

typedef struct pdv_blkdev {
    int               id;
    pdv_blk_type_t    type;
    int               unit;
    bool              is_removable;
    bool              is_readonly;
    uint32_t          sector_size;
    uint64_t          total_sectors;
    pdv_media_state_t media_state;
    uint32_t          media_generation;
    char              name[32];
    char              model[48];
    void*             priv;

    int (*read_sectors)(struct pdv_blkdev* dev, uint64_t lba, uint32_t count, void* buffer);
    int (*write_sectors)(struct pdv_blkdev* dev, uint64_t lba, uint32_t count, const void* buffer);
    pdv_media_state_t (*check_media)(struct pdv_blkdev* dev);
    int (*eject)(struct pdv_blkdev* dev);
} pdv_blkdev_t;

/* --------------------------------------------------------------------------
 * Subsystem Driver Registration Descriptors
 * -------------------------------------------------------------------------- */
typedef struct {
    const char* name;
    int         category;
    int         priority;
    int         (*probe)(void);
    int         (*start)(void);
    void        (*stop)(void);
} pdv_driver_descriptor_t;

#define PDV_DISPLAY_MIN_WIDTH   640
#define PDV_DISPLAY_MIN_HEIGHT  480
#define PDV_FALLBACK_MAX_WIDTH  1024
#define PDV_FALLBACK_MAX_HEIGHT 768
#define PDV_FALLBACK_MAX_BPP    16

#define PDV_BPP_MASK_8       (1U << 0)
#define PDV_BPP_MASK_16      (1U << 1)
#define PDV_BPP_MASK_24      (1U << 2)
#define PDV_BPP_MASK_32      (1U << 3)
#define PDV_BPP_MASK_ALL_STD (PDV_BPP_MASK_8 | PDV_BPP_MASK_16 | PDV_BPP_MASK_24 | PDV_BPP_MASK_32)

static inline uint8_t pdv_bpp_to_mask(int bpp) {
    if (bpp == 8)  return (uint8_t)PDV_BPP_MASK_8;
    if (bpp == 16) return (uint8_t)PDV_BPP_MASK_16;
    if (bpp == 24) return (uint8_t)PDV_BPP_MASK_24;
    if (bpp == 32) return (uint8_t)PDV_BPP_MASK_32;
    return 0U;
}

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t  bpp_mask;
    uint8_t  preferred;
    uint16_t refresh_hz; /* 0 = legacy default 60 Hz */
} pdv_display_mode_t;

/*
 * Complete progressive-scan timing for a display mode.  Horizontal values
 * are pixels and vertical values are lines.  pixel_clock_khz is rounded to
 * the nearest kHz.
 */
typedef struct {
    uint16_t h_display;
    uint16_t h_total;
    uint16_t h_sync_start;
    uint16_t h_sync_end;
    uint16_t v_display;
    uint16_t v_total;
    uint16_t v_sync_start;
    uint16_t v_sync_end;
    uint32_t pixel_clock_khz;
    uint16_t refresh_hz;
    uint8_t  h_sync_positive;
    uint8_t  v_sync_positive;
    uint8_t  flags;
    uint8_t  reserved[3];
} pdv_display_timing_t;

/*
 * DDK DWM (Desktop Window Manager) GPU compositing interface (Phase 5,
 * Neko Crystal plan 7.2).  Optional: display drivers without GPU DWM support
 * simply leave pdv_display_driver_t.get_dwm_ops == NULL.
 */
#define PDV_GFX_CAP_DWM_COMPOSITE  (1U << 0)
#define PDV_GFX_CAP_DWM_BLUR       (1U << 1)
#define PDV_GFX_CAP_DWM_PAGEFLIP   (1U << 2)

#define PDV_DWM_FMT_XRGB8888       0U
#define PDV_DWM_FMT_ARGB8888       1U

#define PDV_DWM_FLAG_ALPHA_BLEND   (1U << 0)
#define PDV_DWM_FLAG_BILINEAR      (1U << 1)

typedef uint32_t pdv_gpu_surf_t; /* 0 = invalid handle */

typedef struct {
    uint32_t       (*get_caps)(void);
    pdv_gpu_surf_t (*surf_create)(int w, int h, uint32_t format);
    void           (*surf_destroy)(pdv_gpu_surf_t surf);
    int            (*surf_upload_rect)(pdv_gpu_surf_t surf, int dx, int dy,
                                       const void* src_pixels, int src_pitch,
                                       int w, int h);
    int            (*frame_begin)(void);
    void           (*draw_quad_solid)(int x, int y, int w, int h, uint32_t argb);
    void           (*draw_quad_tex)(pdv_gpu_surf_t src, int sx, int sy, int sw, int sh,
                                    int dx, int dy, int dw, int dh,
                                    uint32_t tint_argb, uint32_t flags);
    void           (*draw_crystal_glass)(int x, int y, int w, int h,
                                         int corner_radius, uint32_t tint_argb,
                                         uint8_t blur_radius, uint8_t highlight_alpha);
    int            (*frame_present)(int wait_vblank);
    int            (*has_faulted)(void);
} pdv_dwm_ops_t;

typedef struct {
    const char*  name;
    int          priority;
    int          requires_hw_mode_set;
    int          (*probe)(void);
    int          (*start)(void);
    void         (*stop)(void);
    const char*  (*get_name)(void);
    const char*  (*get_status)(void);
    int          (*is_active)(void);
    int          (*is_2d_active)(void);
    unsigned int (*get_vram_size)(void);
    int          (*can_set_mode)(int w, int h, int bpp);
    int          (*supports_bpp)(int w, int h, int bpp);
    int          (*set_mode)(int w, int h, int bpp);
    void         (*fill_rect)(int x, int y, int w, int h, unsigned int color);
    void         (*screen_blt)(int sx, int sy, int dx, int dy, int w, int h);
    void         (*present_rect)(int x, int y, int w, int h);
    void         (*sync)(void);
    int          (*has_hw_cursor)(void);
    int          (*set_cursor)(int x, int y, int visible);
    int          (*get_mode_count)(void);
    int          (*get_mode)(int index, pdv_display_mode_t* out_mode); /* 1=ok, 0=err */
    int          (*get_max_width)(void);
    int          (*get_max_height)(void);
    /* Optional high-refresh, VBlank & Page Flip extensions (tail-appended) */
    int          (*can_set_mode_ex)(int w, int h, int bpp, int refresh_hz);
    int          (*set_mode_ex)(int w, int h, int bpp, int refresh_hz,
                                const pdv_display_timing_t* timing);
    int          (*get_current_refresh_hz)(void);
    void         (*wait_vblank)(void);
    int          (*enable_vblank_irq)(void (*cb)(void));
    int          (*flip_scanout)(uint64_t fb_offset_bytes);
    /* Optional GPU DWM compositor ops (tail-appended, NULL when absent) */
    const pdv_dwm_ops_t* (*get_dwm_ops)(void);
    /* Optional lockless emergency scanout restore for panic screen (tail-appended) */
    void (*panic_restore_scanout)(void);
} pdv_display_driver_t;

typedef struct {
    const char*  name;
    int          priority;
    int          (*probe)(void);
    const char*  (*get_name)(void);
    int          (*is_present)(void);
    void         (*set_format)(int rate, int bits, int stereo);
    void         (*start_dma)(void);
    void         (*stop_dma)(void);
    void         (*pause_dma)(int pause);
    void         (*set_volume)(int master, int pcm);
    int          (*poll_half_needed)(void);
    void         (*write_half)(int half, const void* data, unsigned int bytes);
    void         (*silence_half)(int half);
    unsigned int (*get_dma_frame_pos)(void);
    const void*  (*get_dma_buffer)(void);
} pdv_audio_driver_t;

/* --------------------------------------------------------------------------
 * Network subsystem (PDV_CLASS_NETWORK)
 * --------------------------------------------------------------------------
 * A network PDV owns a pdv_netif_t in its module data, fills in the MAC /
 * media type / callbacks and calls kapi->register_netif().  The kernel's
 * network stack then calls send()/poll() directly and the driver feeds every
 * received Ethernet frame back through kapi->net_receive().
 *
 * pdv_netif_t is layout-identical to the kernel's netif_t (verified by
 * _Static_assert in kernel/pdv.c).  NEVER change member order or widths.
 *
 * Wireless devices register a pdv_wifi_dev_t instead: kapi->
 * wifi_register_device() adds it to the 802.11 core, which creates the
 * wlan# netif automatically.  Received 802.11 frames go back through
 * kapi->wifi_receive().
 */
#define PDV_NET_MAX_FRAME          2048
#define PDV_NET_MAC_LEN            6
#define PDV_NET_NAME_LEN           16
#define PDV_NET_IFACE_TYPE_ETHERNET 1
#define PDV_NET_IFACE_TYPE_WIFI     2
#define PDV_NET_IFACE_UP           0x01
#define PDV_NET_IFACE_RUNNING      0x02
#define PDV_NET_IFACE_DHCP         0x04
#define PDV_NET_IFACE_DEFAULT      0x08

typedef struct pdv_netif {
    char     name[PDV_NET_NAME_LEN];
    char     driver[PDV_NET_NAME_LEN];
    uint8_t  id;
    uint8_t  type;
    uint16_t mtu;
    uint8_t  mac[PDV_NET_MAC_LEN];
    uint8_t  link_up;
    uint8_t  mode;                  /* 0 = DHCP, 1 = static */
    uint8_t  reserved[2];
    uint32_t flags;
    uint32_t ip, netmask, gateway, dns1, dns2;
    uint32_t rx_packets, tx_packets;
    uint64_t rx_bytes, tx_bytes;
    void*    priv;
    int    (*send)(struct pdv_netif* nif, const void* data, size_t len);
    void   (*poll)(struct pdv_netif* nif);
} pdv_netif_t;

/* 802.11 unified device (layout-identical to include/wifi.h wifi_dev_t). */
#define PDV_WIFI_MAX_SSID_LEN 32
#define PDV_WIFI_MODE_SOFTMAC 1
#define PDV_WIFI_MODE_FULLMAC 2
#define PDV_WIFI_BAND_2G   (1u << 0)
#define PDV_WIFI_BAND_5G   (1u << 1)
#define PDV_WIFI_BAND_6G   (1u << 2)
#define PDV_WIFI_STD_B     (1u << 0)
#define PDV_WIFI_STD_G     (1u << 1)
#define PDV_WIFI_STD_N     (1u << 2)
#define PDV_WIFI_STD_AC    (1u << 3)
#define PDV_WIFI_STD_AX    (1u << 4)
#define PDV_WIFI_STD_BE    (1u << 5)
#define PDV_WIFI_STD_A     (1u << 6)
#define PDV_WIFI_BW_20     (1u << 0)
#define PDV_WIFI_BW_40     (1u << 1)
#define PDV_WIFI_BW_80     (1u << 2)
#define PDV_WIFI_BW_160    (1u << 3)
#define PDV_WIFI_BW_320    (1u << 4)
#define PDV_WIFI_CIPHER_CCMP128  (1u << 0)
#define PDV_WIFI_CIPHER_GCMP128  (1u << 1)
#define PDV_WIFI_CIPHER_GCMP256  (1u << 2)
#define PDV_WIFI_SUITE_OPEN      (1u << 0)
#define PDV_WIFI_SUITE_WPA2_PSK  (1u << 1)
#define PDV_WIFI_SUITE_WPA2_SHA256 (1u << 2)
#define PDV_WIFI_SUITE_WPA3_SAE  (1u << 3)
#define PDV_WIFI_CAP_PMF         (1u << 4)

typedef struct {
    uint32_t bands;
    uint32_t standards;
    uint32_t bandwidths;
    uint32_t ciphers;
    uint32_t suites;
    uint8_t  max_tx_chains;
    uint8_t  max_rx_chains;
    uint8_t  supports_pmf;
    uint8_t  supports_amsdu;
} pdv_wifi_caps_t;

typedef struct pdv_wifi_dev {
    int         present;
    int         mode;        /* PDV_WIFI_MODE_SOFTMAC or FULLMAC */
    int         initialized;
    uint8_t     iface_id;
    uint8_t     mac[6];
    uint16_t    channel;
    int         connected;
    char        ssid[33];
    uint8_t     ssid_len;
    uint8_t     security;
    int32_t     rssi;
    pdv_wifi_caps_t caps;
    void*       priv;
    int (*tx)(struct pdv_wifi_dev* dev, const void* frame, size_t len, uint8_t rate);
    int (*set_channel)(struct pdv_wifi_dev* dev, uint16_t channel);
    void (*poll)(struct pdv_wifi_dev* dev);
    int (*hw_scan)(struct pdv_wifi_dev* dev);
    int (*hw_connect)(struct pdv_wifi_dev* dev, const uint8_t* ssid, uint8_t ssid_len);
    int (*hw_set_key)(struct pdv_wifi_dev* dev, const uint8_t* key, size_t key_len);
    char        driver[16];
} pdv_wifi_dev_t;

/* --------------------------------------------------------------------------
 * Kernel Driver Device Interface (DDI) Table v1.0
 * -------------------------------------------------------------------------- */
typedef struct pdv_kernel_api {
    uint32_t ddk_version;

    /* Logging */
    void (*log_printf)(const char* format, ...);

    /* Heap & DMA */
    void* (*kzalloc)(size_t size);
    void  (*kfree)(void* ptr);
    int   (*dma_alloc)(size_t size, uint64_t dma_mask, size_t alignment, pdv_dma_buffer_t* out_buf);
    void  (*dma_free)(pdv_dma_buffer_t* buf);
    void  (*dma_sync_for_cpu)(pdv_dma_buffer_t* buf);
    void  (*dma_sync_for_device)(pdv_dma_buffer_t* buf);

    /* ISA DMA Channel 2 */
    bool (*isadma_setup_read)(void* buffer, unsigned int length);
    bool (*isadma_setup_write)(const void* buffer, unsigned int length);
    void (*isadma_disable)(void);

    /* MMIO & Port I/O */
    volatile void* (*mmio_map_uc)(uint64_t phys, size_t size);
    volatile void* (*mmio_map_wc)(uint64_t phys, size_t size);
    uint8_t  (*inb)(uint16_t port);
    void     (*outb)(uint16_t port, uint8_t val);
    uint16_t (*inw)(uint16_t port);
    void     (*outw)(uint16_t port, uint16_t val);
    uint32_t (*inl)(uint16_t port);
    void     (*outl)(uint16_t port, uint32_t val);

    /* PCI Configuration & Enumeration */
    int                     (*pci_get_device_count)(void);
    const pdv_pci_device_t* (*pci_get_device)(int index);
    const pdv_pci_device_t* (*pci_find_by_id)(uint16_t vendor, uint16_t device);
    const pdv_pci_device_t* (*pci_find_class)(uint8_t class_code, uint8_t subclass);
    uint32_t (*pci_config_read)(uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset);
    void     (*pci_config_write)(uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset, uint32_t value);
    uint16_t (*pci_enable_io)(const pdv_pci_device_t* dev);
    uint16_t (*pci_enable_memory)(const pdv_pci_device_t* dev);
    uint16_t (*pci_enable_bus_master)(const pdv_pci_device_t* dev);
    uint64_t (*pci_get_bar_size)(const pdv_pci_device_t* dev, int bar);
    uint64_t (*pci_get_bar_address)(const pdv_pci_device_t* dev, int bar);
    uint8_t  (*pci_find_capability)(const pdv_pci_device_t* dev, uint8_t capability);

    /* Timing & Boot Splash */
    void (*sleep_ms)(int ms);
    void (*delay_ms)(uint32_t ms);
    int  (*timer_get_ticks)(void);
    void (*boot_screen_tick)(void);

    /* Framebuffer Surface & Display Subsystem */
    void           (*fb_get_surface)(pdv_fb_surface_t* out_surface);
    void           (*fb_set_surface)(const pdv_fb_surface_t* surface, unsigned char* new_lfb);
    void           (*fb_get_desktop_mode)(int* out_w, int* out_h, int* out_bpp);
    unsigned char* (*fb_get_lfb)(void);
    void           (*fb_flush)(void);
    void           (*fb_apply_ati_cap)(void);
    int            (*register_display_driver)(const pdv_display_driver_t* drv);

    /* Audio Subsystem */
    int  (*register_audio_driver)(const pdv_audio_driver_t* drv);
    void (*audio_set_probe_status)(const char* status);

    /* Block Storage Subsystem */
    pdv_blkdev_t* (*block_register)(const char* name, pdv_blk_type_t type, int unit,
                                    uint32_t sector_size, uint64_t total_sectors,
                                    bool is_readonly, bool is_removable,
                                    int (*read_blocks)(pdv_blkdev_t*, uint64_t, uint32_t, void*),
                                    int (*write_blocks)(pdv_blkdev_t*, uint64_t, uint32_t, const void*),
                                    pdv_media_state_t (*check_media)(pdv_blkdev_t*),
                                    void* priv);
    void (*block_unregister)(pdv_blkdev_t* dev);
    void (*block_set_capacity)(pdv_blkdev_t* dev, uint64_t sectors, uint32_t sector_size);

    /* Generic Driver Status Table */
    int (*register_driver_descriptor)(const pdv_driver_descriptor_t* descriptor);

    /* PCI Interrupts & IRQ-Driven Audio DMA Refill */
    int (*pci_register_irq)(const pdv_pci_device_t* dev, void (*handler)(void* ctx), void* ctx);
    int (*audio_handle_dma_half_irq)(int half_idx);

    /* Boot firmware / EDID mode catalog (appended in DDK 1.0 rev ABI) */
    int (*display_get_mode_count)(void);
    int (*display_get_mode)(int index, pdv_display_mode_t* out_mode);
    int (*display_has_edid)(void);
    const char* (*display_get_mode_source)(void);
    int (*display_get_mode_timing)(int width, int height,
                                   pdv_display_timing_t* out_timing);
    int (*display_get_mode_timing_ex)(int width, int height, int refresh_hz,
                                      pdv_display_timing_t* out_timing);
    uint64_t (*monotonic_ns)(void);

    /* Network subsystem (appended in DDK 1.0 rev ABI, never reorder). */
    int   (*register_netif)(pdv_netif_t* nif);
    void  (*unregister_netif)(pdv_netif_t* nif);
    void  (*net_receive)(pdv_netif_t* nif, const void* frame, size_t len);
    int   (*wifi_register_device)(pdv_wifi_dev_t* dev);
    void  (*wifi_unregister_device)(pdv_wifi_dev_t* dev);
    void  (*wifi_receive)(pdv_wifi_dev_t* dev, const void* frame, size_t len, int8_t rssi);
} pdv_kernel_api_t;

/* Convenience PCI byte/word helpers via kapi */
static inline uint8_t pdv_pci_read8(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset) {
    uint32_t val = kapi->pci_config_read(bus, slot, function, (uint16_t)(offset & ~3u));
    return (uint8_t)((val >> ((offset & 3u) * 8u)) & 0xFFu);
}

static inline void pdv_pci_write8(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset, uint8_t value) {
    uint32_t val = kapi->pci_config_read(bus, slot, function, (uint16_t)(offset & ~3u));
    uint32_t shift = (offset & 3u) * 8u;
    val = (val & ~(0xFFu << shift)) | ((uint32_t)value << shift);
    kapi->pci_config_write(bus, slot, function, (uint16_t)(offset & ~3u), val);
}

static inline uint16_t pdv_pci_read16(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset) {
    uint32_t val = kapi->pci_config_read(bus, slot, function, (uint16_t)(offset & ~3u));
    return (uint16_t)((val >> ((offset & 2u) * 8u)) & 0xFFFFu);
}

static inline void pdv_pci_write16(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset, uint16_t value) {
    uint32_t val = kapi->pci_config_read(bus, slot, function, (uint16_t)(offset & ~3u));
    uint32_t shift = (offset & 2u) * 8u;
    val = (val & ~(0xFFFFu << shift)) | ((uint32_t)value << shift);
    kapi->pci_config_write(bus, slot, function, (uint16_t)(offset & ~3u), val);
}

static inline uint32_t pdv_pci_read32(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset) {
    return kapi->pci_config_read(bus, slot, function, offset);
}

static inline void pdv_pci_write32(const pdv_kernel_api_t* kapi, uint8_t bus, uint8_t slot, uint8_t function, uint16_t offset, uint32_t value) {
    kapi->pci_config_write(bus, slot, function, offset, value);
}

static inline pdv_dma_buffer_t pdv_dma_alloc_aligned(const pdv_kernel_api_t* kapi, size_t size, size_t alignment) {
    pdv_dma_buffer_t buf;
    size_t align = alignment < 4096 ? 4096 : alignment;
    if (kapi->dma_alloc(size, PDV_DMA_BIT_MASK(32), align, &buf) != 0) {
        buf.virt_addr = 0;
        buf.phys_addr = 0;
        buf.dma_addr = 0;
        buf.size = 0;
        buf.dma_mask = 0;
        buf.alignment = 0;
        buf.is_coherent = 0;
    }
    return buf;
}

static inline int pdv_dma_is_valid(const pdv_dma_buffer_t* buf) {
    return buf && buf->virt_addr != 0 && buf->phys_addr != 0 && buf->size != 0;
}

static inline void pdv_dma_flush(const pdv_kernel_api_t* kapi, const pdv_dma_buffer_t* buf) {
    if (buf) kapi->dma_sync_for_device((pdv_dma_buffer_t*)buf);
}

/* Mandatory PDV entry point exported by every *.pdv binary */
int pdv_driver_entry(const pdv_kernel_api_t* kapi);

#endif /* PDV_DDK_H */
