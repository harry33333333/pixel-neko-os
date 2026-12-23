/*
 * 802.11 MLME: scanning, Open System authentication, association,
 * beacon monitoring and automatic reconnect with exponential backoff.
 * FullMAC devices may offload scan/connect through hw_scan/hw_connect.
 */
#include "wifi_internal.h"
#include "cpu.h"
#include "log.h"
#include "string.h"

/* Dwell longer than the 102.4 ms beacon interval so each channel is
 * guaranteed to hear a beacon even after the driver's channel switch/radio
 * settle time.  5 GHz gets extra dwell because AR9280 recalibrates and runs
 * a slower PLL update on every channel change.  Active probe requests are
 * sent as well (v26A453e AR9280 TX). */
#define WIFI_SCAN_DWELL_MS        180
#define WIFI_SCAN_DWELL_5G_MS     260
#define WIFI_SCAN_TUNE_MS         35
#define WIFI_SCAN_PROBE2_OFFSET   45
#define WIFI_HW_SCAN_TIMEOUT_MS   4000
#define WIFI_AUTH_TIMEOUT_MS      1500
#define WIFI_ASSOC_TIMEOUT_MS     1500
#define WIFI_HANDSHAKE_TIMEOUT_MS 4500
#define WIFI_TUNE_WAIT_MS         45
#define WIFI_BEACON_TIMEOUT_MS    6500
#define WIFI_RECONNECT_MAX        3
#define WIFI_AUTO_SCAN_INTERVAL_MS 30000ULL

static const uint8_t wifi_rates_basic[] = { 0x82, 0x84, 0x8b, 0x96 };
static const uint8_t wifi_rates_ext[] = { 0x0c, 0x12, 0x18, 0x24, 0x30, 0x48, 0x60, 0x6c };
/* 802.11a OFDM rates (6/9/12/18/24/36/48/54 Mbps), basic rates flagged. */
static const uint8_t wifi_rates_5g[] = { 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };

static const uint8_t wifi_5g_channels[] = {
    36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112,
    116, 120, 124, 128, 132, 136, 140, 149, 153, 157, 161, 165
};

static uint16_t wifi_channel_to_freq(uint16_t channel) {
    if (channel >= 1 && channel <= 13) return (uint16_t)(2412 + (channel - 1) * 5);
    if (channel == 14) return 2484;
    if (channel >= 36 && channel <= 177) return (uint16_t)(5000 + channel * 5);
    if (channel >= 1 && channel <= 233) {
        /* 6 GHz channel numbering overlaps 2.4 GHz; caller usually knows. */
    }
    return 0;
}

static int mlme_channel_is_5g(uint16_t channel) {
    return channel >= 36;
}

static uint64_t mlme_scan_dwell_ns(uint16_t channel) {
    return (mlme_channel_is_5g(channel) ? WIFI_SCAN_DWELL_5G_MS
                                        : WIFI_SCAN_DWELL_MS) * NET_MS;
}

/* Append supported-rates IEs without exceeding the frame capacity.  The
 * first IE carries up to 8 rates, the rest go into Extended Supported Rates
 * (same layout the APs advertise, and mandatory for 5 GHz association). */
static size_t mlme_append_rates(uint8_t* f, size_t pos, size_t cap,
                                const uint8_t* rates, int nr) {
    if (!f || !rates || nr <= 0) return pos;
    int first = nr > 8 ? 8 : nr;
    if (pos + 2u + (size_t)first <= cap) {
        f[pos++] = WIFI_IE_RATES;
        f[pos++] = (uint8_t)first;
        memcpy(f + pos, rates, (size_t)first);
        pos += (size_t)first;
    }
    int ext = nr - first;
    if (ext > 0 && pos + 2u + (size_t)ext <= cap) {
        f[pos++] = WIFI_IE_EXT_RATES;
        f[pos++] = (uint8_t)ext;
        memcpy(f + pos, rates + first, (size_t)ext);
        pos += (size_t)ext;
    }
    return pos;
}

static size_t mlme_append_default_rates(uint8_t* f, size_t pos, size_t cap,
                                        int is_5g) {
    if (is_5g) {
        return mlme_append_rates(f, pos, cap, wifi_rates_5g,
                                 (int)sizeof(wifi_rates_5g));
    }
    uint8_t all[sizeof(wifi_rates_basic) + sizeof(wifi_rates_ext)];
    memcpy(all, wifi_rates_basic, sizeof(wifi_rates_basic));
    memcpy(all + sizeof(wifi_rates_basic), wifi_rates_ext,
           sizeof(wifi_rates_ext));
    return mlme_append_rates(f, pos, cap, all, (int)sizeof(all));
}

/* ------------------------------------------------------------------ */
/* IE parsing                                                         */
/* ------------------------------------------------------------------ */
static int wifi_oui_is_rsn(const uint8_t* p) {
    return p[0] == 0x00 && p[1] == 0x0f && p[2] == 0xac;
}

static void mlme_parse_rsn(const uint8_t* ie, size_t len, wifi_bss_t* bss) {
    if (len < 2) return;
    bss->rsn_present = 1;
    uint16_t version = wifi_le16(ie);
    (void)version;
    size_t pos = 2;
    if (pos + 4 > len) return;
    if (wifi_oui_is_rsn(ie + pos)) bss->group = ie[pos + 3];
    pos += 4;
    if (pos + 2 > len) return;
    uint16_t pairwise_count = wifi_le16(ie + pos);
    pos += 2;
    uint8_t has_ccmp = 0, has_tkip = 0;
    for (uint16_t i = 0; i < pairwise_count && pos + 4 <= len; i++, pos += 4) {
        if (wifi_oui_is_rsn(ie + pos)) {
            uint8_t t = ie[pos + 3];
            if (t == WIFI_CIPHER_TYPE_CCMP) has_ccmp = 1;
            else if (t == WIFI_CIPHER_TYPE_TKIP) has_tkip = 1;
        }
    }
    if (pos + 2 > len) return;
    uint16_t akm_count = wifi_le16(ie + pos);
    pos += 2;
    for (uint16_t i = 0; i < akm_count && pos + 4 <= len; i++, pos += 4) {
        if (!wifi_oui_is_rsn(ie + pos)) continue;
        switch (ie[pos + 3]) {
            case WIFI_AKM_PSK: bss->has_psk = 1; break;
            case WIFI_AKM_PSK_SHA256: bss->has_psk256 = 1; break;
            case WIFI_AKM_SAE: case WIFI_AKM_FT_SAE: bss->has_sae = 1; break;
            default: break;
        }
    }
    if (pos + 2 <= len) {
        uint16_t caps = wifi_le16(ie + pos);
        bss->pmf_required = (caps & WIFI_RSN_CAP_MFP_REQUIRED) ? 1 : 0;
        bss->pmf_capable = (caps & WIFI_RSN_CAP_MFP_CAPABLE) ? 1 : 0;
    }
    bss->has_ccmp = has_ccmp;
    bss->pairwise = has_ccmp ? WIFI_CIPHER_TYPE_CCMP :
                    (has_tkip ? WIFI_CIPHER_TYPE_TKIP : 0);
    int ccmp_group = (bss->group == WIFI_CIPHER_TYPE_CCMP);
    if (bss->has_psk256 && !bss->has_psk) {
        bss->security = NEKO_WIFI_SEC_WPA2_SHA256;
        bss->akm = WIFI_AKM_PSK_SHA256;
    } else if (bss->has_psk) {
        bss->security = NEKO_WIFI_SEC_WPA2_PSK;
        bss->akm = WIFI_AKM_PSK;
    } else if (bss->has_sae) {
        bss->security = NEKO_WIFI_SEC_WPA3_SAE;
        bss->akm = WIFI_AKM_SAE;
        bss->unsupported = 1;
    } else {
        bss->security = NEKO_WIFI_SEC_WPA2_PSK;
        bss->akm = 0;
        bss->unsupported = 1;
    }
    if (!has_ccmp || !ccmp_group) bss->unsupported = 1;
}

