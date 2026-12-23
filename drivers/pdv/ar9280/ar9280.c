/*
 * Qualcomm Atheros AR9280 (AR928x "Kite" generation) PCIe 802.11n WiFi --
 * loadable PDEVICE\ar9280.pdv module (PDV_CLASS_NETWORK).
 *
 * The AR9280 is a 2x2 802.11n SoftMAC chip with two independent radio
 * bands: 2.4 GHz (channels 1..13, 2412..2472 MHz) and 5 GHz (UNII-1/2/3 and
 * the upper ISM band, 5180..5825 MHz).  Pixel Neko already has the software
 * 802.11 stack in net/wifi, so this module exposes the hardware as a
 * wifi_dev_t with both bands and full 20 MHz channel plan.
 *
 * Unlike the earlier stub, this driver now performs the full AR9280 MAC/BB/RF
 * initialization sequence (PCIe SerDes setup, RTC/PLL reset, modal and common
 * initvals, RX/TX gain tables, synthesizer programming, AGC offset calibration)
 * and owns a real 64-entry DMA receive ring.  Received 802.11 frames are handed
 * to the kernel 802.11 core through kapi->wifi_receive(); active probing plus
 * beacon reception makes scanning work on real hardware without requiring the
 * optional EEPROM calibration tables.  The register programming sequence
 * and initval tables are derived from the permissively licensed OpenBSD athn(4)
 * driver (see ar9280_initvals.h and docs/THIRD_PARTY_NOTICES.md).
 *
 * v26A453e adds a 16-entry 128-byte TX descriptor ring on the AC_BE queue.
 * Management frames, EAPOL and data frames are transmitted by the hardware;
 * CCMP encryption/decryption (including GTK for group-addressed frames) is
 * done by the kernel SoftMAC stack, so the TX descriptor encryption type is
 * CLEAR.  Per-channel MAC timing (SIFS/slot/ACK timeout/USEC), 2.4 GHz CCK
 * / 5 GHz OFDM rate mapping and per-rate TX power from the EEPROM
 * calibration targets are programmed as well.  HT/40 MHz, aggregation and
 * the hardware key cache remain follow-ups.
 */

#include <pdv/ddk.h>
#include "ar9280_initvals.h"

_Static_assert(sizeof(g_ar9280_2_0_regs) / sizeof(g_ar9280_2_0_regs[0]) ==
               sizeof(g_ar9280_2_0_vals_5g20) / sizeof(g_ar9280_2_0_vals_5g20[0]) &&
               sizeof(g_ar9280_2_0_regs) / sizeof(g_ar9280_2_0_regs[0]) ==
               sizeof(g_ar9280_2_0_vals_5g40) / sizeof(g_ar9280_2_0_vals_5g40[0]) &&
               sizeof(g_ar9280_2_0_regs) / sizeof(g_ar9280_2_0_regs[0]) ==
               sizeof(g_ar9280_2_0_vals_2g40) / sizeof(g_ar9280_2_0_vals_2g40[0]) &&
               sizeof(g_ar9280_2_0_regs) / sizeof(g_ar9280_2_0_regs[0]) ==
               sizeof(g_ar9280_2_0_vals_2g20) / sizeof(g_ar9280_2_0_vals_2g20[0]),
               "AR9280 modal initval table length mismatch");
_Static_assert(sizeof(g_ar9280_2_0_cm_regs) / sizeof(g_ar9280_2_0_cm_regs[0]) ==
               sizeof(g_ar9280_2_0_cm_vals) / sizeof(g_ar9280_2_0_cm_vals[0]),
               "AR9280 common initval table length mismatch");
_Static_assert(sizeof(g_ar9280_2_0_rx_gain_regs) / sizeof(g_ar9280_2_0_rx_gain_regs[0]) ==
               sizeof(g_ar9280_2_0_rx_gain_vals_5g) / sizeof(g_ar9280_2_0_rx_gain_vals_5g[0]) &&
               sizeof(g_ar9280_2_0_rx_gain_regs) / sizeof(g_ar9280_2_0_rx_gain_regs[0]) ==
               sizeof(g_ar9280_2_0_rx_gain_vals_2g) / sizeof(g_ar9280_2_0_rx_gain_vals_2g[0]),
               "AR9280 RX gain table length mismatch");
_Static_assert(sizeof(g_ar9280_2_0_tx_gain_regs) / sizeof(g_ar9280_2_0_tx_gain_regs[0]) ==
               sizeof(g_ar9280_2_0_tx_gain_vals_5g) / sizeof(g_ar9280_2_0_tx_gain_vals_5g[0]) &&
               sizeof(g_ar9280_2_0_tx_gain_regs) / sizeof(g_ar9280_2_0_tx_gain_regs[0]) ==
               sizeof(g_ar9280_2_0_tx_gain_vals_2g) / sizeof(g_ar9280_2_0_tx_gain_vals_2g[0]),
               "AR9280 TX gain table length mismatch");

extern void* memcpy(void* dest, const void* src, size_t count);
extern void* memset(void* dest, int value, size_t count);

static const pdv_kernel_api_t* g_kapi;

#define klog(fmt, ...) g_kapi->log_printf("[WIFI] " fmt "\n", ##__VA_ARGS__)

#define ATH_VENDOR_ID            0x168C
#define AR9280_DEVICE_ID         0x002A

/* ------------------------------------------------------------------------- */
/* MAC / PCIe register file (BAR0 MMIO)                                      */
/* ------------------------------------------------------------------------- */
#define AR_CR                    0x0008
#define AR_RXDP                  0x000C
#define AR_CFG                   0x0014
#define AR_IER                   0x0024
#define AR_RXCFG                 0x0034
#define AR_MIBC                  0x0040
#define AR_ISR                   0x0080
#define AR_IMR                   0x00A0
#define AR_GTXTO                 0x0064
#define AR_CST                   0x006C
#define AR_RC                    0x4000
#define AR_WA                    0x4004
#define AR_PCIE_PM_CTRL          0x4014
#define AR_PCIE_SERDES           0x4040
#define AR_PCIE_SERDES2          0x4044
#define AR_GPIO_IN_OUT           0x4048
#define AR_EEPROM_STATUS_DATA    0x407C
#define AR_SREV                  0x4020
#define AR5416_EEPROM_OFFSET     0x2000
#define AR5416_EEPROM_S          2
#define AR_EEPROM_DATA_VAL_M     0x0000FFFFu
#define AR_EEPROM_DATA_BUSY      0x00010000u
#define AR_EEPROM_DATA_PROT      0x00040000u
#define AR5416_EEPROM_MAGIC      0xA55Au
#define AR5416_EEPROM_START_OFF  0x0100u
#define AR5416_EEPMISC_BIG_END   0x01u
/* Byte offsets inside the packed AR5416/AR9280 EEPROM image:
 * base header 64 + custData 64 + 2 modal headers 208 + frequency piers 12
 * + calPierData5G (3 chains x 8 piers x 40) 960 + calPierData2G
 * (3 chains x 4 piers x 40) 480 = 1788.  The 5 GHz target table is 8 x 5
 * bytes, followed by the HT20/HT40 tables; calTargetPowerCck starts at
 * 1972 (3 x 5 bytes) and calTargetPower2G at 1987 (4 x 5 bytes). */
#define AR9280_EEPROM_TPOW_5G_OFF   1788u
#define AR9280_EEPROM_TPOW_2G_OFF   1972u
#define AR9280_EEPROM_TPOW_2G_END   2008u
#define AR_EEPROM_RFSILENT_EN    0x0001u
#define AR_EEPROM_RFSILENT_POL_S 1
#define AR_EEPROM_RFSILENT_PIN_S 2
#define AR_EEPROM_RFSILENT_PIN_M 0x003Cu
#define AR_RTC_RC                0x7000
#define AR_RTC_PLL_CONTROL       0x7014
#define AR_RTC_RESET             0x7040
#define AR_RTC_STATUS            0x7044
#define AR_RTC_SLEEP_CLK         0x7048
#define AR_RTC_FORCE_WAKE        0x704C
#define AR_STA_ID0               0x8000
#define AR_STA_ID1               0x8004
#define AR_BSS_ID0               0x8008
#define AR_BSS_ID1               0x800C
#define AR_RSSI_THR              0x8018
#define AR_RX_FILTER             0x803C
#define AR_MCAST_FIL0            0x8040
#define AR_MCAST_FIL1            0x8044
#define AR_DIAG_SW               0x8048
#define AR_TSF_L32               0x804C
#define AR_TSF_U32               0x8050
#define AR_DEF_ANTENNA           0x8058
#define AR_BSSMSKL               0x80E0
#define AR_BSSMSKU               0x80E4
#define AR_TIME_OUT              0x8014
#define AR_USEC                  0x801C
#define AR_PHY_ERR               0x810C
#define AR_FILT_OFDM             0x8124
#define AR_FILT_CCK              0x8128
#define AR_PHY_ERR_1             0x812C
#define AR_PHY_ERR_MASK_1        0x8130
#define AR_PHY_ERR_2             0x8134
#define AR_PHY_ERR_MASK_2        0x8138
#define AR_2040_MODE             0x8318
#define AR_SELFGEN_MASK          0x832C
#define AR_PCU_MISC_MODE2        0x8344

#define AR_RC_AHB                0x00000001u
#define AR_RTC_RC_MAC_WARM       0x00000001u
#define AR_RTC_RC_MAC_COLD       0x00000002u
#define AR_RTC_STATUS_M          0x0000000Fu
#define AR_RTC_STATUS_SHUTDOWN   0x00000001u
#define AR_RTC_STATUS_ON         0x00000002u
#define AR_RTC_FORCE_WAKE_EN     0x00000001u
#define AR_RTC_FORCE_WAKE_ON_INT 0x00000002u
#define AR_RTC_RESET_EN          0x00000001u
#define AR_RTC_FORCE_DERIVED_CLK 0x00000002u
#define AR_PCIE_PM_CTRL_ENA      0x00080000u
#define AR9280_WA_DEFAULT        0x0040073Bu

#define AR_CR_RXE                0x00000004u
#define AR_CR_RXD                0x00000020u

#define AR_RXCFG_ZLFDMA          0x00000010u
#define AR_DIAG_ENCRYPT_DIS      0x00000008u
#define AR_DIAG_DECRYPT_DIS      0x00000010u
#define AR_DIAG_RX_DIS           0x00000020u
#define AR_DIAG_RX_ABORT         0x02000000u

#define AR_RX_FILTER_UCAST       0x00000001u
#define AR_RX_FILTER_MCAST       0x00000002u
#define AR_RX_FILTER_BCAST       0x00000004u
#define AR_RX_FILTER_BEACON      0x00000010u
#define AR_RX_FILTER_PROM        0x00000020u

#define AR_STA_ID1_STA_AP        0x00010000u
#define AR_STA_ID1_ADHOC         0x00020000u
#define AR_STA_ID1_PWR_SAV       0x00040000u
#define AR_STA_ID1_RTS_USE_DEF   0x00800000u
#define AR_STA_ID1_BASE_RATE_11B 0x02000000u
#define AR_STA_ID1_CRPT_MIC_ENABLE 0x08000000u
#define AR_STA_ID1_KSRCH_MODE    0x10000000u

#define AR_PCU_MISC_MODE2_HWWAR1 0x00100000u
#define AR_RSSI_THR_BM_THR_M     0x0000FF00u

/* ------------------------------------------------------------------------- */
/* TX queues and AR5008-family 128-byte TX descriptors                       */
/* ------------------------------------------------------------------------- */
#define AR_QTXDP(i)              (0x0800u + (uint32_t)(i) * 4u)
#define AR_Q_TXE                 0x0840
#define AR_Q_TXD                 0x0880
#define AR_QMISC(i)              (0x09C0u + (uint32_t)(i) * 4u)
#define AR_DLCL_IFS(i)           (0x1040u + (uint32_t)(i) * 4u)
#define AR_DRETRY_LIMIT(i)       (0x1080u + (uint32_t)(i) * 4u)
#define AR_DMISC(i)              (0x1100u + (uint32_t)(i) * 4u)
#define AR_D_GBL_IFS_SIFS        0x1030
#define AR_D_GBL_IFS_SLOT        0x1070

#define AR_TIME_OUT_ACK_M        0x00003FFFu
#define AR_TIME_OUT_CTS_M        0x3FFF0000u
#define AR_TIME_OUT_CTS_S        16
#define AR_USEC_USEC_M           0x0000007Fu

