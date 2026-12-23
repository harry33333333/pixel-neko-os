/*
 * 802.11 core: device registry, netif glue, frame conversion and RX/TX
 * dispatch for SoftMAC and FullMAC Wi-Fi devices.
 */
#include "wifi_internal.h"
#include "cpu.h"
#include "log.h"
#include "string.h"
#include "random.h"

static wifi_state_t g_wifi_states[WIFI_MAX_DEVICES];
static int g_wifi_initialized = 0;
static int g_wifi_enabled = 1;

static const uint8_t wifi_bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
static const uint8_t wifi_llc_snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00 };

static int wifi_mac_valid(const uint8_t mac[6]) {
    int nonzero = 0;
    for (int i = 0; i < 6; i++) {
        if (mac[i]) nonzero = 1;
    }
    if (!nonzero) return 0;
    if (mac[0] & 0x01) return 0; /* multicast */
    return 1;
}

void wifi_init(void) {
    if (g_wifi_initialized) return;
    memset(g_wifi_states, 0, sizeof(g_wifi_states));
    g_wifi_enabled = 1;
    g_wifi_initialized = 1;
    log_printf("[WIFI] 802.11 core initialized (SoftMAC/FullMAC, WPA2-PSK/CCMP)\n");
}

static void wifi_ensure_init(void) {
    if (!g_wifi_initialized) wifi_init();
}

wifi_state_t* wifi_state_for_dev(wifi_dev_t* dev) {
    if (!dev) return NULL;
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        if (g_wifi_states[i].used && g_wifi_states[i].dev == dev) {
            return &g_wifi_states[i];
        }
    }
    return NULL;
}

wifi_state_t* wifi_state_at(int index) {
    if (index < 0 || index >= WIFI_MAX_DEVICES) return NULL;
    if (!g_wifi_states[index].used) return NULL;
    return &g_wifi_states[index];
}

wifi_state_t* wifi_state_active(void) {
    wifi_state_t* fallback = NULL;
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        wifi_state_t* st = &g_wifi_states[i];
        if (!st->used || !st->dev || !st->dev->present) continue;
        if (st->dev->connected) return st;
        if (!fallback) fallback = st;
    }
    return fallback;
}

int wifi_state_count(void) {
    int n = 0;
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        if (g_wifi_states[i].used && g_wifi_states[i].dev &&
            g_wifi_states[i].dev->present) n++;
    }
    return n;
}

uint16_t wifi_seq_next(wifi_state_t* st) {
    if (!st) return 0;
    uint16_t seq = (uint16_t)(st->mlme.mgmt_seq++ & 0x0FFF);
    return seq;
}

static uint8_t wifi_choose_rate(wifi_state_t* st) {
    if (!st) return 22;
    uint8_t best_basic = 0;
    uint8_t best_low = 0;
    for (int i = 0; i < st->mlme.rate_count; i++) {
        uint8_t raw = st->mlme.rates[i];
        uint8_t r = raw & 0x7f;
        if (r < 2) continue;
        if ((raw & 0x80) && r <= 24 && r > best_basic) best_basic = r;
        if (r <= 12 && r > best_low) best_low = r;
    }
    /* There is no per-link rate-control loop yet.  Jumping straight to the
     * highest advertised rate (54 Mbps on this AP) makes DHCP/ARP depend on
     * the most fragile rate; start from the highest basic rate instead and
     * leave higher rates to the hardware retry series / future rate control. */
    if (best_basic) return best_basic;
    if (best_low) return best_low;
    return 22;
}

/* ------------------------------------------------------------------ */
/* TX helpers                                                         */
/* ------------------------------------------------------------------ */
int wifi_tx_mgmt_frame(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                       uint8_t rate) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev || !dev->tx || !frame || len < 24) return -NEKO_EINVAL;
    if (len > 512) return -NEKO_EINVAL;
    uint8_t buf[512];
    memcpy(buf, frame, len);
    uint16_t seq = wifi_seq_next(st);
    buf[22] = (uint8_t)(seq << 4);
    buf[23] = (uint8_t)(seq >> 4);
    int rc = dev->tx(dev, buf, len, rate);
    st->mlme.mgmt_tx++;
    if (rc != 0) {
        st->mlme.mgmt_tx_fail++;
        return rc < 0 ? rc : -NEKO_EPIPE;
    }
    return 0;
}