static void mlme_parse_wpa1(const uint8_t* ie, size_t len, wifi_bss_t* bss) {
    /* Vendor IE: 00 50 F2 01 <version> <group> <pairwise count>... */
    if (len < 6) return;
    if (!(ie[0] == 0x00 && ie[1] == 0x50 && ie[2] == 0xf2 && ie[3] == 0x01))
        return;
    bss->wpa1_present = 1;
    if (bss->rsn_present) return;
    bss->security = NEKO_WIFI_SEC_WPA2_PSK;
    bss->unsupported = 1; /* WPA1/TKIP is not supported by the software CCMP path */
}

static void mlme_parse_ies(const uint8_t* ies, size_t len, wifi_bss_t* bss,
                           uint16_t fallback_channel) {
    size_t pos = 0;
    while (pos + 2 <= len) {
        uint8_t id = ies[pos];
        uint8_t elen = ies[pos + 1];
        if (pos + 2 + elen > len) break;
        const uint8_t* p = ies + pos + 2;
        switch (id) {
            case WIFI_IE_SSID:
                if (elen <= WIFI_MAX_SSID_LEN) {
                    if (elen > 0 || bss->ssid_len == 0) {
                        memset(bss->ssid, 0, sizeof(bss->ssid));
                        memcpy(bss->ssid, p, elen);
                        bss->ssid_len = elen;
                    }
                }
                break;
            case WIFI_IE_RATES:
            case WIFI_IE_EXT_RATES:
                for (uint8_t i = 0; i < elen && bss->rate_count < 16; i++) {
                    bss->rates[bss->rate_count++] = p[i];
                }
                break;
            case WIFI_IE_DS_PARAM:
                if (elen >= 1) bss->channel = p[0];
                break;
            case WIFI_IE_RSN:
                mlme_parse_rsn(p, elen, bss);
                break;
            case WIFI_IE_VENDOR:
                mlme_parse_wpa1(p, elen, bss);
                break;
            case WIFI_IE_HT_CAP:
                bss->ht_cap = 1;
                bss->standards |= WIFI_STD_N;
                bss->bandwidths |= WIFI_BW_20 | WIFI_BW_40;
                break;
            case WIFI_IE_VHT_CAP:
                bss->vht_cap = 1;
                bss->standards |= WIFI_STD_AC;
                bss->bandwidths |= WIFI_BW_80;
                break;
            case WIFI_IE_EXT:
                if (elen >= 1) {
                    if (p[0] == WIFI_EXT_HE_CAP) {
                        bss->he_cap = 1;
                        bss->standards |= WIFI_STD_AX;
                        bss->bandwidths |= WIFI_BW_160;
                    } else if (p[0] == WIFI_EXT_EHT_CAP) {
                        bss->eht_cap = 1;
                        bss->standards |= WIFI_STD_BE;
                        bss->bandwidths |= WIFI_BW_320;
                    }
                }
                break;
            default:
                break;
        }
        pos += 2 + elen;
    }
    if (bss->channel == 0) bss->channel = (uint8_t)fallback_channel;
    bss->freq = wifi_channel_to_freq(bss->channel);
    if (!bss->privacy && !bss->rsn_present && !bss->wpa1_present) {
        bss->security = NEKO_WIFI_SEC_OPEN;
    }
    if (bss->privacy && !bss->rsn_present && !bss->wpa1_present) {
        /* WEP only. */
        bss->security = NEKO_WIFI_SEC_WPA2_PSK;
        bss->unsupported = 1;
    }
    if (bss->rsn_present && !bss->has_ccmp) bss->unsupported = 1;
}

static wifi_bss_t* mlme_bss_slot(wifi_state_t* st, const uint8_t bssid[6]) {
    for (int i = 0; i < st->bss_count; i++) {
        if (memcmp(st->bss[i].bssid, bssid, 6) == 0) return &st->bss[i];
    }
    if (st->bss_count < WIFI_MAX_SCAN) {
        return &st->bss[st->bss_count++];
    }
    /* Replace the oldest entry. */
    int oldest = 0;
    for (int i = 1; i < st->bss_count; i++) {
        if (st->bss[i].last_seen_ns < st->bss[oldest].last_seen_ns) oldest = i;
    }
    memset(&st->bss[oldest], 0, sizeof(st->bss[oldest]));
    return &st->bss[oldest];
}

static void mlme_update_bss(wifi_state_t* st, const uint8_t* frame, size_t len,
                            int8_t rssi, int is_probe_resp) {
    if (len < 24 + 12) return;
    const uint8_t* body = frame + 24;
    uint16_t cap_info = wifi_le16(body + 10);
    const uint8_t* ies = body + 12;
    size_t ies_len = len - 24 - 12;
    const uint8_t* bssid = frame + 16;
    wifi_bss_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    memcpy(parsed.bssid, bssid, 6);
    parsed.privacy = (cap_info & WIFI_CAP_PRIVACY) ? 1 : 0;
    parsed.cap_info = cap_info;
    uint16_t fallback = st->mlme.scan_active ? st->mlme.scan_channel
                                             : (uint16_t)st->dev->channel;
    mlme_parse_ies(ies, ies_len, &parsed, fallback);
    /* WPA1 vendor IEs may appear before the RSN IE in a beacon.  In that
     * order mlme_parse_wpa1() marks the BSS unsupported before the RSN IE
     * is seen.  A valid RSN (WPA2-PSK + CCMP) must win regardless of IE
     * ordering, so recompute support after every IE has been parsed. */
    if (parsed.rsn_present) {
        int rsn_supported =
            parsed.has_ccmp &&
            parsed.group == WIFI_CIPHER_TYPE_CCMP &&
            (parsed.has_psk || parsed.has_psk256);
        parsed.unsupported = rsn_supported ? 0 : 1;
    }
    if (parsed.channel == 0) parsed.channel = (uint8_t)fallback;
    parsed.freq = wifi_channel_to_freq(parsed.channel);
    if (parsed.privacy && !parsed.rsn_present && !parsed.wpa1_present) {
        parsed.unsupported = 1;
        parsed.security = NEKO_WIFI_SEC_WPA2_PSK;
    }
    if (parsed.rate_count == 0) {
        if (mlme_channel_is_5g(parsed.channel)) {
            memcpy(parsed.rates, wifi_rates_5g, sizeof(wifi_rates_5g));
            parsed.rate_count = (uint8_t)sizeof(wifi_rates_5g);
        } else {
            static const uint8_t def_rates[] = { 0x82,0x84,0x8b,0x96,0x0c,0x12,0x18,0x24 };
            memcpy(parsed.rates, def_rates, sizeof(def_rates));
            parsed.rate_count = (uint8_t)sizeof(def_rates);
        }
    }
    wifi_bss_t* slot = mlme_bss_slot(st, bssid);
    /* Preserve a previously learned SSID if this frame used a hidden SSID. */
    if (parsed.ssid_len == 0 && slot->ssid_len > 0 &&
        memcmp(slot->bssid, bssid, 6) == 0) {
        memcpy(parsed.ssid, slot->ssid, 33);
        parsed.ssid_len = slot->ssid_len;
    }
    /* Keep the strongest security description when both RSN and WPA1 exist. */
    if (parsed.wpa1_present && parsed.rsn_present) parsed.wpa1_present = 0;
    memcpy(slot, &parsed, sizeof(parsed));
    slot->rssi = rssi;
    slot->last_seen_ns = cpu_monotonic_ns();
    (void)is_probe_resp;
}