#define AR9280_TX_QID            0u
#define AR9280_TX_QUEUES         8u
#define AR9280_TX_DESC_COUNT     16u
#define AR9280_TX_BUF_SIZE       4096u
#define AR9280_TX_RING_BYTES     (AR9280_TX_DESC_COUNT * 128u)
#define AR_MAX_RATE_POWER        63u

#define AR_TXC0_FRAME_LEN_M      0x00000FFFu
#define AR_TXC0_XMIT_POWER_M     0x003F0000u
#define AR_TXC0_XMIT_POWER_S     16
#define AR_TXC0_CLR_DEST_MASK    0x01000000u
#define AR_TXC0_INTR_REQ         0x20000000u
#define AR_TXC1_BUF_LEN_M        0x00000FFFu
#define AR_TXC1_NO_ACK           0x01000000u
#define AR_TXC2_DUR_UPDATE_ENA   0x00008000u
#define AR_TXC2_XMIT_DATA_TRIES0_S 16
#define AR_TXC2_XMIT_DATA_TRIES1_S 20
#define AR_TXC2_XMIT_DATA_TRIES2_S 24
#define AR_TXC2_XMIT_DATA_TRIES3_S 28
#define AR_TXC4_PACKET_DUR0_M    0x00007FFFu
#define AR_TXC4_PACKET_DUR1_S    16
#define AR_TXC5_PACKET_DUR2_S    0
#define AR_TXC5_PACKET_DUR3_S    16
#define AR_TXC7_CHAIN_SEL0_M     0x0000001Cu
#define AR_TXC7_CHAIN_SEL0_S     2
#define AR_TXC7_CHAIN_SEL1_M     0x00000380u
#define AR_TXC7_CHAIN_SEL1_S     7
#define AR_TXC7_CHAIN_SEL2_M     0x00007000u
#define AR_TXC7_CHAIN_SEL2_S     12
#define AR_TXC7_CHAIN_SEL3_M     0x000E0000u
#define AR_TXC7_CHAIN_SEL3_S     17
#define AR_TXC9_XMIT_POWER1_S    24
#define AR_TXC10_XMIT_POWER2_S   24
#define AR_TXC11_XMIT_POWER3_S   24

#define AR_TXS1_FRM_XMIT_OK      0x00000001u
#define AR_TXS1_EXCESSIVE_RETRIES 0x00000002u
#define AR_TXS1_FIFO_UNDERRUN    0x00000004u
#define AR_TXS1_FILTERED         0x00000008u
#define AR_TXS1_DATA_FAIL_CNT_M  0x00000F00u
#define AR_TXS1_DATA_FAIL_CNT_S  8
#define AR_TXS1_TX_DELIM_UNDERRUN 0x00010000u
#define AR_TXS1_TX_DATA_UNDERRUN 0x00020000u
#define AR_TXS9_DONE             0x00000001u

#define AR_Q_MISC_DCU_EARLY_TERM_REQ 0x00000800u
#define AR_D_MISC_BKOFF_THRESH_M 0x0000003Fu
#define AR_D_MISC_CW_BKOFF_EN    0x00001000u
#define AR_D_MISC_FRAG_WAIT_EN   0x00000100u
#define AR_D_RETRY_LIMIT_FR_SH_M 0x0000000Fu
#define AR_D_RETRY_LIMIT_STA_SH_S 8
#define AR_D_RETRY_LIMIT_STA_LG_S 14

/* ------------------------------------------------------------------------- */
/* PHY / baseband registers                                                  */
/* ------------------------------------------------------------------------- */
#define AR_PHY_BASE              0x9800
#define AR_PHY(i)                (AR_PHY_BASE + (uint32_t)(i) * 4U)
#define AR_PHY_TURBO             0x9804
#define AR_PHY_TIMING3           0x9814
#define AR_PHY_ACTIVE            0x981C
#define AR_PHY_RF_CTL3           0x9828
#define AR_PHY_ADC_CTL           0x982C
#define AR_PHY_ADC_SERIAL_CTL    0x9830
#define AR_PHY_RF_CTL4           0x9834
#define AR_PHY_SETTLING          0x9844
#define AR_PHY_RXGAIN            0x9848
#define AR_PHY_DESIRED_SZ        0x9850
#define AR_PHY_AGC_CONTROL       0x9860
#define AR_PHY_CCA               0x9864
#define AR_PHY_CH1_CCA           0xA864
#define AR_PHY_EXT_CCA0          0x99B8
#define AR_PHY_EXT_CCA           0x99BC
#define AR_PHY_CH1_EXT_CCA       0xA9BC
#define AR_AN_SYNTH9             0x7868
#define AR9280_PHY_SYNTH_CONTROL 0x9874
#define AR_PHY_CCK_DETECT        0xA208
#define AR_PHY_CCK_TX_CTRL       0xA204
#define AR_PHY_GAIN_2GHZ         0xA20C
#define AR_PHY_MODE              0xA200
#define AR_PHY_ANALOG_SWAP       0xA268
#define AR_PHY_TIMING_CTRL4_0    0x9920
#define AR_PHY_RX_CHAINMASK      0x99A4
#define AR_PHY_CAL_CHAINMASK     0xA39C
#define AR_PHY_TIMING11          0x99A0
#define AR_PHY_SFCORR_EXT        0x99C0
#define AR_PHY_HALFGI            0x99D0
#define AR_PHY_RX_DELAY          0x9914
#define AR_PHY_SWITCH_COM        0x9964
#define AR_PHY_SWITCH_CHAIN_0    0x9960
#define AR_PHY_SWITCH_CHAIN_1    0xA960
#define AR_PHY_XPA_CFG           0xA3D8
#define AR_AN_TOP2               0x7894
#define AR_PHY_POWER_TX_RATE1    0x9934
#define AR_PHY_POWER_TX_RATE2    0x9938
#define AR_PHY_POWER_TX_RATE3    0xA234
#define AR_PHY_POWER_TX_RATE4    0xA238
#define AR_PHY_POWER_TX_SUB      0xA3C8

#define AR_PHY_ACTIVE_EN         0x00000001u
#define AR_PHY_FC_HT_EN          0x00000040u
#define AR_PHY_FC_SHORT_GI_40    0x00000080u
#define AR_PHY_FC_WALSH          0x00000100u
#define AR_PHY_FC_SINGLE_HT_LTF1 0x00000200u
#define AR_PHY_MODE_DYNAMIC      0x00000004u
#define AR_PHY_MODE_OFDM         0x00000000u
#define AR9280_BMODE             0x20000000u
#define AR9280_FRACMODE          0x10000000u
#define AR9280_AMODE_REFSEL_M    0x0C000000u
#define AR9280_AMODE_REFSEL_S    26
#define AR_PHY_CCK_TX_CTRL_JAPAN 0x00000010u
#define AR_PHY_ADC_CTL_OFF_PWDADC 0x00008000u
#define AR_PHY_AGC_CONTROL_CAL   0x00000001u
#define AR_PHY_AGC_CONTROL_NF    0x00000002u
#define AR_PHY_AGC_CONTROL_ENABLE_NF    0x00008000u
#define AR_PHY_AGC_CONTROL_FLTR_CAL     0x00010000u
#define AR_PHY_AGC_CONTROL_NO_UPDATE_NF 0x00020000u
#define AR9280_PHY_MINCCA_PWR_M     0x1FF00000u
#define AR9280_PHY_MINCCA_PWR_S     20
#define AR9280_PHY_EXT_MINCCA_PWR_M 0x01FF0000u
#define AR9280_PHY_EXT_MINCCA_PWR_S 16
#define AR9280_PHY_CCA_THRESH62_M   0x0007F000u
#define AR9280_PHY_CCA_THRESH62_S   12
#define AR_PHY_SETTLING_SWITCH_M    0x00003F80u
#define AR_PHY_SETTLING_SWITCH_S    7
#define AR_PHY_DESIRED_SZ_ADC_M     0x000000FFu
#define AR_PHY_DESIRED_SZ_PGA_M     0x0000FF00u
#define AR_PHY_DESIRED_SZ_PGA_S     8
#define AR_AN_TOP2_XPABIAS_LVL_M    0xC0000000u
#define AR_AN_TOP2_XPABIAS_LVL_S    30
#define AR_GTXTO_TIMEOUT_LIMIT_S 16
#define AR_CST_TIMEOUT_LIMIT_S   16
#define AR_PHY_TIMING3_DSC_MAN_S 17
#define AR_PHY_TIMING3_DSC_EXP_S 13
#define AR_PHY_HALFGI_DSC_EXP_S  0
#define AR_PHY_HALFGI_DSC_MAN_S  4
#define AR_PHY_RX_DELAY_DELAY_M  0x00003FFFu

#define AR_DEFAULT_NOISE_FLOOR   (-100)
#define AR9280_NOM_NF_2G         (-112)
#define AR9280_NOM_NF_5G         (-110)

/* ------------------------------------------------------------------------- */
/* RX descriptor ring (AR5008/AR9002 family, 64 bytes per descriptor)        */
/* ------------------------------------------------------------------------- */
#define AR9280_RX_DESC_COUNT     64U
#define AR9280_RX_BUF_SIZE       3872U
#define AR9280_RX_RING_BYTES     (AR9280_RX_DESC_COUNT * 64U)

typedef struct {
    uint32_t ds_link;
    uint32_t ds_data;
    uint32_t ds_ctl0;
    uint32_t ds_ctl1;
    uint32_t ds_status0;
    uint32_t ds_status1;
    uint32_t ds_status2;
    uint32_t ds_status3;
    uint32_t ds_status4;
    uint32_t ds_status5;
    uint32_t ds_status6;
    uint32_t ds_status7;
    uint32_t ds_status8;
    uint32_t pad[3];
} __attribute__((packed, aligned(4))) ar9280_rx_desc_t;

/* One 128-byte TX descriptor (AR5008/AR9002 hardware layout). */
typedef struct {
    uint32_t ds_link;
    uint32_t ds_data;
    uint32_t ds_ctl0;
    uint32_t ds_ctl1;
    uint32_t ds_ctl2;
    uint32_t ds_ctl3;
    uint32_t ds_ctl4;
    uint32_t ds_ctl5;
    uint32_t ds_ctl6;
    uint32_t ds_ctl7;
    uint32_t ds_ctl8;
    uint32_t ds_ctl9;
    uint32_t ds_ctl10;
    uint32_t ds_ctl11;
    uint32_t ds_status0;
    uint32_t ds_status1;
    uint32_t ds_tstamp;
    uint32_t ds_ba_bitmap_lo;
    uint32_t ds_ba_bitmap_hi;
    uint32_t ds_evm0;
    uint32_t ds_evm1;
    uint32_t ds_evm2;
    uint32_t ds_status8;
    uint32_t ds_status9;
    uint32_t pad[8];
} __attribute__((packed, aligned(4))) ar9280_tx_desc_t;

_Static_assert(sizeof(ar9280_tx_desc_t) == 128,
               "AR9280 TX descriptor must be 128 bytes");

#define AR_RXC1_BUF_LEN_M        0x00000FFFu
#define AR_RXC1_BUF_LEN_S        0
#define AR_RXS1_DATA_LEN_M       0x00000FFFu
#define AR_RXS1_DATA_LEN_S       0
#define AR_RXS1_MORE             0x00001000u
#define AR_RXS3_ANTENNA_M        0xFFFFFF00u
#define AR_RXS3_ANTENNA_S        8
#define AR_RXS4_RSSI_COMBINED_M  0xFF000000u
#define AR_RXS4_RSSI_COMBINED_S  24
#define AR_RXS8_DONE             0x00000001u
#define AR_RXS8_FRAME_OK         0x00000002u
#define AR_RXS8_CRC_ERR          0x00000004u
#define AR_RXS8_DECRYPT_CRC_ERR  0x00000008u
#define AR_RXS8_PHY_ERR          0x00000010u
#define AR_RXS8_MICHAEL_ERR      0x00000020u
#define AR_RXS8_DECRYPT_BUSY_ERR 0x40000000u
#define AR_RXS8_KEY_MISS         0x80000000u

typedef struct {
    uint16_t channel;
    uint16_t freq_mhz;
    uint8_t  band;      /* PDV_WIFI_BAND_2G or PDV_WIFI_BAND_5G */
    uint8_t  max_power_qdbm;
} ar9280_channel_t;