int wifi_tx_data_frame(wifi_dev_t* dev, const uint8_t* dst,
                       const uint8_t* payload, size_t len, uint16_t ethertype,
                       int encrypt, uint8_t rate) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev || !dev->tx || !dst || !payload) return -NEKO_EINVAL;
    if (len + 24 + 8 + 24 > 2400) return -NEKO_ENOSPC;
    uint8_t frame[2400];
    uint8_t* p = frame;
    p[0] = WIFI_FC0_TYPE_DATA;
    p[1] = WIFI_FC1_TO_DS;
    p[2] = 0; p[3] = 0;
    memcpy(p + 4, st->mlme.have_bss ? st->mlme.bssid : wifi_bcast, 6);
    memcpy(p + 10, dev->mac, 6);
    memcpy(p + 16, dst, 6);
    uint16_t seq = wifi_seq_next(st);
    p[22] = (uint8_t)(seq << 4);
    p[23] = (uint8_t)(seq >> 4);
    memcpy(p + 24, wifi_llc_snap, 6);
    p[30] = (uint8_t)(ethertype >> 8);
    p[31] = (uint8_t)ethertype;
    memcpy(p + 32, payload, len);
    size_t total = 32 + len;
    int rc;
    if (encrypt) {
        uint8_t enc[2500];
        int n = rsn_tx_data(dev, frame, total, enc, sizeof(enc));
        if (n < 0) return n;
        rc = dev->tx(dev, enc, (size_t)n, rate);
    } else {
        rc = dev->tx(dev, frame, total, rate);
    }
    st->mlme.data_tx++;
    if (rc != 0) {
        st->mlme.data_tx_fail++;
        return rc < 0 ? rc : -NEKO_EPIPE;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 802.3 <-> 802.11 conversion                                        */
/* ------------------------------------------------------------------ */
int ieee80211_8023_to_80211(wifi_dev_t* dev, const uint8_t* eth, size_t len,
                            uint8_t* out, size_t cap) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !eth || !out || len < WIFI_ETH_HDR_LEN) return -NEKO_EINVAL;
    size_t plen = len - WIFI_ETH_HDR_LEN;
    if (plen > 2304) return -NEKO_ENOSPC;
    size_t total = 24 + 8 + plen;
    if (total > cap) return -NEKO_ENOSPC;
    uint8_t* p = out;
    p[0] = WIFI_FC0_TYPE_DATA;
    p[1] = WIFI_FC1_TO_DS;
    p[2] = 0; p[3] = 0;
    memcpy(p + 4, st->mlme.have_bss ? st->mlme.bssid : wifi_bcast, 6);
    memcpy(p + 10, dev->mac, 6);
    memcpy(p + 16, eth, 6);
    uint16_t seq = wifi_seq_next(st);
    p[22] = (uint8_t)(seq << 4);
    p[23] = (uint8_t)(seq >> 4);
    memcpy(p + 24, wifi_llc_snap, 6);
    p[30] = eth[12];
    p[31] = eth[13];
    memcpy(p + 32, eth + 14, plen);
    return (int)total;
}

int ieee80211_80211_to_8023(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                            uint8_t* out, size_t cap) {
    (void)dev;
    if (!frame || !out || len < 24) return -NEKO_EINVAL;
    if ((frame[0] & WIFI_FC0_TYPE_MASK) != WIFI_FC0_TYPE_DATA) return -NEKO_EINVAL;
    uint8_t fc0 = frame[0], fc1 = frame[1];
    size_t hdr_len = ieee80211_hdr_len(frame);
    if (hdr_len + 8 > len) return -NEKO_EINVAL;
    const uint8_t* llc = frame + hdr_len;
    static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
    if (memcmp(llc, snap, 6) != 0) return -NEKO_EINVAL;
    uint16_t ethertype = wifi_be16(llc + 6);
    size_t plen = len - hdr_len - 8;
    if (plen > NET_MAX_FRAME - WIFI_ETH_HDR_LEN) return -NEKO_ENOSPC;
    if (WIFI_ETH_HDR_LEN + plen > cap) return -NEKO_ENOSPC;
    int tods = (fc1 & WIFI_FC1_TO_DS) != 0;
    int fromds = (fc1 & WIFI_FC1_FROM_DS) != 0;
    const uint8_t* dst;
    const uint8_t* src;
    if (tods && fromds) {
        if (hdr_len < 30) return -NEKO_EINVAL;
        dst = frame + 16; /* addr3 = DA */
        src = frame + 24; /* addr4 = SA */
    } else if (fromds) {
        dst = frame + 4;  /* addr1 = DA */
        src = frame + 16; /* addr3 = SA */
    } else if (tods) {
        dst = frame + 16; /* addr3 = DA */
        src = frame + 10; /* addr2 = SA */
    } else {
        dst = frame + 4;
        src = frame + 10;
    }
    uint8_t* o = out;
    memcpy(o, dst, 6);
    memcpy(o + 6, src, 6);
    o[12] = (uint8_t)(ethertype >> 8);
    o[13] = (uint8_t)ethertype;
    memcpy(o + 14, llc + 8, plen);
    (void)fc0;
    return (int)(WIFI_ETH_HDR_LEN + plen);
}

