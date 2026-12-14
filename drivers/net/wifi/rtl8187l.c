/*
 * Realtek RTL8187L USB 802.11b/g (SoftMAC) driver.
 *
 * Independently written in freestanding C11 based on public IEEE 802.11
 * documentation and OpenBSD/FreeBSD urtw(4) register/timing references
 * (ISC / BSD-2-Clause).  No GPL Linux rtl8187 source was used.
 *
 * Architecture:
 *   - probe() runs during USB enumeration (boot context): records endpoints
 *     and defers EEPROM/hardware setup to the kernel Wi-Fi worker thread.
 *   - rtl8187l_worker (Ring 0 kernel thread) performs slow control transfers:
 *     EEPROM bit-bang, MAC/BB/RF init, channel changes and calibration, while
 *     driving the generic async URB engine (usb_urb_poll) with 6 x 4 KiB bulk
 *     IN prefetch URBs and 8 queued bulk OUT TX URBs.
 *   - dev->tx / dev->set_channel / dev->poll callbacks are fast and never
 *     sleep: they only touch spinlock-protected queues.
 */
#include "rtl8187l_regs.h"
#include "usb_core.h"
#include "wifi.h"
#include "process.h"
#include "scheduler.h"
#include "cpu.h"
#include "log.h"
#include "string.h"
#include "random.h"

#define RTL8187L_MAX_DEVICES 2

typedef struct rtl8187l_dev rtl8187l_dev_t;

typedef struct {
    usb_urb_t urb;
    rtl8187l_dev_t* rtl;
    volatile int in_use;
} rtl8187l_tx_urb_t;

typedef struct {
    uint8_t data[RTL8187L_MAX_RX_FRAME];
    uint16_t len;
    int8_t rssi;
} rtl8187l_rx_slot_t;

struct rtl8187l_dev {
    volatile int used;
    volatile int removing;
    volatile int cleanup_pending;
    volatile int needs_late_init;
    volatile int late_init_done;
    volatile int wifi_registered;
    volatile int channel_pending;
    volatile uint32_t req_channel;

    usb_device_t* udev;
    usb_endpoint_t* ep_in;
    usb_endpoint_t* ep_out;
    usb_endpoint_t* ep_out_hi;

    wifi_dev_t wifi;
    uint8_t mac[6];
    int rf_type;
    uint16_t channel;
    uint8_t txpwr_cck[15];
    uint8_t txpwr_ofdm[15];
    uint16_t eeprom[128];
    int eeprom_addr_bits;

    spinlock_t lock;     /* state, TX pool, channel requests */
    spinlock_t rx_lock;  /* RX ring */

    rtl8187l_tx_urb_t tx_urbs[RTL8187L_TX_URB_COUNT];
    usb_urb_t rx_urbs[RTL8187L_RX_URB_COUNT];
    rtl8187l_rx_slot_t rx_ring[RTL8187L_RX_RING_SLOTS];
    volatile uint16_t rx_head;
    volatile uint16_t rx_tail;
    int rx_fail_streak;

    uint32_t rx_completed, rx_dropped, rx_crc_errors, rx_errors;
    uint32_t tx_submitted, tx_completed, tx_dropped, tx_errors;
};

static rtl8187l_dev_t g_rtl[RTL8187L_MAX_DEVICES];
static volatile int g_worker_started = 0;

/* ------------------------------------------------------------------ */
/* Low level register access                                          */
/* ------------------------------------------------------------------ */
static void rtl8187l_spin_delay(void) {
    for (volatile int i = 0; i < 60; i++) {
        __asm__ volatile("pause");
    }
}

static int rtl8187l_reg_write(rtl8187l_dev_t* rtl, uint16_t reg,
                              const void* data, int len) {
    if (!rtl || !rtl->udev || !data || len <= 0 || len > 8) return -1;
    int rc = usb_control_msg(rtl->udev, RTL8187L_REQT_WRITE,
                             RTL8187L_REQ_SET_REG, reg, RTL8187L_CTL_INDEX,
                             (void*)data, len);
    return rc < 0 ? -1 : 0;
}

static int rtl8187l_reg_read(rtl8187l_dev_t* rtl, uint16_t reg,
                             void* data, int len) {
    if (!rtl || !rtl->udev || !data || len <= 0 || len > 8) return -1;
    int rc = usb_control_msg(rtl->udev, RTL8187L_REQT_READ,
                             RTL8187L_REQ_GET_REG, reg, RTL8187L_CTL_INDEX,
                             data, len);
    return rc < 0 ? -1 : 0;
}

static int rtl8187l_write8(rtl8187l_dev_t* rtl, uint16_t reg, uint8_t val) {
    return rtl8187l_reg_write(rtl, reg, &val, 1);
}

static int rtl8187l_read8(rtl8187l_dev_t* rtl, uint16_t reg, uint8_t* val) {
    return rtl8187l_reg_read(rtl, reg, val, 1);
}

static int rtl8187l_write16(rtl8187l_dev_t* rtl, uint16_t reg, uint16_t val) {
    uint8_t b[2] = { (uint8_t)(val & 0xff), (uint8_t)(val >> 8) };
    return rtl8187l_reg_write(rtl, reg, b, 2);
}

static int rtl8187l_write32(rtl8187l_dev_t* rtl, uint16_t reg, uint32_t val) {
    uint8_t b[4] = {
        (uint8_t)(val & 0xff), (uint8_t)((val >> 8) & 0xff),
        (uint8_t)((val >> 16) & 0xff), (uint8_t)((val >> 24) & 0xff)
    };
    return rtl8187l_reg_write(rtl, reg, b, 4);
}