/* 2.4 GHz: channels 1..13 (20 MHz) -- 2400..2472 MHz. */
static const ar9280_channel_t g_channels_2g[] = {
    {  1, 2412, PDV_WIFI_BAND_2G, 0x50 }, {  2, 2417, PDV_WIFI_BAND_2G, 0x50 },
    {  3, 2422, PDV_WIFI_BAND_2G, 0x50 }, {  4, 2427, PDV_WIFI_BAND_2G, 0x50 },
    {  5, 2432, PDV_WIFI_BAND_2G, 0x50 }, {  6, 2437, PDV_WIFI_BAND_2G, 0x50 },
    {  7, 2442, PDV_WIFI_BAND_2G, 0x50 }, {  8, 2447, PDV_WIFI_BAND_2G, 0x50 },
    {  9, 2452, PDV_WIFI_BAND_2G, 0x50 }, { 10, 2457, PDV_WIFI_BAND_2G, 0x50 },
    { 11, 2462, PDV_WIFI_BAND_2G, 0x50 }, { 12, 2467, PDV_WIFI_BAND_2G, 0x50 },
    { 13, 2472, PDV_WIFI_BAND_2G, 0x50 },
};

/* 5 GHz: UNII-1/2A/2C/3, 5180..5825 MHz. */
static const ar9280_channel_t g_channels_5g[] = {
    { 36, 5180, PDV_WIFI_BAND_5G, 0x40 }, { 40, 5200, PDV_WIFI_BAND_5G, 0x40 },
    { 44, 5220, PDV_WIFI_BAND_5G, 0x40 }, { 48, 5240, PDV_WIFI_BAND_5G, 0x40 },
    { 52, 5260, PDV_WIFI_BAND_5G, 0x40 }, { 56, 5280, PDV_WIFI_BAND_5G, 0x40 },
    { 60, 5300, PDV_WIFI_BAND_5G, 0x40 }, { 64, 5320, PDV_WIFI_BAND_5G, 0x40 },
    {100, 5500, PDV_WIFI_BAND_5G, 0x40 }, {104, 5520, PDV_WIFI_BAND_5G, 0x40 },
    {108, 5540, PDV_WIFI_BAND_5G, 0x40 }, {112, 5560, PDV_WIFI_BAND_5G, 0x40 },
    {116, 5580, PDV_WIFI_BAND_5G, 0x40 }, {120, 5600, PDV_WIFI_BAND_5G, 0x40 },
    {124, 5620, PDV_WIFI_BAND_5G, 0x40 }, {128, 5640, PDV_WIFI_BAND_5G, 0x40 },
    {132, 5660, PDV_WIFI_BAND_5G, 0x40 }, {136, 5680, PDV_WIFI_BAND_5G, 0x40 },
    {140, 5700, PDV_WIFI_BAND_5G, 0x40 }, {149, 5745, PDV_WIFI_BAND_5G, 0x50 },
    {153, 5765, PDV_WIFI_BAND_5G, 0x50 }, {157, 5785, PDV_WIFI_BAND_5G, 0x50 },
    {161, 5805, PDV_WIFI_BAND_5G, 0x50 }, {165, 5825, PDV_WIFI_BAND_5G, 0x50 },
};

typedef struct {
    uint32_t ant_ctrl_chain[3];
    uint32_t ant_ctrl_common;
    uint8_t  switch_settling;
    int8_t   adc_desired_size;
    int8_t   pga_desired_size;
    uint8_t  thresh62;
    uint8_t  xpa_bias_lvl;
    uint8_t  pwr_decrease_2chain;
    uint8_t  pwr_decrease_3chain;
} ar9280_eep_modal_t;

static volatile uint8_t* g_mmio;
static pdv_wifi_dev_t g_wdev;
static uint32_t g_srev;
static uint8_t g_band;
static const ar9280_channel_t* g_chan;
static int g_hw_ready;

/* Board parameters loaded from AR5416-format EEPROM when present and valid. */
static int g_eep_valid;
static uint16_t g_eep_version;
static uint8_t g_eep_mac[6];
static uint8_t g_eep_rx_mask = 0x3u;
static uint8_t g_eep_tx_mask = 0x3u;
static uint8_t g_eep_fast_clk_5g;
static uint16_t g_eep_rf_silent;
static uint8_t g_eep_pwr_table_offset;
static uint8_t g_eep_tpow5g[8][5];
static uint8_t g_eep_tpow_cck[3][5];
static uint8_t g_eep_tpow2g[4][5];
static int g_eep_tpow_valid;
static ar9280_eep_modal_t g_eep_modal[2]; /* [0]=5GHz, [1]=2.4GHz */
static int g_txpower_logged[2];

static pdv_dma_buffer_t g_rx_desc_dma;
static pdv_dma_buffer_t g_rx_buf_dma;
static int g_rx_dma_ready;
static uint32_t g_rx_head;
static uint32_t g_rx_tail;
static uint32_t g_rx_frames;
static uint32_t g_rx_errors;
static uint32_t g_rx_done_total;
static uint32_t g_rx_last_status8;
static int g_rx_logged;
static int g_diag_logged;

/* TX descriptor ring + per-slot diagnostics (single BE queue, polled). */
static pdv_dma_buffer_t g_tx_desc_dma;
static pdv_dma_buffer_t g_tx_buf_dma;
static int g_tx_ready;
static uint32_t g_tx_head;
static uint32_t g_tx_tail;
static uint32_t g_tx_pending;
static uint16_t g_tx_len[AR9280_TX_DESC_COUNT];
static uint8_t g_tx_rate[AR9280_TX_DESC_COUNT];
static uint8_t g_tx_mgmt[AR9280_TX_DESC_COUNT];
static uint32_t g_tx_ok;
static uint32_t g_tx_fail;
static uint32_t g_tx_excessive;
static uint32_t g_tx_underrun;
static uint32_t g_tx_full;
static uint32_t g_tx_ok_logged;

static inline uint32_t ath_r32(uint32_t reg) {
    return pdv_mmio_read32(g_mmio + reg);
}
static inline void ath_w32(uint32_t reg, uint32_t value) {
    pdv_mmio_write32(g_mmio + reg, value);
}
static inline void ath_setbits(uint32_t reg, uint32_t bits) {
    ath_w32(reg, ath_r32(reg) | bits);
}
static inline void ath_clrbits(uint32_t reg, uint32_t bits) {
    ath_w32(reg, ath_r32(reg) & ~bits);
}
static void ath_sync(void) {
    (void)ath_r32(AR_SREV);
    __asm__ __volatile__("" ::: "memory");
}

static void ar9280_delay_us(unsigned int us) {
    uint64_t start = g_kapi->monotonic_ns();
    uint64_t wait = (uint64_t)us * 1000ULL;
    uint64_t cap = (uint64_t)us * 10000ULL + 1000ULL;
    for (uint64_t spin = 0; spin < cap; ++spin) {
        if (g_kapi->monotonic_ns() - start >= wait) break;
        __asm__ __volatile__("pause");
    }
}

static uint16_t ar9280_bswap16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t ar9280_bswap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

static int ar9280_eeprom_read_word(uint32_t off, uint16_t* out) {
    (void)ath_r32(AR5416_EEPROM_OFFSET + (off << AR5416_EEPROM_S));
    for (unsigned int i = 0; i < 1000u; ++i) {
        uint32_t st = ath_r32(AR_EEPROM_STATUS_DATA);
        if (!(st & (AR_EEPROM_DATA_BUSY | AR_EEPROM_DATA_PROT))) {
            *out = (uint16_t)(st & AR_EEPROM_DATA_VAL_M);
            return 0;
        }
        ar9280_delay_us(10);
    }
    return -1;
}

/* Read an even-aligned range of EEPROM bytes (word-addressed flash). */
static int ar9280_eeprom_read_region(uint32_t byte_off, uint8_t* out,
                                     size_t len, int swap_words) {
    if ((byte_off & 1u) != 0 || (len & 1u) != 0) return -1;
    for (size_t i = 0; i < len; i += 2u) {
        uint16_t w = 0;
        if (ar9280_eeprom_read_word(AR5416_EEPROM_START_OFF +
                                    ((byte_off + (uint32_t)i) >> 1), &w) != 0)
            return -1;
        if (swap_words) w = ar9280_bswap16(w);
        out[i] = (uint8_t)(w & 0xFFu);
        out[i + 1u] = (uint8_t)(w >> 8);
    }
    return 0;
}

static uint16_t ar9280_eep_u16(const uint8_t* buf, size_t off, int big_end) {
    uint16_t v = (uint16_t)buf[off] | ((uint16_t)buf[off + 1] << 8);
    return big_end ? ar9280_bswap16(v) : v;
}

static uint32_t ar9280_eep_u32(const uint8_t* buf, size_t off, int big_end) {
    uint32_t v = (uint32_t)buf[off] | ((uint32_t)buf[off + 1] << 8) |
                 ((uint32_t)buf[off + 2] << 16) | ((uint32_t)buf[off + 3] << 24);
    return big_end ? ar9280_bswap32(v) : v;
}

/* Read AR5416/AR9280 default EEPROM (v14): MAC, chain masks, RF-kill info,
 * and per-band antenna switch / front-end parameters.  Falls back cleanly
 * to built-in initvals if EEPROM magic or checksum does not match. */
static void ar9280_load_eeprom(void) {
    g_eep_valid = 0;
    uint16_t magic = 0;
    if (ar9280_eeprom_read_word(0, &magic) != 0) {
        klog("ar9280: EEPROM read timeout");
        return;
    }
    int swap_words = 0;
    if (magic == ar9280_bswap16(AR5416_EEPROM_MAGIC)) {
        swap_words = 1;
    } else if (magic != AR5416_EEPROM_MAGIC) {
        klog("ar9280: EEPROM magic=0x%04x (expected 0xa55a); using defaults",
             (unsigned)magic);
        return;
    }

    /* Base header (64B) + custData (64B) + modalHeader[0..1] (2 x 104B) = 336B */
    uint8_t hdr[336];
    for (uint32_t i = 0; i < sizeof(hdr) / 2u; ++i) {
        uint16_t w = 0;
        if (ar9280_eeprom_read_word(AR5416_EEPROM_START_OFF + i, &w) != 0) {
            klog("ar9280: EEPROM header read failed at word %u", (unsigned)i);
            return;
        }
        if (swap_words) w = ar9280_bswap16(w);
        hdr[i * 2u] = (uint8_t)(w & 0xFFu);
        hdr[i * 2u + 1u] = (uint8_t)(w >> 8);
    }

    int big_end = (hdr[7] & AR5416_EEPMISC_BIG_END) ? 1 : 0;
    uint16_t length = ar9280_eep_u16(hdr, 0, big_end);
    uint16_t version = ar9280_eep_u16(hdr, 4, big_end);
    if (length < sizeof(hdr) || length > 4096u || (length & 1u)) {
        klog("ar9280: EEPROM unsupported length=%u ver=0x%04x; using defaults",
             (unsigned)length, (unsigned)version);
        return;
    }

    uint16_t sum = 0;
    uint32_t words = length / 2u;
    for (uint32_t i = 0; i < words; ++i) {
        uint16_t w = 0;
        if (i < sizeof(hdr) / 2u) {
            w = (uint16_t)hdr[i * 2u] | ((uint16_t)hdr[i * 2u + 1u] << 8);
        } else {
            if (ar9280_eeprom_read_word(AR5416_EEPROM_START_OFF + i, &w) != 0)
                return;
            if (swap_words) w = ar9280_bswap16(w);
        }
        sum ^= w;
    }
    if (sum != 0xFFFFu) {
        klog("ar9280: EEPROM checksum mismatch (0x%04x); using defaults",
             (unsigned)sum);
        return;
    }

    g_eep_version = version;
    for (int i = 0; i < 6; ++i) g_eep_mac[i] = hdr[12 + i];
    if (hdr[18] & 0x7u) g_eep_rx_mask = hdr[18] & 0x3u;
    if (hdr[19] & 0x7u) g_eep_tx_mask = hdr[19] & 0x3u;
    if (!g_eep_rx_mask) g_eep_rx_mask = 0x3u;
    if (!g_eep_tx_mask) g_eep_tx_mask = 0x3u;
    g_eep_rf_silent = ar9280_eep_u16(hdr, 20, big_end);
    if ((version & 0x0FFFu) >= 0x0010u) g_eep_fast_clk_5g = hdr[32];
    g_eep_pwr_table_offset = hdr[41];

    for (int b = 0; b < 2; ++b) {
        const uint8_t* m = hdr + 128u + (size_t)b * 104u;
        g_eep_modal[b].ant_ctrl_chain[0] = ar9280_eep_u32(m, 0, big_end);
        g_eep_modal[b].ant_ctrl_chain[1] = ar9280_eep_u32(m, 4, big_end);
        g_eep_modal[b].ant_ctrl_chain[2] = ar9280_eep_u32(m, 8, big_end);
        g_eep_modal[b].ant_ctrl_common   = ar9280_eep_u32(m, 12, big_end);
        g_eep_modal[b].switch_settling   = m[19];
        g_eep_modal[b].adc_desired_size  = (int8_t)m[26];
        g_eep_modal[b].pga_desired_size  = (int8_t)m[27];
        g_eep_modal[b].thresh62          = m[34];
        g_eep_modal[b].xpa_bias_lvl      = m[49];
        g_eep_modal[b].pwr_decrease_2chain = m[50];
        g_eep_modal[b].pwr_decrease_3chain = m[51];
    }

    /* Per-rate calibration targets follow the calibration pier data.  Read
     * the legacy CCK/OFDM tables so ar9280_apply_txpower() can replace the
     * very conservative initval per-rate power values (54 Mbps defaults to
     * 5 dBm, which is not enough to reach the AP for data frames). */
    g_eep_tpow_valid = 0;
    if (length >= AR9280_EEPROM_TPOW_2G_END) {
        uint8_t tail[AR9280_EEPROM_TPOW_2G_END - AR9280_EEPROM_TPOW_2G_OFF];
        if (ar9280_eeprom_read_region(AR9280_EEPROM_TPOW_5G_OFF,
                                      &g_eep_tpow5g[0][0],
                                      sizeof(g_eep_tpow5g), swap_words) == 0 &&
            ar9280_eeprom_read_region(AR9280_EEPROM_TPOW_2G_OFF, tail,
                                      sizeof(tail), swap_words) == 0) {
            for (int i = 0; i < 3; ++i)
                memcpy(g_eep_tpow_cck[i], tail + (size_t)i * 5u, 5u);
            for (int i = 0; i < 4; ++i)
                memcpy(g_eep_tpow2g[i], tail + 15u + (size_t)i * 5u, 5u);
            g_eep_tpow_valid = 1;
        }
    }
    klog("ar9280: EEPROM TX power targets %s (pwrTableOffset=%d)",
         g_eep_tpow_valid ? "loaded" : "unavailable, using initvals",
         (int)(int8_t)g_eep_pwr_table_offset);

    g_eep_valid = 1;
    klog("ar9280: EEPROM ver=0x%04x rxmask=0x%x txmask=0x%x fast5g=%u rfsilent=0x%04x gpio=0x%08x",
         (unsigned)g_eep_version, (unsigned)g_eep_rx_mask,
         (unsigned)g_eep_tx_mask, (unsigned)g_eep_fast_clk_5g,
         (unsigned)g_eep_rf_silent, (unsigned)ath_r32(AR_GPIO_IN_OUT));
    klog("ar9280: EEPROM ant2g com=0x%08x ch0=0x%08x ch1=0x%08x | ant5g com=0x%08x ch0=0x%08x ch1=0x%08x",
         g_eep_modal[1].ant_ctrl_common, g_eep_modal[1].ant_ctrl_chain[0],
         g_eep_modal[1].ant_ctrl_chain[1], g_eep_modal[0].ant_ctrl_common,
         g_eep_modal[0].ant_ctrl_chain[0], g_eep_modal[0].ant_ctrl_chain[1]);
}

