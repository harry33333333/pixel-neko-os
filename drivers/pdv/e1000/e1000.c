/*
 * Intel 8254x / QEMU e1000 NIC driver -- loadable PDEVICE\e1000.pdv module.
 *
 * Network drivers use the same fixed PDV contract as display/audio drivers:
 *   - the manifest (e1000.pdi) declares PDV_CLASS_NETWORK and the PCI IDs;
 *   - pdv_driver_entry() receives the kernel DDI table, probes the hardware
 *     and registers a pdv_netif_t through kapi->register_netif();
 *   - RX frames are delivered with kapi->net_receive(); the network worker
 *     polls the NIC through the registered poll() callback.
 *
 * Polling mode: the NIC never raises interrupts.  First network driver for
 * Pixel Neko OS, now externalised from the kernel (v26A452a).
 */

#include <pdv/ddk.h>

extern void* memcpy(void* dest, const void* src, size_t count);
extern void* memset(void* dest, int value, size_t count);

static const pdv_kernel_api_t* g_kapi;

#define klog(fmt, ...) g_kapi->log_printf("[NET ] " fmt "\n", ##__VA_ARGS__)

#define E1000_VENDOR             0x8086

#define E1000_CTRL               0x0000
#define E1000_STATUS             0x0008
#define E1000_EERD               0x0014
#define E1000_ICR                0x00C0
#define E1000_IMS                0x00D0
#define E1000_IMC                0x00D8
#define E1000_RCTL               0x0100
#define E1000_TCTL               0x0400
#define E1000_RDBAL              0x2800
#define E1000_RDBAH              0x2804
#define E1000_RDLEN              0x2808
#define E1000_RDH                0x2810
#define E1000_RDT                0x2818
#define E1000_TDBAL              0x3800
#define E1000_TDBAH              0x3804
#define E1000_TDLEN              0x3808
#define E1000_TDH                0x3810
#define E1000_TDT                0x3818
#define E1000_MTA                0x5200
#define E1000_RAL0               0x5400
#define E1000_RAH0               0x5404

#define E1000_CTRL_RST           0x04000000u
#define E1000_CTRL_SLU           0x00000040u
#define E1000_EERD_START         0x00000001u
#define E1000_EERD_DONE          0x00000010u
#define E1000_RCTL_EN            0x00000002u
#define E1000_RCTL_BAM           0x00008000u
#define E1000_RCTL_SECRC         0x04000000u
#define E1000_TCTL_EN            0x00000002u
#define E1000_TCTL_PSP           0x00000008u
#define E1000_TCTL_CT            0x000000f0u
#define E1000_TCTL_COLD          0x00040000u
#define E1000_RAH_AV             0x80000000u

#define E1000_RX_COUNT           256
#define E1000_TX_COUNT           64
#define E1000_RX_BUF_SIZE        2048
#define E1000_TX_BUF_SIZE        2048
#define E1000_TX_CMD_EOP         0x01u
#define E1000_TX_CMD_IFCS        0x02u
#define E1000_TX_CMD_RS          0x08u
#define E1000_RX_STATUS_DD       0x01u
#define E1000_RX_STATUS_EOP      0x02u
#define E1000_TX_STATUS_DD       0x01u

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
} e1000_rx_desc_t;

typedef struct __attribute__((packed)) {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
} e1000_tx_desc_t;

static volatile uint8_t* g_mmio;
static pdv_netif_t g_netif;
static pdv_dma_buffer_t g_rx_ring;
static pdv_dma_buffer_t g_tx_ring;
static pdv_dma_buffer_t g_rx_bufs;
static pdv_dma_buffer_t g_tx_bufs;
static uint32_t g_tx_tail, g_rx_next;
static int g_rx_discard;
static int g_ready;

static inline uint32_t e1000_read(uint32_t reg) {
    return pdv_mmio_read32(g_mmio + reg);
}

static inline void e1000_write(uint32_t reg, uint32_t value) {
    pdv_mmio_write32(g_mmio + reg, value);
}