/* Baseband indirect register write through PHY0..PHY3 mailbox. */
static int rtl8187l_write_phy(rtl8187l_dev_t* rtl, uint8_t addr,
                              uint32_t data) {
    int fails = 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_PHY0, (uint8_t)(data & 0xff)) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_PHY1, (uint8_t)((data >> 8) & 0xff)) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_PHY2, (uint8_t)((data >> 16) & 0xff)) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_PHY3, addr) < 0;
    return fails ? -1 : 0;
}

/* RTL8225 3-wire serial RF register write via RFPinsOutput bit-banging. */
static int rtl8187l_rf_write(rtl8187l_dev_t* rtl, uint8_t addr,
                             uint16_t data) {
    if (!rtl) return -1;
    uint16_t word = (uint16_t)(((uint16_t)(addr & 0x0f) << 12) |
                               (data & 0x0fff));
    int fails = 0;
    uint16_t base = RTL8187L_RFPIN_ENABLE;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_OUTPUT, base) < 0;
    rtl8187l_spin_delay();
    for (int i = 15; i >= 0; i--) {
        uint16_t line = (uint16_t)(base |
            ((word & (uint16_t)(1u << i)) ? RTL8187L_RFPIN_DATA : 0));
        fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_OUTPUT,
                                  (uint16_t)(line | RTL8187L_RFPIN_CLK)) < 0;
        rtl8187l_spin_delay();
        fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_OUTPUT, line) < 0;
        rtl8187l_spin_delay();
    }
    fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_OUTPUT, 0) < 0;
    rtl8187l_spin_delay();
    return fails ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* 93C46 / 93C56 EEPROM bit-bang                                      */
/* ------------------------------------------------------------------ */
static int rtl8187l_ee_send_bit(rtl8187l_dev_t* rtl, int bit) {
    uint8_t ctl = (uint8_t)(RTL8187L_EEPROM_CTL_CS |
                            (bit ? RTL8187L_EEPROM_CTL_DI : 0));
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL,
                        (uint8_t)(ctl | RTL8187L_EEPROM_CTL_SK)) < 0) return -1;
    rtl8187l_spin_delay();
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL, ctl) < 0) return -1;
    rtl8187l_spin_delay();
    return 0;
}

static int rtl8187l_ee_read_bit(rtl8187l_dev_t* rtl, int* bit) {
    uint8_t ctl = 0;
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL,
                        RTL8187L_EEPROM_CTL_CS | RTL8187L_EEPROM_CTL_SK) < 0)
        return -1;
    rtl8187l_spin_delay();
    if (rtl8187l_read8(rtl, RTL8187L_REG_EEPROM_CTL, &ctl) < 0) return -1;
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL,
                        RTL8187L_EEPROM_CTL_CS) < 0) return -1;
    rtl8187l_spin_delay();
    *bit = (ctl & RTL8187L_EEPROM_CTL_DO) ? 1 : 0;
    return 0;
}

static int rtl8187l_ee_read_word(rtl8187l_dev_t* rtl, int addr_bits,
                                 uint16_t addr, uint16_t* out) {
    if (!rtl || !out) return -1;
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL, 0) < 0) return -1;
    rtl8187l_spin_delay();
    if (rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL,
                        RTL8187L_EEPROM_CTL_CS) < 0) return -1;
    rtl8187l_spin_delay();
    if (rtl8187l_ee_send_bit(rtl, 1) < 0) return -1; /* start bit */
    if (rtl8187l_ee_send_bit(rtl, 1) < 0) return -1; /* READ opcode = 10 */
    if (rtl8187l_ee_send_bit(rtl, 0) < 0) return -1;
    for (int i = addr_bits - 1; i >= 0; i--) {
        if (rtl8187l_ee_send_bit(rtl, (addr >> i) & 1) < 0) return -1;
    }
    int bit = 0;
    if (rtl8187l_ee_read_bit(rtl, &bit) < 0) return -1; /* dummy 0 */
    uint16_t val = 0;
    for (int i = 0; i < 16; i++) {
        if (rtl8187l_ee_read_bit(rtl, &bit) < 0) return -1;
        val = (uint16_t)((val << 1) | (uint16_t)bit);
    }
    (void)rtl8187l_write8(rtl, RTL8187L_REG_EEPROM_CTL, 0);
    rtl8187l_spin_delay();
    *out = val;
    return 0;
}

static const uint8_t rtl8187l_ee_needed[] = {
    0x00, 0x07, 0x08, 0x09,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
    0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D,
    0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25,
    0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B,
    0x3A
};

static int rtl8187l_ee_read_needed(rtl8187l_dev_t* rtl, int addr_bits) {
    for (size_t i = 0; i < sizeof(rtl8187l_ee_needed); i++) {
        uint16_t val = 0;
        if (rtl8187l_ee_read_word(rtl, addr_bits, rtl8187l_ee_needed[i],
                                  &val) != 0) {
            return -1;
        }
        rtl->eeprom[rtl8187l_ee_needed[i]] = val;
    }
    rtl->eeprom_addr_bits = addr_bits;
    return 0;
}

static int rtl8187l_mac_valid(const uint8_t mac[6]) {
    int nonzero = 0;
    for (int i = 0; i < 6; i++) if (mac[i]) nonzero = 1;
    if (!nonzero) return 0;
    if (mac[0] & 0x01) return 0;
    if (mac[0] == 0xff && mac[1] == 0xff) return 0;
    return 1;
}