/* ------------------------------------------------------------------ */
/* RX path                                                            */
/* ------------------------------------------------------------------ */
void ieee80211_rx(wifi_dev_t* dev, const uint8_t* frame, size_t len, int8_t rssi) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev || !frame || len < 10) return;
    if (!st->nif.link_up && !dev->connected && !st->mlme.scan_active &&
        st->mlme.phase == MLME_IDLE && !st->scanning) {
        /* Still allow beacons to populate the scan cache while idle. */
    }
    uint8_t fc0 = frame[0], fc1 = frame[1];
    uint8_t type = (uint8_t)(fc0 & WIFI_FC0_TYPE_MASK);
    if (type == WIFI_FC0_TYPE_MGMT) {
        st->mlme.rx_mgmt++;
        mlme_handle_frame(dev, frame, len, rssi);
        return;
    }
    if (type != WIFI_FC0_TYPE_DATA) return;
    if (len < 24) { st->mlme.rx_drop++; return; }
    /* Address filter: frames to us, broadcast or multicast. */
    if (memcmp(frame + 4, dev->mac, 6) != 0 && !(frame[4] & 0x01)) {
        st->mlme.rx_drop++;
        return;
    }
    /* AP-to-STA data frames carry the BSSID in addr2.  Multicast from other
     * BSSes on the same channel is received in promiscuous mode, but it is
     * encrypted with that BSS's GTK and can never be decrypted with ours. */
    if ((fc1 & WIFI_FC1_FROM_DS) && st->mlme.have_bss &&
        memcmp(frame + 10, st->mlme.bssid, 6) != 0) {
        st->mlme.rx_drop++;
        return;
    }
    size_t hdr_len = ieee80211_hdr_len(frame);
    if (hdr_len > len) { st->mlme.rx_drop++; return; }
    uint8_t work_buf[2400];
    const uint8_t* work = frame;
    size_t work_len = len;
    uint8_t subtype = (uint8_t)((fc0 & WIFI_FC0_SUBTYPE_MASK) >> WIFI_FC0_SUBTYPE_SHIFT);
    if (subtype >= 0x04 && subtype <= 0x07) return; /* null data */
    st->mlme.last_rssi = rssi;
    if (fc1 & WIFI_FC1_PROTECTED) {
        int n = rsn_rx_data(dev, frame, len, work_buf, sizeof(work_buf));
        if (n < 0) {
            st->mlme.rx_drop++;
            return;
        }
        work = work_buf;
        work_len = (size_t)n;
        hdr_len = ieee80211_hdr_len(work);
        if (hdr_len > work_len) return;
    }
    if (work_len <= hdr_len + 8) return;
    const uint8_t* llc = work + hdr_len;
    static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
    if (memcmp(llc, snap, 6) != 0) { st->mlme.rx_drop++; return; }
    uint16_t ethertype = wifi_be16(llc + 6);
    if (ethertype == WIFI_ETH_TYPE_EAPOL) {
        (void)rsn_rx_eapol(dev, work, work_len);
        return;
    }
    uint8_t eth[NET_MAX_FRAME];
    int n = ieee80211_80211_to_8023(dev, work, work_len, eth, sizeof(eth));
    if (n <= 0) { st->mlme.rx_drop++; return; }
    st->mlme.rx_data++;
    if (st->netif_registered && st->nif.link_up) {
        net_receive(&st->nif, eth, (size_t)n);
    }
}

void ieee80211_tx_ack(wifi_dev_t* dev, uint16_t seq, int ok) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    (void)seq;
    if (!st) return;
    if (ok) st->mlme.txts_ok++;
    else st->mlme.txts_fail++;
}

/* ------------------------------------------------------------------ */
/* netif callbacks                                                    */
/* ------------------------------------------------------------------ */
static int wifi_netif_send(netif_t* nif, const void* data, size_t len) {
    if (!nif || !data || len < WIFI_ETH_HDR_LEN) return -1;
    wifi_state_t* st = (wifi_state_t*)nif->priv;
    if (!st || !st->used || !st->dev || !st->dev->present) return -1;
    wifi_dev_t* dev = st->dev;
    if (!dev->connected) return -1;
    const uint8_t* eth = (const uint8_t*)data;
    uint16_t ethertype = wifi_be16(eth + 12);
    if (ethertype == WIFI_ETH_TYPE_EAPOL) return -1;
    int rc = wifi_tx_data_frame(dev, eth, eth + WIFI_ETH_HDR_LEN,
                                len - WIFI_ETH_HDR_LEN, ethertype, 1,
                                wifi_choose_rate(st));
    return rc == 0 ? 0 : -1;
}

