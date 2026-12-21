/*
 * Realtek RTL8168 / RTL8111 Gigabit Ethernet driver -- loadable
 * PDEVICE\rtl8168.pdv module (PDV_CLASS_NETWORK, polling mode).
 *
 * Covers the RTL8168B/C/CP/D/E/F/8411 (PHYAR generation) and, in a basic
 * configuration, the newer RTL8168G/GU/H/EP/FP parts.  The register layout
 * and descriptor format follow the public Realtek RTL8168 programming model:
 *   - 16-byte TX/RX descriptors (len/flags, vlan, 64-bit buffer address)
 *   - TxDescStartAddr 0x20, RxDescAddr 0xE4 (high word first)
 *   - ChipCmd 0x37 (Reset / RXEnable / TXEnable), TxPoll 0x38
 *   - legacy PHY access through PHYAR 0x60 (pre-RTL8168G)
 *
 * Like e1000.pdv / rtl8139.pdv it registers a pdv_netif_t with the kernel
 * through the fixed network PDV contract; the network worker polls it.
 */

#include <pdv/ddk.h>

extern void* memcpy(void* dest, const void* src, size_t count);
extern void* memset(void* dest, int value, size_t count);

static const pdv_kernel_api_t* g_kapi;

#define klog(fmt, ...) g_kapi->log_printf("[NET ] " fmt "\n", ##__VA_ARGS__)

#define RTL8168_VENDOR           0x10EC
#define RTL8168_DEVICE           0x8168
#define RTL8162_DEVICE           0x8162
#define RTL8161_DEVICE           0x8161
#define RTL8411_DEVICE           0x8168

/* Registers (first MMIO BAR). */
#define RTL_REG_MAC0             0x00
#define RTL_REG_MAR0             0x08
#define RTL_REG_TX_DESC_LO       0x20
#define RTL_REG_TX_DESC_HI       0x24
#define RTL_REG_CHIP_CMD         0x37
#define RTL_REG_TX_POLL          0x38
#define RTL_REG_INTR_MASK        0x3C
#define RTL_REG_INTR_STATUS      0x3E
#define RTL_REG_TX_CONFIG        0x40
#define RTL_REG_RX_CONFIG        0x44
#define RTL_REG_CFG9346          0x50
#define RTL_REG_PHYAR            0x60
#define RTL_REG_PHYSTATUS        0x6C
#define RTL_REG_ERIDR            0x70   /* ERI data (RTL8168E-VL and later) */
#define RTL_REG_ERIAR            0x74   /* ERI address/command */
#define RTL_ERIAR_FLAG           0x80000000u
#define RTL_ERIAR_MASK_1111      (0xFu << 12)
#define RTL_REG_GPHY_OCP         0xB8   /* OCP GPHY access (RTL8168G and later) */
#define RTL_GPHY_OCP_FLAG        0x80000000u
#define RTL_OCP_STD_PHY_BASE     0xA400u
#define RTL_REG_CPLUS_CMD        0xE0
#define RTL_REG_INT_MODERATE     0xE2
#define RTL_REG_RX_DESC_LO       0xE4
#define RTL_REG_RX_DESC_HI       0xE8
#define RTL_REG_MAX_TX_PKT_SIZE  0xEC
#define RTL_REG_RX_MAX_SIZE      0xDA

#define RTL_CMD_RESET            0x10
#define RTL_CMD_RX_ENABLE        0x08
#define RTL_CMD_TX_ENABLE        0x04
#define RTL_CMD_STOP             0x80

#define RTL_TXCFG_DMA_UNLIMITED  (7u << 8)
#define RTL_TXCFG_IFG            (3u << 24)
#define RTL_TXCFG_AUTO_FIFO      (1u << 7)  /* 8111E-VL and later */

#define RTL_RXCFG_ACCEPT_ALL     0x1u
#define RTL_RXCFG_ACCEPT_PHYS    0x2u
#define RTL_RXCFG_ACCEPT_MULTI   0x4u
#define RTL_RXCFG_ACCEPT_BCAST   0x8u
#define RTL_RXCFG_ACCEPT_MASK    0x3Fu
#define RTL_RXCFG_DMA_UNLIMITED  (7u << 8)
#define RTL_RXCFG_FIFO_THRESH    (7u << 13)
#define RTL_RXCFG_MULTI_EN       (1u << 14)
#define RTL_RXCFG_128_INT_EN     (1u << 15)
#define RTL_RXCFG_EARLY_OFF      (1u << 11) /* RTL8168G/H and later */