static void ar9280_apply_eeprom_modal(int is_2ghz) {
    if (!g_eep_valid) return;
    const ar9280_eep_modal_t* m = &g_eep_modal[is_2ghz ? 1 : 0];
    ath_w32(AR_PHY_SWITCH_COM, m->ant_ctrl_common);
    ath_w32(AR_PHY_SWITCH_CHAIN_0, m->ant_ctrl_chain[0]);
    ath_w32(AR_PHY_SWITCH_CHAIN_1, m->ant_ctrl_chain[1]);

    uint32_t reg = ath_r32(AR_PHY_SETTLING);
    reg = (reg & ~AR_PHY_SETTLING_SWITCH_M) |
          (((uint32_t)m->switch_settling << AR_PHY_SETTLING_SWITCH_S) &
           AR_PHY_SETTLING_SWITCH_M);
    ath_w32(AR_PHY_SETTLING, reg);

    reg = ath_r32(AR_PHY_DESIRED_SZ);
    reg = (reg & ~(AR_PHY_DESIRED_SZ_ADC_M | AR_PHY_DESIRED_SZ_PGA_M)) |
          ((uint32_t)(uint8_t)m->adc_desired_size) |
          (((uint32_t)(uint8_t)m->pga_desired_size << AR_PHY_DESIRED_SZ_PGA_S) &
           AR_PHY_DESIRED_SZ_PGA_M);
    ath_w32(AR_PHY_DESIRED_SZ, reg);

    reg = ath_r32(AR_PHY_CCA);
    reg = (reg & ~AR9280_PHY_CCA_THRESH62_M) |
          (((uint32_t)m->thresh62 << AR9280_PHY_CCA_THRESH62_S) &
           AR9280_PHY_CCA_THRESH62_M);
    ath_w32(AR_PHY_CCA, reg);

    if (m->xpa_bias_lvl != 0xFFu) {
        reg = ath_r32(AR_AN_TOP2);
        reg = (reg & ~AR_AN_TOP2_XPABIAS_LVL_M) |
              (((uint32_t)(m->xpa_bias_lvl & 0x3u) << AR_AN_TOP2_XPABIAS_LVL_S) &
               AR_AN_TOP2_XPABIAS_LVL_M);
        ath_w32(AR_AN_TOP2, reg);
        ath_sync();
        ar9280_delay_us(100);
    }
    ath_sync();
}

/* ------------------------------------------------------------------------- */
/* Per-rate TX power from the EEPROM calibration targets                     */
/* ------------------------------------------------------------------------- */
static uint8_t ar9280_power_clamp(int value) {
    if (value < 0) return 0;
    if (value > (int)AR_MAX_RATE_POWER) return (uint8_t)AR_MAX_RATE_POWER;
    return (uint8_t)value;
}

static uint8_t ar9280_eep_fbin(const ar9280_channel_t* ch) {
    if (ch->band == PDV_WIFI_BAND_2G)
        return (uint8_t)(ch->freq_mhz - 2300u);
    return (uint8_t)((ch->freq_mhz - 4800u) / 5u);
}

static int ar9280_eep_interp(int x, int x1, int y1, int x2, int y2) {
    if (x1 == x2) return y1;
    return y1 + ((x - x1) * (y2 - y1)) / (x2 - x1);
}

/* Interpolate one 4-rate target-power table at the channel's frequency bin.
 * Each entry is { bChannel, tPow2x[4] }. */
static void ar9280_eep_get_tpow(const uint8_t tbl[][5], int count,
                                uint8_t fbin, uint8_t out[4]) {
    int i;
    for (i = 0; i < count; i++) {
        if (tbl[i][0] == 0xFFu || tbl[i][0] > fbin) break;
    }
    int hi = i;
    int lo = hi - 1;
    if (lo < 0) lo = hi;
    else if (hi == count || tbl[hi][0] == 0xFFu) hi = lo;
    if (lo >= count) lo = count - 1;
    if (hi >= count) hi = count - 1;
    for (int r = 0; r < 4; r++) {
        out[r] = (uint8_t)ar9280_eep_interp(fbin, tbl[lo][0], tbl[lo][1 + r],
                                            tbl[hi][0], tbl[hi][1 + r]);
    }
}

/* Program AR_PHY_POWER_TX_RATE1..4 and AR_PHY_POWER_TX_SUB like athn(4).
 * The initval tables leave 24..54 Mbps at only 5..6.5 dBm, so an
 * uncalibrated AR9280 transmits management/CCK frames fine but can never
 * get an ACK for OFDM data frames (DHCP, ARP, ping). */
static void ar9280_apply_txpower(const ar9280_channel_t* ch) {
    if (!g_eep_valid || !g_eep_tpow_valid || !ch) return;
    int is_2ghz = (ch->band == PDV_WIFI_BAND_2G);
    uint8_t fbin = ar9280_eep_fbin(ch);
    uint8_t ofdm[4] = {0}, cck[4] = {0};
    if (is_2ghz) {
        ar9280_eep_get_tpow(g_eep_tpow_cck, 3, fbin, cck);
        ar9280_eep_get_tpow(g_eep_tpow2g, 4, fbin, ofdm);
    } else {
        ar9280_eep_get_tpow(g_eep_tpow5g, 8, fbin, ofdm);
        memcpy(cck, ofdm, sizeof(cck));
    }

    /* EEPROM v14.x stores half-dBm targets relative to the -5 dB table
     * offset; newer revisions carry pwrTableOffset explicitly. */
    int pwroff = ((g_eep_version & 0x0FFFu) >= 0x0015u)
                     ? (int)(int8_t)g_eep_pwr_table_offset : -5;
    int adjust = -pwroff * 2;
    uint8_t p_ofdm[4], p_cck[4];
    for (int i = 0; i < 4; i++) {
        p_ofdm[i] = ar9280_power_clamp((int)ofdm[i] + adjust);
        p_cck[i] = ar9280_power_clamp((int)cck[i] + adjust);
    }

    /* RATE1: OFDM 6/9/12/18 Mbps; RATE2: OFDM 24/36/48/54 Mbps.
     * RATE3: CCK 1/2 Mbps (+ OFDM XR); RATE4: CCK 5.5/11 Mbps. */
    ath_w32(AR_PHY_POWER_TX_RATE1,
            (uint32_t)p_ofdm[0] * 0x01010101u);
    ath_w32(AR_PHY_POWER_TX_RATE2,
            (uint32_t)p_ofdm[0] | ((uint32_t)p_ofdm[1] << 8) |
            ((uint32_t)p_ofdm[2] << 16) | ((uint32_t)p_ofdm[3] << 24));
    ath_w32(AR_PHY_POWER_TX_RATE3,
            (uint32_t)p_cck[0] | ((uint32_t)p_ofdm[0] << 8) |
            ((uint32_t)p_cck[1] << 16) | ((uint32_t)p_cck[1] << 24));
    ath_w32(AR_PHY_POWER_TX_RATE4,
            (uint32_t)p_cck[2] | ((uint32_t)p_cck[2] << 8) |
            ((uint32_t)p_cck[3] << 16) | ((uint32_t)p_cck[3] << 24));

    const ar9280_eep_modal_t* m = &g_eep_modal[is_2ghz ? 1 : 0];
    ath_w32(AR_PHY_POWER_TX_SUB,
            (((uint32_t)m->pwr_decrease_3chain & 0x3Fu) << 6) |
            ((uint32_t)m->pwr_decrease_2chain & 0x3Fu));
    ath_sync();

    int band_idx = is_2ghz ? 1 : 0;
    if (!g_txpower_logged[band_idx]) {
        g_txpower_logged[band_idx] = 1;
        klog("ar9280: TX power %s ofdm(6-24/36/48/54)=%u/%u/%u/%u "
             "cck(1/2/5/11)=%u/%u/%u/%u ch=%u",
             is_2ghz ? "2.4G" : "5G", p_ofdm[0], p_ofdm[1], p_ofdm[2],
             p_ofdm[3], p_cck[0], p_cck[1], p_cck[2], p_cck[3],
             (unsigned)ch->channel);
    }
}

static const ar9280_channel_t* ar9280_find_channel(uint16_t channel) {
    for (size_t i = 0; i < sizeof(g_channels_2g) / sizeof(g_channels_2g[0]); i++) {
        if (g_channels_2g[i].channel == channel) return &g_channels_2g[i];
    }
    for (size_t i = 0; i < sizeof(g_channels_5g) / sizeof(g_channels_5g[0]); i++) {
        if (g_channels_5g[i].channel == channel) return &g_channels_5g[i];
    }
    return NULL;
}

static int ar9280_mac_valid(const uint8_t mac[6]) {
    int zero = 1, ff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0x00) zero = 0;
        if (mac[i] != 0xFF) ff = 0;
    }
    return !(zero || ff || (mac[0] & 1));
}

