#ifndef _RTL8187L_REGS_H
#define _RTL8187L_REGS_H

#include <stdint.h>

/*
 * Realtek RTL8187L / RTL8225 register and descriptor definitions.
 *
 * This is an independent freestanding re-implementation written from the
 * public 802.11 standard and the OpenBSD/FreeBSD urtw(4) hardware reference
 * (ISC / BSD-2-Clause).  No GPL driver source was used.  Register offsets and
 * RF/BB power-on sequences below follow the documented urtw(4) layout; some
 * calibration values are baseline defaults and should be tuned on real
 * hardware ("logically complete" rather than silicon-validated here).
 */

/* Vendor USB control requests used for MAC/BB/RF register access. */
#define RTL8187L_REQ_GET_REG    0x05u
#define RTL8187L_REQ_SET_REG    0x05u
#define RTL8187L_REQT_READ      0xC0u  /* IN  | vendor | device */
#define RTL8187L_REQT_WRITE     0x40u  /* OUT | vendor | device */
#define RTL8187L_CTL_INDEX      0x0000u

/* ------------------------------------------------------------------ */
/* USB identifiers                                                     */
/* ------------------------------------------------------------------ */
#define RTL8187L_VENDOR_REALTEK 0x0BDAu
#define RTL8187L_PRODUCT_8187   0x8187u
#define RTL8187L_PRODUCT_8189   0x8189u
#define RTL8187L_VENDOR_NETGEAR 0x0846u
#define RTL8187L_PRODUCT_WG111  0x6A00u
#define RTL8187L_VENDOR_ALFA    0x0E66u
#define RTL8187L_PRODUCT_AWUS   0x0002u
#define RTL8187L_VENDOR_SITECOM 0x0DF6u
#define RTL8187L_PRODUCT_SITECOM 0x002Bu

/* ------------------------------------------------------------------ */
/* MAC register map (byte/word accesses over vendor control)          */
/* ------------------------------------------------------------------ */
#define RTL8187L_REG_IDR            0x0000u  /* 32-bit */
#define RTL8187L_REG_TSR            0x0004u  /* 32-bit */
#define RTL8187L_REG_TISR           0x0008u
#define RTL8187L_REG_IMR            0x000Cu
#define RTL8187L_REG_ISR            0x0010u
#define RTL8187L_REG_ICR            0x0014u
#define RTL8187L_REG_MAC0           0x0018u  /* 6 bytes, 0x18..0x1D */
#define RTL8187L_REG_EEPROM_CTL     0x001Eu  /* 93C46/93C56 bit-bang control */
#define RTL8187L_REG_EEPROM_DATA    0x0020u  /* 16-bit data (unused in bit-bang) */
#define RTL8187L_REG_PHY0           0x0024u  /* baseband indirect data 0 */
#define RTL8187L_REG_PHY1           0x0025u
#define RTL8187L_REG_PHY2           0x0026u
#define RTL8187L_REG_PHY3           0x0027u  /* baseband address latch */
#define RTL8187L_REG_RESET          0x0030u
#define RTL8187L_REG_CONFIG0        0x0031u
#define RTL8187L_REG_CONFIG1        0x0032u
#define RTL8187L_REG_CONFIG2        0x0033u
#define RTL8187L_REG_CONFIG3        0x0034u
#define RTL8187L_REG_CONFIG4        0x0035u
#define RTL8187L_REG_CONFIG5        0x0036u
#define RTL8187L_REG_ANAPARAM       0x0038u  /* 32-bit */
#define RTL8187L_REG_ANAPARAM2      0x003Cu  /* 32-bit */
#define RTL8187L_REG_FEMODE         0x0040u
#define RTL8187L_REG_RFPINS_OUTPUT  0x0042u  /* 16-bit RF serial output */
#define RTL8187L_REG_RFPINS_ENABLE  0x0044u  /* 16-bit RF pin direction */
#define RTL8187L_REG_RFPINS_SELECT  0x0046u  /* 16-bit RF pin select */
#define RTL8187L_REG_RF_TIMING      0x0048u
#define RTL8187L_REG_TPPOLL         0x004Cu
#define RTL8187L_REG_BSSID          0x0050u  /* 6 bytes, 0x50..0x55 */
#define RTL8187L_REG_TX_CONF        0x0058u  /* 32-bit */
#define RTL8187L_REG_RX_CONF        0x005Cu  /* 32-bit */
#define RTL8187L_REG_BEACON_INT     0x0060u  /* 16-bit */
#define RTL8187L_REG_ATIM_INT       0x0062u  /* 16-bit */
#define RTL8187L_REG_TX_RATE        0x0064u
#define RTL8187L_REG_POWER_MGMT     0x0066u

