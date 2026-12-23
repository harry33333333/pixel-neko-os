#ifndef _WIFI_INTERNAL_H
#define _WIFI_INTERNAL_H

/*
 * Internal definitions shared by the 802.11 core, MLME and RSN modules.
 * Everything in this file is independent from any driver private data.
 */

#include <stdint.h>
#include <stddef.h>
#include "wifi.h"
#include "net.h"
#include "net_internal.h"
#include "string.h"

#define WIFI_MAX_DEVICES    4
#define WIFI_ETH_HDR_LEN    14
#define WIFI_ETH_TYPE_EAPOL 0x888E
#define WIFI_LLC_SNAP_LEN   8

/* 802.11 frame control (frame control is little endian). */
#define WIFI_FC0_PROTO_MASK 0x03
#define WIFI_FC0_TYPE_MASK  0x0C
#define WIFI_FC0_TYPE_MGMT  0x00
#define WIFI_FC0_TYPE_CTRL  0x04
#define WIFI_FC0_TYPE_DATA  0x08
#define WIFI_FC0_SUBTYPE_MASK 0xF0
#define WIFI_FC0_SUBTYPE_SHIFT 4
#define WIFI_FC0_QOS_MASK   0x80

#define WIFI_FC1_TO_DS      0x01
#define WIFI_FC1_FROM_DS    0x02
#define WIFI_FC1_MORE_FRAG  0x04
#define WIFI_FC1_RETRY      0x08
#define WIFI_FC1_PWR_MGMT   0x10
#define WIFI_FC1_MORE_DATA  0x20
#define WIFI_FC1_PROTECTED  0x40
#define WIFI_FC1_ORDER      0x80

/* Management subtypes. */
#define WIFI_ST_ASSOC_REQ     0x00
#define WIFI_ST_ASSOC_RESP    0x01
#define WIFI_ST_REASSOC_REQ   0x02
#define WIFI_ST_REASSOC_RESP  0x03
#define WIFI_ST_PROBE_REQ     0x04
#define WIFI_ST_PROBE_RESP    0x05
#define WIFI_ST_BEACON        0x08
#define WIFI_ST_DISASSOC      0x0A
#define WIFI_ST_AUTH          0x0B
#define WIFI_ST_DEAUTH        0x0C
#define WIFI_ST_ACTION        0x0D

/* Data subtypes. */
#define WIFI_ST_DATA          0x00
#define WIFI_ST_DATA_CF_ACK   0x01
#define WIFI_ST_QOS_DATA      0x08
#define WIFI_ST_QOS_NULL      0x0C
#define WIFI_ST_NULL          0x04

/* Information element IDs. */
#define WIFI_IE_SSID          0
#define WIFI_IE_RATES         1
#define WIFI_IE_DS_PARAM      3
#define WIFI_IE_TIM           5
#define WIFI_IE_ERP           42
#define WIFI_IE_HT_CAP        45
#define WIFI_IE_RSN           48
#define WIFI_IE_EXT_RATES     50
#define WIFI_IE_HT_OPER       61
#define WIFI_IE_EXT_CAP       127
#define WIFI_IE_VHT_CAP       191
#define WIFI_IE_VHT_OPER      192
#define WIFI_IE_VENDOR        221
#define WIFI_IE_RSNXE         244
#define WIFI_IE_EXT           255

/* Extended element IDs (element 255). */
#define WIFI_EXT_HE_CAP       35
#define WIFI_EXT_HE_OPER      36
#define WIFI_EXT_EHT_OPER     106
#define WIFI_EXT_EHT_CAP      108

/* Capability information bits. */
#define WIFI_CAP_ESS          0x0001
#define WIFI_CAP_IBSS         0x0002
#define WIFI_CAP_PRIVACY      0x0010
#define WIFI_CAP_SHORT_PREAMBLE 0x0020
#define WIFI_CAP_QOS          0x0200
#define WIFI_CAP_SHORT_SLOT   0x0400

/* Status / reason codes (selected). */
#define WIFI_STATUS_SUCCESS       0
#define WIFI_STATUS_UNSPECIFIED   1
#define WIFI_STATUS_AUTH_REJECT   6
#define WIFI_STATUS_ASSOC_REJECT  17