static void ar9280_read_mac(uint8_t mac[6]) {
    if (g_eep_valid && ar9280_mac_valid(g_eep_mac)) {
        memcpy(mac, g_eep_mac, 6);
        return;
    }
    uint32_t id0 = ath_r32(AR_STA_ID0);
    uint32_t id1 = ath_r32(AR_STA_ID1);
    mac[0] = (uint8_t)(id0 & 0xFFu);
    mac[1] = (uint8_t)((id0 >> 8) & 0xFFu);
    mac[2] = (uint8_t)((id0 >> 16) & 0xFFu);
    mac[3] = (uint8_t)((id0 >> 24) & 0xFFu);
    mac[4] = (uint8_t)(id1 & 0xFFu);
    mac[5] = (uint8_t)((id1 >> 8) & 0xFFu);
    if (ar9280_mac_valid(mac)) return;

    /* STA_ID registers are zero after a cold reset.  Derive a stable local
     * address from the chip SREV; wifi_add_device() only needs a valid
     * unicast MAC and the driver programs the same value back to STA_ID. */
    mac[0] = 0x02; /* locally administered, unicast */
    mac[1] = 0x92;
    mac[2] = 0x80;
    mac[3] = (uint8_t)((g_srev >> 8) & 0xFFu);
    mac[4] = (uint8_t)(0x52u ^ (g_srev & 0xFFu));
    mac[5] = 0xC4;
}

static void ar9280_write_mac(const uint8_t mac[6]) {
    uint32_t id0 = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                   ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
    uint32_t id1 = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8);
    ath_w32(AR_STA_ID0, id0);
    /* Keep KSRCH_MODE off so software-decrypted SoftMAC RX does not depend on
     * hardware key-cache entries. */
    ath_w32(AR_STA_ID1, id1 | AR_STA_ID1_RTS_USE_DEF);
}

/* ------------------------------------------------------------------------- */
/* MAC / PHY bring-up                                                        */
/* ------------------------------------------------------------------------- */
static void ar9280_init_pll(int is_2ghz);

static int ar9280_reset_power_on(void) {
    ath_w32(AR_RTC_FORCE_WAKE,
            AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);
    ath_w32(AR_RC, AR_RC_AHB);
    ath_w32(AR_RTC_RESET, 0);
    ath_sync();
    ar9280_delay_us(2);
    ath_w32(AR_RC, 0);
    ath_w32(AR_RTC_RESET, AR_RTC_RESET_EN);

    for (unsigned int i = 0; i < 1000u; i++) {
        if ((ath_r32(AR_RTC_STATUS) & AR_RTC_STATUS_M) == AR_RTC_STATUS_ON)
            break;
        ar9280_delay_us(10);
        if (i == 999u) return -1;
    }
    return 0;
}

static int ar9280_reset(void) {
    ath_w32(AR_RTC_FORCE_WAKE,
            AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);
    ath_w32(AR_RC, AR_RC_AHB);
    ath_w32(AR_RTC_RC, AR_RTC_RC_MAC_WARM);
    ath_sync();
    ar9280_delay_us(50);
    ath_w32(AR_RTC_RC, 0);
    for (unsigned int i = 0; i < 1000u; i++) {
        if (!(ath_r32(AR_RTC_RC) &
              (AR_RTC_RC_MAC_WARM | AR_RTC_RC_MAC_COLD)))
            break;
        ar9280_delay_us(10);
        if (i == 999u) return -1;
    }
    ath_w32(AR_RC, 0);
    ath_sync();
    return 0;
}

static int ar9280_set_power_awake(void) {
    if ((ath_r32(AR_RTC_STATUS) & AR_RTC_STATUS_M) == AR_RTC_STATUS_SHUTDOWN) {
        if (ar9280_reset_power_on() != 0) return -1;
        /* Match athn_set_power_awake(): program the PLL (2.4 GHz default)
         * right after power-on reset, before any EEPROM/RTC access. */
        ar9280_init_pll(1);
    }
    ath_setbits(AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN);
    ath_sync();
    ar9280_delay_us(50);
    for (unsigned int i = 0; i < 4000u; i++) {
        if ((ath_r32(AR_RTC_STATUS) & AR_RTC_STATUS_M) == AR_RTC_STATUS_ON)
            break;
        ar9280_delay_us(50);
        ath_setbits(AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN);
        if (i == 3999u) return -1;
    }
    ath_clrbits(AR_STA_ID1, AR_STA_ID1_PWR_SAV);
    ath_sync();
    return 0;
}

static void ar9280_config_pcie(void) {
    for (size_t i = 0; i < sizeof(g_ar9280_serdes_vals) / sizeof(g_ar9280_serdes_vals[0]); i++)
        ath_w32(g_ar9280_serdes_regs[i], g_ar9280_serdes_vals[i]);
    ath_sync();
    ar9280_delay_us(1000);
    ath_setbits(AR_PCIE_PM_CTRL, AR_PCIE_PM_CTRL_ENA);
    ath_w32(AR_WA, AR9280_WA_DEFAULT);
    ath_sync();
}

static void ar9280_init_pll(int is_2ghz) {
    uint32_t pll;
    if (is_2ghz || (g_eep_valid && g_eep_fast_clk_5g)) {
        pll = (0x5u << 10) | 0x2Cu;
    } else {
        pll = 0x2850u; /* AR9280 2.0, non-fast 5 GHz PLL */
    }
    ath_w32(AR_RTC_PLL_CONTROL, pll);
    ath_sync();
    ar9280_delay_us(100);
    ath_w32(AR_RTC_SLEEP_CLK, AR_RTC_FORCE_DERIVED_CLK);
    ath_sync();
}

static void ar9280_set_rf_mode(int is_2ghz) {
    uint32_t reg = is_2ghz ? AR_PHY_MODE_DYNAMIC : AR_PHY_MODE_OFDM;
    ath_w32(AR_PHY_MODE, reg);
    ath_sync();
}

/* Program the MAC's microsecond clock and SIFS/slot/ACK timeouts.  These
 * registers are not part of the initval tables; leaving them at reset values
 * makes the hardware time out ACKs immediately (TX retries, no association).
 * The association request intentionally does not advertise short slot or
 * short preamble, so 2.4 GHz uses 20 us slots (20 us slot + 10 us SIFS);
 * 5 GHz uses its native 9 us slot and 16 us SIFS. */
static void ar9280_set_mac_timing(int is_2ghz) {
    uint32_t clk = is_2ghz ? 44u
                           : ((g_eep_valid && g_eep_fast_clk_5g) ? 44u : 40u);
    uint32_t sifs = is_2ghz ? 10u : 16u;
    uint32_t slot = is_2ghz ? 20u : 9u;
    uint32_t ackto = sifs + slot;
    if (is_2ghz) ackto += 64u - sifs - slot; /* early-ACK workaround */
    uint32_t ctsto = ackto + 48u - sifs - slot;

    ath_w32(AR_D_GBL_IFS_SIFS, (sifs - 2u) * clk);
    ath_w32(AR_D_GBL_IFS_SLOT, slot * clk);
    uint32_t to = ath_r32(AR_TIME_OUT);
    to &= ~(AR_TIME_OUT_ACK_M | AR_TIME_OUT_CTS_M);
    to |= (ackto * clk) & AR_TIME_OUT_ACK_M;
    to |= ((ctsto * clk) & 0x3FFFu) << AR_TIME_OUT_CTS_S;
    ath_w32(AR_TIME_OUT, to);
    uint32_t usec = ath_r32(AR_USEC);
    usec = (usec & ~AR_USEC_USEC_M) | ((clk - 1u) & AR_USEC_USEC_M);
    ath_w32(AR_USEC, usec);
    ath_sync();
}

static void ar9280_get_delta_slope(uint32_t coeff, uint32_t* exponent,
                                   uint32_t* mantissa) {
    uint32_t exp = 31;
    while (exp > 0 && !(coeff & (1u << exp))) exp--;
    exp = 14u - (exp - 24u);
    uint32_t man = coeff + (1u << (24u - exp - 1u));
    *mantissa = man >> (24u - exp);
    *exponent = exp - 16u;
}

static void ar9280_set_delta_slope(uint16_t freq) {
    uint32_t coeff = (100u << 24) / freq;
    uint32_t exp, man, reg;
    ar9280_get_delta_slope(coeff, &exp, &man);
    reg = ath_r32(AR_PHY_TIMING3);
    reg &= ~((0xFFFE0000u) | (0x0001E000u));
    reg |= (man << AR_PHY_TIMING3_DSC_MAN_S) |
           (exp << AR_PHY_TIMING3_DSC_EXP_S);
    ath_w32(AR_PHY_TIMING3, reg);

    coeff = (9u * coeff) / 10u;
    ar9280_get_delta_slope(coeff, &exp, &man);
    reg = ath_r32(AR_PHY_HALFGI);
    reg &= ~((0x0007FFF0u) | 0x0000000Fu);
    reg |= (man << AR_PHY_HALFGI_DSC_MAN_S) |
           (exp << AR_PHY_HALFGI_DSC_EXP_S);
    ath_w32(AR_PHY_HALFGI, reg);
    ath_sync();
}

static void ar9280_set_phy(const ar9280_channel_t* ch) {
    ath_w32(AR_PHY_TURBO, AR_PHY_FC_HT_EN | AR_PHY_FC_SHORT_GI_40 |
                          AR_PHY_FC_WALSH | AR_PHY_FC_SINGLE_HT_LTF1);
    ath_w32(AR_2040_MODE, 0);
    ath_w32(AR_GTXTO, 25u << AR_GTXTO_TIMEOUT_LIMIT_S);
    ath_w32(AR_CST, 15u << AR_CST_TIMEOUT_LIMIT_S);
    ar9280_set_delta_slope(ch->freq_mhz);
    ath_sync();
}

/* Program the AR9280 synthesizer for a 20 MHz channel. */
static void ar9280_set_synth(const ar9280_channel_t* ch) {
    uint32_t phy = ath_r32(AR9280_PHY_SYNTH_CONTROL) & ~0x3FFFFFFFu;
    uint32_t freq = ch->freq_mhz;

    if (ch->band == PDV_WIFI_BAND_2G) {
        phy |= (freq << 16) / 15u;
        phy |= AR9280_BMODE | AR9280_FRACMODE;
        if (freq == 2484)
            ath_setbits(AR_PHY_CCK_TX_CTRL, AR_PHY_CCK_TX_CTRL_JAPAN);
        else
            ath_clrbits(AR_PHY_CCK_TX_CTRL, AR_PHY_CCK_TX_CTRL_JAPAN);
    } else {
        uint32_t ndiv = 0;
        if ((freq % 20u) == 0u) {
            ndiv = (freq * 3u) / 60u;
            phy |= 3u << AR9280_AMODE_REFSEL_S;
        } else if ((freq % 10u) == 0u) {
            ndiv = (freq * 6u) / 60u;
            phy |= 2u << AR9280_AMODE_REFSEL_S;
        }
        if (ndiv != 0u) {
            phy |= (ndiv & 0x1FFu) << 17;
            phy |= (ndiv & ~0x1FFu) * 2u;
        } else {
            phy |= (freq << 15) / 15u;
            phy |= AR9280_FRACMODE;
            uint32_t reg = ath_r32(AR_AN_SYNTH9) & ~0xF8000000u;
            reg |= 1u << 27;
            ath_w32(AR_AN_SYNTH9, reg);
        }
    }
    ath_sync();
    ath_w32(AR9280_PHY_SYNTH_CONTROL, phy);
    ath_sync();
}

static void ar9280_write_gain_tables(int is_2ghz) {
    const uint32_t* rxvals = is_2ghz ? g_ar9280_2_0_rx_gain_vals_2g
                                     : g_ar9280_2_0_rx_gain_vals_5g;
    const uint32_t* txvals = is_2ghz ? g_ar9280_2_0_tx_gain_vals_2g
                                     : g_ar9280_2_0_tx_gain_vals_5g;
    for (size_t i = 0; i < sizeof(g_ar9280_2_0_rx_gain_regs) /
                               sizeof(g_ar9280_2_0_rx_gain_regs[0]); i++)
        ath_w32(g_ar9280_2_0_rx_gain_regs[i], rxvals[i]);
    for (size_t i = 0; i < sizeof(g_ar9280_2_0_tx_gain_regs) /
                               sizeof(g_ar9280_2_0_tx_gain_regs[0]); i++)
        ath_w32(g_ar9280_2_0_tx_gain_regs[i], txvals[i]);
}