static void wifi_netif_poll(netif_t* nif) {
    if (!nif) return;
    wifi_state_t* st = (wifi_state_t*)nif->priv;
    if (!st || !st->used || !st->dev || !st->dev->present) return;
    if (!g_wifi_enabled) return;
    wifi_dev_t* dev = st->dev;
    if (dev->poll) dev->poll(dev);
    mlme_tick(dev, cpu_monotonic_ns());
}

/* ------------------------------------------------------------------ */
/* Link / DHCP glue (called with g_net_lock held)                     */
/* ------------------------------------------------------------------ */
void wifi_link_up_changed(wifi_state_t* st, int up) {
    if (!st) return;
    netif_t* nif = &st->nif;
    st->online = 0;
    st->online_probe = 0;
    st->online_next_ns = 0;
    if (!st->netif_registered) return;
    if (up) {
        nif->link_up = 1;
        nif->flags |= NEKO_NET_IFACE_UP;
        if (nif->mode == 1 && nif->ip) {
            nif->flags |= NEKO_NET_IFACE_RUNNING;
        } else {
            net_dhcp_start(nif, 1);
        }
    } else {
        nif->link_up = 0;
        nif->flags &= ~(NEKO_NET_IFACE_RUNNING | NEKO_NET_IFACE_DHCP);
        nif->flags |= NEKO_NET_IFACE_UP;
        net_dhcp_stop(nif);
        if (nif->mode != 1) {
            nif->ip = 0;
            nif->netmask = 0;
            nif->gateway = 0;
        }
    }
    net_refresh_default_locked();
}