#define RTL_CFG9346_UNLOCK       0xC0

#define RTL_DESC_OWN             0x8000u
#define RTL_DESC_EOR             0x4000u
#define RTL_DESC_FS              0x2000u
#define RTL_DESC_LS              0x1000u
#define RTL_RX_DESC_ERROR        0x0020u
#define RTL_RX_DESC_LEN_MASK     0x3FFFu

#define RTL_TX_POLL_NPQ          0x40u

#define RTL_PHY_FLAG             0x80000000u
#define RTL_PHY_BMCR             0u
#define RTL_PHY_ANAR             4u
#define RTL_PHY_GBCR             9u
#define RTL_PHY_BMCR_RESET       0x8000u
#define RTL_PHY_BMCR_ANEG        0x1000u
#define RTL_PHY_BMCR_RESTART     0x0200u

#define RTL_RX_DESC_COUNT        128u
#define RTL_TX_DESC_COUNT        32u
#define RTL_RX_BUF_SIZE          2048u
#define RTL_TX_BUF_SIZE          2048u

typedef struct __attribute__((packed)) {
    uint16_t length;   /* low 16 bits of opts1: buffer size / received length */
    uint16_t flags;    /* high 16 bits of opts1: OWN, EOR, FS, LS, ... */
    uint16_t vlan_tag;
    uint16_t vlan_flags;
    uint32_t addr_low;
    uint32_t addr_high;
} rtl8168_desc_t;

static volatile uint8_t* g_mmio;
static pdv_netif_t g_netif;
static pdv_dma_buffer_t g_rx_ring;
static pdv_dma_buffer_t g_rx_bufs;
static pdv_dma_buffer_t g_tx_ring;
static pdv_dma_buffer_t g_tx_bufs;
static uint32_t g_xid;
static uint32_t g_tx_next;
static uint32_t g_rx_next;
static int g_ready;
static int g_phy_legacy;
static int g_eri_mac;

static inline uint8_t rtl_r8(uint32_t reg) {
    return pdv_mmio_read8(g_mmio + reg);
}
static inline uint16_t rtl_r16(uint32_t reg) {
    return pdv_mmio_read16(g_mmio + reg);
}
static inline uint32_t rtl_r32(uint32_t reg) {
    return pdv_mmio_read32(g_mmio + reg);
}
static inline void rtl_w8(uint32_t reg, uint8_t value) {
    pdv_mmio_write8(g_mmio + reg, value);
}
static inline void rtl_w16(uint32_t reg, uint16_t value) {
    pdv_mmio_write16(g_mmio + reg, value);
}
static inline void rtl_w32(uint32_t reg, uint32_t value) {
    pdv_mmio_write32(g_mmio + reg, value);
}
static inline void rtl_w64(uint32_t reg, uint64_t value) {
    /* Some RTL8168 revisions require the high word to be written first. */
    rtl_w32(reg + 4, (uint32_t)(value >> 32));
    rtl_w32(reg, (uint32_t)(value & 0xFFFFFFFFu));
}

static void rtl8168_delay_ms(unsigned int ms) {
    uint64_t start = g_kapi->monotonic_ns();
    uint64_t wait = (uint64_t)ms * 1000000ULL;
    for (unsigned int spin = 0; spin < ms * 100000u &&
                                g_kapi->monotonic_ns() - start < wait; ++spin) {
        __asm__ __volatile__("pause");
    }
}

/* Legacy PHY register access (RTL8168B .. RTL8168F/8411). */
static uint16_t rtl8168_phy_read(uint8_t addr) {
    rtl_w32(RTL_REG_PHYAR, (uint32_t)(addr & 0x1Fu) << 16);
    for (unsigned int i = 0; i < 100000u; i++) {
        uint32_t v = rtl_r32(RTL_REG_PHYAR);
        if (v & RTL_PHY_FLAG) return (uint16_t)(v & 0xFFFFu);
        __asm__ __volatile__("pause");
    }
    return 0xFFFFu;
}

static void rtl8168_phy_write(uint8_t addr, uint16_t value) {
    rtl_w32(RTL_REG_PHYAR, RTL_PHY_FLAG | ((uint32_t)(addr & 0x1Fu) << 16) | value);
    for (unsigned int i = 0; i < 100000u; i++) {
        if ((rtl_r32(RTL_REG_PHYAR) & RTL_PHY_FLAG) == 0u) return;
        __asm__ __volatile__("pause");
    }
}