static void e1000_delay_ms(unsigned int ms) {
    uint64_t start = g_kapi->monotonic_ns();
    uint64_t wait = (uint64_t)ms * 1000000ULL;
    /* Before interrupts are enabled, the fallback APIC clock may not tick. */
    for (unsigned int spin = 0; spin < ms * 100000u &&
                                g_kapi->monotonic_ns() - start < wait; ++spin) {
        __asm__ __volatile__("pause");
    }
}

static const uint16_t k_e1000_ids[] = {
    0x100E, /* 82540EM, QEMU default */
    0x100F, /* 82545EM */
};

static const pdv_pci_device_t* e1000_find_device(void) {
    for (size_t i = 0; i < sizeof(k_e1000_ids) / sizeof(k_e1000_ids[0]); i++) {
        const pdv_pci_device_t* dev = g_kapi->pci_find_by_id(E1000_VENDOR, k_e1000_ids[i]);
        if (dev) return dev;
    }
    return NULL;
}

static int e1000_eeprom_read16(uint8_t addr, uint16_t* out) {
    if (!g_mmio || !out) return -1;
    e1000_write(E1000_EERD, ((uint32_t)addr << 8) | E1000_EERD_START);
    for (int i = 0; i < 100000; i++) {
        uint32_t v = e1000_read(E1000_EERD);
        if (v & E1000_EERD_DONE) {
            *out = (uint16_t)(v >> 16);
            return 0;
        }
        __asm__ __volatile__("pause");
    }
    return -1;
}

static int e1000_read_mac(uint8_t mac[6]) {
    uint32_t ral = e1000_read(E1000_RAL0);
    uint32_t rah = e1000_read(E1000_RAH0);
    mac[0] = (uint8_t)(ral & 0xFF);
    mac[1] = (uint8_t)((ral >> 8) & 0xFF);
    mac[2] = (uint8_t)((ral >> 16) & 0xFF);
    mac[3] = (uint8_t)((ral >> 24) & 0xFF);
    mac[4] = (uint8_t)(rah & 0xFF);
    mac[5] = (uint8_t)((rah >> 8) & 0xFF);

    int zero = 1, ff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) zero = 0;
        if (mac[i] != 0xFF) ff = 0;
    }

    if (zero || ff) {
        uint16_t w0 = 0, w1 = 0, w2 = 0;
        if (e1000_eeprom_read16(0, &w0) == 0 &&
            e1000_eeprom_read16(1, &w1) == 0 &&
            e1000_eeprom_read16(2, &w2) == 0) {
            mac[0] = (uint8_t)(w0 & 0xFF);
            mac[1] = (uint8_t)(w0 >> 8);
            mac[2] = (uint8_t)(w1 & 0xFF);
            mac[3] = (uint8_t)(w1 >> 8);
            mac[4] = (uint8_t)(w2 & 0xFF);
            mac[5] = (uint8_t)(w2 >> 8);
        }
    }

    zero = 1; ff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) zero = 0;
        if (mac[i] != 0xFF) ff = 0;
    }
    return (zero || ff || (mac[0] & 1)) ? -1 : 0;
}

static void e1000_write_mac(const uint8_t mac[6]) {
    e1000_write(E1000_RAL0,
                (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24));
    e1000_write(E1000_RAH0,
                (uint32_t)mac[4] | ((uint32_t)mac[5] << 8) | E1000_RAH_AV);
}

static int e1000_send(pdv_netif_t* nif, const void* data, size_t len) {
    (void)nif;
    if (!g_ready || !data || len == 0 || len > E1000_TX_BUF_SIZE) return -1;

    volatile e1000_tx_desc_t* desc = g_tx_ring.virt;
    uint32_t idx = g_tx_tail;
    g_kapi->dma_sync_for_cpu(&g_tx_ring);
    uint32_t next = (idx + 1) % E1000_TX_COUNT;
    if (next == e1000_read(E1000_TDH) || !(desc[idx].status & E1000_TX_STATUS_DD)) return -1;

    /* Each descriptor has its own DMA buffer.  A single shared TX buffer can
     * be overwritten while the previous descriptor is still being transmitted. */
    memcpy((uint8_t*)g_tx_bufs.virt + idx * E1000_TX_BUF_SIZE, data, len);
    g_kapi->dma_sync_for_device(&g_tx_bufs);
    desc[idx].addr = g_tx_bufs.dma_addr + idx * E1000_TX_BUF_SIZE;
    desc[idx].length = (uint16_t)len;
    desc[idx].cso = 0;
    desc[idx].cmd = E1000_TX_CMD_EOP | E1000_TX_CMD_IFCS | E1000_TX_CMD_RS;
    desc[idx].status = 0;
    desc[idx].css = 0;
    desc[idx].special = 0;
    g_kapi->dma_sync_for_device(&g_tx_ring);

    g_tx_tail = next;
    e1000_write(E1000_TDT, g_tx_tail);
    return 0;
}