/* cipher suite selector types (OUI 00-0F-AC). */
#define WIFI_CIPHER_TYPE_WEP40  1
#define WIFI_CIPHER_TYPE_TKIP   2
#define WIFI_CIPHER_TYPE_CCMP   4
#define WIFI_CIPHER_TYPE_WEP104 5
#define WIFI_CIPHER_TYPE_GCMP128 8
#define WIFI_CIPHER_TYPE_GCMP256 9

/* AKM suite selector types. */
#define WIFI_AKM_8021X        1
#define WIFI_AKM_PSK          2
#define WIFI_AKM_FT_8021X     3
#define WIFI_AKM_FT_PSK       4
#define WIFI_AKM_8021X_SHA256 5
#define WIFI_AKM_PSK_SHA256   6
#define WIFI_AKM_SAE          8
#define WIFI_AKM_FT_SAE       9

/* RSN capabilities bits. */
#define WIFI_RSN_CAP_PREAUTH      0x0001
#define WIFI_RSN_CAP_NO_PAIRWISE  0x0002
#define WIFI_RSN_CAP_MFP_REQUIRED 0x0040
#define WIFI_RSN_CAP_MFP_CAPABLE  0x0080

/* EAPOL-Key key information bits. */
#define WIFI_KEY_INFO_VERSION_MASK 0x0007
#define WIFI_KEY_INFO_KEY_TYPE     0x0008
#define WIFI_KEY_INFO_INSTALL      0x0040
#define WIFI_KEY_INFO_ACK          0x0080
#define WIFI_KEY_INFO_MIC          0x0100
#define WIFI_KEY_INFO_SECURE       0x0200
#define WIFI_KEY_INFO_ERROR        0x0400
#define WIFI_KEY_INFO_REQUEST      0x0800
#define WIFI_KEY_INFO_ENC_KEY_DATA 0x1000
#define WIFI_KEY_INFO_SMK          0x2000

/* Scan purposes. */
#define WIFI_SCAN_PURPOSE_USER    0
#define WIFI_SCAN_PURPOSE_CONNECT 1
#define WIFI_SCAN_PURPOSE_AUTO    2

/* Small endian helpers. */
static inline uint16_t wifi_le16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint16_t wifi_be16(const uint8_t* p) {
    return ((uint16_t)p[0] << 8) | p[1];
}
static inline uint32_t wifi_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wifi_put_le16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static inline void wifi_put_be16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}

/* Length of an 802.11 MAC header (without FCS). */
static inline size_t ieee80211_hdr_len(const uint8_t* frame) {
    uint8_t fc0 = frame[0];
    uint8_t fc1 = frame[1];
    size_t len = 24;
    if ((fc0 & WIFI_FC0_TYPE_MASK) == WIFI_FC0_TYPE_DATA) {
        if ((fc1 & (WIFI_FC1_TO_DS | WIFI_FC1_FROM_DS)) ==
            (WIFI_FC1_TO_DS | WIFI_FC1_FROM_DS)) {
            len += 6;
        }
        if (fc0 & WIFI_FC0_QOS_MASK) {
            len += 2;
            if (fc1 & WIFI_FC1_ORDER) len += 4;
        }
    }
    return len;
}

/* A single BSS/scan entry. */
typedef struct {
    char     ssid[33];
    uint8_t  ssid_len;
    uint8_t  bssid[6];
    uint8_t  channel;
    uint16_t freq;
    uint16_t cap_info;
    int32_t  rssi;
    uint8_t  security;      /* NEKO_WIFI_SEC_* */
    uint8_t  privacy;
    uint8_t  unsupported;   /* e.g. TKIP-only, WPA1-only, 802.1X-only */
    uint8_t  rsn_present;
    uint8_t  wpa1_present;
    uint8_t  akm;           /* selected AKM (2 or 6) */
    uint8_t  pairwise;      /* selected pairwise cipher (4 = CCMP) */
    uint8_t  group;         /* group cipher (4 = CCMP) */
    uint8_t  pmf_required;
    uint8_t  pmf_capable;
    uint8_t  standards;
    uint32_t bandwidths;
    uint8_t  ht_cap;
    uint8_t  vht_cap;
    uint8_t  he_cap;
    uint8_t  eht_cap;
    uint8_t  rates[16];
    uint8_t  rate_count;
    uint8_t  has_ccmp;
    uint8_t  has_psk;
    uint8_t  has_psk256;
    uint8_t  has_sae;
    uint8_t  reserved[2];
    uint64_t last_seen_ns;
} wifi_bss_t;