static void mlme_sort_bss(wifi_state_t* st) {
    for (int i = 1; i < st->bss_count; i++) {
        wifi_bss_t tmp = st->bss[i];
        int j = i - 1;
        while (j >= 0 && st->bss[j].rssi < tmp.rssi) {
            st->bss[j + 1] = st->bss[j];
            j--;
        }
        st->bss[j + 1] = tmp;
    }
}

wifi_bss_t* mlme_find_bss(wifi_state_t* st, const uint8_t* ssid, uint8_t ssid_len) {
    if (!st || !ssid || ssid_len == 0) return NULL;
    wifi_bss_t* best = NULL;
    for (int i = 0; i < st->bss_count; i++) {
        wifi_bss_t* b = &st->bss[i];
        if (b->ssid_len != ssid_len) continue;
        if (memcmp(b->ssid, ssid, ssid_len) != 0) continue;
        if (!best || b->rssi > best->rssi) best = b;
    }
    return best;
}

wifi_bss_t* mlme_find_compatible_bss(wifi_state_t* st, const uint8_t* ssid,
                                     uint8_t ssid_len, uint8_t security) {
    if (!st || !ssid || ssid_len == 0) return NULL;
    wifi_bss_t* best = NULL;
    for (int i = 0; i < st->bss_count; i++) {
        wifi_bss_t* b = &st->bss[i];
        if (b->ssid_len != ssid_len) continue;
        if (memcmp(b->ssid, ssid, ssid_len) != 0) continue;
        if (!wifi_bss_is_compatible(b, security)) continue;
        if (!best || b->rssi > best->rssi) best = b;
    }
    return best;
}

static void mlme_log_target_bss(wifi_state_t* st, const wifi_bss_t* b) {
    if (!st) return;
    if (!b) {
        log_printf("[WIFI] target %s not present in scan cache\n",
                   st->target_valid && st->target_ssid[0] ? st->target_ssid : "?");
        return;
    }
    log_printf("[WIFI] target %s present but not compatible: bss_sec=%u "
               "want_sec=%u unsupported=%u rsn=%u wpa1=%u privacy=%u "
               "pmf_req=%u pmf_cap=%u psk=%u psk256=%u sae=%u ccmp=%u "
               "group=%u akm=%u ch=%u rssi=%d\n",
               b->ssid, (unsigned)b->security,
               (unsigned)(st->target_valid ? st->target_security : 0),
               (unsigned)b->unsupported, (unsigned)b->rsn_present,
               (unsigned)b->wpa1_present, (unsigned)b->privacy,
               (unsigned)b->pmf_required,
               (unsigned)b->pmf_capable, (unsigned)b->has_psk,
               (unsigned)b->has_psk256, (unsigned)b->has_sae,
               (unsigned)b->has_ccmp, (unsigned)b->group,
               (unsigned)b->akm, (unsigned)b->channel, (int)b->rssi);
}

/* ------------------------------------------------------------------ */
/* Management TX                                                      */
/* ------------------------------------------------------------------ */
static void mlme_fill_hdr(uint8_t* f, uint8_t subtype, const uint8_t* addr1,
                          const uint8_t* addr2, const uint8_t* addr3) {
    memset(f, 0, 24);
    f[0] = (uint8_t)(WIFI_FC0_TYPE_MGMT | (subtype << 4));
    f[1] = 0;
    memcpy(f + 4, addr1, 6);
    memcpy(f + 10, addr2, 6);
    memcpy(f + 16, addr3, 6);
}

static void mlme_send_probe_request(wifi_dev_t* dev, const uint8_t* ssid,
                                    uint8_t ssid_len) {
    static const uint8_t bcast[6] = { 0xff,0xff,0xff,0xff,0xff,0xff };
    wifi_state_t* st = wifi_state_for_dev(dev);
    uint16_t ch = (st && st->mlme.scan_active && st->mlme.scan_channel)
                      ? st->mlme.scan_channel : (uint16_t)dev->channel;
    int is5g = mlme_channel_is_5g(ch);
    uint8_t f[128];
    mlme_fill_hdr(f, WIFI_ST_PROBE_REQ, bcast, dev->mac, bcast);
    size_t pos = 24;
    if (ssid_len > 32) ssid_len = 32;
    f[pos++] = WIFI_IE_SSID;
    f[pos++] = ssid_len;
    if (ssid_len) { memcpy(f + pos, ssid, ssid_len); pos += ssid_len; }
    pos = mlme_append_default_rates(f, pos, sizeof(f), is5g);
    if (st) st->mlme.tx_mgmt_probe++;
    (void)wifi_tx_mgmt_frame(dev, f, pos, 2);
}

static void mlme_send_auth(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    uint8_t f[30];
    mlme_fill_hdr(f, WIFI_ST_AUTH, st->mlme.bssid, dev->mac, st->mlme.bssid);
    /* Open System authentication, transaction sequence 1. */
    wifi_put_le16(f + 24, 0);
    wifi_put_le16(f + 26, 1);
    wifi_put_le16(f + 28, 0);
    st->mlme.tx_mgmt_auth++;
    int rc = wifi_tx_mgmt_frame(dev, f, sizeof(f), 2);
    log_printf("[WIFI] auth tx bssid=%02x:%02x:%02x:%02x:%02x:%02x try=%u rc=%d\n",
               st->mlme.bssid[0], st->mlme.bssid[1], st->mlme.bssid[2],
               st->mlme.bssid[3], st->mlme.bssid[4], st->mlme.bssid[5],
               (unsigned)(st->mlme.auth_tries ? st->mlme.auth_tries : 1), rc);
}