static void e1000_poll(pdv_netif_t* nif) {
    (void)nif;
    if (!g_ready) return;
    g_netif.link_up = (e1000_read(E1000_STATUS) & 0x02u) != 0;
    g_kapi->dma_sync_for_cpu(&g_rx_ring);
    volatile e1000_rx_desc_t* desc = g_rx_ring.virt;
    for (uint32_t budget = 0; budget < 128; ++budget) {
        uint32_t i = g_rx_next;
        uint8_t status = desc[i].status;
        if (!(status & E1000_RX_STATUS_DD)) break;
        g_kapi->dma_sync_for_cpu(&g_rx_ring);
        uint16_t len = desc[i].length;
        if ((status & E1000_RX_STATUS_EOP) && !g_rx_discard &&
            len <= E1000_RX_BUF_SIZE && !desc[i].errors) {
            g_kapi->dma_sync_for_cpu(&g_rx_bufs);
            g_kapi->net_receive(&g_netif,
                                (uint8_t*)g_rx_bufs.virt + i * E1000_RX_BUF_SIZE, len);
        }
        g_rx_discard = !(status & E1000_RX_STATUS_EOP);
        desc[i].status = 0;
        g_kapi->dma_sync_for_device(&g_rx_ring);
        e1000_write(E1000_RDT, i);
        g_rx_next = (i + 1) % E1000_RX_COUNT;
    }
}