static int rtl8187l_ee_mac(rtl8187l_dev_t* rtl, uint8_t mac[6]) {
    mac[0] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC0] & 0xff);
    mac[1] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC0] >> 8);
    mac[2] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC1] & 0xff);
    mac[3] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC1] >> 8);
    mac[4] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC2] & 0xff);
    mac[5] = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_MAC2] >> 8);
    return rtl8187l_mac_valid(mac);
}

static void rtl8187l_parse_eeprom(rtl8187l_dev_t* rtl) {
    uint16_t cfg = rtl->eeprom[RTL8187L_EEPROM_WORD_CONFIG];
    uint8_t rf = (uint8_t)((cfg >> 8) & 0x03);
    rtl->rf_type = (rf == 1) ? RTL8187L_RF_RTL8225 : RTL8187L_RF_RTL8225Z2;
    uint16_t ch = (uint16_t)(rtl->eeprom[0x3A] & 0xff);
    if (ch >= 1 && ch <= RTL8187L_MAX_CHANNEL) rtl->channel = ch;
    else rtl->channel = RTL8187L_DEFAULT_CHANNEL;
    for (int c = 1; c <= RTL8187L_MAX_CHANNEL; c++) {
        uint8_t cck = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_CCK_PWR + (c - 1)] & 0xff);
        uint8_t ofdm = (uint8_t)(rtl->eeprom[RTL8187L_EEPROM_WORD_OFDM_PWR + (c - 1)] & 0xff);
        if (cck == 0 || cck == 0xff) cck = RTL8187L_DEFAULT_CCK_TXPWR;
        if (ofdm == 0 || ofdm == 0xff) ofdm = RTL8187L_DEFAULT_OFDM_TXPWR;
        if (cck > 0x3f) cck = 0x3f;
        if (ofdm > 0x3f) ofdm = 0x3f;
        rtl->txpwr_cck[c] = cck;
        rtl->txpwr_ofdm[c] = ofdm;
    }
}

/* ------------------------------------------------------------------ */
/* MAC / baseband / RF initialization                                 */
/* ------------------------------------------------------------------ */
typedef struct {
    uint8_t addr;
    uint32_t value;
} rtl_bb_write_t;

typedef struct {
    uint8_t addr;
    uint16_t value;
} rtl_rf_write_t;

/* Baseline RTL8225z2 baseband register initialization. */
static const rtl_bb_write_t rtl8187l_bb_init[] = {
    { 0x00, 0x00000180 }, /* RF switch / antenna control */
    { 0x01, 0x00000000 },
    { 0x02, 0x00000000 },
    { 0x03, 0x00000000 },
    { 0x04, 0x00000000 },
    { 0x05, 0x00000000 },
    { 0x06, 0x00000000 },
    { 0x07, 0x00000000 },
    { 0x08, 0x00000000 },
    { 0x09, 0x00000000 },
    { 0x0A, 0x000000FF }, /* CCK TX gain */
    { 0x0B, 0x000000FF }, /* OFDM TX gain */
    { 0x0C, 0x00000000 }, /* RX AGC */
    { 0x0D, 0x00000000 },
    { 0x0E, 0x00000000 },
    { 0x0F, 0x00000000 },
    { 0x10, RTL8187L_DEFAULT_CCK_TXPWR },
    { 0x11, RTL8187L_DEFAULT_OFDM_TXPWR },
    { 0x12, 0x00000000 }
};

/* Baseline RTL8225z2 RF register initialization. */
static const rtl_rf_write_t rtl8187l_rf_init[] = {
    { 0x00, 0x0000 }, /* RF enable / switch */
    { 0x01, 0x0000 },
    { 0x02, 0x0000 },
    { 0x03, 0x0000 },
    { 0x04, 0x0000 },
    { 0x05, 0x04B6 }, /* synthesizer: channel 1 default */
    { 0x06, 0x0000 }, /* TX gain */
    { 0x07, 0x0000 }, /* RX LNA */
    { 0x08, 0x0000 }, /* RX AGC */
    { 0x09, 0x0000 }, /* calibration */
    { 0x0A, 0x0000 }, /* TX power */
    { 0x0B, 0x0000 }, /* crystal */
    { 0x0C, 0x0000 }  /* test */
};

/* 12-bit RTL8225 synthesizer words for channels 1..14 (2.4 GHz). */
static const uint16_t rtl8187l_synth_words[RTL8187L_MAX_CHANNEL] = {
    0x4B6, 0x4B9, 0x4BB, 0x4BE, 0x4C0, 0x4C3, 0x4C5,
    0x4C8, 0x4CA, 0x4CD, 0x4CF, 0x4D2, 0x4D4, 0x4DA
};

static void rtl8187l_set_channel_sync(rtl8187l_dev_t* rtl, uint16_t channel) {
    if (!rtl || channel < 1 || channel > RTL8187L_MAX_CHANNEL) return;
    rtl8187l_rf_write(rtl, RTL8225_REG_SYNTH,
                      rtl8187l_synth_words[channel - 1]);
    rtl8187l_rf_write(rtl, RTL8225_REG_TX_GAIN,
                      (uint16_t)(rtl->txpwr_cck[channel] & 0x3f));
    rtl8187l_write_phy(rtl, RTL8187L_BB_TXPWR_CCK, rtl->txpwr_cck[channel]);
    rtl8187l_write_phy(rtl, RTL8187L_BB_TXPWR_OFDM, rtl->txpwr_ofdm[channel]);
    rtl8187l_write_phy(rtl, RTL8187L_BB_RF_SWITCH, 0x00000180);
    rtl->channel = channel;
    /* Allow the synthesizer / PA to settle (worker thread only). */
    usb_delay_ms(2);
}