/* Extended Register Interface read (RTL8168E-VL and later).  The command
 * writes ERIAR (0x74) with the mask 0xF000 | address and polls bit 31 until
 * the data is ready in ERIDR (0x70).  The MAC address of these chips is
 * stored in ERI 0xE0 (bytes 0..3) and 0xE4 (bytes 4..5); the legacy
 * MAC0..MAC5 registers at 0x00 do not hold it. */
static uint32_t rtl8168_eri_read(uint32_t addr) {
    rtl_w32(RTL_REG_ERIAR, RTL_ERIAR_MASK_1111 | (addr & 0xFFFu));
    for (unsigned int i = 0; i < 200000u; i++) {
        if (rtl_r32(RTL_REG_ERIAR) & RTL_ERIAR_FLAG) return rtl_r32(RTL_REG_ERIDR);
        __asm__ __volatile__("pause");
    }
    return 0xFFFFFFFFu;
}

/* OCP GPHY access used by RTL8168G / H and later (GPHY_OCP 0xB8).  PHY
 * register `reg` lives at OCP address OCP_STD_PHY_BASE + reg * 2. */
static uint32_t rtl8168_phy_ocp_read(uint32_t reg) {
    rtl_w32(RTL_REG_GPHY_OCP, reg << 15);
    for (unsigned int i = 0; i < 100000u; i++) {
        uint32_t v = rtl_r32(RTL_REG_GPHY_OCP);
        if (v & RTL_GPHY_OCP_FLAG) return v & 0xFFFFu;
        __asm__ __volatile__("pause");
    }
    return 0xFFFFFFFFu;
}

static void rtl8168_phy_ocp_write(uint32_t reg, uint16_t value) {
    rtl_w32(RTL_REG_GPHY_OCP, RTL_GPHY_OCP_FLAG | (reg << 15) | value);
    for (unsigned int i = 0; i < 100000u; i++) {
        if ((rtl_r32(RTL_REG_GPHY_OCP) & RTL_GPHY_OCP_FLAG) == 0u) return;
        __asm__ __volatile__("pause");
    }
}

/* XID identification table (TXConfig >> 20 & 0xfcf), following the public
 * r8169 mac_info mask/value table.  Different silicon revisions can differ
 * in the low bits of the XID, so matching is done with a mask instead of an
 * exact value.  Required for "Realtek PCIe GbE Family Controller" boards
 * with DEV_8168 and a recent revision (e.g. REV_2B -> XID 0x541).
 *
 * phy_legacy: legacy PHYAR register works (up to RTL8168F/8411).
 * eri_mac:    the MAC address lives in ERI registers 0xE0/0xE4 instead of
 *             the MAC0..MAC5 MMIO registers (RTL8168E-VL and later). */
typedef struct {
    uint16_t mask;
    uint16_t value;
    const char* name;
    uint8_t phy_legacy;
    uint8_t eri_mac;
} rtl8168_chip_t;