/* RSN handshake state (WPA2-PSK and the reserved WPA3 hooks). */
typedef enum {
    RSN_STATE_IDLE = 0,
    RSN_STATE_WAIT_M1,
    RSN_STATE_WAIT_M3,
    RSN_STATE_DONE
} rsn_phase_t;

typedef struct {
    rsn_phase_t state;
    int      active;
    int      sha256;          /* AKM 6: SHA-256 PRF + AES-CMAC MIC */
    uint8_t  akm;
    uint8_t  security;
    uint8_t  pmk[32];
    int      has_pmk;
    uint8_t  snonce[32];
    uint8_t  anonce[32];
    uint8_t  ptk[48];
    uint8_t  kck[16];
    uint8_t  kek[16];
    uint8_t  tk[16];
    uint8_t  gtk[32];
    int      gtk_len;
    int      gtk_key_id;
    uint8_t  replay_ctr[8];
    uint8_t  last_m1_replay[8];
    uint64_t tx_pn;
    uint64_t rx_pn[4];
    uint64_t rx_gtk_pn[4];
    int      keys_installed;
    int      gtk_miss_logged;
    uint32_t rx_decrypt_errors;
    int      key_id;
    int      key_version;
    uint64_t deadline_ns;
    int      m1_count;
    int      m2_count;
    int      m3_count;
    int      m4_count;
    int      handshake_failures;
    char     passphrase[65];
    uint8_t  ssid[33];
    uint8_t  ssid_len;
    uint8_t  bssid[6];
    uint8_t  sta[6];
    uint8_t  rsn_ie[64];
    uint8_t  rsn_ie_len;
    /* 802.11w PMF flags.  pmf_active is the MFP-capable bit advertised in
     * assoc/M2 RSN IEs for a PMF-required WPA2-PSK AP; BIP/SA Query are not
     * implemented yet. */
    uint8_t  pmf_capable;
    uint8_t  pmf_required;
    uint8_t  pmf_active;
    /* WPA3-SAE (Dragonfly) reservation. */
    uint8_t  sae_reserved[16];
    int      sae_pending;
} rsn_state_t;

typedef enum {
    MLME_IDLE = 0,
    MLME_AUTH_WAIT,
    MLME_ASSOC_WAIT,
    MLME_WAIT_M1,
    MLME_CONNECTED,
    MLME_RECONNECT_WAIT
} mlme_phase_t;

typedef struct {
    mlme_phase_t phase;
    uint8_t  bssid[6];
    char     ssid[33];
    uint8_t  ssid_len;
    uint8_t  security;
    uint8_t  mfp_advertise;
    uint16_t channel;
    uint16_t cap_info;
    uint16_t assoc_id;
    uint8_t  bss_index;
    int      have_bss;
    uint32_t mgmt_seq;
    uint16_t last_status;
    int      auth_tries;
    int      assoc_tries;
    int      auth_sent;
    uint64_t phase_start_ns;
    uint64_t phase_deadline_ns;
    uint64_t last_beacon_ns;
    uint64_t last_probe_ns;
    uint64_t last_rx_ns;
    /* Scanning sub-state (conflict free with the connection FSM). */
    int      scan_active;
    int      scan_hw;
    int      scan_purpose;
    uint8_t  scan_channels[64];
    int      scan_channel_count;
    int      scan_channel_index;
    int      scan_probe_sent;
    uint16_t scan_channel;
    uint64_t scan_phase_start_ns;
    uint64_t scan_deadline_ns;
    uint64_t scan_start_ns;
    uint16_t home_channel;
    /* Connection maintenance / auto reconnect. */
    int      want_connect;
    int      target_incompat_failures;
    int      reconnect_attempts;
    uint32_t backoff_ms;
    uint64_t reconnect_at_ns;
    uint64_t auto_scan_at_ns;
    uint32_t auto_attempts;
    int8_t   last_rssi;
    uint8_t  rates[16];
    uint8_t  rate_count;
    uint32_t mgmt_tx, mgmt_tx_fail;
    uint32_t data_tx, data_tx_fail;
    uint32_t txts_ok, txts_fail;
    uint32_t beacon_seen, beacon_lost;
    uint32_t auth_ok, assoc_ok;
    uint32_t rx_mgmt, rx_data, rx_drop;
    uint32_t tx_mgmt_probe, tx_mgmt_auth, tx_mgmt_assoc;
} mlme_state_t;