static int rtl8187l_hw_init(rtl8187l_dev_t* rtl) {
    if (!rtl || !rtl->udev) return -1;
    int fails = 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_RESET,
                             RTL8187L_RESET_BIT) < 0;
    usb_delay_ms(20);
    fails += rtl8187l_write8(rtl, RTL8187L_REG_RESET, 0) < 0;
    usb_delay_ms(5);

    /* MAC address and configuration registers. */
    for (int i = 0; i < 6; i++) {
        fails += rtl8187l_write8(rtl, (uint16_t)(RTL8187L_REG_MAC0 + i),
                                 rtl->mac[i]) < 0;
    }
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG0, RTL8187L_CONFIG0_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG1, RTL8187L_CONFIG1_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG2, RTL8187L_CONFIG2_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG3, RTL8187L_CONFIG3_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG4, RTL8187L_CONFIG4_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_CONFIG5, RTL8187L_CONFIG5_DEFAULT) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_ANAPARAM, RTL8187L_ANAPARAM_DEFAULT) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_ANAPARAM2, RTL8187L_ANAPARAM2_DEFAULT) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_FEMODE, 0) < 0;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_ENABLE,
                              RTL8187L_RFPINS_ENABLE_VAL) < 0;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_SELECT, 0) < 0;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_RFPINS_OUTPUT, 0) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_IMR, 0) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_ICR, 0xFFFFFFFFu) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_ISR, 0xFFFFFFFFu) < 0;

    /* Baseband initialization table. */
    for (size_t i = 0; i < sizeof(rtl8187l_bb_init) / sizeof(rtl8187l_bb_init[0]); i++) {
        fails += rtl8187l_write_phy(rtl, rtl8187l_bb_init[i].addr,
                                    rtl8187l_bb_init[i].value) < 0;
    }
    /* RF initialization table. */
    for (size_t i = 0; i < sizeof(rtl8187l_rf_init) / sizeof(rtl8187l_rf_init[0]); i++) {
        fails += rtl8187l_rf_write(rtl, rtl8187l_rf_init[i].addr,
                                   rtl8187l_rf_init[i].value) < 0;
    }

    /* Transmit / receive configuration. */
    fails += rtl8187l_write32(rtl, RTL8187L_REG_TX_CONF,
                              RTL8187L_TX_CONF_ENABLE |
                              RTL8187L_TX_CONF_SHORT_PRE |
                              RTL8187L_TX_CONF_RTS_OFF) < 0;
    fails += rtl8187l_write32(rtl, RTL8187L_REG_RX_CONF,
                              RTL8187L_RX_CONF_ON |
                              RTL8187L_RX_CONF_ALL_MGMT) < 0;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_BEACON_INT, 100) < 0;
    fails += rtl8187l_write16(rtl, RTL8187L_REG_ATIM_INT, 0) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_TX_RATE, RTL8187L_RATE_1M) < 0;
    fails += rtl8187l_write8(rtl, RTL8187L_REG_POWER_MGMT, 0) < 0;

    uint16_t ch = rtl->channel;
    if (ch < 1 || ch > RTL8187L_MAX_CHANNEL) ch = RTL8187L_DEFAULT_CHANNEL;
    rtl8187l_set_channel_sync(rtl, ch);
    if (fails > 12) {
        log_printf("[RTL8187L] hardware init had %d failed control transfers\n",
                   fails);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* USB URB callbacks (run in the RTL8187L worker thread)              */
/* ------------------------------------------------------------------ */
static uint32_t rtl8187l_get_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void rtl8187l_rx_complete(usb_urb_t* urb, int status, int actual) {
    if (!urb) return;
    rtl8187l_dev_t* rtl = (rtl8187l_dev_t*)urb->context;
    if (!rtl) return;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (rtl->removing || !rtl->wifi_registered) {
        spin_unlock_irqrestore(&rtl->lock, flags);
        return;
    }
    if (status != 0) {
        rtl->rx_errors++;
        rtl->rx_fail_streak++;
        int stop = rtl->rx_fail_streak > 16;
        spin_unlock_irqrestore(&rtl->lock, flags);
        if (!stop) (void)usb_submit_urb(urb);
        return;
    }
    rtl->rx_fail_streak = 0;
    rtl->rx_completed++;
    spin_unlock_irqrestore(&rtl->lock, flags);

    int total = actual;
    if (total <= (int)RTL8187L_RX_DESC_LEN + (int)RTL8187L_FCS_LEN + 10 ||
        total > (int)urb->length) {
        flags = spin_lock_irqsave(&rtl->lock);
        rtl->rx_dropped++;
        int ok = !rtl->removing && rtl->wifi_registered;
        spin_unlock_irqrestore(&rtl->lock, flags);
        if (ok) (void)usb_submit_urb(urb);
        return;
    }
    const uint8_t* buf = urb->buffer;
    int frame_area = total - (int)RTL8187L_RX_DESC_LEN;
    const rtl8187l_rx_desc_t* desc =
        (const rtl8187l_rx_desc_t*)(buf + frame_area);
    uint32_t dflags = rtl8187l_get_le32((const uint8_t*)&desc->flags);
    if (dflags & (RTL8187L_RX_DESC_CRC_ERR | RTL8187L_RX_DESC_PHY_ERR |
                  RTL8187L_RX_DESC_DECRYPT_ERR)) {
        flags = spin_lock_irqsave(&rtl->lock);
        rtl->rx_crc_errors++;
        spin_unlock_irqrestore(&rtl->lock, flags);
    } else {
        int flen = frame_area - (int)RTL8187L_FCS_LEN;
        if (flen >= 10 && flen <= (int)RTL8187L_MAX_RX_FRAME) {
            int signal = desc->signal;
            int rssi = -(signal / 2) - 30;
            if (rssi < -100) rssi = -100;
            if (rssi > -10) rssi = -10;
            uint64_t rxflags = spin_lock_irqsave(&rtl->rx_lock);
            uint16_t next = (uint16_t)((rtl->rx_head + 1) % RTL8187L_RX_RING_SLOTS);
            if (next != rtl->rx_tail) {
                rtl8187l_rx_slot_t* slot = &rtl->rx_ring[rtl->rx_head];
                memcpy(slot->data, buf, (size_t)flen);
                slot->len = (uint16_t)flen;
                slot->rssi = (int8_t)rssi;
                rtl->rx_head = next;
            } else {
                rtl->rx_dropped++;
            }
            spin_unlock_irqrestore(&rtl->rx_lock, rxflags);
        } else {
            flags = spin_lock_irqsave(&rtl->lock);
            rtl->rx_dropped++;
            spin_unlock_irqrestore(&rtl->lock, flags);
        }
    }
    flags = spin_lock_irqsave(&rtl->lock);
    int resubmit = !rtl->removing && rtl->wifi_registered;
    spin_unlock_irqrestore(&rtl->lock, flags);
    if (resubmit) (void)usb_submit_urb(urb);
}

static void rtl8187l_tx_complete(usb_urb_t* urb, int status, int actual) {
    (void)actual;
    if (!urb) return;
    rtl8187l_tx_urb_t* tx = (rtl8187l_tx_urb_t*)urb->context;
    if (!tx || !tx->rtl) return;
    rtl8187l_dev_t* rtl = tx->rtl;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (status == 0) rtl->tx_completed++;
    else rtl->tx_errors++;
    tx->in_use = 0;
    spin_unlock_irqrestore(&rtl->lock, flags);
}

/* ------------------------------------------------------------------ */
/* wifi_dev_t callbacks                                               */
/* ------------------------------------------------------------------ */
static uint8_t rtl8187l_rate_index(uint8_t rate_500k) {
    switch (rate_500k) {
        case 2: return RTL8187L_RATE_1M;
        case 4: return RTL8187L_RATE_2M;
        case 11: return RTL8187L_RATE_5_5M;
        case 22: return RTL8187L_RATE_11M;
        case 12: return RTL8187L_RATE_6M;
        case 18: return RTL8187L_RATE_9M;
        case 24: return RTL8187L_RATE_12M;
        case 36: return RTL8187L_RATE_18M;
        case 48: return RTL8187L_RATE_24M;
        case 72: return RTL8187L_RATE_36M;
        case 96: return RTL8187L_RATE_48M;
        case 108: return RTL8187L_RATE_54M;
        default: return RTL8187L_RATE_11M;
    }
}

static uint32_t rtl8187l_crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static int rtl8187l_wifi_tx(wifi_dev_t* wdev, const void* frame, size_t len,
                            uint8_t rate) {
    if (!wdev) return -1;
    rtl8187l_dev_t* rtl = (rtl8187l_dev_t*)wdev->priv;
    if (!rtl || !frame || len == 0) return -1;
    if (len + RTL8187L_TX_HDR_LEN + RTL8187L_FCS_LEN > RTL8187L_TX_URB_SIZE)
        return -1;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (rtl->removing || !rtl->wifi_registered) {
        spin_unlock_irqrestore(&rtl->lock, flags);
        return -1;
    }
    rtl8187l_tx_urb_t* tx = NULL;
    for (unsigned i = 0; i < RTL8187L_TX_URB_COUNT; i++) {
        if (!rtl->tx_urbs[i].in_use) {
            tx = &rtl->tx_urbs[i];
            tx->in_use = 1;
            break;
        }
    }
    if (!tx) {
        rtl->tx_dropped++;
        spin_unlock_irqrestore(&rtl->lock, flags);
        return -1;
    }
    rtl->tx_submitted++;
    spin_unlock_irqrestore(&rtl->lock, flags);

    usb_urb_t* urb = &tx->urb;
    uint8_t* buf = urb->buffer;
    if (!buf) {
        flags = spin_lock_irqsave(&rtl->lock);
        tx->in_use = 0;
        spin_unlock_irqrestore(&rtl->lock, flags);
        return -1;
    }
    uint8_t* payload = buf + RTL8187L_TX_HDR_LEN;
    memcpy(payload, frame, len);
    uint32_t crc = rtl8187l_crc32(payload, len);
    payload[len] = (uint8_t)(crc & 0xff);
    payload[len + 1] = (uint8_t)((crc >> 8) & 0xff);
    payload[len + 2] = (uint8_t)((crc >> 16) & 0xff);
    payload[len + 3] = (uint8_t)((crc >> 24) & 0xff);
    memset(buf, 0, RTL8187L_TX_HDR_LEN);
    rtl8187l_tx_desc_t* desc = (rtl8187l_tx_desc_t*)buf;
    desc->flags = 0; /* hardware encryption disabled; CCMP done in software */
    desc->rate = rtl8187l_rate_index(rate);
    desc->retry = RTL8187L_TX_RETRY_LIMIT;
    desc->length = (uint16_t)(len + RTL8187L_FCS_LEN);
    desc->rts_duration = 0;
    if (usb_submit_urb(urb) != 0) {
        flags = spin_lock_irqsave(&rtl->lock);
        tx->in_use = 0;
        rtl->tx_errors++;
        spin_unlock_irqrestore(&rtl->lock, flags);
        return -1;
    }
    return 0;
}

static int rtl8187l_wifi_set_channel(wifi_dev_t* wdev, uint16_t channel) {
    if (!wdev) return -1;
    rtl8187l_dev_t* rtl = (rtl8187l_dev_t*)wdev->priv;
    if (!rtl || channel < 1 || channel > RTL8187L_MAX_CHANNEL) return -1;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (rtl->removing) {
        spin_unlock_irqrestore(&rtl->lock, flags);
        return -1;
    }
    rtl->req_channel = channel;
    rtl->channel_pending = 1;
    spin_unlock_irqrestore(&rtl->lock, flags);
    return 0;
}

static void rtl8187l_wifi_poll(wifi_dev_t* wdev) {
    if (!wdev) return;
    rtl8187l_dev_t* rtl = (rtl8187l_dev_t*)wdev->priv;
    if (!rtl || rtl->removing || !rtl->wifi_registered) return;
    for (int frames = 0; frames < 24; frames++) {
        uint8_t frame[RTL8187L_MAX_RX_FRAME];
        uint16_t flen = 0;
        int8_t rssi = -90;
        uint64_t flags = spin_lock_irqsave(&rtl->rx_lock);
        if (rtl->rx_head == rtl->rx_tail) {
            spin_unlock_irqrestore(&rtl->rx_lock, flags);
            break;
        }
        rtl8187l_rx_slot_t* slot = &rtl->rx_ring[rtl->rx_tail];
        flen = slot->len;
        rssi = slot->rssi;
        if (flen > sizeof(frame)) flen = sizeof(frame);
        memcpy(frame, slot->data, flen);
        rtl->rx_tail = (uint16_t)((rtl->rx_tail + 1) % RTL8187L_RX_RING_SLOTS);
        spin_unlock_irqrestore(&rtl->rx_lock, flags);
        if (flen) ieee80211_rx(wdev, frame, flen, rssi);
    }
}

/* ------------------------------------------------------------------ */
/* Worker thread                                                      */
/* ------------------------------------------------------------------ */
static void rtl8187l_fallback_mac(rtl8187l_dev_t* rtl, uint8_t mac[6]) {
    usb_device_t* dev = rtl ? rtl->udev : NULL;
    mac[0] = 0x02; /* locally administered, unicast */
    mac[1] = 0x81;
    mac[2] = 0x87;
    mac[3] = (uint8_t)(dev ? (dev->product & 0xff) : 0x87);
    mac[4] = (uint8_t)(dev ? ((dev->product >> 8) & 0xff) : 0x81);
    mac[5] = (uint8_t)(dev ? (0x10 + dev->address) : 0x01);
}

static void rtl8187l_urb_cleanup(rtl8187l_dev_t* rtl) {
    for (unsigned i = 0; i < RTL8187L_RX_URB_COUNT; i++) {
        if (rtl->rx_urbs[i].buffer) {
            (void)usb_cancel_urb(&rtl->rx_urbs[i]);
            usb_urb_destroy(&rtl->rx_urbs[i]);
        }
    }
    for (unsigned i = 0; i < RTL8187L_TX_URB_COUNT; i++) {
        if (rtl->tx_urbs[i].urb.buffer) {
            (void)usb_cancel_urb(&rtl->tx_urbs[i].urb);
            usb_urb_destroy(&rtl->tx_urbs[i].urb);
        }
        rtl->tx_urbs[i].in_use = 0;
    }
}

static void rtl8187l_late_init(rtl8187l_dev_t* rtl) {
    if (!rtl || rtl->removing || rtl->late_init_done) return;
    rtl->needs_late_init = 0;
    rtl->late_init_done = 1;
    usb_device_t* dev = rtl->udev;
    if (!dev) return;

    memset(rtl->eeprom, 0, sizeof(rtl->eeprom));
    int ee_ok = rtl8187l_ee_read_needed(rtl, RTL8187L_EEPROM_ADDR_BITS_46);
    uint8_t mac[6];
    int mac_ok = 0;
    if (ee_ok == 0) mac_ok = rtl8187l_ee_mac(rtl, mac);
    if (!mac_ok) {
        memset(rtl->eeprom, 0, sizeof(rtl->eeprom));
        ee_ok = rtl8187l_ee_read_needed(rtl, RTL8187L_EEPROM_ADDR_BITS_56);
        if (ee_ok == 0) mac_ok = rtl8187l_ee_mac(rtl, mac);
    }
    if (!mac_ok) {
        rtl8187l_fallback_mac(rtl, mac);
        log_printf("[RTL8187L] EEPROM read failed; using fallback MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                   mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    memcpy(rtl->mac, mac, 6);
    rtl8187l_parse_eeprom(rtl);

    int init_rc = rtl8187l_hw_init(rtl);
    if (init_rc != 0) {
        log_printf("[RTL8187L] hardware init incomplete (%d); continuing in degraded mode\n",
                   init_rc);
    }
    if (rtl->removing) return;

    wifi_dev_t* w = &rtl->wifi;
    memset(w, 0, sizeof(*w));
    w->mode = WIFI_MODE_SOFTMAC;
    memcpy(w->mac, rtl->mac, 6);
    w->channel = rtl->channel;
    w->priv = rtl;
    w->tx = rtl8187l_wifi_tx;
    w->set_channel = rtl8187l_wifi_set_channel;
    w->poll = rtl8187l_wifi_poll;
    w->caps.bands = WIFI_BAND_2G;
    w->caps.standards = WIFI_STD_B | WIFI_STD_G;
    w->caps.bandwidths = WIFI_BW_20;
    w->caps.ciphers = WIFI_CIPHER_CCMP128;
    w->caps.suites = WIFI_SUITE_OPEN | WIFI_SUITE_WPA2_PSK |
                     WIFI_SUITE_WPA2_SHA256;
    w->caps.max_tx_chains = 1;
    w->caps.max_rx_chains = 1;
    w->caps.supports_pmf = 1;
    w->caps.supports_amsdu = 0;
    strcpy(w->driver, "rtl8187l");

    /* Prefetch URBs: 6 x 4 KiB bulk IN, 8 bulk OUT TX buffers. */
    int urbs_ok = 1;
    for (unsigned i = 0; i < RTL8187L_RX_URB_COUNT; i++) {
        if (usb_urb_init(&rtl->rx_urbs[i], dev, rtl->ep_in, USB_DIR_IN,
                         RTL8187L_RX_URB_SIZE, rtl8187l_rx_complete, rtl) != 0) {
            urbs_ok = 0;
            break;
        }
    }
    if (urbs_ok) {
        for (unsigned i = 0; i < RTL8187L_TX_URB_COUNT; i++) {
            rtl->tx_urbs[i].rtl = rtl;
            rtl->tx_urbs[i].in_use = 0;
            if (usb_urb_init(&rtl->tx_urbs[i].urb, dev, rtl->ep_out, USB_DIR_OUT,
                             RTL8187L_TX_URB_SIZE, rtl8187l_tx_complete,
                             &rtl->tx_urbs[i]) != 0) {
                urbs_ok = 0;
                break;
            }
        }
    }
    if (!urbs_ok) {
        rtl8187l_urb_cleanup(rtl);
        log_printf("[RTL8187L] failed to allocate DMA URBs\n");
        return;
    }
    if (rtl->removing) {
        rtl8187l_urb_cleanup(rtl);
        return;
    }
    if (wifi_add_device(w) != 0) {
        log_printf("[RTL8187L] wifi_add_device failed\n");
        rtl8187l_urb_cleanup(rtl);
        return;
    }
    __atomic_store_n(&rtl->wifi_registered, 1, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < RTL8187L_RX_URB_COUNT; i++) {
        if (usb_submit_urb(&rtl->rx_urbs[i]) != 0) {
            log_printf("[RTL8187L] RX URB submit failed (%u)\n", i);
        }
    }
    log_printf("[RTL8187L] ready: MAC %02x:%02x:%02x:%02x:%02x:%02x RF=%s ch=%u\n",
               rtl->mac[0], rtl->mac[1], rtl->mac[2], rtl->mac[3],
               rtl->mac[4], rtl->mac[5],
               rtl->rf_type == RTL8187L_RF_RTL8225 ? "RTL8225" : "RTL8225z2",
               (unsigned)rtl->channel);
}

static void rtl8187l_apply_channel(rtl8187l_dev_t* rtl) {
    if (!rtl || !rtl->wifi_registered || rtl->removing) return;
    uint32_t ch = 0;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (rtl->channel_pending) {
        ch = rtl->req_channel;
        rtl->channel_pending = 0;
    }
    spin_unlock_irqrestore(&rtl->lock, flags);
    if (ch >= 1 && ch <= RTL8187L_MAX_CHANNEL && ch != rtl->channel) {
        rtl8187l_set_channel_sync(rtl, (uint16_t)ch);
    }
}

static void rtl8187l_worker_step(void) {
    for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
        rtl8187l_dev_t* rtl = &g_rtl[i];
        if (!__atomic_load_n(&rtl->used, __ATOMIC_ACQUIRE)) continue;
        if (__atomic_load_n(&rtl->cleanup_pending, __ATOMIC_ACQUIRE)) {
            rtl8187l_urb_cleanup(rtl);
            rtl->cleanup_pending = 0;
            rtl->removing = 0;
            rtl->wifi_registered = 0;
            rtl->late_init_done = 0;
            rtl->needs_late_init = 0;
            rtl->udev = NULL;
            rtl->ep_in = NULL;
            rtl->ep_out = NULL;
            rtl->ep_out_hi = NULL;
            memset(&rtl->wifi, 0, sizeof(rtl->wifi));
            __atomic_store_n(&rtl->used, 0, __ATOMIC_RELEASE);
            continue;
        }
        if (__atomic_load_n(&rtl->needs_late_init, __ATOMIC_ACQUIRE) &&
            !rtl->late_init_done) {
            rtl8187l_late_init(rtl);
        }
    }
    for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
        rtl8187l_apply_channel(&g_rtl[i]);
    }
    usb_urb_poll();
    for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
        rtl8187l_apply_channel(&g_rtl[i]);
    }
}