static void mlme_send_assoc_req(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    uint8_t f[256];
    memset(f, 0, sizeof(f));
    mlme_fill_hdr(f, WIFI_ST_ASSOC_REQ, st->mlme.bssid, dev->mac, st->mlme.bssid);
    int is5g = mlme_channel_is_5g(st->mlme.channel);
    size_t pos = 24;
    uint16_t cap = WIFI_CAP_ESS;
    if (st->mlme.security != NEKO_WIFI_SEC_OPEN) cap |= WIFI_CAP_PRIVACY;
    /* Deliberately omit SHORT_PREAMBLE / SHORT_SLOT: the driver programs
     * long-preamble CCK and 20 us (2.4 GHz) / 9 us (5 GHz) slot timing. */
    wifi_put_le16(f + pos, cap); pos += 2;
    wifi_put_le16(f + pos, 10); pos += 2; /* listen interval */
    f[pos++] = WIFI_IE_SSID;
    f[pos++] = st->mlme.ssid_len;
    memcpy(f + pos, st->mlme.ssid, st->mlme.ssid_len);
    pos += st->mlme.ssid_len;
    /* Advertise the AP's own supported-rate set; 5 GHz APs reject CCK rates
     * in an association request and only accept 802.11a OFDM rates. */
    if (st->mlme.rate_count > 0) {
        pos = mlme_append_rates(f, pos, sizeof(f), st->mlme.rates,
                                st->mlme.rate_count);
    } else {
        pos = mlme_append_default_rates(f, pos, sizeof(f), is5g);
    }
    if (st->mlme.security != NEKO_WIFI_SEC_OPEN) {
        int n = rsn_build_ie_ex(st->mlme.security,
                                st->mlme.mfp_advertise
                                    ? WIFI_RSN_CAP_MFP_CAPABLE : 0,
                                f + pos, sizeof(f) - pos);
        if (n > 0) pos += (size_t)n;
    }
    st->mlme.tx_mgmt_assoc++;
    int rc = wifi_tx_mgmt_frame(dev, f, pos, 2);
    log_printf("[WIFI] assoc tx bssid=%02x:%02x:%02x:%02x:%02x:%02x ch=%u "
               "band=%s rates=%u try=%u rc=%d\n",
               st->mlme.bssid[0], st->mlme.bssid[1], st->mlme.bssid[2],
               st->mlme.bssid[3], st->mlme.bssid[4], st->mlme.bssid[5],
               (unsigned)st->mlme.channel, is5g ? "5G" : "2.4G",
               (unsigned)st->mlme.rate_count,
               (unsigned)(st->mlme.assoc_tries ? st->mlme.assoc_tries : 1), rc);
}

static void mlme_send_disassoc(wifi_dev_t* dev, uint8_t subtype, uint16_t reason) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    uint8_t f[26];
    mlme_fill_hdr(f, subtype, st->mlme.bssid, dev->mac, st->mlme.bssid);
    wifi_put_le16(f + 24, reason);
    (void)wifi_tx_mgmt_frame(dev, f, sizeof(f), 2);
}

/* ------------------------------------------------------------------ */
/* Scanning                                                           */
/* ------------------------------------------------------------------ */
static int mlme_build_scan_channels(wifi_dev_t* dev, uint8_t* out, int max) {
    int n = 0;
    uint32_t bands = dev->caps.bands ? dev->caps.bands : WIFI_BAND_2G;
    if (bands & WIFI_BAND_2G) {
        for (int ch = 1; ch <= 13 && n < max; ch++) out[n++] = (uint8_t)ch;
    }
    if (bands & WIFI_BAND_5G) {
        for (size_t i = 0; i < sizeof(wifi_5g_channels) && n < max; i++) {
            out[n++] = wifi_5g_channels[i];
        }
    }
    if (bands & WIFI_BAND_6G) {
        for (int ch = 1; ch <= 233 && n < max; ch += 4) out[n++] = (uint8_t)ch;
    }
    if (n == 0) {
        for (int ch = 1; ch <= 13 && n < max; ch++) out[n++] = (uint8_t)ch;
    }
    return n;
}

static void mlme_scan_start_channel(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    uint16_t ch = m->scan_channels[m->scan_channel_index];
    m->scan_channel = ch;
    m->scan_probe_sent = 0;
    if (dev->set_channel) (void)dev->set_channel(dev, ch);
    dev->channel = ch;
    /* Start the dwell timer after the radio has finished tuning/calibrating
     * so hardware channel-reset time does not eat into passive beacon dwell. */
    uint64_t settled = cpu_monotonic_ns();
    if (settled < now) settled = now;
    m->scan_phase_start_ns = settled;
    m->scan_deadline_ns = settled + mlme_scan_dwell_ns(ch);
}

static void mlme_autoconnect_from_results(wifi_dev_t* dev);

static void mlme_scan_finish(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    if (!m->scan_active) return;
    int purpose = m->scan_purpose;
    int was_hw = m->scan_hw;
    m->scan_active = 0;
    m->scan_hw = 0;
    st->scanning = 0;
    st->last_scan_ns = now;
    if (purpose != WIFI_SCAN_PURPOSE_AUTO) {
        m->auto_scan_at_ns = now + WIFI_AUTO_SCAN_INTERVAL_MS * NET_MS;
    }
    mlme_sort_bss(st);
    /* Restore the operating channel if we are associated. */
    if (dev->connected && m->home_channel && !was_hw &&
        m->home_channel != dev->channel) {
        if (dev->set_channel) (void)dev->set_channel(dev, m->home_channel);
        dev->channel = m->home_channel;
    }
    int seen = 0, seen5 = 0;
    for (int i = 0; i < st->bss_count; i++) {
        if (st->bss[i].last_seen_ns >= m->scan_start_ns) {
            seen++;
            if (mlme_channel_is_5g(st->bss[i].channel)) seen5++;
        }
    }
    log_printf("[WIFI] scan complete: %d seen (%d on 5GHz), %d cached, "
               "purpose=%d\n", seen, seen5, st->bss_count, purpose);
    if (purpose == WIFI_SCAN_PURPOSE_CONNECT) {
        if (st->target_valid) {
            wifi_bss_t* bss = mlme_find_compatible_bss(
                st, (const uint8_t*)st->target_ssid, st->target_ssid_len,
                st->target_security);
            if (bss) {
                m->target_incompat_failures = 0;
                mlme_begin_connect(dev, bss);
                return;
            }
            wifi_bss_t* any = mlme_find_bss(
                st, (const uint8_t*)st->target_ssid, st->target_ssid_len);
            if (any) {
                mlme_log_target_bss(st, any);
                m->target_incompat_failures++;
                if (m->target_incompat_failures >= 2) {
                    m->want_connect = 0;
                    log_printf("[WIFI] target %s is advertised but not "
                               "supported by this build; not retrying\n",
                               st->target_ssid);
                    mlme_fail_connection(dev, -NEKO_EAFNOSUPPORT);
                    return;
                }
                mlme_fail_connection(dev, -NEKO_EAFNOSUPPORT);
                return;
            }
            mlme_log_target_bss(st, NULL);
        }
        mlme_fail_connection(dev, -NEKO_ENOENT);
    } else if (purpose == WIFI_SCAN_PURPOSE_AUTO) {
        mlme_autoconnect_from_results(dev);
    }
}