static void ar9280_write_initvals(int is_2ghz) {
    const uint32_t* modal = is_2ghz ? g_ar9280_2_0_vals_2g20
                                    : g_ar9280_2_0_vals_5g20;

    ath_w32(AR_PHY(0), 0x00000007u);
    ath_w32(AR_PHY_ADC_SERIAL_CTL, 1u); /* external radio */
    ath_w32(AR_PHY_ADC_SERIAL_CTL, 0u); /* internal addac */

    for (size_t i = 0; i < sizeof(g_ar9280_2_0_regs) /
                               sizeof(g_ar9280_2_0_regs[0]); i++) {
        uint32_t reg = g_ar9280_2_0_regs[i];
        ath_w32(reg, modal[i]);
        if (reg >= 0x7800u && reg <= 0x78B4u) {
            ath_sync();
            ar9280_delay_us(100);
        }
        if ((i & 0x1Fu) == 0u) ar9280_delay_us(1);
    }
    ath_sync();

    ar9280_write_gain_tables(is_2ghz);
    ath_sync();

    for (size_t i = 0; i < sizeof(g_ar9280_2_0_cm_regs) /
                               sizeof(g_ar9280_2_0_cm_regs[0]); i++) {
        uint32_t reg = g_ar9280_2_0_cm_regs[i];
        ath_w32(reg, g_ar9280_2_0_cm_vals[i]);
        if (reg >= 0x7800u && reg <= 0x78B4u) {
            ath_sync();
            ar9280_delay_us(100);
        }
        if ((i & 0x1Fu) == 0u) ar9280_delay_us(1);
    }
    ath_sync();

    /* RX is explicitly stopped until the DMA ring is ready. */
    ath_setbits(AR_DIAG_SW, AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT);
    if (ath_r32(AR_SREV) != 0xFFFFFFFFu) {
        uint32_t reg = ath_r32(AR_PCU_MISC_MODE2);
        reg &= ~AR_PCU_MISC_MODE2_HWWAR1;
        ath_w32(AR_PCU_MISC_MODE2, reg);
    }

    uint32_t rxmask = g_eep_valid ? (uint32_t)g_eep_rx_mask : 0x3u;
    uint32_t txmask = g_eep_valid ? (uint32_t)g_eep_tx_mask : 0x3u;
    ath_w32(AR_PHY_RX_CHAINMASK, rxmask);
    ath_w32(AR_PHY_CAL_CHAINMASK, rxmask);
    ath_w32(AR_SELFGEN_MASK, txmask);
    ath_sync();
}

/* Load nominal AR9280 noise floor into chain 0/1 CCA registers and trigger
 * hardware noise-floor calibration so MINCCA_PWR is never left at 0 dBm. */
static void ar9280_load_nf(int is_2ghz) {
    int32_t nf = is_2ghz ? AR9280_NOM_NF_2G : AR9280_NOM_NF_5G;
    uint32_t nf9 = (uint32_t)nf & 0x1FFu;
    static const uint32_t cca_regs[2] = { AR_PHY_CCA, AR_PHY_CH1_CCA };
    static const uint32_t ext_regs[2] = { AR_PHY_EXT_CCA, AR_PHY_CH1_EXT_CCA };
    uint32_t rxmask = g_eep_valid ? (uint32_t)g_eep_rx_mask : 0x3u;

    for (unsigned int c = 0; c < 2u; ++c) {
        if (!(rxmask & (1u << c))) continue;
        uint32_t val = ath_r32(cca_regs[c]);
        val = (val & ~AR9280_PHY_MINCCA_PWR_M) |
              (nf9 << AR9280_PHY_MINCCA_PWR_S);
        ath_w32(cca_regs[c], val);

        val = ath_r32(ext_regs[c]);
        val = (val & ~AR9280_PHY_EXT_MINCCA_PWR_M) |
              (nf9 << AR9280_PHY_EXT_MINCCA_PWR_S);
        ath_w32(ext_regs[c], val);
    }

    /* Load nominal NF into internal CCA latches without overwriting it,
     * then start a live background NF calibration. */
    ath_clrbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_ENABLE_NF);
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);
    ath_sync();
    for (unsigned int i = 0; i < 1000u; ++i) {
        if (!(ath_r32(AR_PHY_AGC_CONTROL) & AR_PHY_AGC_CONTROL_NF)) break;
        ar9280_delay_us(10);
    }

    /* Re-arm background NF tracking with live updates enabled. */
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_ENABLE_NF);
    ath_clrbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);
    ath_sync();
}

/* AGC offset calibration (ar5416_init_calib).  Returns 0 on completion;
 * a timeout is non-fatal for RX bring-up but reported to the caller. */
static int ar9280_init_calib(void) {
    ath_clrbits(AR_PHY_ADC_CTL, AR_PHY_ADC_CTL_OFF_PWDADC);
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_FLTR_CAL);
    ath_setbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_CAL);
    int done = 0;
    for (unsigned int i = 0; i < 4000u; i++) {
        if (!(ath_r32(AR_PHY_AGC_CONTROL) & AR_PHY_AGC_CONTROL_CAL)) {
            done = 1;
            break;
        }
        ar9280_delay_us(10);
    }
    ath_setbits(AR_PHY_ADC_CTL, AR_PHY_ADC_CTL_OFF_PWDADC);
    ath_clrbits(AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_FLTR_CAL);
    ath_sync();
    return done ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* RX DMA ring                                                               */
/* ------------------------------------------------------------------------- */
static ar9280_rx_desc_t* ar9280_rx_desc(uint32_t idx) {
    return &((ar9280_rx_desc_t*)g_rx_desc_dma.virt)[idx];
}

static uint32_t ar9280_rx_desc_addr(uint32_t idx) {
    return (uint32_t)(g_rx_desc_dma.dma_addr +
                      (uint64_t)idx * sizeof(ar9280_rx_desc_t));
}

static uint8_t* ar9280_rx_buf(uint32_t idx) {
    return (uint8_t*)g_rx_buf_dma.virt + (size_t)idx * AR9280_RX_BUF_SIZE;
}

static int ar9280_rx_alloc(void) {
    if (g_rx_dma_ready) return 0;
    memset(&g_rx_desc_dma, 0, sizeof(g_rx_desc_dma));
    memset(&g_rx_buf_dma, 0, sizeof(g_rx_buf_dma));
    if (g_kapi->dma_alloc(AR9280_RX_RING_BYTES, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_rx_desc_dma) != 0 ||
        g_kapi->dma_alloc((size_t)AR9280_RX_DESC_COUNT * AR9280_RX_BUF_SIZE,
                          PDV_DMA_BIT_MASK(32), PDV_PAGE_SIZE,
                          &g_rx_buf_dma) != 0) {
        if (g_rx_desc_dma.virt) g_kapi->dma_free(&g_rx_desc_dma);
        if (g_rx_buf_dma.virt) g_kapi->dma_free(&g_rx_buf_dma);
        memset(&g_rx_desc_dma, 0, sizeof(g_rx_desc_dma));
        memset(&g_rx_buf_dma, 0, sizeof(g_rx_buf_dma));
        return -1;
    }
    g_rx_dma_ready = 1;
    return 0;
}

static void ar9280_rx_reset_ring(void) {
    if (!g_rx_dma_ready) return;
    memset(g_rx_desc_dma.virt, 0, AR9280_RX_RING_BYTES);
    for (uint32_t i = 0; i < AR9280_RX_DESC_COUNT; i++) {
        ar9280_rx_desc_t* ds = ar9280_rx_desc(i);
        ds->ds_data = (uint32_t)(g_rx_buf_dma.dma_addr +
                                 (uint64_t)i * AR9280_RX_BUF_SIZE);
        ds->ds_ctl1 = AR9280_RX_BUF_SIZE & AR_RXC1_BUF_LEN_M;
        ds->ds_link = (i + 1u < AR9280_RX_DESC_COUNT)
                          ? ar9280_rx_desc_addr(i + 1u) : 0u;
    }
    g_rx_head = 0;
    g_rx_tail = AR9280_RX_DESC_COUNT - 1u;
    g_kapi->dma_sync_for_device(&g_rx_buf_dma);
    g_kapi->dma_sync_for_device(&g_rx_desc_dma);
}

static void ar9280_start_rx(void) {
    if (!g_rx_dma_ready) return;
    ar9280_rx_reset_ring();

    ath_w32(AR_BSSMSKL, 0xFFFFFFFFu);
    ath_w32(AR_BSSMSKU, 0x0000FFFFu);
    ath_w32(AR_MCAST_FIL0, 0xFFFFFFFFu);
    ath_w32(AR_MCAST_FIL1, 0xFFFFFFFFu);
    ath_w32(AR_FILT_OFDM, 0);
    ath_w32(AR_FILT_CCK, 0);
    ath_w32(AR_MIBC, 0);
    ath_w32(AR_PHY_ERR, 0);
    ath_w32(AR_PHY_ERR_MASK_1, 0x00020000u);
    ath_w32(AR_PHY_ERR_MASK_2, 0x02000000u);
    ath_w32(AR_PHY_ERR_1, 0);
    ath_w32(AR_PHY_ERR_2, 0);
    ath_clrbits(AR_RXCFG, AR_RXCFG_ZLFDMA);
    ath_setbits(AR_DIAG_SW, AR_DIAG_ENCRYPT_DIS | AR_DIAG_DECRYPT_DIS);
    ath_clrbits(AR_DIAG_SW, AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT);

    ath_w32(AR_RX_FILTER, AR_RX_FILTER_UCAST | AR_RX_FILTER_MCAST |
                          AR_RX_FILTER_BCAST | AR_RX_FILTER_BEACON |
                          AR_RX_FILTER_PROM);
    ath_w32(AR_RXDP, ar9280_rx_desc_addr(0));
    ath_sync();
    ath_w32(AR_CR, AR_CR_RXE);
    ath_sync();
}

static void ar9280_rx_drop(ar9280_rx_desc_t* ds, uint32_t idx) {
    ds->ds_status0 = 0; ds->ds_status1 = 0; ds->ds_status2 = 0;
    ds->ds_status3 = 0; ds->ds_status4 = 0; ds->ds_status5 = 0;
    ds->ds_status6 = 0; ds->ds_status7 = 0; ds->ds_status8 = 0;
    ds->ds_link = 0;
    ar9280_rx_desc(g_rx_tail)->ds_link = ar9280_rx_desc_addr(idx);
    g_rx_tail = idx;
    g_rx_head = (g_rx_head + 1u) % AR9280_RX_DESC_COUNT;
}

static void ar9280_rx_process(void) {
    if (!g_hw_ready || !g_rx_dma_ready) return;
    g_kapi->dma_sync_for_cpu(&g_rx_desc_dma);

    int processed = 0;
    for (unsigned int budget = 0; budget < AR9280_RX_DESC_COUNT; budget++) {
        ar9280_rx_desc_t* ds = ar9280_rx_desc(g_rx_head);
        if (!(ds->ds_status8 & AR_RXS8_DONE)) break;
        processed = 1;
        g_rx_done_total++;

        uint32_t idx = g_rx_head;
        uint32_t bad = 0;
        uint32_t status8 = ds->ds_status8;
        g_rx_last_status8 = status8;
        uint32_t len = (ds->ds_status1 & AR_RXS1_DATA_LEN_M) >> AR_RXS1_DATA_LEN_S;
        /* Do NOT reject AR_RXS8_KEY_MISS or hardware-decrypt status bits:
         * beacons/probe responses are unencrypted and SoftMAC decryption runs
         * in software with AR_DIAG_DECRYPT_DIS enabled. */
        if (!(status8 & AR_RXS8_FRAME_OK)) bad = 1;
        if (status8 & (AR_RXS8_CRC_ERR | AR_RXS8_PHY_ERR)) bad = 1;
        if (ds->ds_status1 & AR_RXS1_MORE) bad = 1;
        if (len < 14u || len > AR9280_RX_BUF_SIZE) bad = 1;

        if (!bad) {
            g_kapi->dma_sync_for_cpu(&g_rx_buf_dma);
            const uint8_t* frame = ar9280_rx_buf(idx);
            /* Strip the trailing 4-byte FCS before handing the frame to the
             * kernel 802.11 stack. */
            size_t frame_len = len - 4u;
            int8_t rssi = (int8_t)((int)((ds->ds_status4 &
                                          AR_RXS4_RSSI_COMBINED_M) >>
                                         AR_RXS4_RSSI_COMBINED_S) +
                                   AR_DEFAULT_NOISE_FLOOR);
            if (frame_len >= 10u) {
                g_kapi->wifi_receive(&g_wdev, frame, frame_len, rssi);
                g_rx_frames++;
                if (!g_rx_logged) {
                    g_rx_logged = 1;
                    klog("ar9280: first RX frame len=%u rssi=%d ch=%u s8=0x%08x",
                         (unsigned)frame_len, (int)rssi, (unsigned)g_wdev.channel,
                         status8);
                }
            }
        } else {
            g_rx_errors++;
        }

        ar9280_rx_drop(ds, idx);
    }

    if (processed) {
        g_kapi->dma_sync_for_device(&g_rx_desc_dma);
        ath_sync();
        if (!(ath_r32(AR_CR) & AR_CR_RXE)) {
            ath_w32(AR_RXDP, ar9280_rx_desc_addr(g_rx_head));
            ath_sync();
        }
        ath_w32(AR_CR, AR_CR_RXE);
        ath_sync();
    }
}