static void rtl8187l_worker_entry(int argc, char** argv, void* api) {
    (void)argc; (void)argv; (void)api;
    for (;;) {
        rtl8187l_worker_step();
        int active = 0;
        for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
            if (g_rtl[i].used &&
                (g_rtl[i].wifi_registered || g_rtl[i].needs_late_init ||
                 g_rtl[i].cleanup_pending)) {
                active = 1;
                break;
            }
        }
        uint64_t delay = active ? 1000000ULL : 20000000ULL;
        scheduler_block_current_ns(cpu_monotonic_ns() + delay);
    }
}

static void rtl8187l_poll_deferred(void) {
    if (g_worker_started) return;
    int need = 0;
    for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
        if (g_rtl[i].used &&
            (__atomic_load_n(&g_rtl[i].needs_late_init, __ATOMIC_ACQUIRE) ||
             __atomic_load_n(&g_rtl[i].cleanup_pending, __ATOMIC_ACQUIRE))) {
            need = 1;
        }
    }
    if (!need) return;
    if (!scheduler_is_ready()) return;
    process_t* proc = process_create_r0_empty("wifi-worker", NULL);
    if (!proc) {
        log_printf("[RTL8187L] failed to allocate worker process\n");
        return;
    }
    proc->is_system_daemon = true;
    process_register(proc);
    thread_t* th = process_create_r0_thread(
        proc, (uint64_t)(uintptr_t)rtl8187l_worker_entry, 0, NULL, 0, 32);
    if (!th) {
        log_printf("[RTL8187L] failed to create worker thread\n");
        return;
    }
    __atomic_store_n(&g_worker_started, 1, __ATOMIC_RELEASE);
    log_printf("[RTL8187L] worker thread started (PID=%u)\n", proc->pid);
}