int wifi_bss_is_compatible(const wifi_bss_t* bss, uint8_t security) {
    if (!bss) return 0;
    if (bss->unsupported) return 0;
    if (security == NEKO_WIFI_SEC_OPEN) {
        return !bss->privacy && !bss->rsn_present && !bss->wpa1_present;
    }
    if (!bss->has_ccmp) return 0;
    if (security == NEKO_WIFI_SEC_WPA2_PSK) {
        return bss->has_psk || bss->has_psk256;
    }
    if (security == NEKO_WIFI_SEC_WPA2_SHA256) {
        return bss->has_psk256;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Device registry                                                    */
/* ------------------------------------------------------------------ */
int wifi_add_device(wifi_dev_t* dev) {
    wifi_ensure_init();
    if (!dev || !dev->tx) return -NEKO_EINVAL;
    if (!wifi_mac_valid(dev->mac)) {
        log_printf("[WIFI] refusing device with invalid MAC\n");
        return -NEKO_EINVAL;
    }
    if (wifi_state_for_dev(dev)) return 0;
    wifi_state_t* st = NULL;
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        if (!g_wifi_states[i].used) { st = &g_wifi_states[i]; break; }
    }
    if (!st) return -NEKO_ENOSPC;
    memset(st, 0, sizeof(*st));
    st->used = 1;
    st->dev = dev;
    st->enabled = 1;
    st->registered_ns = cpu_monotonic_ns();
    st->mlme.phase = MLME_IDLE;
    st->mlme.last_status = WIFI_STATUS_SUCCESS;
    st->mlme.last_rssi = -100;
    dev->present = 1;
    dev->initialized = 1;
    dev->connected = 0;
    dev->channel = 1;
    dev->rssi = -100;
    dev->ssid[0] = '\0';
    dev->ssid_len = 0;
    dev->security = 0;
    if (dev->caps.bands == 0) {
        dev->caps.bands = WIFI_BAND_2G;
        dev->caps.standards = WIFI_STD_B | WIFI_STD_G;
        dev->caps.bandwidths = WIFI_BW_20;
        dev->caps.ciphers = WIFI_CIPHER_CCMP128;
        dev->caps.suites = WIFI_SUITE_OPEN | WIFI_SUITE_WPA2_PSK |
                           WIFI_SUITE_WPA2_SHA256;
        dev->caps.supports_pmf = 1;
    }
    if (dev->caps.ciphers == 0) dev->caps.ciphers = WIFI_CIPHER_CCMP128;
    if (dev->caps.suites == 0)
        dev->caps.suites = WIFI_SUITE_OPEN | WIFI_SUITE_WPA2_PSK;
    netif_t* nif = &st->nif;
    memset(nif, 0, sizeof(*nif));
    nif->type = NEKO_NET_IFACE_TYPE_WIFI;
    nif->mtu = 1500;
    memcpy(nif->mac, dev->mac, 6);
    strncpy(nif->driver, dev->driver[0] ? dev->driver : "wifi",
            sizeof(nif->driver) - 1);
    nif->link_up = 0;
    nif->priv = st;
    nif->send = wifi_netif_send;
    nif->poll = wifi_netif_poll;
    st->netif_registered = 1;
    int rc = net_register_netif(nif);
    if (rc != 0) {
        log_printf("[WIFI] net_register_netif failed (%d)\n", rc);
        st->netif_registered = 0;
        st->used = 0;
        st->dev = NULL;
        dev->present = 0;
        dev->initialized = 0;
        return rc < 0 ? rc : -NEKO_EPIPE;
    }
    dev->iface_id = nif->id;
    log_printf("[WIFI] %s registered as %s (%s) mode=%s\n",
               dev->driver[0] ? dev->driver : "wifi", nif->name, nif->driver,
               dev->mode == WIFI_MODE_FULLMAC ? "FullMAC" : "SoftMAC");
    return 0;
}

void wifi_remove_device(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    st->scanning = 0;
    st->connecting = 0;
    st->mlme.scan_active = 0;
    st->mlme.want_connect = 0;
    if (st->netif_registered) {
        wifi_link_up_changed(st, 0);
        if (dev) {
            dev->connected = 0;
            dev->ssid[0] = '\0';
            dev->ssid_len = 0;
            dev->security = 0;
            dev->rssi = -100;
        }
    }
    memset(&st->mlme, 0, sizeof(st->mlme));
    memset(&st->rsn, 0, sizeof(st->rsn));
    st->mlme.phase = MLME_IDLE;
    int was_registered = st->netif_registered;
    st->netif_registered = 0;
    if (dev) {
        dev->present = 0;
        dev->initialized = 0;
        dev->connected = 0;
        dev->iface_id = 0;
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    char name[NET_NAME_LEN];
    memcpy(name, st->nif.name, NET_NAME_LEN);
    if (was_registered) net_unregister_netif(&st->nif);
    st->used = 0;
    st->dev = NULL;
    log_printf("[WIFI] %s removed\n", name[0] ? name : "wifi");
}

void wifi_poll_all(void) {
    wifi_ensure_init();
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    uint64_t now = cpu_monotonic_ns();
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        wifi_state_t* st = &g_wifi_states[i];
        if (!st->used || !st->dev || !st->dev->present) continue;
        if (!g_wifi_enabled) continue;
        wifi_dev_t* dev = st->dev;
        if (dev->poll) dev->poll(dev);
        mlme_tick(dev, now);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
}

int wifi_is_present(void) {
    return wifi_state_count() > 0;
}

int wifi_get_enabled(void) {
    return g_wifi_enabled;
}

void wifi_set_enabled(int enabled) {
    wifi_ensure_init();
    enabled = enabled ? 1 : 0;
    g_wifi_enabled = enabled;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        wifi_state_t* st = &g_wifi_states[i];
        if (!st->used || !st->dev) continue;
        if (!enabled) {
            st->suppress_auto = 1;
            st->connecting = 0;
            st->target_valid = 0;
            mlme_disconnect(st->dev);
        } else {
            st->suppress_auto = 0;
            st->mlme.auto_scan_at_ns = 0;
            st->mlme.auto_attempts = 0;
        }
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    log_printf("[WIFI] radio %s\n", enabled ? "enabled" : "disabled");
}

/* ------------------------------------------------------------------ */
/* Scan / connect API                                                 */
/* ------------------------------------------------------------------ */
int wifi_scan_start(void) {
    wifi_ensure_init();
    if (!g_wifi_enabled) return -NEKO_EPERM;
    wifi_state_t* st = wifi_state_active();
    if (!st) return -NEKO_ENOENT;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int rc = 0;
    if (!st->mlme.scan_active) {
        mlme_scan_start_purpose(st->dev, WIFI_SCAN_PURPOSE_USER);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

int wifi_scan_status(void) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    wifi_state_t* st = wifi_state_active();
    int active = (st && (st->mlme.scan_active || st->scanning)) ? 1 : 0;
    spin_unlock_irqrestore(&g_net_lock, flags);
    return active;
}

int wifi_scan_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    wifi_state_t* st = wifi_state_active();
    int count = st ? st->bss_count : 0;
    spin_unlock_irqrestore(&g_net_lock, flags);
    return count;
}

int wifi_scan_get(int index, char ssid[33], uint8_t* security,
                  int32_t* rssi, uint32_t* channel) {
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    wifi_state_t* st = wifi_state_active();
    if (!st || index < 0 || index >= st->bss_count) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -NEKO_ENOENT;
    }
    const wifi_bss_t* b = &st->bss[index];
    if (ssid) {
        memset(ssid, 0, 33);
        size_t n = b->ssid_len;
        if (n > 32) n = 32;
        memcpy(ssid, b->ssid, n);
        ssid[n] = '\0';
    }
    if (security) *security = b->security;
    if (rssi) *rssi = b->rssi;
    if (channel) *channel = b->channel;
    spin_unlock_irqrestore(&g_net_lock, flags);
    return 0;
}

int wifi_core_connect_pmk(wifi_state_t* st, const char* ssid, uint8_t security,
                          const uint8_t* pmk, int has_pmk, int is_auto) {
    if (!st || !st->dev || !ssid) return -NEKO_EINVAL;
    wifi_dev_t* dev = st->dev;
    size_t slen = strlen(ssid);
    if (slen == 0 || slen > WIFI_MAX_SSID_LEN) return -NEKO_EINVAL;
    if (security == NEKO_WIFI_SEC_WPA3_SAE) return -NEKO_EAFNOSUPPORT;
    if (security != NEKO_WIFI_SEC_OPEN &&
        security != NEKO_WIFI_SEC_WPA2_PSK &&
        security != NEKO_WIFI_SEC_WPA2_SHA256) return -NEKO_EINVAL;
    if (security != NEKO_WIFI_SEC_OPEN && (!pmk || !has_pmk)) return -NEKO_EINVAL;
    /* Adapt the requested WPA2 variant to what the AP actually advertises. */
    wifi_bss_t* bss = mlme_find_bss(st, (const uint8_t*)ssid, (uint8_t)slen);
    if (bss && security != NEKO_WIFI_SEC_OPEN) {
        if (security == NEKO_WIFI_SEC_WPA2_PSK && !bss->has_psk && bss->has_psk256)
            security = NEKO_WIFI_SEC_WPA2_SHA256;
        else if (security == NEKO_WIFI_SEC_WPA2_SHA256 && !bss->has_psk256 && bss->has_psk)
            security = NEKO_WIFI_SEC_WPA2_PSK;
    }
    if (dev->connected) {
        /* Drop the current association before starting a new one. */
        dev->connected = 0;
        wifi_link_up_changed(st, 0);
    }
    memset(st->target_ssid, 0, sizeof(st->target_ssid));
    memcpy(st->target_ssid, ssid, slen);
    st->target_ssid_len = (uint8_t)slen;
    st->target_security = security;
    st->target_valid = 1;
    st->connecting = 1;
    st->last_error = 0;
    st->last_status = 0;
    st->suppress_auto = 0;
    st->last_connect_auto = is_auto;
    st->mlme.reconnect_attempts = 0;
    st->mlme.want_connect = 1;
    if (security != NEKO_WIFI_SEC_OPEN) {
        rsn_4way_start_pmk(dev, pmk, (const uint8_t*)ssid, (uint8_t)slen);
    } else {
        rsn_reset(dev);
    }
    int rc = mlme_connect(dev, (const uint8_t*)ssid, (uint8_t)slen, security);
    if (rc < 0) {
        st->connecting = 0;
        st->last_error = rc;
        st->mlme.want_connect = 0;
        return rc;
    }
    return 0;
}

static void wifi_ssid_hex(const char* ssid, char out[65]) {
    static const char hex[] = "0123456789abcdef";
    size_t len = strlen(ssid);
    if (len > 32) len = 32;
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = hex[((uint8_t)ssid[i]) >> 4];
        out[i * 2 + 1] = hex[((uint8_t)ssid[i]) & 0x0f];
    }
    out[len * 2] = '\0';
}

