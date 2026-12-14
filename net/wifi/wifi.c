/* Temporary Wi-Fi abstraction stub; replaced by the full 802.11 layer. */
#include "wifi.h"
#include "net.h"
#include "string.h"

void wifi_init(void) {}
int wifi_add_device(wifi_dev_t* dev) { (void)dev; return -1; }
void wifi_remove_device(wifi_dev_t* dev) { (void)dev; }
void wifi_poll_all(void) {}
int wifi_is_present(void) { return 0; }
int wifi_get_enabled(void) { return 1; }
void wifi_set_enabled(int enabled) { (void)enabled; }
int wifi_scan_start(void) { return -NEKO_ENOENT; }
int wifi_scan_status(void) { return 0; }
int wifi_scan_count(void) { return 0; }
int wifi_scan_get(int index, char ssid[33], uint8_t* security,
                  int32_t* rssi, uint32_t* channel) {
    (void)index; (void)ssid; (void)security; (void)rssi; (void)channel;
    return -NEKO_ENOENT;
}
int wifi_connect(const char* ssid, const char* password, uint8_t security,
                 int remember, int auto_connect) {
    (void)ssid; (void)password; (void)security; (void)remember; (void)auto_connect;
    return -NEKO_ENOENT;
}
int wifi_disconnect(void) { return 0; }
int wifi_get_status(wifi_status_t* out) {
    if (out) memset(out, 0, sizeof(*out));
    return 0;
}
void wifi_forget(const char* ssid) { (void)ssid; }
int wifi_derive_pmk(const char* password, const uint8_t* ssid, uint8_t ssid_len,
                    uint8_t pmk[32]) {
    (void)password; (void)ssid; (void)ssid_len; (void)pmk;
    return -NEKO_ENOENT;
}
int wifi_rsn_pmk_hex(const char* ssid, const char* password, char out_hex[65]) {
    (void)ssid; (void)password; (void)out_hex;
    return -NEKO_ENOENT;
}
void ieee80211_rx(wifi_dev_t* dev, const uint8_t* frame, size_t len, int8_t rssi) {
    (void)dev; (void)frame; (void)len; (void)rssi;
}