static const rtl8168_chip_t g_rtl8168_chips[] = {
    /* RTL8168B */
    { 0x7C8, 0x380, "RTL8168B/8111B", 1, 0 },
    { 0x7C8, 0x300, "RTL8168B/8111B", 1, 0 },
    /* RTL8168C */
    { 0x7CF, 0x3C9, "RTL8168C/8111C", 1, 0 },
    { 0x7CF, 0x3C8, "RTL8168C/8111C", 1, 0 },
    { 0x7C8, 0x3C8, "RTL8168CP/8111CP", 1, 0 },
    { 0x7CF, 0x3C0, "RTL8168C/8111C", 1, 0 },
    { 0x7CF, 0x3C2, "RTL8168C/8111C", 1, 0 },
    { 0x7CF, 0x3C3, "RTL8168C/8111C", 1, 0 },
    { 0x7C8, 0x3C0, "RTL8168CP/8111CP", 1, 0 },
    /* RTL8168D / DP */
    { 0x7CF, 0x281, "RTL8168D/8111D", 1, 0 },
    { 0x7C8, 0x280, "RTL8168D/8111D", 1, 0 },
    { 0x7CF, 0x28A, "RTL8168DP/8111DP", 1, 0 },
    { 0x7CF, 0x28B, "RTL8168DP/8111DP", 1, 0 },
    /* RTL8168E / E-VL */
    { 0x7C8, 0x2C8, "RTL8168E-VL/8111E-VL", 1, 1 },
    { 0x7CF, 0x2C1, "RTL8168E/8111E", 1, 0 },
    { 0x7C8, 0x2C0, "RTL8168E/8111E", 1, 0 },
    /* RTL8168F / RTL8411 */
    { 0x7C8, 0x488, "RTL8411", 1, 1 },
    { 0x7CF, 0x481, "RTL8168F/8111F", 1, 1 },
    { 0x7CF, 0x480, "RTL8168F/8111F", 1, 1 },
    /* RTL8168G / RTL8411B */
    { 0x7CF, 0x5C8, "RTL8411B", 0, 1 },
    { 0x7CF, 0x509, "RTL8168G/8111G", 0, 1 },
    { 0x7CF, 0x4C0, "RTL8168G/8111G", 0, 1 },
    /* RTL8168H (XID 0x541 / 0x540) */
    { 0x7CF, 0x541, "RTL8168H/8111H", 0, 1 },
    { 0x7CF, 0x540, "RTL8168H/8111H", 0, 1 },
    /* RTL8168M (XID 0x6c0, PCI rev 2b): Realtek says its handling is
     * identical to RTL8168H; Linux r8169 maps it to the same MAC_VER_46
     * path (upstream 39f59c72 "r8169: add support for RTL8168M"). */
    { 0x7CF, 0x6C0, "RTL8168M/8111M", 0, 1 },
    /* RTL8168EP */
    { 0x7CF, 0x502, "RTL8168EP/8111EP", 0, 1 },
    { 0x7CF, 0x500, "RTL8168EP/8111EP", 0, 1 },
    /* RTL8117 / RTL8168FP / 8168GU */
    { 0x7CF, 0x54B, "RTL8117", 0, 1 },
    { 0x7CF, 0x54A, "RTL8117", 0, 1 },
    { 0x7CF, 0x548, "RTL8168FP/8117", 0, 1 },
    { 0x7CF, 0x508, "RTL8168GU/8111GU", 0, 1 },
};

static const rtl8168_chip_t* rtl8168_chip_lookup(uint16_t xid) {
    for (unsigned i = 0; i < sizeof(g_rtl8168_chips) / sizeof(g_rtl8168_chips[0]); i++) {
        const rtl8168_chip_t* c = &g_rtl8168_chips[i];
        if ((xid & c->mask) == c->value) return c;
    }
    return NULL;
}

static int rtl8168_mac_valid(const uint8_t mac[6]) {
    int zero = 1, ff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) zero = 0;
        if (mac[i] != 0xFF) ff = 0;
    }
    return !(zero || ff || (mac[0] & 1));
}

static void rtl8168_read_mac(uint8_t mac[6]) {
    if (g_eri_mac) {
        uint32_t lo = rtl8168_eri_read(0xE0u);
        uint32_t hi = rtl8168_eri_read(0xE4u);
        mac[0] = (uint8_t)(lo & 0xFFu);
        mac[1] = (uint8_t)((lo >> 8) & 0xFFu);
        mac[2] = (uint8_t)((lo >> 16) & 0xFFu);
        mac[3] = (uint8_t)((lo >> 24) & 0xFFu);
        mac[4] = (uint8_t)(hi & 0xFFu);
        mac[5] = (uint8_t)((hi >> 8) & 0xFFu);
        if (rtl8168_mac_valid(mac)) return;
    }
    for (int i = 0; i < 6; i++) mac[i] = rtl_r8(RTL_REG_MAC0 + (uint32_t)i);
}

static void rtl8168_reset(void) {
    rtl_w8(RTL_REG_CHIP_CMD, RTL_CMD_RESET);
    for (unsigned int i = 0; i < 1000u; i++) {
        if ((rtl_r8(RTL_REG_CHIP_CMD) & RTL_CMD_RESET) == 0u) break;
        rtl8168_delay_ms(1);
    }
}