int wifi_connect(const char* ssid, const char* password, uint8_t security,
                 int remember, int auto_connect) {
    wifi_ensure_init();
    if (!ssid) return -NEKO_EINVAL;
    if (!g_wifi_enabled) return -NEKO_EPERM;
    wifi_state_t* st = wifi_state_active();
    if (!st) return -NEKO_ENOENT;
    if (security == NEKO_WIFI_SEC_WPA3_SAE) return -NEKO_EAFNOSUPPORT;
    if (security != NEKO_WIFI_SEC_OPEN &&
        security != NEKO_WIFI_SEC_WPA2_PSK &&
        security != NEKO_WIFI_SEC_WPA2_SHA256) return -NEKO_EINVAL;
    size_t slen = strlen(ssid);
    if (slen == 0 || slen > WIFI_MAX_SSID_LEN) return -NEKO_EINVAL;
    uint8_t pmk[32];
    int has_pmk = 0;
    memset(pmk, 0, sizeof(pmk));
    if (security != NEKO_WIFI_SEC_OPEN) {
        if (password && password[0]) {
            size_t plen = strlen(password);
            if (plen == 64 && rsn_pmk_from_hex(password, pmk) == 0) {
                has_pmk = 1;
            } else {
                int rc = wifi_derive_pmk(password, (const uint8_t*)ssid,
                                         (uint8_t)slen, pmk);
                if (rc < 0) return rc;
                has_pmk = 1;
            }
        } else {
            int cfg_has = 0;
            (void)net_config_find_wifi(ssid, pmk, &cfg_has);
            if (!cfg_has) return -NEKO_EINVAL;
            has_pmk = 1;
        }
    }
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int rc = wifi_core_connect_pmk(st, ssid, security, pmk, has_pmk, 0);
    spin_unlock_irqrestore(&g_net_lock, flags);
    if (rc == 0 && remember) {
        char hex[65];
        wifi_ssid_hex(ssid, hex);
        net_config_remember_wifi(ssid, hex, security, pmk, has_pmk,
                                 auto_connect ? 1 : 0);
        log_printf("[WIFI] remembered network %s (auto=%d)\n", ssid,
                   auto_connect ? 1 : 0);
    }
    memset(pmk, 0, sizeof(pmk));
    return rc;
}