void mlme_scan_start_purpose(wifi_dev_t* dev, int purpose) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev) return;
    mlme_state_t* m = &st->mlme;
    if (m->scan_active) return;
    uint64_t now = cpu_monotonic_ns();
    /* Keep the previous cache while scanning: the control panel should not
     * see an empty list (and a connect request during the scan must still be
     * able to find its target).  Entries are refreshed in place as beacons
     * and probe responses arrive and are only aged out when the fixed-size
     * cache is full. */
    m->scan_start_ns = now;
    m->scan_purpose = purpose;
    m->scan_hw = 0;
    m->scan_probe_sent = 0;
    m->scan_channel_index = 0;
    m->scan_channel_count = 0;
    m->scan_channel = 0;
    m->home_channel = dev->channel;
    m->scan_active = 1;
    st->scanning = 1;
    if (dev->mode == WIFI_MODE_FULLMAC && dev->hw_scan) {
        if (dev->hw_scan(dev) == 0) {
            m->scan_hw = 1;
            m->scan_phase_start_ns = now;
            m->scan_deadline_ns = now +
                (uint64_t)WIFI_HW_SCAN_TIMEOUT_MS * NET_MS;
            return;
        }
    }
    m->scan_channel_count = mlme_build_scan_channels(dev, m->scan_channels, 64);
    if (m->scan_channel_count == 0) {
        m->scan_active = 0;
        st->scanning = 0;
        return;
    }
    mlme_scan_start_channel(dev, now);
    log_printf("[WIFI] scan start purpose=%d channels=%d bands=0x%x\n",
               purpose, m->scan_channel_count, dev->caps.bands);
}

void mlme_scan_start(wifi_dev_t* dev) {
    mlme_scan_start_purpose(dev, WIFI_SCAN_PURPOSE_USER);
}

void mlme_scan_cancel(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    if (st->mlme.scan_active) {
        st->mlme.scan_active = 0;
        st->mlme.scan_hw = 0;
        st->scanning = 0;
        if (dev->connected && st->mlme.home_channel && dev->set_channel &&
            dev->channel != st->mlme.home_channel) {
            (void)dev->set_channel(dev, st->mlme.home_channel);
            dev->channel = st->mlme.home_channel;
        }
    }
}

static void mlme_scan_tick(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    if (!m->scan_active) return;
    if (m->scan_hw) {
        if (now >= m->scan_deadline_ns) mlme_scan_finish(dev, now);
        return;
    }
    uint64_t elapsed = now - m->scan_phase_start_ns;
    if (m->scan_probe_sent == 0 &&
        elapsed >= (uint64_t)WIFI_SCAN_TUNE_MS * NET_MS) {
        if (m->scan_purpose == WIFI_SCAN_PURPOSE_CONNECT && st->target_valid) {
            mlme_send_probe_request(dev, (const uint8_t*)st->target_ssid,
                                    st->target_ssid_len);
        } else {
            mlme_send_probe_request(dev, NULL, 0);
        }
        m->scan_probe_sent = 1;
    } else if (m->scan_probe_sent == 1 &&
               elapsed >= (uint64_t)(WIFI_SCAN_TUNE_MS + WIFI_SCAN_PROBE2_OFFSET) * NET_MS) {
        mlme_send_probe_request(dev, NULL, 0);
        m->scan_probe_sent = 2;
    }
    if (now >= m->scan_deadline_ns) {
        m->scan_channel_index++;
        if (m->scan_channel_index >= m->scan_channel_count) {
            mlme_scan_finish(dev, now);
        } else {
            mlme_scan_start_channel(dev, now);
        }
    }
}

void ieee80211_scan_complete(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_scan_finish(dev, cpu_monotonic_ns());
}

/* ------------------------------------------------------------------ */
/* Connection state machine                                           */
/* ------------------------------------------------------------------ */
static void mlme_schedule_reconnect(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    if (m->reconnect_attempts >= WIFI_RECONNECT_MAX) {
        m->phase = MLME_IDLE;
        m->want_connect = 0;
        st->connecting = 0;
        st->last_error = -NEKO_ETIMEDOUT;
        return;
    }
    m->reconnect_attempts++;
    uint32_t backoff = 1000u << (m->reconnect_attempts - 1);
    if (backoff > 8000u) backoff = 8000u;
    m->backoff_ms = backoff;
    m->reconnect_at_ns = now + (uint64_t)backoff * NET_MS;
    m->phase = MLME_RECONNECT_WAIT;
    st->connecting = 1;
    log_printf("[WIFI] reconnect scheduled in %u ms (attempt %d)\n",
               (unsigned)backoff, m->reconnect_attempts);
}

void mlme_fail_connection(wifi_dev_t* dev, int error) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    mlme_phase_t fail_phase = m->phase;
    uint64_t now = cpu_monotonic_ns();
    int was_up = dev->connected || st->nif.link_up;
    dev->connected = 0;
    dev->ssid[0] = '\0';
    dev->ssid_len = 0;
    dev->security = 0;
    st->online = 0;
    st->online_probe = 0;
    if (was_up) wifi_link_up_changed(st, 0);
    st->connecting = 0;
    st->last_error = error;
    m->phase = MLME_IDLE;
    if (m->want_connect) {
        mlme_schedule_reconnect(dev, now);
    }
    log_printf("[WIFI] connection to %s failed (%d) phase=%d ch=%u "
               "mgmt_tx=%u/%u auth_ok=%u assoc_ok=%u m1=%u m3=%u\n",
               m->ssid[0] ? m->ssid : "?", error, (int)fail_phase,
               (unsigned)m->channel, (unsigned)m->mgmt_tx,
               (unsigned)m->mgmt_tx_fail, (unsigned)m->auth_ok,
               (unsigned)m->assoc_ok, (unsigned)st->rsn.m1_count,
               (unsigned)st->rsn.m3_count);
}

void mlme_connection_lost(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    uint64_t now = cpu_monotonic_ns();
    m->beacon_lost++;
    log_printf("[WIFI] connection lost (beacon timeout / deauth), reconnecting\n");
    int was_up = dev->connected || st->nif.link_up;
    dev->connected = 0;
    dev->ssid[0] = '\0';
    dev->ssid_len = 0;
    dev->security = 0;
    st->online = 0;
    st->online_probe = 0;
    if (was_up) wifi_link_up_changed(st, 0);
    /* Drop data keys; keep the PMK so the reconnect can redo the handshake. */
    st->rsn.keys_installed = 0;
    st->rsn.state = RSN_STATE_IDLE;
    st->rsn.active = 0;
    st->rsn.tx_pn = 0;
    memset(st->rsn.rx_pn, 0, sizeof(st->rsn.rx_pn));
    memset(st->rsn.rx_gtk_pn, 0, sizeof(st->rsn.rx_gtk_pn));
    st->connecting = 1;
    if (m->want_connect) {
        mlme_schedule_reconnect(dev, now);
    } else {
        m->phase = MLME_IDLE;
        st->connecting = 0;
    }
}