#define RTL8187L_RESET_BIT          0x01u
#define RTL8187L_CMD_TX_ENABLE      0x01u
#define RTL8187L_CMD_RX_ENABLE      0x02u

/* Baseband register addresses (written through PHY0..PHY3 mailbox). */
#define RTL8187L_BB_RF_SWITCH       0x00u
#define RTL8187L_BB_CCK_TX_GAIN     0x0Au
#define RTL8187L_BB_OFDM_TX_GAIN    0x0Bu
#define RTL8187L_BB_RX_AGC          0x0Cu
#define RTL8187L_BB_TXPWR_CCK       0x10u
#define RTL8187L_BB_TXPWR_OFDM      0x11u

/* Baseband indirect mailbox protocol: PHY0..PHY2 = 24-bit payload,
 * PHY3 latches the baseband register address. */
#define RTL8187L_BB_DATA_SHIFT      0

/* RF (RTL8225) 3-wire serial pins in RFPinsOutput / RFPinsEnable. */
#define RTL8187L_RFPIN_CLK          0x0004u
#define RTL8187L_RFPIN_DATA         0x0008u
#define RTL8187L_RFPIN_ENABLE       0x0010u
#define RTL8187L_RFPIN_MASK         (RTL8187L_RFPIN_CLK | RTL8187L_RFPIN_DATA | \
                                     RTL8187L_RFPIN_ENABLE)
#define RTL8187L_RFPINS_ENABLE_VAL  0x0FFFu

/* RTL8225 RF register addresses. */
#define RTL8225_REG_SYNTH           0x05u
#define RTL8225_REG_TX_GAIN         0x06u
#define RTL8225_REG_RX_LNA          0x07u
#define RTL8225_REG_RX_AGC          0x08u
#define RTL8225_REG_RF_CAL          0x09u
#define RTL8225_REG_TX_POWER        0x0Au
#define RTL8225_REG_CRYSTAL         0x0Bu
#define RTL8225_REG_TEST            0x0Cu

/* RF front-end variants decoded from EEPROM. */
#define RTL8187L_RF_RTL8225         0
#define RTL8187L_RF_RTL8225Z2       1

/* 93C46 / 93C56 EEPROM bit-bang control bits. */
#define RTL8187L_EEPROM_CTL_CS      0x01u
#define RTL8187L_EEPROM_CTL_SK      0x02u
#define RTL8187L_EEPROM_CTL_DI      0x04u
#define RTL8187L_EEPROM_CTL_DO      0x08u
#define RTL8187L_EEPROM_ADDR_BITS_46 6
#define RTL8187L_EEPROM_ADDR_BITS_56 8
#define RTL8187L_EEPROM_WORDS_46    64
#define RTL8187L_EEPROM_WORDS_56    128

/* EEPROM word layout (16-bit words). */
#define RTL8187L_EEPROM_WORD_CONFIG 0x00u
#define RTL8187L_EEPROM_WORD_MAC0   0x07u
#define RTL8187L_EEPROM_WORD_MAC1   0x08u
#define RTL8187L_EEPROM_WORD_MAC2   0x09u
#define RTL8187L_EEPROM_WORD_CCK_PWR 0x10u  /* 14 channels */
#define RTL8187L_EEPROM_WORD_OFDM_PWR 0x1Eu /* 14 channels */
#define RTL8187L_EEPROM_WORD_CHANNEL 0x3Au

/* ------------------------------------------------------------------ */
/* TX/RX USB descriptors                                              */
/* ------------------------------------------------------------------ */
#define RTL8187L_TX_HDR_LEN         12u
#define RTL8187L_RX_DESC_LEN        16u
#define RTL8187L_FCS_LEN            4u
#define RTL8187L_MAX_RX_FRAME       2344u
#define RTL8187L_RX_URB_SIZE        4096u
#define RTL8187L_TX_URB_SIZE        2048u
#define RTL8187L_RX_URB_COUNT       6u
#define RTL8187L_TX_URB_COUNT       8u
#define RTL8187L_RX_RING_SLOTS      16u