int wifi_disconnect(void) {
    wifi_ensure_init();
    wifi_state_t* st = wifi_state_active();
    if (!st || !st->dev) return 0;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    st->suppress_auto = 1;
    st->target_valid = 0;
    st->connecting = 0;
    st->last_error = 0;
    st->mlme.want_connect = 0;
    mlme_disconnect(st->dev);
    spin_unlock_irqrestore(&g_net_lock, flags);
    return 0;
}

void wifi_forget(const char* ssid) {
    wifi_ensure_init();
    if (!ssid) return;
    wifi_state_t* st = wifi_state_active();
    if (!st || !st->dev) return;
    int matches_target = st->target_valid && strcmp(st->target_ssid, ssid) == 0;
    int matches_ssid = st->dev->ssid[0] && strcmp(st->dev->ssid, ssid) == 0;
    if (!matches_target && !matches_ssid) return;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    st->suppress_auto = 1;
    st->target_valid = 0;
    st->connecting = 0;
    st->mlme.want_connect = 0;
    mlme_disconnect(st->dev);
    rsn_reset(st->dev);
    spin_unlock_irqrestore(&g_net_lock, flags);
}

/* Caller holds g_net_lock.  Keep all reads of the Wi-Fi state in one helper
 * so locked snapshots (net_get_info) do not recurse into wifi_get_status(). */
int wifi_get_status_locked(wifi_status_t* out) {
    if (!out) return -NEKO_EINVAL;
    memset(out, 0, sizeof(*out));
    out->enabled = g_wifi_enabled;
    wifi_state_t* st = wifi_state_active();
    if (!st || !st->dev) return 0;
    wifi_dev_t* dev = st->dev;
    out->present = dev->present ? 1 : 0;
    out->enabled = g_wifi_enabled ? 1 : 0;
    out->scanning = (st->mlme.scan_active || st->scanning) ? 1 : 0;
    out->scan_count = st->bss_count;
    out->connected = dev->connected ? 1 : 0;
    if (dev->connected) {
        memcpy(out->ssid, dev->ssid, 33);
    } else if (st->connecting && st->target_valid) {
        memcpy(out->ssid, st->target_ssid, sizeof(out->ssid));
    } else if (st->mlme.phase != MLME_IDLE && st->mlme.ssid[0]) {
        memcpy(out->ssid, st->mlme.ssid, sizeof(out->ssid));
    }
    out->ssid[32] = '\0';
    out->security = dev->connected ? dev->security
                                   : (st->connecting && st->target_valid
                                          ? st->target_security : 0);
    out->rssi = dev->rssi;
    out->channel = dev->channel;
    memcpy(out->mac, dev->mac, 6);
    out->connecting = st->connecting ? 1 : 0;
    out->last_error = st->last_error;
    out->status = st->last_status;
    out->online = (dev->connected && st->online) ? 1 : 0;
    out->ip = st->nif.ip;
    out->netmask = st->nif.netmask;
    out->gateway = st->nif.gateway;
    out->dns1 = st->nif.dns1;
    out->dns2 = st->nif.dns2;
    return 0;
}