void mlme_begin_connect(wifi_dev_t* dev, wifi_bss_t* bss) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !bss) return;
    mlme_state_t* m = &st->mlme;
    uint64_t now = cpu_monotonic_ns();
    m->target_incompat_failures = 0;
    if (dev->connected || st->nif.link_up) {
        dev->connected = 0;
        wifi_link_up_changed(st, 0);
    }
    m->want_connect = 1;
    memcpy(m->bssid, bss->bssid, 6);
    memset(m->ssid, 0, sizeof(m->ssid));
    memcpy(m->ssid, bss->ssid, bss->ssid_len > 32 ? 32 : bss->ssid_len);
    m->ssid_len = bss->ssid_len > 32 ? 32 : bss->ssid_len;
    m->security = st->target_security;
    if (!wifi_bss_is_compatible(bss, m->security)) {
        mlme_fail_connection(dev, -NEKO_EAFNOSUPPORT);
        return;
    }
    m->channel = bss->channel;
    /* A PMF-required AP needs the STA's RSN capabilities to advertise
     * MFP-capable, otherwise association is rejected.  The kernel does not
     * implement BIP/SA Query yet, so only advertise the capability when the
     * target insists on it (and log that fact). */
    m->mfp_advertise = bss->pmf_required ? 1 : 0;
    st->rsn.pmf_active = m->mfp_advertise;
    if (m->mfp_advertise) {
        log_printf("[WIFI] target requires PMF (802.11w); advertising "
                   "MFP-capable (BIP/SA Query not implemented)\n");
    }
    m->cap_info = bss->cap_info;
    m->last_rssi = (int8_t)bss->rssi;
    memcpy(m->rates, bss->rates, sizeof(m->rates));
    m->rate_count = bss->rate_count;
    m->have_bss = 1;
    m->auth_tries = 0;
    m->assoc_tries = 0;
    m->auth_sent = 0;
    m->phase = MLME_AUTH_WAIT;
    m->phase_start_ns = now;
    m->phase_deadline_ns = now + (uint64_t)WIFI_AUTH_TIMEOUT_MS * NET_MS;
    /* Keep dev->ssid empty until the association + RSN handshake completes;
     * the UI/status would otherwise report a failed attempt as connected. */
    dev->ssid[0] = '\0';
    dev->ssid_len = 0;
    dev->security = 0;
    dev->channel = m->channel;
    dev->rssi = bss->rssi;
    if (dev->set_channel) (void)dev->set_channel(dev, m->channel);
    /* FullMAC devices offload the association / key handshake to firmware. */
    if (dev->mode == WIFI_MODE_FULLMAC && dev->hw_connect) {
        int hrc = dev->hw_connect(dev, (const uint8_t*)m->ssid, m->ssid_len);
        if (hrc == 0) {
            if (m->security != NEKO_WIFI_SEC_OPEN && dev->hw_set_key &&
                st->rsn.has_pmk) {
                (void)dev->hw_set_key(dev, st->rsn.pmk, 32);
            }
            dev->connected = 1;
            dev->rssi = bss->rssi;
            m->phase = MLME_WAIT_M1;
            m->phase_start_ns = now;
            m->phase_deadline_ns = now +
                (uint64_t)WIFI_HANDSHAKE_TIMEOUT_MS * NET_MS;
            st->connecting = 1;
            st->last_error = 0;
            return;
        }
        mlme_fail_connection(dev, hrc < 0 ? hrc : -NEKO_EPERM);
        return;
    }
    if (m->security != NEKO_WIFI_SEC_OPEN) {
        if (!st->rsn.has_pmk) {
            mlme_fail_connection(dev, -NEKO_EINVAL);
            return;
        }
    }
    st->connecting = 1;
    st->last_error = 0;
    log_printf("[WIFI] connecting to '%s' ch=%u band=%s bssid=%02x:%02x:%02x:%02x:%02x:%02x "
               "security=%u rates=%u pmf=%u group=%u akm=%u\n",
               m->ssid, (unsigned)m->channel,
               mlme_channel_is_5g(m->channel) ? "5G" : "2.4G",
               m->bssid[0], m->bssid[1], m->bssid[2], m->bssid[3],
               m->bssid[4], m->bssid[5], (unsigned)m->security,
               (unsigned)m->rate_count, (unsigned)m->mfp_advertise,
               (unsigned)bss->group, (unsigned)bss->akm);
}

int mlme_connect(wifi_dev_t* dev, const uint8_t* ssid, uint8_t ssid_len,
                 uint8_t security) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev || !ssid) return -NEKO_EINVAL;
    if (ssid_len == 0 || ssid_len > WIFI_MAX_SSID_LEN) return -NEKO_EINVAL;
    if (security == NEKO_WIFI_SEC_WPA3_SAE) return -NEKO_EAFNOSUPPORT;
    if (security != NEKO_WIFI_SEC_OPEN &&
        security != NEKO_WIFI_SEC_WPA2_PSK &&
        security != NEKO_WIFI_SEC_WPA2_SHA256) return -NEKO_EINVAL;
    mlme_state_t* m = &st->mlme;
    int had_connection = dev->connected || m->phase == MLME_CONNECTED ||
                         m->phase == MLME_WAIT_M1;
    if (had_connection) {
        if (m->have_bss) mlme_send_disassoc(dev, WIFI_ST_DISASSOC, 3);
        dev->connected = 0;
        if (st->nif.link_up) wifi_link_up_changed(st, 0);
    }
    memset(m->ssid, 0, sizeof(m->ssid));
    memcpy(m->ssid, ssid, ssid_len);
    m->ssid_len = ssid_len;
    m->security = security;
    m->want_connect = 1;
    m->reconnect_attempts = 0;
    m->target_incompat_failures = 0;
    m->phase = MLME_IDLE;
    m->have_bss = 0;
    st->connecting = 1;
    st->last_error = 0;
    /* If a scan for a previous request is in flight, restart it for this one. */
    int had_scan = m->scan_active;
    if (m->scan_active) mlme_scan_cancel(dev);
    log_printf("[WIFI] connection request SSID=%s security=%u scan=%s\n",
               m->ssid, (unsigned)security, had_scan ? "restart" : "idle");
    wifi_bss_t* bss = mlme_find_compatible_bss(st, ssid, ssid_len, security);
    if (bss) {
        mlme_begin_connect(dev, bss);
        return 0;
    }
    wifi_bss_t* any = mlme_find_bss(st, ssid, ssid_len);
    if (any) mlme_log_target_bss(st, any);
    mlme_scan_start_purpose(dev, WIFI_SCAN_PURPOSE_CONNECT);
    return 0;
}

void mlme_disconnect(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev) return;
    mlme_state_t* m = &st->mlme;
    if (m->have_bss && (dev->connected || m->phase == MLME_CONNECTED ||
                        m->phase == MLME_WAIT_M1 || m->phase == MLME_ASSOC_WAIT)) {
        mlme_send_disassoc(dev, WIFI_ST_DISASSOC, 3);
    }
    if (m->scan_active) mlme_scan_cancel(dev);
    dev->connected = 0;
    dev->ssid[0] = '\0';
    dev->ssid_len = 0;
    dev->security = 0;
    dev->rssi = -100;
    rsn_reset(dev);
    if (st->nif.link_up || (st->nif.flags & NEKO_NET_IFACE_RUNNING)) {
        wifi_link_up_changed(st, 0);
    }
    m->phase = MLME_IDLE;
    m->want_connect = 0;
    m->have_bss = 0;
    m->reconnect_attempts = 0;
    st->connecting = 0;
    st->scanning = 0;
}