/* ------------------------------------------------------------------------- */
/* TX path (software-encrypted 802.11 frames, single polled AC_BE queue)     */
/* ------------------------------------------------------------------------- */
static ar9280_tx_desc_t* ar9280_tx_desc(uint32_t idx) {
    return &((ar9280_tx_desc_t*)g_tx_desc_dma.virt)[idx];
}

static uint32_t ar9280_tx_desc_addr(uint32_t idx) {
    return (uint32_t)(g_tx_desc_dma.dma_addr +
                      (uint64_t)idx * sizeof(ar9280_tx_desc_t));
}

static uint8_t* ar9280_tx_buf(uint32_t idx) {
    return (uint8_t*)g_tx_buf_dma.virt + (size_t)idx * AR9280_TX_BUF_SIZE;
}

/* Map an 802.11 rate (500 kbps units) to the AR9280 hardware rate byte. */
static uint8_t ar9280_hw_rate(uint8_t rate, int is_5g) {
    if (is_5g && rate <= 22u) rate = 12u;
    switch (rate) {
        case 2:   return 0x1b; /* 1 Mbps DSSS */
        case 4:   return 0x1a; /* 2 Mbps DSSS */
        case 11:  return 0x19; /* 5.5 Mbps DSSS */
        case 22:  return 0x18; /* 11 Mbps DSSS */
        case 12:  return 0x0b; /* 6 Mbps OFDM */
        case 18:  return 0x0f; /* 9 Mbps */
        case 24:  return 0x0a; /* 12 Mbps */
        case 36:  return 0x0e; /* 18 Mbps */
        case 48:  return 0x09; /* 24 Mbps */
        case 72:  return 0x0d; /* 36 Mbps */
        case 96:  return 0x08; /* 48 Mbps */
        case 108: return 0x0c; /* 54 Mbps */
        default:  return is_5g ? 0x0b : 0x1b;
    }
}

/* Pick the rate for one of the four hardware retry series. */
static uint8_t ar9280_pick_rate(uint8_t req, int is_5g, unsigned int series) {
    static const uint8_t ofdm[] = { 108, 96, 72, 48, 36, 24, 18, 12 };
    static const uint8_t cck[]  = { 22, 11, 4, 2 };
    const uint8_t* tab;
    int n;
    if (is_5g) {
        if (req < 12u || req > 108u) req = 12u;
        tab = ofdm; n = (int)sizeof(ofdm);
    } else if (req >= 12u) {
        if (req > 108u) req = 108u;
        tab = ofdm; n = (int)sizeof(ofdm);
    } else {
        tab = cck; n = (int)sizeof(cck);
    }
    int idx = n - 1;
    for (int i = 0; i < n; i++) {
        if (tab[i] <= req) { idx = i; break; }
    }
    idx += (int)series;
    if (idx >= n) idx = n - 1;
    return tab[idx];
}

static uint16_t ar9280_tx_duration(uint16_t len, uint8_t rate, int is_5g) {
    (void)is_5g;
    uint32_t txtime;
    if (rate >= 12u) {
        txtime = (8u + 4u * (uint32_t)len + 3u) / rate;
        txtime = 16u + 4u + 4u * txtime + 16u;
    } else {
        if (rate == 0u) rate = 2u;
        txtime = (16u * (uint32_t)len) / rate;
        txtime += 144u + 48u; /* long preamble */
        txtime += 10u;        /* SIFS */
    }
    if (txtime > 0x7FFFu) txtime = 0x7FFFu;
    return (uint16_t)txtime;
}

static void ar9280_tx_prepare(uint32_t idx, const void* frame_ptr, size_t len,
                              uint8_t req_rate, int is_mgmt) {
    const uint8_t* frame = (const uint8_t*)frame_ptr;
    ar9280_tx_desc_t* ds = ar9280_tx_desc(idx);
    uint8_t* buf = ar9280_tx_buf(idx);
    int is_5g = (g_band == PDV_WIFI_BAND_5G);
    int no_ack = (frame[4] & 0x01u) != 0; /* addr1 is multicast/broadcast */
    uint8_t base = is_5g ? 12u : 2u;
    uint8_t hw[4];
    uint16_t dur[4];

    memcpy(buf, frame, len);
    for (unsigned int i = 0; i < 4u; i++) {
        uint8_t rate;
        if (is_mgmt || no_ack) {
            rate = base;
        } else if (i == 3u) {
            /* Last retry series always falls back to the most robust rate
             * (1 Mbps CCK on 2.4 GHz, 6 Mbps OFDM on 5 GHz) so a single bad
             * high-rate attempt cannot starve DHCP/ARP completely. */
            rate = base;
        } else {
            rate = ar9280_pick_rate(req_rate ? req_rate : base, is_5g, i);
        }
        hw[i] = ar9280_hw_rate(rate, is_5g);
        uint8_t resp_rate = (rate >= 12u) ? 12u : 2u;
        uint32_t d = ar9280_tx_duration((uint16_t)(len + 4u), rate, is_5g);
        if (!no_ack) d += ar9280_tx_duration(14u, resp_rate, is_5g);
        dur[i] = (uint16_t)(d > 0x7FFFu ? 0x7FFFu : d);
    }

    memset(ds, 0, sizeof(*ds));
    ds->ds_data = (uint32_t)(g_tx_buf_dma.dma_addr +
                             (uint64_t)idx * AR9280_TX_BUF_SIZE);
    ds->ds_ctl0 = ((uint32_t)(len + 4u) & AR_TXC0_FRAME_LEN_M) |
                  (AR_MAX_RATE_POWER << AR_TXC0_XMIT_POWER_S) |
                  AR_TXC0_CLR_DEST_MASK | AR_TXC0_INTR_REQ;
    ds->ds_ctl1 = ((uint32_t)len & AR_TXC1_BUF_LEN_M) |
                  (no_ack ? AR_TXC1_NO_ACK : 0u);
    ds->ds_ctl2 = (2u << AR_TXC2_XMIT_DATA_TRIES0_S) |
                  (2u << AR_TXC2_XMIT_DATA_TRIES1_S) |
                  (2u << AR_TXC2_XMIT_DATA_TRIES2_S) |
                  (4u << AR_TXC2_XMIT_DATA_TRIES3_S) |
                  AR_TXC2_DUR_UPDATE_ENA;
    ds->ds_ctl3 = (uint32_t)hw[0] | ((uint32_t)hw[1] << 8) |
                  ((uint32_t)hw[2] << 16) | ((uint32_t)hw[3] << 24);
    ds->ds_ctl4 = (uint32_t)dur[0] | ((uint32_t)dur[1] << AR_TXC4_PACKET_DUR1_S);
    ds->ds_ctl5 = (uint32_t)dur[2] | ((uint32_t)dur[3] << AR_TXC5_PACKET_DUR3_S);
    ds->ds_ctl6 = 0; /* software crypto: hardware encryption type CLEAR */
    uint32_t chains = (uint32_t)(g_eep_tx_mask ? (g_eep_tx_mask & 0x7u) : 0x3u);
    ds->ds_ctl7 = (chains << AR_TXC7_CHAIN_SEL0_S) |
                  (chains << AR_TXC7_CHAIN_SEL1_S) |
                  (chains << AR_TXC7_CHAIN_SEL2_S) |
                  (chains << AR_TXC7_CHAIN_SEL3_S);
    ds->ds_ctl9  = AR_MAX_RATE_POWER << AR_TXC9_XMIT_POWER1_S;
    ds->ds_ctl10 = AR_MAX_RATE_POWER << AR_TXC10_XMIT_POWER2_S;
    ds->ds_ctl11 = AR_MAX_RATE_POWER << AR_TXC11_XMIT_POWER3_S;
    ds->ds_link = 0;

    g_tx_len[idx] = (uint16_t)len;
    g_tx_rate[idx] = ar9280_hw_rate((is_mgmt || no_ack)
                                        ? base
                                        : (req_rate ? req_rate : base),
                                    is_5g) & 0x7Fu;
    g_tx_mgmt[idx] = is_mgmt ? 1u : 0u;
}

/* Reap completed descriptors (hardware ACK/retry result is in status1). */
static void ar9280_tx_reap(void) {
    if (!g_tx_ready || !g_tx_pending || !g_kapi) return;
    g_kapi->dma_sync_for_cpu(&g_tx_desc_dma);
    while (g_tx_pending > 0) {
        uint32_t idx = g_tx_head;
        ar9280_tx_desc_t* ds = ar9280_tx_desc(idx);
        uint32_t s9 = ds->ds_status9;
        if (!(s9 & AR_TXS9_DONE)) break;
        uint32_t s1 = ds->ds_status1;
        if (s1 & AR_TXS1_FRM_XMIT_OK) {
            g_tx_ok++;
            if (g_tx_ok_logged < 8u) {
                g_tx_ok_logged++;
                klog("ar9280: TX ok #%u %s len=%u rate=0x%02x ch=%u",
                     (unsigned)g_tx_ok,
                     g_tx_mgmt[idx] ? "mgmt" : "data",
                     (unsigned)g_tx_len[idx], (unsigned)g_tx_rate[idx],
                     (unsigned)g_wdev.channel);
            }
        } else {
            g_tx_fail++;
            if (s1 & AR_TXS1_EXCESSIVE_RETRIES) g_tx_excessive++;
            if (s1 & (AR_TXS1_FIFO_UNDERRUN | AR_TXS1_TX_DELIM_UNDERRUN |
                      AR_TXS1_TX_DATA_UNDERRUN)) g_tx_underrun++;
            if (g_tx_fail <= 8u || (g_tx_fail % 64u) == 0u) {
                klog("ar9280: TX fail #%u %s len=%u rate=0x%02x s1=0x%08x "
                     "s9=0x%08x data_retries=%u excessive=%u underrun=%u ch=%u",
                     (unsigned)g_tx_fail,
                     g_tx_mgmt[idx] ? "mgmt" : "data",
                     (unsigned)g_tx_len[idx], (unsigned)g_tx_rate[idx],
                     s1, s9,
                     (unsigned)((s1 & AR_TXS1_DATA_FAIL_CNT_M) >>
                                AR_TXS1_DATA_FAIL_CNT_S),
                     (unsigned)g_tx_excessive, (unsigned)g_tx_underrun,
                     (unsigned)g_wdev.channel);
            }
        }
        ds->ds_status9 = 0;
        g_tx_head = (g_tx_head + 1u) % AR9280_TX_DESC_COUNT;
        g_tx_pending--;
    }
}

static void ar9280_init_tx_queues(void) {
    for (uint32_t q = 0; q < AR9280_TX_QUEUES; q++) {
        ath_w32(AR_DRETRY_LIMIT(q),
                (32u << AR_D_RETRY_LIMIT_STA_SH_S) |
                (32u << AR_D_RETRY_LIMIT_STA_LG_S) |
                (10u & AR_D_RETRY_LIMIT_FR_SH_M));
        ath_w32(AR_QMISC(q), AR_Q_MISC_DCU_EARLY_TERM_REQ);
        ath_w32(AR_DMISC(q),
                (2u & AR_D_MISC_BKOFF_THRESH_M) |
                AR_D_MISC_CW_BKOFF_EN | AR_D_MISC_FRAG_WAIT_EN);
    }
    ath_sync();
}

static void ar9280_tx_quiesce(void) {
    if (!g_tx_ready) return;
    ath_w32(AR_Q_TXD, 1u << AR9280_TX_QID);
    ath_sync();
    g_tx_head = 0;
    g_tx_tail = 0;
    g_tx_pending = 0;
}

static void ar9280_tx_ring_reinit(void) {
    if (!g_tx_ready) return;
    memset(g_tx_desc_dma.virt, 0, AR9280_TX_RING_BYTES);
    g_kapi->dma_sync_for_device(&g_tx_desc_dma);
    g_tx_head = 0;
    g_tx_tail = 0;
    g_tx_pending = 0;
    ath_w32(AR_QTXDP(AR9280_TX_QID), 0);
    ath_w32(AR_Q_TXD, 0);
    ath_sync();
}