static void rtl8168_start_rx(void) {
    for (uint32_t i = 0; i < RTL_RX_DESC_COUNT; i++) {
        rtl8168_desc_t* d = (rtl8168_desc_t*)g_rx_ring.virt + i;
        d->length = (uint16_t)RTL_RX_BUF_SIZE;
        d->flags = (uint16_t)(RTL_DESC_OWN |
                              (i == RTL_RX_DESC_COUNT - 1u ? RTL_DESC_EOR : 0u));
        d->vlan_tag = 0;
        d->vlan_flags = 0;
        uint64_t pa = g_rx_bufs.dma_addr + (uint64_t)i * RTL_RX_BUF_SIZE;
        d->addr_low = (uint32_t)(pa & 0xFFFFFFFFu);
        d->addr_high = (uint32_t)(pa >> 32);
    }
    g_kapi->dma_sync_for_device(&g_rx_ring);
    g_rx_next = 0;

    rtl_w64(RTL_REG_RX_DESC_LO, g_rx_ring.dma_addr);
    rtl_w16(RTL_REG_RX_MAX_SIZE, (uint16_t)RTL_RX_BUF_SIZE);
    uint32_t rxcfg = RTL_RXCFG_ACCEPT_PHYS | RTL_RXCFG_ACCEPT_MULTI |
                     RTL_RXCFG_ACCEPT_BCAST | RTL_RXCFG_DMA_UNLIMITED;
    if (g_eri_mac) {
        /* RTL8168E-VL and later (Linux rtl_init_rxcfg VER_40..53):
         * RX128_INT_EN | RX_MULTI_EN | RX_DMA_BURST | RX_EARLY_OFF. */
        rxcfg |= RTL_RXCFG_128_INT_EN | RTL_RXCFG_MULTI_EN | RTL_RXCFG_EARLY_OFF;
    } else {
        rxcfg |= RTL_RXCFG_FIFO_THRESH | RTL_RXCFG_128_INT_EN;
    }
    rtl_w32(RTL_REG_RX_CONFIG, rxcfg);
}

static void rtl8168_start_tx(void) {
    for (uint32_t i = 0; i < RTL_TX_DESC_COUNT; i++) {
        rtl8168_desc_t* d = (rtl8168_desc_t*)g_tx_ring.virt + i;
        d->length = 0;
        d->flags = (uint16_t)(RTL_DESC_FS | RTL_DESC_LS |
                              (i == RTL_TX_DESC_COUNT - 1u ? RTL_DESC_EOR : 0u));
        d->vlan_tag = 0;
        d->vlan_flags = 0;
        uint64_t pa = g_tx_bufs.dma_addr + (uint64_t)i * RTL_TX_BUF_SIZE;
        d->addr_low = (uint32_t)(pa & 0xFFFFFFFFu);
        d->addr_high = (uint32_t)(pa >> 32);
    }
    g_kapi->dma_sync_for_device(&g_tx_ring);
    g_tx_next = 0;

    rtl_w64(RTL_REG_TX_DESC_LO, g_tx_ring.dma_addr);
    uint32_t txcfg = RTL_TXCFG_DMA_UNLIMITED | RTL_TXCFG_IFG;
    if (g_eri_mac) txcfg |= RTL_TXCFG_AUTO_FIFO; /* 8111E-VL and later */
    rtl_w32(RTL_REG_TX_CONFIG, txcfg);
    rtl_w8(RTL_REG_MAX_TX_PKT_SIZE, 0x3Fu); /* 8064 bytes */
}