static void mlme_autoconnect_from_results(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    int count = net_config_known_wifi_count();
    char best_ssid[33];
    uint8_t best_security = 0;
    int best_priority = -0x7fffffff;
    int found = 0;
    memset(best_ssid, 0, sizeof(best_ssid));
    for (int i = 0; i < count && i < WIFI_MAX_KNOWN; i++) {
        char ssid[33];
        int priority = 0, auto_connect = 0, has_pmk = 0;
        uint8_t security = 0, pmk[32];
        memset(ssid, 0, sizeof(ssid));
        if (net_config_known_wifi_get(i, ssid, &priority, &auto_connect,
                                      &security, pmk, &has_pmk) < 0) continue;
        if (!auto_connect || !ssid[0]) continue;
        if (security == NEKO_WIFI_SEC_WPA3_SAE) continue;
        if (security != NEKO_WIFI_SEC_OPEN && !has_pmk) continue;
        wifi_bss_t* bss = mlme_find_compatible_bss(
            st, (const uint8_t*)ssid, (uint8_t)strlen(ssid), security);
        /* Auto-connect only to networks actually heard in this scan, not to
         * stale cache entries retained for the UI/connect path. */
        if (!bss || bss->last_seen_ns < st->mlme.scan_start_ns) continue;
        if (!found || priority > best_priority) {
            found = 1;
            best_priority = priority;
            memset(best_ssid, 0, sizeof(best_ssid));
            memcpy(best_ssid, ssid, 32);
            best_security = security;
        }
    }
    if (!found) return;
    uint8_t pmk[32];
    int has_pmk = 0;
    memset(pmk, 0, sizeof(pmk));
    if (best_security != NEKO_WIFI_SEC_OPEN) {
        (void)net_config_find_wifi(best_ssid, pmk, &has_pmk);
        if (!has_pmk) return;
    }
    log_printf("[WIFI] auto-connecting to known network %s\n", best_ssid);
    (void)wifi_core_connect_pmk(st, best_ssid, best_security, pmk, has_pmk, 1);
    memset(pmk, 0, sizeof(pmk));
}

static void mlme_autoconnect_try(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    mlme_state_t* m = &st->mlme;
    if (m->phase != MLME_IDLE || m->scan_active || st->suppress_auto) return;
    if (now < m->auto_scan_at_ns) return;
    m->auto_scan_at_ns = now + WIFI_AUTO_SCAN_INTERVAL_MS * NET_MS;
    int count = net_config_known_wifi_count();
    if (count <= 0) return;
    int have_auto = 0;
    for (int i = 0; i < count && i < WIFI_MAX_KNOWN; i++) {
        char ssid[33];
        int priority = 0, auto_connect = 0, has_pmk = 0;
        uint8_t security = 0, pmk[32];
        memset(ssid, 0, sizeof(ssid));
        if (net_config_known_wifi_get(i, ssid, &priority, &auto_connect,
                                      &security, pmk, &has_pmk) == 0 &&
            auto_connect) {
            have_auto = 1;
            break;
        }
    }
    if (!have_auto) return;
    m->auto_attempts++;
    log_printf("[WIFI] auto-connect: scanning for known networks (attempt %u)\n",
               (unsigned)m->auto_attempts);
    mlme_scan_start_purpose(dev, WIFI_SCAN_PURPOSE_AUTO);
}