static int ar9280_tx_alloc(void) {
    if (g_tx_ready) return 0;
    memset(&g_tx_desc_dma, 0, sizeof(g_tx_desc_dma));
    memset(&g_tx_buf_dma, 0, sizeof(g_tx_buf_dma));
    if (g_kapi->dma_alloc(AR9280_TX_RING_BYTES, PDV_DMA_BIT_MASK(32),
                          PDV_PAGE_SIZE, &g_tx_desc_dma) != 0) {
        return -1;
    }
    if (g_kapi->dma_alloc((size_t)AR9280_TX_DESC_COUNT * AR9280_TX_BUF_SIZE,
                          PDV_DMA_BIT_MASK(32), PDV_PAGE_SIZE,
                          &g_tx_buf_dma) != 0) {
        g_kapi->dma_free(&g_tx_desc_dma);
        memset(&g_tx_desc_dma, 0, sizeof(g_tx_desc_dma));
        return -1;
    }
    memset(g_tx_desc_dma.virt, 0, AR9280_TX_RING_BYTES);
    memset(g_tx_buf_dma.virt, 0,
           (size_t)AR9280_TX_DESC_COUNT * AR9280_TX_BUF_SIZE);
    g_tx_head = 0;
    g_tx_tail = 0;
    g_tx_pending = 0;
    g_tx_ready = 1;
    klog("ar9280: TX ring ready (%u x 128B descriptors, %u-byte buffers)",
         (unsigned)AR9280_TX_DESC_COUNT, (unsigned)AR9280_TX_BUF_SIZE);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Channel / full hardware reconfiguration                                   */
/* ------------------------------------------------------------------------- */
static int ar9280_hw_reset_channel(const ar9280_channel_t* ch) {
    int is_2ghz = (ch->band == PDV_WIFI_BAND_2G);

    if (ar9280_set_power_awake() != 0) return -1;
    /* Stop and discard any in-flight TX from the previous channel. */
    ar9280_tx_quiesce();
    uint32_t def_ant = ath_r32(AR_DEF_ANTENNA);
    if (def_ant == 0) def_ant = 1;

    ath_w32(AR_PHY_ACTIVE, 0);
    ath_sync();
    if (ar9280_reset() != 0) return -1;
    if (ar9280_set_power_awake() != 0) return -1;

    ar9280_init_pll(is_2ghz);
    ar9280_set_rf_mode(is_2ghz);
    ar9280_set_mac_timing(is_2ghz);
    ar9280_write_initvals(is_2ghz);
    ar9280_init_tx_queues();
    ar9280_tx_ring_reinit();
    ar9280_apply_eeprom_modal(is_2ghz);
    ar9280_apply_txpower(ch);

    ar9280_write_mac(g_wdev.mac);
    ath_w32(AR_BSS_ID0, 0);
    ath_w32(AR_BSS_ID1, 0);
    ath_w32(AR_BSSMSKL, 0xFFFFFFFFu);
    ath_w32(AR_BSSMSKU, 0x0000FFFFu);
    ath_w32(AR_ISR, 0xFFFFFFFFu);
    ath_w32(AR_RSSI_THR, 7u << 8);
    ath_w32(AR_DEF_ANTENNA, def_ant);

    /* Configure PHY delta-slope and synthesizer BEFORE activating the PHY,
     * then wait for radio settle and run offset + noise-floor calibration. */
    ar9280_set_phy(ch);
    ar9280_set_synth(ch);
    ath_w32(AR_PHY_ACTIVE, AR_PHY_ACTIVE_EN);
    ath_sync();
    uint32_t rx_delay = ath_r32(AR_PHY_RX_DELAY) & AR_PHY_RX_DELAY_DELAY_M;
    ar9280_delay_us(1000u + rx_delay / 4u);
    (void)ar9280_init_calib();
    ar9280_load_nf(is_2ghz);

    /* The hardware is polled; keep the interrupt line quiet. */
    ath_w32(AR_IER, 0);
    ath_w32(AR_IMR, 0);
    ath_w32(AR_ISR, 0xFFFFFFFFu);
    ath_sync();

    g_chan = ch;
    g_band = ch->band;
    g_wdev.channel = ch->channel;
    if (g_wdev.priv == &g_wdev) g_wdev.priv = &g_wdev;

    ar9280_start_rx();
    return 0;
}

static int ar9280_set_channel(pdv_wifi_dev_t* dev, uint16_t channel) {
    if (!g_hw_ready) return -1;
    const ar9280_channel_t* ch = ar9280_find_channel(channel);
    if (!ch) return -1;
    if (g_chan && g_chan->channel == 13 && channel != 13 &&
        g_rx_frames == 0 && !g_diag_logged) {
        g_diag_logged = 1;
        klog("ar9280 diag (after 2.4G): rx_ok=%u rx_err=%u done=%u last_s8=0x%08x cr=0x%08x rxdp=0x%08x cca=0x%08x phy=0x%08x",
             g_rx_frames, g_rx_errors, g_rx_done_total, g_rx_last_status8,
             ath_r32(AR_CR), ath_r32(AR_RXDP), ath_r32(AR_PHY_CCA),
             ath_r32(AR_PHY_ACTIVE));
    }
    if (g_chan == ch && g_wdev.channel == channel) {
        if (dev == &g_wdev) dev->channel = channel;
        return 0;
    }
    if (ar9280_hw_reset_channel(ch) != 0) return -1;
    if (dev == &g_wdev) dev->channel = channel;
    return 0;
}

static int ar9280_tx(pdv_wifi_dev_t* dev, const void* frame, size_t len,
                     uint8_t rate) {
    (void)dev;
    if (!g_hw_ready || !g_tx_ready || !g_mmio || !frame) return -1;
    if (len < 10u || len > AR9280_TX_BUF_SIZE - 4u) return -1;
    const uint8_t* f = (const uint8_t*)frame;
    ar9280_tx_reap();
    if (g_tx_pending >= AR9280_TX_DESC_COUNT) {
        g_tx_full++;
        if (g_tx_full == 1u || (g_tx_full % 256u) == 0u) {
            klog("ar9280: TX ring full (pending=%u ok=%u fail=%u full=%u)",
                 (unsigned)g_tx_pending, (unsigned)g_tx_ok,
                 (unsigned)g_tx_fail, (unsigned)g_tx_full);
        }
        return -1;
    }
    uint32_t idx = (g_tx_head + g_tx_pending) % AR9280_TX_DESC_COUNT;
    int is_mgmt = (f[0] & 0x0Cu) == 0x00u;
    ar9280_tx_prepare(idx, f, len, rate, is_mgmt);
    uint32_t desc_addr = ar9280_tx_desc_addr(idx);
    g_kapi->dma_sync_for_device(&g_tx_buf_dma);
    if (g_tx_pending == 0u) {
        g_tx_tail = idx;
        g_tx_pending = 1;
        g_kapi->dma_sync_for_device(&g_tx_desc_dma);
        ath_sync();
        ath_w32(AR_QTXDP(AR9280_TX_QID), desc_addr);
    } else {
        ar9280_tx_desc_t* last = ar9280_tx_desc(g_tx_tail);
        last->ds_link = desc_addr;
        g_tx_tail = idx;
        g_tx_pending++;
        g_kapi->dma_sync_for_device(&g_tx_desc_dma);
        ath_sync();
    }
    ath_w32(AR_Q_TXE, 1u << AR9280_TX_QID);
    ath_sync();
    return 0;
}

static void ar9280_poll(pdv_wifi_dev_t* dev) {
    (void)dev;
    if (!g_hw_ready || !g_mmio) return;
    ar9280_tx_reap();
    uint32_t isr = ath_r32(AR_ISR);
    if (isr != 0u) ath_w32(AR_ISR, isr);
    ar9280_rx_process();
}

static int ar9280_init(void) {
    const pdv_pci_device_t* dev = g_kapi->pci_find_by_id(ATH_VENDOR_ID, AR9280_DEVICE_ID);
    if (!dev) {
        klog("ar9280: PCIe AR9280 not found");
        return -1;
    }
    uint64_t bar0 = g_kapi->pci_get_bar_address(dev, 0);
    if (!bar0 || dev->bar[0].is_io || dev->bar[0].resource_conflict) {
        klog("ar9280: BAR0 is not a valid MMIO window");
        return -1;
    }
    g_kapi->pci_enable_memory(dev);
    g_mmio = (volatile uint8_t*)g_kapi->mmio_map_uc(bar0, 0x10000u);
    if (!g_mmio) {
        klog("ar9280: MMIO map failed");
        return -1;
    }
    g_kapi->pci_enable_bus_master(dev);

    g_srev = ath_r32(AR_SREV);
    if (g_srev == 0xFFFFFFFFu) {
        klog("ar9280: PCIe read failed");
        return -1;
    }
    uint32_t mac_ver = (g_srev & 0xFFu) == 0xFFu
                           ? ((g_srev & 0xFFFC0000u) >> 12)
                           : ((g_srev >> 4) & 0x3Fu);
    klog("ar9280: SREV=0x%08x (2.4GHz + 5GHz dual-band)", g_srev);
    if (mac_ver != 0x80u) {
        klog("ar9280: unsupported MAC version 0x%x (expected AR9280 0x80)", mac_ver);
        return -1;
    }

    memset(&g_wdev, 0, sizeof(g_wdev));
    if (ar9280_reset_power_on() != 0) {
        klog("ar9280: RTC power-on reset failed");
        return -1;
    }
    if (ar9280_set_power_awake() != 0) {
        klog("ar9280: RTC did not wake up");
        return -1;
    }
    ar9280_config_pcie();
    ar9280_load_eeprom();

    /* Prefer EEPROM MAC, then STA_ID, then deterministic local MAC. */
    ar9280_read_mac(g_wdev.mac);
    if (!ar9280_mac_valid(g_wdev.mac)) {
        klog("ar9280: no valid MAC address");
        return -1;
    }

    if (ar9280_rx_alloc() != 0) {
        klog("ar9280: RX DMA allocation failed");
        return -1;
    }
    if (ar9280_tx_alloc() != 0) {
        klog("ar9280: TX DMA allocation failed");
        return -1;
    }

    g_wdev.mode = PDV_WIFI_MODE_SOFTMAC;
    g_wdev.channel = 1;
    g_wdev.priv = &g_wdev;
    g_wdev.tx = ar9280_tx;
    g_wdev.set_channel = ar9280_set_channel;
    g_wdev.poll = ar9280_poll;
    g_wdev.caps.bands = PDV_WIFI_BAND_2G | PDV_WIFI_BAND_5G;
    g_wdev.caps.standards = PDV_WIFI_STD_A | PDV_WIFI_STD_B | PDV_WIFI_STD_G |
                            PDV_WIFI_STD_N;
    g_wdev.caps.bandwidths = PDV_WIFI_BW_20 | PDV_WIFI_BW_40;
    g_wdev.caps.ciphers = PDV_WIFI_CIPHER_CCMP128;
    g_wdev.caps.suites = PDV_WIFI_SUITE_OPEN | PDV_WIFI_SUITE_WPA2_PSK |
                         PDV_WIFI_SUITE_WPA2_SHA256;
    g_wdev.caps.max_tx_chains = 2;
    g_wdev.caps.max_rx_chains = 2;
    g_wdev.caps.supports_pmf = 1;
    g_wdev.caps.supports_amsdu = 1;
    memcpy(g_wdev.driver, "ar9280", 7);

    const ar9280_channel_t* ch = ar9280_find_channel(1);
    if (!ch || ar9280_hw_reset_channel(ch) != 0) {
        klog("ar9280: hardware initialization failed");
        return -1;
    }
    g_hw_ready = 1;
    if (g_kapi->wifi_register_device(&g_wdev) != 0) {
        g_hw_ready = 0;
        klog("ar9280: wifi_register_device failed");
        return -1;
    }
    klog("ar9280 up: %02x:%02x:%02x:%02x:%02x:%02x bands=2.4G+5G (ch 1-13, 36-165) 2T2R 40MHz RX=%u",
         g_wdev.mac[0], g_wdev.mac[1], g_wdev.mac[2],
         g_wdev.mac[3], g_wdev.mac[4], g_wdev.mac[5],
         (unsigned)AR9280_RX_DESC_COUNT);
    return 0;
}

int pdv_driver_entry(const pdv_kernel_api_t* kapi) {
    if (!kapi || kapi->ddk_version < PDV_DDK_VERSION_1_0 ||
        !kapi->wifi_register_device || !kapi->wifi_receive)
        return -1;
    g_kapi = kapi;
    return ar9280_init() == 0 ? 0 : 1;
}
