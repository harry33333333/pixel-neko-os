/*
 * Realtek RTL8139 series NIC driver -- loadable PDEVICE\rtl8139.pdv module.
 *
 * Supports the classic RTL8139 PCI I/O BAR layout used by QEMU, VMware
 * (where an RTL8139 device is exposed), and many real RTL8139 cards.
 * Externalised from the kernel into the fixed PDV network-driver form.
 */

#include <pdv/ddk.h>

extern void* memcpy(void* dest, const void* src, size_t count);
extern void* memset(void* dest, int value, size_t count);

static const pdv_kernel_api_t* g_kapi;

#define klog(fmt, ...) g_kapi->log_printf("[NET ] " fmt "\n", ##__VA_ARGS__)

#define RTL8139_VENDOR          0x10EC
#define RTL8139_DEVICE          0x8139

#define RTL_REG_IDR0            0x00
#define RTL_REG_MAR0            0x08
#define RTL_REG_TSD0            0x10
#define RTL_REG_TSAD0           0x20 /* TX DMA addresses follow four TSD registers. */
#define RTL_REG_RBSTART         0x30
#define RTL_REG_CR              0x37
#define RTL_REG_CAPR            0x38
#define RTL_REG_IMR             0x3C
#define RTL_REG_ISR             0x3E
#define RTL_REG_TCR             0x40
#define RTL_REG_RCR             0x44
#define RTL_REG_9346CR          0x50
#define RTL_REG_CONFIG1         0x52
#define RTL_REG_MSR             0x58
#define RTL_MSR_LINK_DOWN       0x04u
#define RTL_ISR_RX_OVERFLOW     0x0050u

#define RTL_CR_RST              0x10
#define RTL_CR_RE               0x08
#define RTL_CR_TE               0x04
#define RTL_CR_BUFE             0x01

#define RTL_RCR_APM             0x00000002u
#define RTL_RCR_AB              0x00000008u
#define RTL_RCR_WRAP            0x00000080u
#define RTL_RCR_DMA_BURST       0x00000700u
#define RTL_RCR_FIFO_THRESHOLD  0x0000e000u

#define RTL_TCR_DEFAULT         0x03000700u

#define RTL_TSD_OWN             0x00002000u

#define RTL_RX_RING_SIZE        8192u
#define RTL_RX_BUFFER_SIZE      (RTL_RX_RING_SIZE + 0x1000u)
#define RTL_TX_COUNT            4u
#define RTL_TX_BUFFER_SIZE      2048u
#define RTL_RX_STATUS_ROK       0x01u

static uint16_t g_io_base;
static pdv_netif_t g_netif;
static pdv_dma_buffer_t g_rx_buffer;
static pdv_dma_buffer_t g_tx_buffers;
static uint32_t g_rx_offset;
static uint32_t g_tx_index;
static int g_ready;

static void rtl8139_delay_ms(unsigned int ms) {
    uint64_t start = g_kapi->monotonic_ns();
    uint64_t wait = (uint64_t)ms * 1000000ULL;
    /* Before interrupts are enabled, the fallback APIC clock may not tick. */
    for (unsigned int spin = 0; spin < ms * 100000u &&
                                g_kapi->monotonic_ns() - start < wait; ++spin) {
        __asm__ __volatile__("pause");
    }
}

static int rtl8139_read_mac(uint8_t mac[6]) {
    pdv_outb(g_io_base + RTL_REG_9346CR, 0xC0);
    for (int i = 0; i < 6; i++) {
        mac[i] = pdv_inb(g_io_base + RTL_REG_IDR0 + i);
    }
    pdv_outb(g_io_base + RTL_REG_9346CR, 0x00);

    int zero = 1, ff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) zero = 0;
        if (mac[i] != 0xFF) ff = 0;
    }
    return (zero || ff || (mac[0] & 1)) ? -1 : 0;
}