typedef struct {
    int         used;
    wifi_dev_t* dev;
    netif_t     nif;
    int         netif_registered;
    int         enabled;
    wifi_bss_t  bss[WIFI_MAX_SCAN];
    int         bss_count;
    int         scanning;
    int         connecting;
    int         last_error;
    uint16_t    last_status;
    char        target_ssid[33];
    uint8_t     target_ssid_len;
    uint8_t     target_security;
    int         target_valid;
    int         suppress_auto;
    uint64_t    registered_ns;
    uint64_t    last_scan_ns;
    uint64_t    connected_ns;
    int         last_connect_auto;
    /* v26A453e: link verification (ICMP echo) state. */
    int         online;
    int         online_probe;
    uint32_t    online_target;
    uint32_t    online_attempts;
    uint32_t    online_successes;
    uint32_t    online_failures;
    uint32_t    online_target_idx;
    uint64_t    online_probe_ns;
    uint64_t    online_next_ns;
    uint64_t    online_token;
    mlme_state_t mlme;
    rsn_state_t rsn;
} wifi_state_t;

/* ---- ieee80211_core.c ---- */
wifi_state_t* wifi_state_for_dev(wifi_dev_t* dev);
wifi_state_t* wifi_state_at(int index);
wifi_state_t* wifi_state_active(void);
int  wifi_state_count(void);
uint16_t wifi_seq_next(wifi_state_t* st);
int  wifi_tx_mgmt_frame(wifi_dev_t* dev, const uint8_t* frame, size_t len, uint8_t rate);
int  wifi_tx_data_frame(wifi_dev_t* dev, const uint8_t* dst,
                        const uint8_t* payload, size_t len, uint16_t ethertype,
                        int encrypt, uint8_t rate);
void wifi_link_up_changed(wifi_state_t* st, int up);
int  wifi_bss_is_compatible(const wifi_bss_t* bss, uint8_t security);
int  wifi_core_connect_pmk(wifi_state_t* st, const char* ssid, uint8_t security,
                           const uint8_t* pmk, int has_pmk, int is_auto);

/* ---- mlme.c ---- */
void mlme_scan_start_purpose(wifi_dev_t* dev, int purpose);
void mlme_scan_cancel(wifi_dev_t* dev);
wifi_bss_t* mlme_find_bss(wifi_state_t* st, const uint8_t* ssid, uint8_t ssid_len);
wifi_bss_t* mlme_find_compatible_bss(wifi_state_t* st, const uint8_t* ssid,
                                     uint8_t ssid_len, uint8_t security);
void mlme_begin_connect(wifi_dev_t* dev, wifi_bss_t* bss);
void mlme_fail_connection(wifi_dev_t* dev, int error);
void mlme_connection_lost(wifi_dev_t* dev);
int  rsn_build_ie(uint8_t security, uint8_t* out, size_t cap);
int  rsn_build_ie_ex(uint8_t security, uint16_t caps, uint8_t* out, size_t cap);

/* ---- rsn.c ---- */
void rsn_4way_start_pmk(wifi_dev_t* dev, const uint8_t pmk[32],
                        const uint8_t* ssid, uint8_t ssid_len);
void rsn_handshake_begin(wifi_dev_t* dev);
void rsn_reset(wifi_dev_t* dev);
void rsn_tick(wifi_dev_t* dev, uint64_t now);
int  rsn_pmk_from_hex(const char* hex, uint8_t pmk[32]);
int  rsn_ccmp_decrypt(const uint8_t key[16], const uint8_t* aad, size_t aad_len,
                      const uint8_t* data, size_t data_len, uint64_t pn,
                      uint8_t* out, size_t cap, size_t* out_len);

#endif /* _WIFI_INTERNAL_H */