/* ------------------------------------------------------------------ */
/* USB driver                                                         */
/* ------------------------------------------------------------------ */
static int rtl8187l_probe(usb_device_t* dev) {
    if (!dev || !dev->hci) return -1;
    usb_endpoint_t* ep_in = NULL;
    usb_endpoint_t* ep_out = NULL;
    usb_endpoint_t* ep_hi = NULL;
    for (uint8_t i = 0; i < dev->endpoint_count; i++) {
        usb_endpoint_t* e = &dev->endpoints[i];
        if (e->type != USB_EP_TYPE_BULK) continue;
        if (e->direction == USB_DIR_IN) {
            if (!ep_in) ep_in = e;
        } else {
            if (!ep_out) ep_out = e;
            else if (!ep_hi) ep_hi = e;
        }
    }
    if (!ep_in || !ep_out) {
        log_printf("[RTL8187L] missing bulk endpoints on %04x:%04x\n",
                   dev->vendor, dev->product);
        return -1;
    }
    rtl8187l_dev_t* rtl = NULL;
    for (int i = 0; i < RTL8187L_MAX_DEVICES; i++) {
        if (!g_rtl[i].used) { rtl = &g_rtl[i]; break; }
    }
    if (!rtl) {
        log_printf("[RTL8187L] device table full\n");
        return -1;
    }
    memset(rtl, 0, sizeof(*rtl));
    spin_lock_init(&rtl->lock);
    spin_lock_init(&rtl->rx_lock);
    rtl->used = 1;
    rtl->udev = dev;
    rtl->ep_in = ep_in;
    rtl->ep_out = ep_out;
    rtl->ep_out_hi = ep_hi;
    rtl->rf_type = RTL8187L_RF_RTL8225Z2;
    rtl->channel = RTL8187L_DEFAULT_CHANNEL;
    for (int c = 0; c <= RTL8187L_MAX_CHANNEL; c++) {
        rtl->txpwr_cck[c] = RTL8187L_DEFAULT_CCK_TXPWR;
        rtl->txpwr_ofdm[c] = RTL8187L_DEFAULT_OFDM_TXPWR;
    }
    rtl->needs_late_init = 1;
    dev->driver_data = rtl;
    log_printf("[RTL8187L] probed %04x:%04x in=%02x out=%02x (deferred init)\n",
               dev->vendor, dev->product, ep_in->address, ep_out->address);
    return 0;
}