int wifi_get_status(wifi_status_t* out) {
    wifi_ensure_init();
    if (!out) return -NEKO_EINVAL;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int rc = wifi_get_status_locked(out);
    spin_unlock_irqrestore(&g_net_lock, flags);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Link verification: ICMP echo probe to the gateway / DNS            */
/* ------------------------------------------------------------------ */
static uint32_t g_wifi_probe_seq;

static void wifi_probe_log_target(const char* what, uint32_t ip) {
    log_printf("[WIFI] network verify: %s %u.%u.%u.%u\n", what,
               ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
}

/* Called from net-worker tick with g_net_lock held. */
void wifi_connectivity_tick_all(uint64_t now) {
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        wifi_state_t* st = &g_wifi_states[i];
        if (!st->used || !st->dev || !st->nif.link_up) continue;
        wifi_dev_t* dev = st->dev;
        netif_t* nif = &st->nif;
        if (!dev->connected) {
            if (st->online || st->online_probe) {
                st->online = 0;
                st->online_probe = 0;
            }
            continue;
        }
        /* Channel hopping for a scan would make a gateway ping time out;
         * keep the last verified state until the radio settles again. */
        if (st->mlme.scan_active || st->scanning) {
            if (st->online_probe) {
                st->online_probe = 0;
                st->online_next_ns = now + 1000ULL * NET_MS;
            }
            continue;
        }
        if (st->online_probe) {
            if (now - st->online_probe_ns < 1500ULL * NET_MS) continue;
            uint32_t target = st->online_target;
            int was_online = st->online;
            st->online_probe = 0;
            st->online_failures++;
            st->online = 0;
            st->last_error = -NEKO_ETIMEDOUT;
            st->online_next_ns = now + 1000ULL * NET_MS;
            if (was_online || st->online_failures == 1 ||
                (st->online_failures % 5u) == 0u) {
                wifi_probe_log_target("timeout waiting for ICMP reply from", target);
                log_printf("[WIFI] network verify: failures=%u (will retry)\n",
                           (unsigned)st->online_failures);
            }
            continue;
        }
        if (!nif->ip || !nif->netmask) {
            st->online = 0;
            st->online_next_ns = now + 300ULL * NET_MS;
            continue;
        }
        if (now < st->online_next_ns) continue;

        uint32_t targets[3];
        int ntargets = 0;
        if (nif->gateway) targets[ntargets++] = nif->gateway;
        if (nif->dns1) targets[ntargets++] = nif->dns1;
        targets[ntargets++] = 0xDF050505u; /* 223.5.5.5 fallback */
        uint32_t target = st->online ? targets[0]
                                     : targets[st->online_target_idx % (uint32_t)ntargets];
        uint32_t hop = net_route_next_hop(nif, target);
        if (!hop) hop = nif->gateway;
        if (!hop) {
            st->online_next_ns = now + 1000ULL * NET_MS;
            continue;
        }
        uint8_t mac[6];
        if (!net_arp_resolve(nif, hop, mac, now)) {
            st->online_next_ns = now + 300ULL * NET_MS;
            continue;
        }
        uint64_t token = ((uint64_t)0x57494649u << 32) |
                         (uint64_t)(++g_wifi_probe_seq);
        st->online_token = token;
        st->online_target = target;
        st->online_target_idx++;
        st->online_probe_ns = now;
        st->online_probe = 1;
        st->online_attempts++;
        st->online_next_ns = now + (st->online ? 15000ULL : 1000ULL) * NET_MS;
        int rc = net_ping_send_raw(nif, nif->ip, target, mac, token);
        if (rc == 0) {
            if (st->online_attempts == 1 || (st->online_attempts % 20u) == 1u) {
                wifi_probe_log_target("ICMP echo ->", target);
                log_printf("[WIFI] network verify: attempt=%u SSID=%s iface=%s\n",
                           (unsigned)st->online_attempts,
                           dev->ssid[0] ? dev->ssid : "?",
                           nif->name[0] ? nif->name : "wlan");
            }
        } else {
            st->online_probe = 0;
            st->online_next_ns = now + 1000ULL * NET_MS;
            if (st->online_attempts == 1 || (st->online_attempts % 20u) == 1u) {
                log_printf("[WIFI] network verify: ping TX failed (%d)\n", rc);
            }
        }
    }
}

/* Called by the IPv4 ICMP input path for every Echo Reply. */
void wifi_ping_reply(uint32_t src, uint64_t token) {
    uint64_t now = cpu_monotonic_ns();
    for (int i = 0; i < WIFI_MAX_DEVICES; i++) {
        wifi_state_t* st = &g_wifi_states[i];
        if (!st->used || !st->online_probe || st->online_token != token) continue;
        if (src != st->online_target) continue;
        uint64_t rtt_ns = now >= st->online_probe_ns ? now - st->online_probe_ns : 0;
        uint32_t rtt_ms = (uint32_t)(rtt_ns / NET_MS);
        st->online_probe = 0;
        st->online = 1;
        st->online_successes++;
        st->last_error = 0;
        st->online_next_ns = now + 15000ULL * NET_MS;
        log_printf("[WIFI] network verify: ICMP reply from %u.%u.%u.%u in %u ms "
                   "(SSID=%s) -> ONLINE\n",
                   src >> 24, (src >> 16) & 255u, (src >> 8) & 255u, src & 255u,
                   (unsigned)rtt_ms,
                   st->dev && st->dev->ssid[0] ? st->dev->ssid : "?");
        return;
    }
}