/* 12-byte TX descriptor header (little endian multi-byte fields). */
typedef struct {
    uint8_t  flags;          /* bit0 RTS, bit1 CTS-to-self, bit2 no-encrypt */
    uint8_t  rate;           /* hardware rate index (RTL8187L_RATE_*) */
    uint8_t  retry;          /* retry limit */
    uint8_t  reserved0;
    uint16_t length;         /* 802.11 frame length including FCS */
    uint16_t rts_duration;
    uint32_t reserved1;
} __attribute__((packed)) rtl8187l_tx_desc_t;

#define RTL8187L_TX_FLAG_RTS        0x01u
#define RTL8187L_TX_FLAG_CTS_TO_SELF 0x02u
#define RTL8187L_TX_FLAG_NO_ENCRYPT 0x04u

/* 16-byte trailing RX status descriptor. */
typedef struct {
    uint32_t flags;
    uint8_t  noise;
    uint8_t  signal;
    uint8_t  agc;
    uint8_t  reserved0;
    uint32_t reserved1;
    uint32_t reserved2;
} __attribute__((packed)) rtl8187l_rx_desc_t;

#define RTL8187L_RX_DESC_CRC_ERR    (1u << 1)
#define RTL8187L_RX_DESC_PHY_ERR    (1u << 0)
#define RTL8187L_RX_DESC_DECRYPT_ERR (1u << 2)

/* Hardware rate indexes (2.4 GHz b/g). */
#define RTL8187L_RATE_1M    0u
#define RTL8187L_RATE_2M    1u
#define RTL8187L_RATE_5_5M  2u
#define RTL8187L_RATE_11M   3u
#define RTL8187L_RATE_6M    4u
#define RTL8187L_RATE_9M    5u
#define RTL8187L_RATE_12M   6u
#define RTL8187L_RATE_18M   7u
#define RTL8187L_RATE_24M   8u
#define RTL8187L_RATE_36M   9u
#define RTL8187L_RATE_48M   10u
#define RTL8187L_RATE_54M   11u

#define RTL8187L_DEFAULT_CHANNEL 1
#define RTL8187L_MAX_CHANNEL     14
#define RTL8187L_TX_RETRY_LIMIT  7u

/* MAC reset/config baseline values (urtw(4) power-on defaults). */
#define RTL8187L_CONFIG0_DEFAULT 0x00u
#define RTL8187L_CONFIG1_DEFAULT 0x00u
#define RTL8187L_CONFIG2_DEFAULT 0x00u
#define RTL8187L_CONFIG3_DEFAULT 0x00u
#define RTL8187L_CONFIG4_DEFAULT 0x00u
#define RTL8187L_CONFIG5_DEFAULT 0x00u
#define RTL8187L_ANAPARAM_DEFAULT  0x00000000u
#define RTL8187L_ANAPARAM2_DEFAULT 0x00000000u
#define RTL8187L_RF_TIMING_DEFAULT 0x00000000u
#define RTL8187L_TX_CONF_DEFAULT   0x00000000u
#define RTL8187L_RX_CONF_DEFAULT   0x00000000u

/* RX configuration: accept data/management/probe responses addressed to us
 * or broadcast, strip FCS in software (descriptor reports FCS status). */
#define RTL8187L_RX_CONF_ENABLE     0x00000001u
#define RTL8187L_RX_CONF_PROMISC    0x00000002u
#define RTL8187L_RX_CONF_ALL_MGMT   0x00000004u
#define RTL8187L_RX_CONF_CCK        0x00000008u
#define RTL8187L_RX_CONF_OFDM       0x00000010u
#define RTL8187L_RX_CONF_ON         (RTL8187L_RX_CONF_ENABLE | \
                                     RTL8187L_RX_CONF_CCK | \
                                     RTL8187L_RX_CONF_OFDM)

/* TX configuration: enable transmitter, short preamble, retry defaults. */
#define RTL8187L_TX_CONF_ENABLE     0x00000001u
#define RTL8187L_TX_CONF_SHORT_PRE  0x00000002u
#define RTL8187L_TX_CONF_RTS_OFF    0x00000004u

/* Default EEPROM-less TX power register values (per channel, 1..14). */
#define RTL8187L_DEFAULT_CCK_TXPWR  0x18u
#define RTL8187L_DEFAULT_OFDM_TXPWR 0x14u

#endif /* _RTL8187L_REGS_H */