static void rtl8168_setup_phy(void) {
    if (g_eri_mac) {
        /* RTL8168G/H/EP: PHY is accessed through OCP (GPHY_OCP 0xB8). */
        uint32_t bmcr = rtl8168_phy_ocp_read(RTL_OCP_STD_PHY_BASE +
                                             2u * RTL_PHY_BMCR);
        if (bmcr == 0xFFFFFFFFu) return; /* OCP not answering: keep PHY defaults */
        rtl8168_phy_ocp_write(RTL_OCP_STD_PHY_BASE + 2u * RTL_PHY_BMCR,
                              (uint16_t)(bmcr | RTL_PHY_BMCR_RESET));
        for (unsigned int i = 0; i < 1000u; i++) {
            uint32_t v = rtl8168_phy_ocp_read(RTL_OCP_STD_PHY_BASE +
                                              2u * RTL_PHY_BMCR);
            if (v == 0xFFFFFFFFu || (v & RTL_PHY_BMCR_RESET) == 0u) break;
            rtl8168_delay_ms(1);
        }
        uint32_t anar = rtl8168_phy_ocp_read(RTL_OCP_STD_PHY_BASE +
                                             2u * RTL_PHY_ANAR);
        anar |= 0x0020u | 0x0040u | 0x0080u | 0x0100u | 0x0400u | 0x0800u;
        rtl8168_phy_ocp_write(RTL_OCP_STD_PHY_BASE + 2u * RTL_PHY_ANAR,
                              (uint16_t)anar);
        uint32_t gbcr = rtl8168_phy_ocp_read(RTL_OCP_STD_PHY_BASE +
                                             2u * RTL_PHY_GBCR);
        gbcr |= 0x0100u | 0x0200u;
        rtl8168_phy_ocp_write(RTL_OCP_STD_PHY_BASE + 2u * RTL_PHY_GBCR,
                              (uint16_t)gbcr);
        rtl8168_phy_ocp_write(RTL_OCP_STD_PHY_BASE + 2u * RTL_PHY_BMCR,
                              (uint16_t)(RTL_PHY_BMCR_ANEG | RTL_PHY_BMCR_RESTART));
        return;
    }
    if (!g_phy_legacy) return;
    uint16_t bmcr = rtl8168_phy_read(RTL_PHY_BMCR);
    rtl8168_phy_write(RTL_PHY_BMCR, (uint16_t)(bmcr | RTL_PHY_BMCR_RESET));
    for (unsigned int i = 0; i < 1000u; i++) {
        if ((rtl8168_phy_read(RTL_PHY_BMCR) & RTL_PHY_BMCR_RESET) == 0u) break;
        rtl8168_delay_ms(1);
    }
    /* Advertise 10/100/1000 full+half duplex with symmetric/asymmetric pause. */
    uint16_t anar = rtl8168_phy_read(RTL_PHY_ANAR);
    anar |= 0x0020u | 0x0040u | 0x0080u | 0x0100u | 0x0400u | 0x0800u;
    rtl8168_phy_write(RTL_PHY_ANAR, anar);
    uint16_t gbcr = rtl8168_phy_read(RTL_PHY_GBCR);
    gbcr |= 0x0100u | 0x0200u;
    rtl8168_phy_write(RTL_PHY_GBCR, gbcr);
    rtl8168_phy_write(RTL_PHY_BMCR, (uint16_t)(RTL_PHY_BMCR_ANEG | RTL_PHY_BMCR_RESTART));
}

static int rtl8168_send(pdv_netif_t* nif, const void* data, size_t len) {
    (void)nif;
    if (!g_ready || !data || len == 0 || len > RTL_TX_BUF_SIZE) return -1;
    rtl8168_desc_t* desc = (rtl8168_desc_t*)g_tx_ring.virt;
    uint32_t idx = g_tx_next;
    if (desc[idx].flags & RTL_DESC_OWN) return -1; /* ring full */

    memcpy((uint8_t*)g_tx_bufs.virt + (size_t)idx * RTL_TX_BUF_SIZE, data, len);
    g_kapi->dma_sync_for_device(&g_tx_bufs);
    desc[idx].length = (uint16_t)(len & 0x3FFFu);
    desc[idx].vlan_tag = 0;
    desc[idx].vlan_flags = 0;
    uint16_t flags = (uint16_t)(RTL_DESC_OWN | RTL_DESC_FS | RTL_DESC_LS);
    if (idx == RTL_TX_DESC_COUNT - 1u) flags |= RTL_DESC_EOR;
    desc[idx].flags = flags;
    g_kapi->dma_sync_for_device(&g_tx_ring);
    g_tx_next = (idx + 1u) % RTL_TX_DESC_COUNT;
    rtl_w8(RTL_REG_TX_POLL, RTL_TX_POLL_NPQ);
    return 0;
}