static int rtl8139_send(pdv_netif_t* nif, const void* data, size_t len) {
    (void)nif;
    if (!g_ready || !data || len == 0 || len > RTL_TX_BUFFER_SIZE) return -1;

    uint32_t idx = g_tx_index;
    if (!(pdv_inl(g_io_base + RTL_REG_TSD0 + idx * 4) & RTL_TSD_OWN)) return -1;

    uint8_t* dst = (uint8_t*)g_tx_buffers.virt + idx * RTL_TX_BUFFER_SIZE;
    memcpy(dst, data, len);
    g_kapi->dma_sync_for_device(&g_tx_buffers);

    pdv_outl(g_io_base + RTL_REG_TSAD0 + idx * 4,
             (uint32_t)(g_tx_buffers.dma_addr + idx * RTL_TX_BUFFER_SIZE));
    pdv_outl(g_io_base + RTL_REG_TSD0 + idx * 4, (uint32_t)len);

    g_tx_index = (idx + 1) % RTL_TX_COUNT;
    return 0;
}

static void rtl8139_start_rx(void) {
    g_rx_offset = 0;
    pdv_outl(g_io_base + RTL_REG_RBSTART, (uint32_t)g_rx_buffer.dma_addr);
    pdv_outw(g_io_base + RTL_REG_CAPR, (uint16_t)-16);
    pdv_outb(g_io_base + RTL_REG_CR, RTL_CR_RE | RTL_CR_TE);
    pdv_outl(g_io_base + RTL_REG_RCR, RTL_RCR_APM | RTL_RCR_AB | RTL_RCR_WRAP |
                                      RTL_RCR_DMA_BURST | RTL_RCR_FIFO_THRESHOLD);
}

static void rtl8139_restart_rx(void) {
    pdv_outb(g_io_base + RTL_REG_CR, RTL_CR_TE);
    pdv_outw(g_io_base + RTL_REG_ISR, RTL_ISR_RX_OVERFLOW);
    rtl8139_start_rx();
}

static void rtl8139_poll(pdv_netif_t* nif) {
    (void)nif;
    if (!g_ready) return;
    g_netif.link_up = !(pdv_inb(g_io_base + RTL_REG_MSR) & RTL_MSR_LINK_DOWN);
    if (pdv_inw(g_io_base + RTL_REG_ISR) & RTL_ISR_RX_OVERFLOW) {
        rtl8139_restart_rx();
        return;
    }
    const uint8_t* rx = g_rx_buffer.virt;
    for (unsigned budget = 0; budget < 16 &&
                              !(pdv_inb(g_io_base + RTL_REG_CR) & RTL_CR_BUFE); ++budget) {
        g_kapi->dma_sync_for_cpu(&g_rx_buffer);
        const uint8_t* packet = rx + g_rx_offset;
        uint16_t status = (uint16_t)(packet[0] | ((uint16_t)packet[1] << 8));
        uint16_t len = (uint16_t)(packet[2] | ((uint16_t)packet[3] << 8));
        if (len == 0xfff0) break; /* DMA in progress. */
        if (len < 4 || len > PDV_NET_MAX_FRAME + 4) { rtl8139_restart_rx(); break; }
        if (status & RTL_RX_STATUS_ROK) g_kapi->net_receive(&g_netif, packet + 4, len - 4);
        g_rx_offset = ((g_rx_offset + len + 7) & ~3u) & (RTL_RX_RING_SIZE - 1);
        pdv_outw(g_io_base + RTL_REG_CAPR, (uint16_t)(g_rx_offset - 16));
    }
    pdv_outw(g_io_base + RTL_REG_ISR,
             (uint16_t)(pdv_inw(g_io_base + RTL_REG_ISR) & ~RTL_ISR_RX_OVERFLOW));
}

