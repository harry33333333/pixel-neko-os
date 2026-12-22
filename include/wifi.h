#ifndef _WIFI_H
#define _WIFI_H

#include <stdint.h>
#include <stddef.h>
#include "neko_abi.h"

/* 802.11 unified abstraction layer (Phase 3). */
#define WIFI_MAX_SSID_LEN 32
#define WIFI_MAX_SCAN 32
#define WIFI_MAX_KNOWN 16

#define WIFI_MODE_SOFTMAC 1
#define WIFI_MODE_FULLMAC 2

#define WIFI_BAND_2G   (1u << 0)
#define WIFI_BAND_5G   (1u << 1)
#define WIFI_BAND_6G   (1u << 2)

#define WIFI_STD_B     (1u << 0)
#define WIFI_STD_G     (1u << 1)
#define WIFI_STD_N     (1u << 2)
#define WIFI_STD_AC    (1u << 3)
#define WIFI_STD_AX    (1u << 4)
#define WIFI_STD_BE    (1u << 5)
/* 802.11a (5 GHz OFDM) is the legacy 5 GHz companion of g; AR9280 dual-band
 * radios advertise A|B|G|N. */
#define WIFI_STD_A     (1u << 6)

#define WIFI_BW_20     (1u << 0)
#define WIFI_BW_40     (1u << 1)
#define WIFI_BW_80     (1u << 2)
#define WIFI_BW_160    (1u << 3)
#define WIFI_BW_320    (1u << 4)

#define WIFI_CIPHER_CCMP128  (1u << 0)
#define WIFI_CIPHER_GCMP128  (1u << 1)
#define WIFI_CIPHER_GCMP256  (1u << 2)
#define WIFI_SUITE_OPEN      (1u << 0)
#define WIFI_SUITE_WPA2_PSK  (1u << 1)
#define WIFI_SUITE_WPA2_SHA256 (1u << 2)
#define WIFI_SUITE_WPA3_SAE  (1u << 3)
#define WIFI_CAP_PMF         (1u << 4)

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
} wifi_caps_t;

typedef struct wifi_dev {
    int         present;
    int         mode;        /* SOFTMAC or FULLMAC */
    int         initialized;
    uint8_t     iface_id;
    uint8_t     mac[6];
    uint16_t    channel;
    int         connected;
    char        ssid[33];
    uint8_t     ssid_len;
    uint8_t     security;
    int32_t     rssi;
    wifi_caps_t caps;
    void*       priv;
    int (*tx)(struct wifi_dev* dev, const void* frame, size_t len, uint8_t rate);
    int (*set_channel)(struct wifi_dev* dev, uint16_t channel);
    void (*poll)(struct wifi_dev* dev);
    int (*hw_scan)(struct wifi_dev* dev);
    int (*hw_connect)(struct wifi_dev* dev, const uint8_t* ssid, uint8_t ssid_len);
    int (*hw_set_key)(struct wifi_dev* dev, const uint8_t* key, size_t key_len);
    /* Optional descriptive name used for netif->driver ("rtl8187l", ...). */
    char        driver[16];
} wifi_dev_t;

typedef struct {
    char     ssid[33];
    uint8_t  ssid_len;
    uint8_t  security;
    int32_t  rssi;
    uint32_t channel;
    uint8_t  bssid[6];
} wifi_scan_result_t;

typedef struct {
    int      present;
    int      enabled;
    int      scanning;
    int      scan_count;
    int      connected;
    char     ssid[33];
    uint8_t  security;
    int32_t  rssi;
    uint16_t channel;
    uint8_t  mac[6];
    int      connecting;
    int      last_error;
    uint16_t status;
    /* v26A453e: appended kernel-internal fields (not a userspace ABI). */
    int      online;      /* ICMP echo probe to the gateway succeeded */
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
} wifi_status_t;

void wifi_init(void);
int  wifi_add_device(wifi_dev_t* dev);
void wifi_remove_device(wifi_dev_t* dev);
void wifi_poll_all(void);
int  wifi_is_present(void);
int  wifi_get_enabled(void);
void wifi_set_enabled(int enabled);
int  wifi_scan_start(void);
int  wifi_scan_status(void);
int  wifi_scan_count(void);
int  wifi_scan_get(int index, char ssid[33], uint8_t* security,
                   int32_t* rssi, uint32_t* channel);
int  wifi_connect(const char* ssid, const char* password, uint8_t security,
                  int remember, int auto_connect);
int  wifi_disconnect(void);
int  wifi_get_status(wifi_status_t* out);
/* Same as wifi_get_status(), but the caller must already hold g_net_lock.
 * Callers that already hold g_net_lock must use this variant; calling
 * wifi_get_status() while holding the lock self-deadlocks the ticket
 * spinlock (net_get_info()'s snapshot path runs under that lock). */
int  wifi_get_status_locked(wifi_status_t* out);
void wifi_connectivity_tick_all(uint64_t now);
void wifi_ping_reply(uint32_t src, uint64_t token);
void wifi_forget(const char* ssid);
int  wifi_derive_pmk(const char* password, const uint8_t* ssid, uint8_t ssid_len,
                     uint8_t pmk[32]);
int  wifi_rsn_pmk_hex(const char* ssid, const char* password, char out_hex[65]);

int  ieee80211_8023_to_80211(wifi_dev_t* dev, const uint8_t* eth, size_t len,
                             uint8_t* out, size_t cap);
int  ieee80211_80211_to_8023(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                             uint8_t* out, size_t cap);
void ieee80211_rx(wifi_dev_t* dev, const uint8_t* frame, size_t len, int8_t rssi);
void ieee80211_tx_ack(wifi_dev_t* dev, uint16_t seq, int ok);
void mlme_scan_start(wifi_dev_t* dev);
void mlme_handle_frame(wifi_dev_t* dev, const uint8_t* frame, size_t len, int8_t rssi);
void mlme_tick(wifi_dev_t* dev, uint64_t now);
int  mlme_connect(wifi_dev_t* dev, const uint8_t* ssid, uint8_t ssid_len,
                  uint8_t security);
void mlme_disconnect(wifi_dev_t* dev);
void rsn_install_keys(wifi_dev_t* dev);
int  rsn_4way_start(wifi_dev_t* dev, const char* password, const uint8_t* ssid,
                    uint8_t ssid_len);
int  rsn_rx_eapol(wifi_dev_t* dev, const uint8_t* frame, size_t len);
int  rsn_tx_data(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                 uint8_t* out, size_t cap);
int  rsn_rx_data(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                 uint8_t* out, size_t cap);
int  rsn_ccmp_encrypt(const uint8_t key[16], const uint8_t* aad, size_t aad_len,
                      const uint8_t* data, size_t data_len, uint64_t pn,
                      uint8_t* out, size_t cap);

/* Optional notification used by FullMAC drivers when a firmware scan ends. */
void ieee80211_scan_complete(wifi_dev_t* dev);

#endif