static void rtl8168_poll(pdv_netif_t* nif) {
    (void)nif;
    if (!g_ready) return;
    g_netif.link_up = (rtl_r8(RTL_REG_PHYSTATUS) & 0x02u) != 0u;
    g_kapi->dma_sync_for_cpu(&g_rx_ring);
    rtl8168_desc_t* desc = (rtl8168_desc_t*)g_rx_ring.virt;
    for (unsigned budget = 0; budget < 64u; ++budget) {
        uint32_t idx = g_rx_next;
        uint16_t flags = desc[idx].flags;
        if (flags & RTL_DESC_OWN) break; /* still owned by the NIC */
        uint16_t len = (uint16_t)(desc[idx].length & RTL_RX_DESC_LEN_MASK);
        if (len > 0 && !(flags & RTL_RX_DESC_ERROR) && len <= RTL_RX_BUF_SIZE) {
            g_kapi->dma_sync_for_cpu(&g_rx_bufs);
            g_kapi->net_receive(&g_netif,
                                (const uint8_t*)g_rx_bufs.virt + (size_t)idx * RTL_RX_BUF_SIZE,
                                len);
        }
        desc[idx].length = (uint16_t)RTL_RX_BUF_SIZE;
        desc[idx].flags = (uint16_t)(RTL_DESC_OWN |
                                    (idx == RTL_RX_DESC_COUNT - 1u ? RTL_DESC_EOR : 0u));
        g_kapi->dma_sync_for_device(&g_rx_ring);
        g_rx_next = (idx + 1u) % RTL_RX_DESC_COUNT;
    }
}

static const pdv_pci_device_t* rtl8168_find_device(void) {
    static const uint16_t ids[] = { RTL8168_DEVICE, RTL8162_DEVICE, RTL8161_DEVICE };
    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        const pdv_pci_device_t* dev = g_kapi->pci_find_by_id(RTL8168_VENDOR, ids[i]);
        if (dev) return dev;
    }
    return NULL;
}