/* ------------------------------------------------------------------ */
/* RX management frames                                               */
/* ------------------------------------------------------------------ */
void mlme_handle_frame(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                       int8_t rssi) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev || !frame || len < 24) return;
    mlme_state_t* m = &st->mlme;
    uint8_t fc0 = frame[0], fc1 = frame[1];
    if ((fc0 & WIFI_FC0_TYPE_MASK) != WIFI_FC0_TYPE_MGMT) return;
    uint8_t subtype = (uint8_t)((fc0 & WIFI_FC0_SUBTYPE_MASK) >> WIFI_FC0_SUBTYPE_SHIFT);
    uint64_t now = cpu_monotonic_ns();
    (void)fc1;
    const uint8_t* addr2 = frame + 10;
    const uint8_t* addr3 = frame + 16;

    if (subtype == WIFI_ST_BEACON || subtype == WIFI_ST_PROBE_RESP) {
        if (len < 24 + 12) return;
        /* Update scan cache for any beacon/probe response we hear. */
        mlme_update_bss(st, frame, len, rssi, subtype == WIFI_ST_PROBE_RESP);
        if (m->have_bss && memcmp(addr3, m->bssid, 6) == 0) {
            if (m->phase == MLME_CONNECTED || m->phase == MLME_WAIT_M1) {
                m->last_beacon_ns = now;
                m->last_rssi = rssi;
                m->beacon_seen++;
                dev->rssi = rssi;
            }
        }
        return;
    }

    if (subtype == WIFI_ST_AUTH) {
        if (len < 30) return;
        if (memcmp(frame + 4, dev->mac, 6) != 0) return;
        if (memcmp(addr2, m->bssid, 6) != 0) return;
        if (m->phase != MLME_AUTH_WAIT) return;
        uint16_t alg = wifi_le16(frame + 24);
        uint16_t seq = wifi_le16(frame + 26);
        uint16_t status = wifi_le16(frame + 28);
        log_printf("[WIFI] auth response alg=%u seq=%u status=%u\n",
                   (unsigned)alg, (unsigned)seq, (unsigned)status);
        if (alg != 0) return;
        if (status != 0) {
            st->last_status = status;
            mlme_fail_connection(dev, -NEKO_EPERM);
            return;
        }
        if (seq != 2) return;
        m->last_status = 0;
        m->auth_ok++;
        mlme_send_assoc_req(dev);
        m->phase = MLME_ASSOC_WAIT;
        m->phase_start_ns = now;
        m->assoc_tries = 1;
        m->phase_deadline_ns = now + (uint64_t)WIFI_ASSOC_TIMEOUT_MS * NET_MS;
        return;
    }

    if (subtype == WIFI_ST_ASSOC_RESP || subtype == WIFI_ST_REASSOC_RESP) {
        if (len < 30) return;
        if (memcmp(frame + 4, dev->mac, 6) != 0) return;
        if (memcmp(addr2, m->bssid, 6) != 0) return;
        if (m->phase != MLME_ASSOC_WAIT && m->phase != MLME_RECONNECT_WAIT)
            return;
        uint16_t status = wifi_le16(frame + 26);
        uint16_t aid = (uint16_t)(wifi_le16(frame + 28) & 0x3fff);
        log_printf("[WIFI] assoc response status=%u aid=%u band=%s\n",
                   (unsigned)status, (unsigned)aid,
                   mlme_channel_is_5g(m->channel) ? "5G" : "2.4G");
        if (status != 0) {
            st->last_status = status;
            mlme_fail_connection(dev, -NEKO_EPERM);
            return;
        }
        if (m->phase != MLME_ASSOC_WAIT) return;
        m->last_status = 0;
        m->assoc_ok++;
        m->assoc_id = (uint16_t)(wifi_le16(frame + 28) & 0x3fff);
        m->last_rssi = rssi;
        st->last_status = 0;
        m->phase = MLME_WAIT_M1;
        m->phase_start_ns = now;
        m->phase_deadline_ns = now + (uint64_t)WIFI_HANDSHAKE_TIMEOUT_MS * NET_MS;
        if (m->security == NEKO_WIFI_SEC_OPEN) {
            dev->connected = 1;
            dev->rssi = rssi;
            memset(dev->ssid, 0, sizeof(dev->ssid));
            memcpy(dev->ssid, m->ssid, 33);
            dev->ssid_len = m->ssid_len;
            dev->security = NEKO_WIFI_SEC_OPEN;
            st->connected_ns = now;
        } else {
            if (!st->rsn.has_pmk) {
                mlme_fail_connection(dev, -NEKO_EINVAL);
                return;
            }
            rsn_handshake_begin(dev);
        }
        return;
    }

    if (subtype == WIFI_ST_DEAUTH || subtype == WIFI_ST_DISASSOC) {
        if (memcmp(addr2, m->bssid, 6) != 0 && memcmp(addr3, m->bssid, 6) != 0)
            return;
        if (m->phase == MLME_AUTH_WAIT || m->phase == MLME_ASSOC_WAIT) {
            mlme_fail_connection(dev, -NEKO_ECONNREFUSED);
        } else if (dev->connected || m->phase == MLME_CONNECTED ||
                   m->phase == MLME_WAIT_M1) {
            mlme_connection_lost(dev);
        }
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Periodic MLME tick (called from wifi_netif_poll / wifi_poll_all)   */
/* ------------------------------------------------------------------ */
void mlme_tick(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !dev) return;
    mlme_state_t* m = &st->mlme;

    if (m->scan_active) mlme_scan_tick(dev, now);

    /* RSN handshake timeouts. */
    rsn_tick(dev, now);

    /* Transition into CONNECTED once the association is fully secured. */
    if (m->phase == MLME_WAIT_M1 && dev->connected) {
        m->phase = MLME_CONNECTED;
        m->last_beacon_ns = now;
        m->reconnect_attempts = 0;
        m->backoff_ms = 0;
        st->connecting = 0;
        st->last_error = 0;
        wifi_link_up_changed(st, 1);
        log_printf("[WIFI] link up: SSID=%s ch=%u band=%s rssi=%d; "
                   "DHCP started, waiting for ICMP verification\n",
                   m->ssid, (unsigned)m->channel,
                   mlme_channel_is_5g(m->channel) ? "5G" : "2.4G",
                   (int)dev->rssi);
    }

    switch (m->phase) {
        case MLME_AUTH_WAIT: {
            if (!m->auth_sent) {
                if (now - m->phase_start_ns >= (uint64_t)WIFI_TUNE_WAIT_MS * NET_MS) {
                    mlme_send_auth(dev);
                    m->auth_sent = 1;
                    m->auth_tries = 1;
                    m->phase_deadline_ns = now +
                        (uint64_t)WIFI_AUTH_TIMEOUT_MS * NET_MS;
                }
            } else if (now >= m->phase_deadline_ns) {
                if (m->auth_tries < 3) {
                    m->auth_tries++;
                    mlme_send_auth(dev);
                    m->phase_deadline_ns = now +
                        (uint64_t)WIFI_AUTH_TIMEOUT_MS * NET_MS;
                } else {
                    mlme_fail_connection(dev, -NEKO_ETIMEDOUT);
                }
            }
            break;
        }
        case MLME_ASSOC_WAIT: {
            if (now >= m->phase_deadline_ns) {
                if (m->assoc_tries < 3) {
                    m->assoc_tries++;
                    mlme_send_assoc_req(dev);
                    m->phase_deadline_ns = now +
                        (uint64_t)WIFI_ASSOC_TIMEOUT_MS * NET_MS;
                } else {
                    mlme_fail_connection(dev, -NEKO_ETIMEDOUT);
                }
            }
            break;
        }
        case MLME_WAIT_M1: {
            if (!dev->connected && now >= m->phase_deadline_ns) {
                mlme_fail_connection(dev, -NEKO_ETIMEDOUT);
            }
            break;
        }
        case MLME_CONNECTED: {
            if (dev->connected) {
                uint64_t timeout = (uint64_t)WIFI_BEACON_TIMEOUT_MS * NET_MS;
                if (m->scan_active) timeout += 3000ULL * NET_MS;
                if (now - m->last_beacon_ns > timeout) {
                    mlme_connection_lost(dev);
                }
            } else {
                mlme_connection_lost(dev);
            }
            break;
        }
        case MLME_RECONNECT_WAIT: {
            if (now >= m->reconnect_at_ns) {
                const uint8_t* qssid = NULL;
                uint8_t qlen = 0;
                uint8_t qsec = st->target_valid ? st->target_security : m->security;
                if (st->target_valid) {
                    qssid = (const uint8_t*)st->target_ssid;
                    qlen = st->target_ssid_len;
                } else if (m->ssid_len) {
                    qssid = (const uint8_t*)m->ssid;
                    qlen = m->ssid_len;
                }
                wifi_bss_t* bss = qssid
                    ? mlme_find_compatible_bss(st, qssid, qlen, qsec) : NULL;
                if (bss) {
                    mlme_begin_connect(dev, bss);
                } else if (st->target_valid) {
                    wifi_bss_t* any = mlme_find_bss(
                        st, (const uint8_t*)st->target_ssid,
                        st->target_ssid_len);
                    if (any) {
                        mlme_log_target_bss(st, any);
                        m->target_incompat_failures++;
                        if (m->target_incompat_failures >= 2) {
                            m->phase = MLME_IDLE;
                            m->want_connect = 0;
                            st->connecting = 0;
                            st->last_error = -NEKO_EAFNOSUPPORT;
                            log_printf("[WIFI] target %s is advertised but "
                                       "not supported by this build; not "
                                       "retrying\n", st->target_ssid);
                            break;
                        }
                    }
                    /* The target was not seen in the last scan (or its
                     * cached entry is not usable): rescan for it. */
                    m->ssid_len = st->target_ssid_len;
                    memset(m->ssid, 0, sizeof(m->ssid));
                    memcpy(m->ssid, st->target_ssid, m->ssid_len);
                    m->security = st->target_security;
                    mlme_scan_start_purpose(dev, WIFI_SCAN_PURPOSE_CONNECT);
                } else {
                    m->phase = MLME_IDLE;
                    m->want_connect = 0;
                    st->connecting = 0;
                }
            }
            break;
        }
        default:
            break;
    }

    if (m->phase == MLME_IDLE) {
        mlme_autoconnect_try(dev, now);
    }
}