static void rtl8187l_disconnect(usb_device_t* dev) {
    if (!dev) return;
    rtl8187l_dev_t* rtl = (rtl8187l_dev_t*)dev->driver_data;
    if (!rtl) return;
    uint64_t flags = spin_lock_irqsave(&rtl->lock);
    if (rtl->removing) {
        spin_unlock_irqrestore(&rtl->lock, flags);
        return;
    }
    rtl->removing = 1;
    int had_wifi = rtl->wifi_registered;
    rtl->wifi_registered = 0;
    rtl->channel_pending = 0;
    spin_unlock_irqrestore(&rtl->lock, flags);
    if (had_wifi) wifi_remove_device(&rtl->wifi);
    /* Stop DMA immediately; buffers are destroyed by the worker thread. */
    for (unsigned i = 0; i < RTL8187L_RX_URB_COUNT; i++) {
        if (rtl->rx_urbs[i].buffer) (void)usb_cancel_urb(&rtl->rx_urbs[i]);
    }
    for (unsigned i = 0; i < RTL8187L_TX_URB_COUNT; i++) {
        if (rtl->tx_urbs[i].urb.buffer) (void)usb_cancel_urb(&rtl->tx_urbs[i].urb);
    }
    dev->driver_data = NULL;
    __atomic_store_n(&rtl->cleanup_pending, 1, __ATOMIC_RELEASE);
    log_printf("[RTL8187L] disconnected\n");
}

static const usb_id_t rtl8187l_id_table[] = {
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_REALTEK, .product = RTL8187L_PRODUCT_8187 },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_REALTEK, .product = RTL8187L_PRODUCT_8189 },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_REALTEK, .product = 0x8197u },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_REALTEK, .product = 0x8198u },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_NETGEAR, .product = RTL8187L_PRODUCT_WG111 },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_ALFA, .product = RTL8187L_PRODUCT_AWUS },
    { .match_flags = USB_ID_MATCH_VENDOR | USB_ID_MATCH_PRODUCT,
      .vendor = RTL8187L_VENDOR_SITECOM, .product = RTL8187L_PRODUCT_SITECOM },
    { .match_flags = 0, .vendor = 0, .product = 0 }
};

static usb_driver_t rtl8187l_usb_driver = {
    .name = "rtl8187l",
    .id_table = rtl8187l_id_table,
    .probe = rtl8187l_probe,
    .disconnect = rtl8187l_disconnect,
    .poll = rtl8187l_poll_deferred,
    .next = NULL
};

void rtl8187l_usb_init(void) {
    memset(g_rtl, 0, sizeof(g_rtl));
    (void)usb_register_driver(&rtl8187l_usb_driver);
}