static int e1000_init(void) {
    if (g_ready) return 0;

    const pdv_pci_device_t* dev = e1000_find_device();
    if (!dev) {
        klog("e1000: NIC not found");
        return -1;
    }

    g_kapi->pci_enable_memory(dev);

    uint64_t bar0 = g_kapi->pci_get_bar_address(dev, 0);
    if (!bar0 || dev->bar[0].resource_conflict || dev->bar[0].is_io ||
        g_kapi->pci_get_bar_size(dev, 0) < 0x20000) {
        klog("e1000: BAR0 missing");
        return -1;
    }
    g_mmio = (volatile uint8_t*)g_kapi->mmio_map_uc(bar0, 0x20000);
    if (!g_mmio) {
        klog("e1000: MMIO map failed");
        return -1;
    }

    e1000_write(E1000_IMC, 0xFFFFFFFFu);
    e1000_write(E1000_CTRL, E1000_CTRL_RST);
    e1000_delay_ms(10);
    if (e1000_read(E1000_CTRL) & E1000_CTRL_RST) return -1;
    e1000_write(E1000_IMC, 0xFFFFFFFFu);
    (void)e1000_read(E1000_ICR);
    memset(&g_netif, 0, sizeof(g_netif));
    if (e1000_read_mac(g_netif.mac)) return -1;

    e1000_write(E1000_RCTL, 0);
    e1000_write(E1000_TCTL, 0);
    for (int i = 0; i < 128; i++) e1000_write(E1000_MTA + i * 4, 0);

    if (g_kapi->dma_alloc(E1000_RX_COUNT * sizeof(e1000_rx_desc_t), PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_rx_ring) != 0 ||
        g_kapi->dma_alloc(E1000_TX_COUNT * sizeof(e1000_tx_desc_t), PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_tx_ring) != 0 ||
        g_kapi->dma_alloc(E1000_RX_COUNT * E1000_RX_BUF_SIZE, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_rx_bufs) != 0 ||
        g_kapi->dma_alloc(E1000_TX_COUNT * E1000_TX_BUF_SIZE, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_tx_bufs) != 0) {
        klog("e1000: DMA allocation failed");
        goto free_dma;
    }

    memset(g_rx_ring.virt, 0, E1000_RX_COUNT * sizeof(e1000_rx_desc_t));
    memset(g_tx_ring.virt, 0, E1000_TX_COUNT * sizeof(e1000_tx_desc_t));
    for (uint32_t i = 0; i < E1000_RX_COUNT; i++) {
        e1000_rx_desc_t* desc = (e1000_rx_desc_t*)g_rx_ring.virt + i;
        desc->addr = g_rx_bufs.dma_addr + i * E1000_RX_BUF_SIZE;
        desc->status = 0;
    }
    for (uint32_t i = 0; i < E1000_TX_COUNT; i++) {
        e1000_tx_desc_t* desc = (e1000_tx_desc_t*)g_tx_ring.virt + i;
        desc->status = E1000_TX_STATUS_DD;
        desc->cmd = 0;
        desc->addr = 0;
    }
    g_kapi->dma_sync_for_device(&g_rx_ring);
    g_kapi->dma_sync_for_device(&g_tx_ring);

    e1000_write_mac(g_netif.mac);

    g_kapi->pci_enable_bus_master(dev);
    e1000_write(E1000_RDBAL, (uint32_t)g_rx_ring.dma_addr);
    e1000_write(E1000_RDBAH, (uint32_t)(g_rx_ring.dma_addr >> 32));
    e1000_write(E1000_RDLEN, E1000_RX_COUNT * sizeof(e1000_rx_desc_t));
    e1000_write(E1000_RDH, 0);
    e1000_write(E1000_RDT, E1000_RX_COUNT - 1);

    e1000_write(E1000_TDBAL, (uint32_t)g_tx_ring.dma_addr);
    e1000_write(E1000_TDBAH, (uint32_t)(g_tx_ring.dma_addr >> 32));
    e1000_write(E1000_TDLEN, E1000_TX_COUNT * sizeof(e1000_tx_desc_t));
    e1000_write(E1000_TDH, 0);
    e1000_write(E1000_TDT, 0);

    e1000_write(E1000_RCTL,
                E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC);
    e1000_write(E1000_TCTL,
                E1000_TCTL_EN | E1000_TCTL_PSP |
                E1000_TCTL_CT | E1000_TCTL_COLD);
    e1000_write(E1000_CTRL, e1000_read(E1000_CTRL) | E1000_CTRL_SLU);

    memcpy(g_netif.name, "e1000", 6);
    memcpy(g_netif.driver, "e1000", 6);
    g_netif.type = PDV_NET_IFACE_TYPE_ETHERNET;
    g_netif.mtu = 1500;
    g_netif.link_up = (e1000_read(E1000_STATUS) & 0x02u) != 0;
    g_netif.send = e1000_send;
    g_netif.poll = e1000_poll;
    g_tx_tail = 0;
    g_rx_next = 0;
    g_ready = 1;

    if (g_kapi->register_netif(&g_netif) != 0) {
        g_ready = 0;
        e1000_write(E1000_RCTL, 0);
        e1000_write(E1000_TCTL, 0);
        (void)e1000_read(E1000_STATUS);
        goto free_dma;
    }

    klog("e1000 up: %02x:%02x:%02x:%02x:%02x:%02x link=%s",
         g_netif.mac[0], g_netif.mac[1], g_netif.mac[2],
         g_netif.mac[3], g_netif.mac[4], g_netif.mac[5],
         g_netif.link_up ? "up" : "down");
    return 0;

free_dma:
    g_kapi->dma_free(&g_rx_ring);
    g_kapi->dma_free(&g_tx_ring);
    g_kapi->dma_free(&g_rx_bufs);
    g_kapi->dma_free(&g_tx_bufs);
    return -1;
}

int pdv_driver_entry(const pdv_kernel_api_t* kapi) {
    if (!kapi || kapi->ddk_version < PDV_DDK_VERSION_1_0 ||
        !kapi->register_netif || !kapi->net_receive)
        return -1;
    g_kapi = kapi;
    return e1000_init() == 0 ? 0 : 1;
}