static int rtl8139_init(void) {
    if (g_ready) return 0;

    const pdv_pci_device_t* dev = g_kapi->pci_find_by_id(RTL8139_VENDOR, RTL8139_DEVICE);
    if (!dev) {
        klog("rtl8139: NIC not found");
        return -1;
    }

    uint64_t bar0 = g_kapi->pci_get_bar_address(dev, 0);
    if (!bar0 || dev->bar[0].resource_conflict || bar0 > 0xff00u || !dev->bar[0].is_io ||
        g_kapi->pci_get_bar_size(dev, 0) < 0x100) {
        klog("rtl8139: I/O BAR invalid");
        return -1;
    }
    g_io_base = (uint16_t)bar0;
    g_kapi->pci_enable_io(dev);

    pdv_outb(g_io_base + RTL_REG_CONFIG1, 0x00);
    pdv_outb(g_io_base + RTL_REG_CR, RTL_CR_RST);
    for (int i = 0; i < 100; i++) {
        if (!(pdv_inb(g_io_base + RTL_REG_CR) & RTL_CR_RST)) break;
        rtl8139_delay_ms(1);
    }
    if (pdv_inb(g_io_base + RTL_REG_CR) & RTL_CR_RST) return -1;
    pdv_outb(g_io_base + RTL_REG_CR, 0);
    memset(&g_netif, 0, sizeof(g_netif));
    if (rtl8139_read_mac(g_netif.mac)) return -1;

    if (g_kapi->dma_alloc(RTL_RX_BUFFER_SIZE, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_rx_buffer) != 0 ||
        g_kapi->dma_alloc(RTL_TX_COUNT * RTL_TX_BUFFER_SIZE, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_tx_buffers) != 0) {
        klog("rtl8139: DMA allocation failed");
        goto free_dma;
    }

    memset(g_rx_buffer.virt, 0, RTL_RX_BUFFER_SIZE);
    memset(g_tx_buffers.virt, 0, RTL_TX_COUNT * RTL_TX_BUFFER_SIZE);
    g_kapi->dma_sync_for_device(&g_rx_buffer);
    g_kapi->dma_sync_for_device(&g_tx_buffers);

    g_kapi->pci_enable_bus_master(dev);
    pdv_outw(g_io_base + RTL_REG_IMR, 0);
    pdv_outw(g_io_base + RTL_REG_ISR, 0xffff);
    rtl8139_start_rx();
    pdv_outl(g_io_base + RTL_REG_TCR, RTL_TCR_DEFAULT);
    memcpy(g_netif.name, "rtl8139", 8);
    memcpy(g_netif.driver, "rtl8139", 8);
    g_netif.type = PDV_NET_IFACE_TYPE_ETHERNET;
    g_netif.mtu = 1500;
    g_netif.link_up = !(pdv_inb(g_io_base + RTL_REG_MSR) & RTL_MSR_LINK_DOWN);
    g_netif.send = rtl8139_send;
    g_netif.poll = rtl8139_poll;
    g_rx_offset = 0;
    g_tx_index = 0;
    g_ready = 1;

    if (g_kapi->register_netif(&g_netif) != 0) {
        g_ready = 0;
        pdv_outb(g_io_base + RTL_REG_CR, 0);
        goto free_dma;
    }

    klog("rtl8139 up: %02x:%02x:%02x:%02x:%02x:%02x io=0x%04x",
         g_netif.mac[0], g_netif.mac[1], g_netif.mac[2],
         g_netif.mac[3], g_netif.mac[4], g_netif.mac[5],
         g_io_base);
    return 0;

free_dma:
    g_kapi->dma_free(&g_rx_buffer);
    g_kapi->dma_free(&g_tx_buffers);
    return -1;
}

int pdv_driver_entry(const pdv_kernel_api_t* kapi) {
    if (!kapi || kapi->ddk_version < PDV_DDK_VERSION_1_0 ||
        !kapi->register_netif || !kapi->net_receive)
        return -1;
    g_kapi = kapi;
    return rtl8139_init() == 0 ? 0 : 1;
}