static int rtl8168_init(void) {
    if (g_ready) return 0;
    const pdv_pci_device_t* dev = rtl8168_find_device();
    if (!dev) {
        klog("rtl8168 NIC not found");
        return -1;
    }

    uint64_t mmio_phys = 0;
    uint64_t mmio_size = 0;
    for (int b = 0; b < 6; b++) {
        if (dev->bar[b].valid && !dev->bar[b].is_io && !dev->bar[b].resource_conflict &&
            dev->bar[b].address) {
            mmio_phys = dev->bar[b].address;
            mmio_size = dev->bar[b].size;
            break;
        }
    }
    if (!mmio_phys || mmio_size < 0x100u) {
        klog("rtl8168 MMIO BAR missing");
        return -1;
    }
    if (mmio_size > 0x100000u) mmio_size = 0x100000u;
    g_kapi->pci_enable_memory(dev);
    g_mmio = (volatile uint8_t*)g_kapi->mmio_map_uc(mmio_phys, (size_t)mmio_size);
    if (!g_mmio) {
        klog("rtl8168 MMIO map failed");
        return -1;
    }
    g_kapi->pci_enable_bus_master(dev);

    uint32_t txcfg = rtl_r32(RTL_REG_TX_CONFIG);
    if (txcfg == 0xFFFFFFFFu) {
        klog("rtl8168: PCI read failed");
        return -1;
    }
    /* XID = (TXConfig >> 20) & 0xfcf (the r8169 mac_info convention: the low
     * numeric bits identify variants such as 0x541 / 0x540 RTL8168H). */
    g_xid = (txcfg >> 20) & 0xFCFu;
    const rtl8168_chip_t* chip = rtl8168_chip_lookup((uint16_t)g_xid);
    if (!chip) {
        klog("rtl8168: unsupported chip XID 0x%03x", g_xid);
        return -1;
    }
    g_phy_legacy = chip->phy_legacy;
    g_eri_mac = chip->eri_mac;

    memset(&g_netif, 0, sizeof(g_netif));
    rtl8168_read_mac(g_netif.mac);
    if (!rtl8168_mac_valid(g_netif.mac)) {
        klog("rtl8168: invalid MAC address");
        return -1;
    }

    /* Polling mode: mask/clear all interrupts. */
    rtl_w16(RTL_REG_INTR_MASK, 0);
    rtl_w16(RTL_REG_INTR_STATUS, 0xFFFFu);

    /* Unlock config registers and software reset the MAC. */
    rtl_w8(RTL_REG_CFG9346, RTL_CFG9346_UNLOCK);
    rtl8168_reset();
    rtl_w8(RTL_REG_CFG9346, RTL_CFG9346_UNLOCK);

    /* Legacy chips: program our MAC address into ID registers (RAR0).
     * RTL8168E-VL+ keeps its MAC in ERI 0xE0/0xE4 (already programmed). */
    if (!g_eri_mac) {
        for (int i = 0; i < 6; i++) rtl_w8(RTL_REG_MAC0 + (uint32_t)i, g_netif.mac[i]);
    }

    if (g_kapi->dma_alloc((size_t)RTL_RX_DESC_COUNT * sizeof(rtl8168_desc_t),
                          PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &g_rx_ring) != 0 ||
        g_kapi->dma_alloc((size_t)RTL_RX_DESC_COUNT * RTL_RX_BUF_SIZE,
                          PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &g_rx_bufs) != 0 ||
        g_kapi->dma_alloc((size_t)RTL_TX_DESC_COUNT * sizeof(rtl8168_desc_t),
                          PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &g_tx_ring) != 0 ||
        g_kapi->dma_alloc((size_t)RTL_TX_DESC_COUNT * RTL_TX_BUF_SIZE,
                          PDV_DMA_BIT_MASK(64), PDV_PAGE_SIZE, &g_tx_bufs) != 0) {
        klog("rtl8168: DMA allocation failed");
        goto free_dma;
    }
    memset(g_rx_ring.virt, 0, (size_t)RTL_RX_DESC_COUNT * sizeof(rtl8168_desc_t));
    memset(g_rx_bufs.virt, 0, (size_t)RTL_RX_DESC_COUNT * RTL_RX_BUF_SIZE);
    memset(g_tx_ring.virt, 0, (size_t)RTL_TX_DESC_COUNT * sizeof(rtl8168_desc_t));
    memset(g_tx_bufs.virt, 0, (size_t)RTL_TX_DESC_COUNT * RTL_TX_BUF_SIZE);
    g_kapi->dma_sync_for_device(&g_rx_ring);
    g_kapi->dma_sync_for_device(&g_rx_bufs);
    g_kapi->dma_sync_for_device(&g_tx_ring);
    g_kapi->dma_sync_for_device(&g_tx_bufs);

    /* C+ command: checksum offload + VLAN strip (as the vendor driver does). */
    rtl_w16(RTL_REG_CPLUS_CMD, (uint16_t)(rtl_r16(RTL_REG_CPLUS_CMD) | 0x0020u | 0x0040u));
    rtl_w16(RTL_REG_INT_MODERATE, 0x5151u);

    /* Clear multicast hash table, then start RX/TX engines. */
    rtl_w32(RTL_REG_MAR0, 0xFFFFFFFFu);
    rtl_w32(RTL_REG_MAR0 + 4, 0xFFFFFFFFu);

    rtl8168_start_rx();
    rtl8168_start_tx();
    rtl_w8(RTL_REG_CFG9346, 0);
    rtl8168_setup_phy();
    rtl_w8(RTL_REG_CHIP_CMD, (uint8_t)(RTL_CMD_RX_ENABLE | RTL_CMD_TX_ENABLE));

    memcpy(g_netif.driver, "rtl8168", 8);
    g_netif.type = PDV_NET_IFACE_TYPE_ETHERNET;
    g_netif.mtu = 1500;
    g_netif.link_up = (rtl_r8(RTL_REG_PHYSTATUS) & 0x02u) != 0u;
    g_netif.send = rtl8168_send;
    g_netif.poll = rtl8168_poll;
    g_ready = 1;

    if (g_kapi->register_netif(&g_netif) != 0) {
        g_ready = 0;
        rtl_w8(RTL_REG_CHIP_CMD, 0);
        goto free_dma;
    }

    klog("rtl8168 up: %s XID=0x%03x (%s) %02x:%02x:%02x:%02x:%02x:%02x link=%s",
         chip->name, g_xid, g_phy_legacy ? "PHYAR" : "OCP-basic",
         g_netif.mac[0], g_netif.mac[1], g_netif.mac[2],
         g_netif.mac[3], g_netif.mac[4], g_netif.mac[5],
         g_netif.link_up ? "up" : "down");
    return 0;

free_dma:
    g_kapi->dma_free(&g_rx_ring);
    g_kapi->dma_free(&g_rx_bufs);
    g_kapi->dma_free(&g_tx_ring);
    g_kapi->dma_free(&g_tx_bufs);
    return -1;
}

int pdv_driver_entry(const pdv_kernel_api_t* kapi) {
    if (!kapi || kapi->ddk_version < PDV_DDK_VERSION_1_0 ||
        !kapi->register_netif || !kapi->net_receive)
        return -1;
    g_kapi = kapi;
    return rtl8168_init() == 0 ? 0 : 1;
}
