#include "cpanel_internal.h"

#define WIFI_TOP_Y        4
#define WIFI_STATUS_Y     30
#define WIFI_HEADER_Y     46
#define WIFI_LIST_Y       58
#define WIFI_BOTTOM_H     104
#define WIFI_SB_W         14
#define WIFI_SAVED_BTN_H  22

typedef struct {
    int w;
    int h;
    int list_x;
    int list_y;
    int list_w;
    int list_h;
    int list_bottom;
    int rows;
    int scrollbar_x;
    int saved_header_y;
    int saved_box_y;
    int saved_btn_y;
    int status_y;
} wifi_layout_t;

typedef struct {
    int dx;
    int dy;
    int dw;
    int dh;
    int field_y;
    int show_y;
    int auto_y;
    int msg_y;
    int btn_y;
    int btn_w;
    int btn_h;
    int connect_x;
    int cancel_x;
} wifi_modal_layout_t;

static void wifi_layout(int w, int content_h, wifi_layout_t* L) {
    memset(L, 0, sizeof(*L));
    L->w = w;
    L->h = content_h;
    L->list_x = 8;
    L->list_y = WIFI_LIST_Y;
    L->list_w = w - 16;
    if (L->list_w < 200) L->list_w = 200;
    L->list_bottom = content_h - WIFI_BOTTOM_H;
    int min_bottom = L->list_y + 3 * CPANEL_WIFI_ROW_H + 4;
    if (L->list_bottom < min_bottom) L->list_bottom = min_bottom;
    L->list_h = L->list_bottom - L->list_y;
    L->rows = (L->list_h - 4) / CPANEL_WIFI_ROW_H;
    if (L->rows < 1) L->rows = 1;
    L->scrollbar_x = L->list_x + L->list_w - WIFI_SB_W - 1;
    L->saved_header_y = L->list_bottom + 2;
    L->saved_box_y = L->list_bottom + 18;
    L->saved_btn_y = L->list_bottom + 42;
    L->status_y = L->list_bottom + 70;
}

static void wifi_modal_layout(int ww, int wh, wifi_modal_layout_t* M) {
    memset(M, 0, sizeof(*M));
    int dw = ww - 16;
    if (dw > 340) dw = 340;
    if (dw < 260) dw = 260;
    int dh = 198;
    M->dw = dw;
    M->dh = dh;
    M->dx = (ww - dw) / 2;
    if (M->dx < 0) M->dx = 0;
    M->dy = (wh - dh) / 2;
    if (M->dy < CPANEL_TAB_BAR_H) M->dy = CPANEL_TAB_BAR_H;
    M->field_y = M->dy + 76;
    M->show_y = M->dy + 103;
    M->auto_y = M->dy + 123;
    M->msg_y = M->dy + 142;
    M->btn_w = 96;
    M->btn_h = 24;
    M->btn_y = M->dy + dh - 32;
    M->connect_x = M->dx + (dw - (2 * 96 + 8)) / 2;
    M->cancel_x = M->connect_x + 96 + 8;
}

static void wifi_clamp_scroll_row(cpanel_wifi_t* w, const wifi_layout_t* L) {
    int max_row = w->ap_count - L->rows;
    if (max_row < 0) max_row = 0;
    if (w->scroll_row < 0) w->scroll_row = 0;
    if (w->scroll_row > max_row) w->scroll_row = max_row;
}

static const char* wifi_sec_text(uint32_t sec) {
    if (sec == PXE_WIFI_SEC_OPEN) return "Open";
    if (sec == PXE_WIFI_SEC_WPA3_SAE) return "WPA3";
    return "WPA2";
}

static void wifi_sec_colors(uint32_t sec, uint32_t* bg, uint32_t* fg) {
    if (sec == PXE_WIFI_SEC_OPEN) {
        *bg = PXE_COL_LIGHT_GRAY;
        *fg = PXE_COL_BLACK;
    } else if (sec == PXE_WIFI_SEC_WPA3_SAE) {
        *bg = PXE_COL_DARK_MAGENTA;
        *fg = PXE_COL_WHITE;
    } else {
        *bg = PXE_COL_DARK_BLUE;
        *fg = PXE_COL_WHITE;
    }
}

static int wifi_signal_bars(int32_t rssi) {
    if (rssi >= -55) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -78) return 2;
    if (rssi >= -90) return 1;
    return 0;
}

static void wifi_set_status(cpanel_wifi_t* w, int kind, const char* text) {
    w->status_kind = kind;
    cpanel_strlcpy(w->status, sizeof(w->status), text, sizeof(w->status) - 1);
}

static int wifi_refresh_status(cpanel_wifi_t* w) {
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_STATUS);
    if (pxe_net_ctrl(&req) < 0) return 0;

    int enabled = req.wifi_enabled ? 1 : 0;
    uint32_t state = req.result;
    int err = (int32_t)req.mode;
    char ssid[33];
    cpanel_strlcpy(ssid, sizeof(ssid), req.ssid, sizeof(req.ssid) - 1);

    int changed = 0;
    if (enabled != w->wifi_enabled || state != w->link_state ||
        err != w->last_error || req.ip != w->iface_ip ||
        req.netmask != w->iface_netmask || req.gateway != w->iface_gateway ||
        req.dns1 != w->iface_dns1 || req.dns2 != w->iface_dns2 ||
        (w->connected && (req.rssi != w->connected_rssi ||
                          req.channel != w->connected_channel))) {
        changed = 1;
    }
    w->wifi_enabled = enabled;
    w->link_state = state;
    w->last_error = err;
    w->connecting = (state & PXE_WIFI_STATE_CONNECTING) ? 1 : 0;
    w->iface_ip = req.ip;
    w->iface_netmask = req.netmask;
    w->iface_gateway = req.gateway;
    w->iface_dns1 = req.dns1;
    w->iface_dns2 = req.dns2;
    if (ssid[0]) {
        if (strcmp(w->target_ssid, ssid) != 0) changed = 1;
        cpanel_strlcpy(w->target_ssid, sizeof(w->target_ssid),
                       ssid, sizeof(ssid) - 1);
        w->have_target = 1;
    }

    /* Only ONLINE (ICMP ping verified) is considered "connected".  The
     * kernel reports L2 association and IPv4 separately; showing success as
     * soon as WIFI_CONNECT returned was the v26A453d false-positive bug. */
    int online = (state & PXE_WIFI_STATE_ONLINE) != 0;
    if (online && ssid[0]) {
        if (!w->connected || strcmp(w->connected_ssid, ssid) != 0) changed = 1;
        w->connected = 1;
        cpanel_strlcpy(w->connected_ssid, sizeof(w->connected_ssid),
                       ssid, sizeof(ssid) - 1);
        w->connected_rssi = req.rssi;
        w->connected_channel = req.channel;
        w->connected_security = req.security;
    } else {
        if (w->connected) changed = 1;
        w->connected = 0;
        w->connected_ssid[0] = '\0';
    }
    return changed;
}

static void wifi_ip_text(uint32_t ip, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (ip) cpanel_format_ipv4(ip, out, cap);
}

/* Update the bottom status text only on real state transitions so scan and
 * action messages are not overwritten every poll. */
static int wifi_apply_state_message(cpanel_wifi_t* w, uint32_t old_state,
                                    int old_error) {
    uint32_t state = w->link_state;
    if (state == old_state && w->last_error == old_error) return 0;
    char ip[24];
    wifi_ip_text(w->iface_ip, ip, sizeof(ip));
    const char* ssid = w->connected_ssid[0] ? w->connected_ssid
                                            : (w->target_ssid[0] ? w->target_ssid : "?");
    char msg[192];
    int kind = 0;
    if (!w->wifi_enabled) {
        snprintf(msg, sizeof(msg), "%s", w->zh ? "Wi-Fi 已关闭。" : "Wi-Fi is off.");
    } else if (state & PXE_WIFI_STATE_ONLINE) {
        if (ip[0]) {
            snprintf(msg, sizeof(msg),
                     w->zh ? "Wi-Fi 已连接并通过 ICMP ping 验证：%s (IP %s)。"
                           : "Wi-Fi connected and ICMP-verified: %s (IP %s).",
                     ssid, ip);
        } else {
            snprintf(msg, sizeof(msg),
                     w->zh ? "Wi-Fi 已连接并通过 ICMP ping 验证：%s。"
                           : "Wi-Fi connected and ICMP-verified: %s.",
                     ssid);
        }
        kind = 1;
    } else if (state & PXE_WIFI_STATE_L2_CONNECTED) {
        if (state & PXE_WIFI_STATE_IPV4_READY) {
            if (w->last_error < 0) {
                snprintf(msg, sizeof(msg),
                         w->zh ? "已关联 %s 并获取 IP %s，但 ping 验证失败 (错误 %d)。"
                               : "Associated to %s with IP %s, but ping verification failed (%d).",
                         ssid, ip[0] ? ip : "?", w->last_error);
                kind = 2;
            } else {
                snprintf(msg, sizeof(msg),
                         w->zh ? "已关联 %s 并获取 IP %s，正在等待 ICMP ping 验证..."
                               : "Associated to %s with IP %s; waiting for ICMP ping verification...",
                         ssid, ip[0] ? ip : "?");
            }
        } else {
            snprintf(msg, sizeof(msg),
                     w->zh ? "已关联 %s，正在通过 DHCP 获取 IP..."
                           : "Associated to %s; waiting for a DHCP address...",
                     ssid);
        }
    } else if (state & PXE_WIFI_STATE_CONNECTING) {
        snprintf(msg, sizeof(msg),
                 w->zh ? "正在连接 %s：认证 / 关联 / RSN 握手中..."
                       : "Connecting to %s: auth / assoc / RSN handshake...",
                 ssid);
    } else if (old_state & PXE_WIFI_STATE_CONNECTING) {
        if (w->last_error < 0) {
            snprintf(msg, sizeof(msg),
                     w->zh ? "连接 %s 失败 (错误 %d)。"
                           : "Connection to %s failed (error %d).",
                     ssid, w->last_error);
            kind = 2;
        } else {
            snprintf(msg, sizeof(msg),
                     w->zh ? "连接 %s 已取消或断开。" : "Connection to %s was cancelled or dropped.",
                     ssid);
            kind = 2;
        }
    } else if (old_state & (PXE_WIFI_STATE_ONLINE | PXE_WIFI_STATE_L2_CONNECTED)) {
        snprintf(msg, sizeof(msg), "%s", w->zh ? "Wi-Fi 连接已断开。" : "Wi-Fi disconnected.");
        kind = 2;
    } else {
        return 0;
    }
    wifi_set_status(w, kind, msg);
    return 1;
}

static void wifi_connection_line(const cpanel_wifi_t* w, char* out, size_t cap,
                                 uint32_t* color) {
    char ip[24];
    wifi_ip_text(w->iface_ip, ip, sizeof(ip));
    const char* ssid = w->connected_ssid[0] ? w->connected_ssid
                                            : (w->target_ssid[0] ? w->target_ssid : "?");
    uint32_t col = PXE_COL_DARK_GRAY;
    if (!w->wifi_enabled) {
        snprintf(out, cap, "%s", w->zh ? "Wi-Fi 已关闭" : "Wi-Fi is off");
        col = PXE_COL_BROWN;
    } else if (w->link_state & PXE_WIFI_STATE_ONLINE) {
        if (ip[0]) {
            snprintf(out, cap,
                     w->zh ? "已连接: %s (IP %s, 信号 %d dBm, 信道 %u, ping 成功)"
                           : "Connected: %s (IP %s, %d dBm, ch %u, ping OK)",
                     ssid, ip, (int)w->connected_rssi,
                     (unsigned)w->connected_channel);
        } else {
            snprintf(out, cap,
                     w->zh ? "已连接: %s (信号 %d dBm, 信道 %u, ping 成功)"
                           : "Connected: %s (%d dBm, ch %u, ping OK)",
                     ssid, (int)w->connected_rssi,
                     (unsigned)w->connected_channel);
        }
        col = PXE_COL_DARK_GREEN;
    } else if (w->link_state & PXE_WIFI_STATE_L2_CONNECTED) {
        if (w->link_state & PXE_WIFI_STATE_IPV4_READY) {
            snprintf(out, cap,
                     w->zh ? "网络验证中: %s (IP %s, 等待 ping 响应)"
                           : "Verifying network: %s (IP %s, waiting for ping)",
                     ssid, ip[0] ? ip : "?");
        } else {
            snprintf(out, cap,
                     w->zh ? "正在获取 IP: %s (已关联，等待 DHCP)"
                           : "Getting IP: %s (associated, waiting for DHCP)",
                     ssid);
        }
        col = PXE_COL_DARK_BLUE;
    } else if (w->link_state & PXE_WIFI_STATE_CONNECTING) {
        snprintf(out, cap, w->zh ? "正在连接: %s ..." : "Connecting: %s ...", ssid);
        col = PXE_COL_DARK_BLUE;
    } else if (w->last_error < 0 && w->target_ssid[0]) {
        snprintf(out, cap,
                 w->zh ? "连接失败: %s (错误 %d)" : "Connection failed: %s (error %d)",
                 ssid, w->last_error);
        col = PXE_COL_DARK_RED;
    } else {
        snprintf(out, cap, "%s", w->zh ? "未连接" : "Not connected");
    }
    if (color) *color = col;
}

static void wifi_refresh_known(cpanel_wifi_t* w) {
    w->known_count = 0;
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_KNOWN);
    req.index = 0;
    if (pxe_net_ctrl(&req) < 0) {
        w->known_sel = 0;
        return;
    }
    uint32_t count = req.count;
    if (count == 0 && req.ssid[0]) count = 1;
    if (count > CPANEL_WIFI_MAX_KNOWN) count = CPANEL_WIFI_MAX_KNOWN;
    for (uint32_t i = 0; i < count; i++) {
        if (i > 0) {
            pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_KNOWN);
            req.index = i;
            if (pxe_net_ctrl(&req) < 0) break;
        }
        char ssid[33];
        cpanel_strlcpy(ssid, sizeof(ssid), req.ssid, sizeof(req.ssid) - 1);
        if (!ssid[0]) break;
        cpanel_wifi_known_t* k = &w->known[w->known_count];
        memset(k, 0, sizeof(*k));
        cpanel_strlcpy(k->ssid, sizeof(k->ssid), ssid, sizeof(ssid) - 1);
        k->priority = req.priority;
        k->auto_connect = req.auto_connect;
        k->security = req.security;
        w->known_count++;
    }
    if (w->known_sel < 0) w->known_sel = 0;
    if (w->known_sel >= w->known_count) {
        w->known_sel = w->known_count > 0 ? w->known_count - 1 : 0;
    }
}

static void wifi_refresh_known_select(cpanel_wifi_t* w, const char* keep_ssid) {
    wifi_refresh_known(w);
    if (keep_ssid && keep_ssid[0]) {
        for (int i = 0; i < w->known_count; i++) {
            if (strcmp(w->known[i].ssid, keep_ssid) == 0) {
                w->known_sel = i;
                break;
            }
        }
    }
    if (w->known_sel < 0) w->known_sel = 0;
    if (w->known_sel >= w->known_count) {
        w->known_sel = w->known_count > 0 ? w->known_count - 1 : 0;
    }
}

static void wifi_sync_scan_state(cpanel_wifi_t* w);
static void wifi_start_scan(cpanel_wifi_t* w);

void cpanel_wifi_init(cpanel_wifi_t* w, int zh) {
    memset(w, 0, sizeof(*w));
    w->zh = zh;
    w->auto_connect = 1;
    w->known_sel = 0;
    cpanel_edit_init(&w->password, "", 64);
    wifi_set_status(w, 0, zh ? "就绪" : "Ready");
    wifi_refresh_status(w);
    wifi_refresh_known(w);
    wifi_sync_scan_state(w);
    w->status_poll_ns = pxe_get_time_ns();
}

void cpanel_wifi_on_show(cpanel_wifi_t* w) {
    char keep[33];
    keep[0] = '\0';
    if (w->known_count > 0 && w->known_sel >= 0 && w->known_sel < w->known_count) {
        cpanel_strlcpy(keep, sizeof(keep), w->known[w->known_sel].ssid, sizeof(keep) - 1);
    }
    uint32_t old_state = w->link_state;
    int old_error = w->last_error;
    (void)wifi_refresh_status(w);
    wifi_apply_state_message(w, old_state, old_error);
    wifi_refresh_known_select(w, keep);
    wifi_sync_scan_state(w);
    /* Opening the Wi-Fi page is expected to discover nearby networks without
     * requiring a separate Refresh click.  Kernel scan results are kept in
     * cache, so the list stays visible while this background scan runs. */
    if (w->wifi_enabled && !w->scanning && !w->connecting &&
        !(w->link_state & (PXE_WIFI_STATE_L2_CONNECTED |
                           PXE_WIFI_STATE_CONNECTING))) {
        uint64_t now = pxe_get_time_ns();
        if (w->ap_count == 0 || w->scan_completed_ns == 0 ||
            (now >= w->scan_completed_ns &&
             now - w->scan_completed_ns > 10ULL * 1000000000ULL)) {
            wifi_start_scan(w);
        }
    }
    w->status_poll_ns = pxe_get_time_ns();
}

static void wifi_add_ap(cpanel_wifi_t* w, const pxe_net_ctrl_t* req) {
    char ssid[33];
    cpanel_strlcpy(ssid, sizeof(ssid), req->ssid, sizeof(req->ssid) - 1);
    if (!ssid[0]) return;
    for (int i = 0; i < w->ap_count; i++) {
        if (strcmp(w->aps[i].ssid, ssid) == 0) {
            if (req->rssi > w->aps[i].rssi) {
                w->aps[i].rssi = req->rssi;
                w->aps[i].channel = req->channel;
                w->aps[i].security = req->security;
            }
            return;
        }
    }
    if (w->ap_count >= CPANEL_WIFI_MAX_AP) return;
    cpanel_wifi_ap_t* ap = &w->aps[w->ap_count++];
    memset(ap, 0, sizeof(*ap));
    cpanel_strlcpy(ap->ssid, sizeof(ap->ssid), ssid, sizeof(ssid) - 1);
    ap->security = req->security;
    ap->rssi = req->rssi;
    ap->channel = req->channel;
}

static void wifi_sort_aps(cpanel_wifi_t* w) {
    for (int i = 1; i < w->ap_count; i++) {
        cpanel_wifi_ap_t key = w->aps[i];
        int j = i - 1;
        while (j >= 0 && w->aps[j].rssi < key.rssi) {
            w->aps[j + 1] = w->aps[j];
            j--;
        }
        w->aps[j + 1] = key;
    }
}

#define WIFI_SCAN_POLL_NS     150000000ULL   /* 150 ms between kernel polls */
#define WIFI_SCAN_TIMEOUT_NS  25000000000ULL /* 25 s safety timeout */
#define WIFI_STATUS_POLL_NS   200000000ULL   /* WIFI_STATUS progress poll */

static void wifi_finish_scan(cpanel_wifi_t* w) {
    w->scanning = 0;
    w->scan_completed_ns = pxe_get_time_ns();
    wifi_sort_aps(w);
    w->scroll_row = 0;
    if (w->ap_count == 0) {
        wifi_set_status(w, 1, w->zh ? "扫描完成，未发现热点。"
                                    : "Scan complete: no networks found.");
    } else {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 w->zh ? "扫描完成，找到 %d 个热点。" : "Scan complete: %d networks found.",
                 w->ap_count);
        wifi_set_status(w, 1, msg);
    }
}

/* Pull the current scan table and in-progress flag from the kernel.
 * Returns 0 on success, or negative error code if the syscall itself failed. */
static int wifi_pull_scan_results(cpanel_wifi_t* w, int* out_scanning) {
    if (out_scanning) *out_scanning = 0;
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_SCAN_GET);
    req.index = 0;
    int rc = pxe_net_ctrl(&req);
    int still_scanning = req.result ? 1 : 0;
    uint32_t total = req.count;
    if (out_scanning) *out_scanning = still_scanning;

    /* When the kernel scan has just started (count == 0), WIFI_SCAN_GET
     * returns -ENOENT (-2) while still writing req.count and req.result
     * (scanning flag) back to user space. */
    if (rc < 0 && total == 0) {
        if (still_scanning || rc == -2) {
            w->ap_count = 0;
            w->scan_total = 0;
            w->scan_index = 0;
            return 0;
        }
        return rc;
    }

    if (total > 64u) total = 64u;
    w->ap_count = 0;
    if (rc >= 0 && total > 0) {
        wifi_add_ap(w, &req);
    }
    for (uint32_t i = 1; i < total; i++) {
        pxe_net_ctrl_t item;
        pxe_net_ctrl_init(&item, PXE_NET_CTRL_WIFI_SCAN_GET);
        item.index = i;
        int irc = pxe_net_ctrl(&item);
        if (irc < 0) break;
        if (item.result) {
            still_scanning = 1;
            if (out_scanning) *out_scanning = 1;
        }
        wifi_add_ap(w, &item);
    }
    wifi_sort_aps(w);
    w->scan_total = total;
    w->scan_index = (uint32_t)w->ap_count;
    return 0;
}

static void wifi_sync_scan_state(cpanel_wifi_t* w) {
    if (!w->wifi_enabled) return;
    int still_scanning = 0;
    if (wifi_pull_scan_results(w, &still_scanning) < 0) return;
    if (still_scanning) {
        if (!w->scanning) {
            uint64_t now = pxe_get_time_ns();
            w->scanning = 1;
            w->scan_started_ns = now;
            w->scan_last_poll_ns = now;
        }
        if (w->ap_count > 0) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     w->zh ? "正在扫描热点... (已发现 %d 个)"
                           : "Scanning for networks... (%d found)",
                     w->ap_count);
            wifi_set_status(w, 0, msg);
        } else {
            wifi_set_status(w, 0, w->zh ? "正在扫描热点..." : "Scanning for networks...");
        }
    } else if (w->ap_count > 0) {
        w->scanning = 0;
        char msg[160];
        snprintf(msg, sizeof(msg),
                 w->zh ? "扫描完成，找到 %d 个热点。" : "Scan complete: %d networks found.",
                 w->ap_count);
        wifi_set_status(w, 1, msg);
    }
}

static void wifi_start_scan(cpanel_wifi_t* w) {
    if (!w->wifi_enabled) {
        wifi_set_status(w, 2, w->zh ? "请先开启 Wi-Fi。" : "Enable Wi-Fi first.");
        return;
    }
    if (w->scanning) return;

    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_SCAN);
    int rc = pxe_net_ctrl(&req);
    char msg[160];
    if (rc < 0) {
        w->scanning = 0;
        snprintf(msg, sizeof(msg),
                 w->zh ? "扫描失败 (错误 %d)。" : "Scan failed (error %d).", rc);
        wifi_set_status(w, 2, msg);
        return;
    }
    /* Kernel Wi-Fi scanning runs asynchronously in net-worker across channels.
     * Keep scanning=1 until WIFI_SCAN_GET reports result==0, rather than
     * treating the initial count==0 as an empty completed scan. */
    w->scan_total = req.count;
    w->scan_index = 0;
    w->scan_completed_ns = 0;
    w->scanning = 1;
    w->scan_started_ns = pxe_get_time_ns();
    w->scan_last_poll_ns = 0;
    wifi_set_status(w, 0, w->zh ? "正在扫描热点..." : "Scanning for networks...");

    if (req.result == 0 && req.count > 0) {
        int still_scanning = 0;
        if (wifi_pull_scan_results(w, &still_scanning) == 0 && !still_scanning) {
            wifi_finish_scan(w);
        }
    }
}

int cpanel_wifi_tick(cpanel_wifi_t* w) {
    int dirty = 0;
    uint64_t now = pxe_get_time_ns();
    if (w->status_poll_ns == 0 || now < w->status_poll_ns ||
        now - w->status_poll_ns >= WIFI_STATUS_POLL_NS) {
        w->status_poll_ns = now;
        uint32_t old_state = w->link_state;
        int old_error = w->last_error;
        if (wifi_refresh_status(w)) dirty = 1;
        if (wifi_apply_state_message(w, old_state, old_error)) dirty = 1;
    }
    if (!w->scanning) return dirty;
    if (w->scan_last_poll_ns != 0 &&
        now >= w->scan_last_poll_ns &&
        now - w->scan_last_poll_ns < WIFI_SCAN_POLL_NS) {
        return dirty;
    }
    w->scan_last_poll_ns = now;

    int prev_count = w->ap_count;
    int still_scanning = 0;
    int rc = wifi_pull_scan_results(w, &still_scanning);
    if (rc < 0) {
        w->scanning = 0;
        char msg[160];
        snprintf(msg, sizeof(msg),
                 w->zh ? "读取扫描结果失败 (错误 %d)。"
                       : "Failed to read scan results (error %d).", rc);
        wifi_set_status(w, 2, msg);
        return 1;
    }
    if (!still_scanning ||
        (now >= w->scan_started_ns &&
         now - w->scan_started_ns >= WIFI_SCAN_TIMEOUT_NS)) {
        wifi_finish_scan(w);
        return 1;
    }
    if (w->ap_count != prev_count) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 w->zh ? "正在扫描热点... (已发现 %d 个)"
                       : "Scanning for networks... (%d found)",
                 w->ap_count);
        wifi_set_status(w, 0, msg);
        return 1;
    }
    return dirty;
}

static void wifi_toggle_enabled(cpanel_wifi_t* w) {
    int want = w->wifi_enabled ? 0 : 1;
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_ENABLE);
    req.wifi_enabled = (uint32_t)want;
    int rc = pxe_net_ctrl(&req);
    char msg[128];
    if (rc >= 0) {
        w->wifi_enabled = want;
        if (!want) {
            w->scanning = 0;
            w->connected = 0;
            w->connected_ssid[0] = '\0';
            w->connecting = 0;
            w->link_state = 0;
            w->last_error = 0;
            w->have_target = 0;
            w->target_ssid[0] = '\0';
            w->iface_ip = w->iface_netmask = w->iface_gateway = 0;
            w->iface_dns1 = w->iface_dns2 = 0;
        } else {
            (void)wifi_refresh_status(w);
            if (!w->scanning && !w->connecting &&
                !(w->link_state & (PXE_WIFI_STATE_L2_CONNECTED |
                                   PXE_WIFI_STATE_CONNECTING))) {
                wifi_start_scan(w);
            }
        }
        wifi_set_status(w, 1, want ? (w->zh ? "Wi-Fi 已开启。" : "Wi-Fi enabled.")
                                   : (w->zh ? "Wi-Fi 已关闭。" : "Wi-Fi disabled."));
    } else {
        snprintf(msg, sizeof(msg),
                 w->zh ? "切换 Wi-Fi 开关失败 (错误 %d)。"
                       : "Failed to toggle Wi-Fi (error %d).", rc);
        wifi_set_status(w, 2, msg);
    }
}

static void wifi_open_modal(cpanel_wifi_t* w, int ap_idx) {
    if (ap_idx < 0 || ap_idx >= w->ap_count) return;
    w->modal = 1;
    w->modal_ap = ap_idx;
    cpanel_edit_init(&w->password, "", 64);
    w->password.focused = 1;
    w->show_plain = 0;
    w->auto_connect = 1;
    w->modal_msg[0] = '\0';
}

static void wifi_close_modal(cpanel_wifi_t* w) {
    w->modal = 0;
    w->password.focused = 0;
}

static void wifi_do_connect(cpanel_wifi_t* w) {
    if (w->modal_ap < 0 || w->modal_ap >= w->ap_count) {
        wifi_close_modal(w);
        return;
    }
    cpanel_wifi_ap_t ap = w->aps[w->modal_ap];

    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_CONNECT);
    cpanel_strlcpy(req.ssid, sizeof(req.ssid), ap.ssid, sizeof(ap.ssid) - 1);
    cpanel_strlcpy(req.password, sizeof(req.password), w->password.text,
                   CPANEL_EDIT_MAX - 1);
    req.security = ap.security;
    req.auto_connect = w->auto_connect ? 1u : 0u;
    req.remember = w->auto_connect ? 1u : 0u;
    req.wpa2_sha256 = (ap.security == PXE_WIFI_SEC_WPA2_SHA256) ? 1u : 0u;
    int rc = pxe_net_ctrl(&req);
    char msg[192];
    if (rc >= 0) {
        uint32_t old_state = w->link_state;
        int old_error = w->last_error;
        wifi_close_modal(w);
        w->connecting = 1;
        w->last_error = 0;
        w->have_target = 1;
        cpanel_strlcpy(w->target_ssid, sizeof(w->target_ssid),
                       ap.ssid, sizeof(ap.ssid) - 1);
        (void)wifi_refresh_status(w);
        if (!wifi_apply_state_message(w, old_state, old_error)) {
            snprintf(msg, sizeof(msg),
                     w->zh ? "正在连接 %s：认证 / 关联 / RSN 握手中，等待 ping 验证..."
                           : "Connecting to %s: auth / assoc / RSN handshake, waiting for ping...",
                     ap.ssid);
            wifi_set_status(w, 0, msg);
        }
        wifi_refresh_known_select(w, ap.ssid);
    } else {
        snprintf(w->modal_msg, sizeof(w->modal_msg),
                 w->zh ? "连接失败 (错误 %d)。" : "Connect failed (error %d).", rc);
        snprintf(msg, sizeof(msg), "%s", w->modal_msg);
        wifi_set_status(w, 2, msg);
    }
}

static void wifi_priority_change(cpanel_wifi_t* w, int delta) {
    if (w->known_count <= 0) return;
    if (w->known_sel < 0) w->known_sel = 0;
    if (w->known_sel >= w->known_count) w->known_sel = w->known_count - 1;
    cpanel_wifi_known_t* k = &w->known[w->known_sel];
    uint32_t old_prio = k->priority;
    int np = (int)old_prio + delta;
    if (np < 0) np = 0;
    if (np > CPANEL_WIFI_PRIO_MAX) np = CPANEL_WIFI_PRIO_MAX;
    if ((uint32_t)np == old_prio) return;

    char ssid[33];
    cpanel_strlcpy(ssid, sizeof(ssid), k->ssid, sizeof(k->ssid) - 1);
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_SET_PRIORITY);
    cpanel_strlcpy(req.ssid, sizeof(req.ssid), ssid, sizeof(ssid) - 1);
    req.priority = (uint32_t)np;
    int rc = pxe_net_ctrl(&req);
    char msg[192];
    if (rc >= 0) {
        wifi_refresh_known_select(w, ssid);
        snprintf(msg, sizeof(msg),
                 w->zh ? "已将 %s 的优先级设为 %d。" : "Priority for %s set to %d.",
                 ssid, np);
        wifi_set_status(w, 1, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 w->zh ? "调整优先级失败 (错误 %d)。" : "Failed to change priority (error %d).",
                 rc);
        wifi_set_status(w, 2, msg);
    }
}

static void wifi_forget(cpanel_wifi_t* w) {
    if (w->known_count <= 0) return;
    if (w->known_sel < 0) w->known_sel = 0;
    if (w->known_sel >= w->known_count) w->known_sel = w->known_count - 1;
    char ssid[33];
    cpanel_strlcpy(ssid, sizeof(ssid), w->known[w->known_sel].ssid,
                   sizeof(w->known[w->known_sel].ssid) - 1);
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_WIFI_FORGET);
    cpanel_strlcpy(req.ssid, sizeof(req.ssid), ssid, sizeof(ssid) - 1);
    int rc = pxe_net_ctrl(&req);
    char msg[192];
    if (rc >= 0) {
        wifi_refresh_status(w);
        wifi_refresh_known_select(w, NULL);
        snprintf(msg, sizeof(msg),
                 w->zh ? "已忘记网络 %s。" : "Forgot network %s.", ssid);
        wifi_set_status(w, 1, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 w->zh ? "忘记网络失败 (错误 %d)。" : "Failed to forget network (error %d).",
                 rc);
        wifi_set_status(w, 2, msg);
    }
}

static void wifi_draw_center_msg(const pxe_win_surface_t* surf, const wifi_layout_t* L,
                                 const char* text, uint32_t color) {
    int maxw = L->list_w - 12;
    int tw = pxe_text_width_small(text);
    int x = L->list_x + (L->list_w - tw) / 2;
    if (x < L->list_x + 6) x = L->list_x + 6;
    if (tw > maxw) tw = maxw;
    int y = L->list_y + L->list_h / 2 - 6;
    cpanel_draw_text_clipped(surf, x, y, maxw, text, color, 1);
}

static void wifi_draw_checkbox(const pxe_win_surface_t* surf, int x, int y,
                               int checked, const char* label) {
    pxe_fill_rect(surf, x, y, 12, 12, PXE_COL_WHITE);
    pxe_draw_rect(surf, x, y, 12, 12, PXE_COL_DARK_GRAY);
    if (checked) {
        pxe_fill_rect(surf, x + 3, y + 3, 6, 6, PXE_COL_DARK_BLUE);
    }
    pxe_draw_text_small(surf, x + 18, cpanel_text_y(y, 12, label, 1),
                        label, PXE_COL_BLACK);
}

void cpanel_wifi_render(cpanel_wifi_t* w, const pxe_win_surface_t* surf) {
    wifi_layout_t L;
    wifi_layout(surf->width, surf->height, &L);
    wifi_clamp_scroll_row(w, &L);
    w->visible_rows = L.rows;

    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, pxe_ui_window_bg(surf));

    /* Top controls: Wi-Fi toggle + Scan button */
    pxe_draw_text_small(surf, 10, cpanel_text_y(WIFI_TOP_Y, 20, "Wi-Fi", 1),
                        "Wi-Fi:", PXE_COL_BLACK);
    const char* toggle_lbl = w->wifi_enabled
        ? (w->zh ? "已开启" : "Enabled")
        : (w->zh ? "已关闭" : "Disabled");
    cpanel_draw_toggle(surf, 52, WIFI_TOP_Y, 84, 20, toggle_lbl, w->wifi_enabled);

    int scan_w = 94;
    int scan_x = surf->width - 10 - scan_w;
    const char* scan_lbl = w->scanning
        ? (w->zh ? "扫描中..." : "Scanning...")
        : (w->zh ? "扫描热点" : "Scan");
    pxe_draw_button(surf, scan_x, WIFI_TOP_Y, scan_w, 22, scan_lbl, 0,
                    w->scanning ? 0 : 1);

    /* Connection status line */
    {
        char st[192];
        uint32_t col = PXE_COL_DARK_GRAY;
        wifi_connection_line(w, st, sizeof(st), &col);
        cpanel_draw_text_clipped(surf, 10, WIFI_STATUS_Y, surf->width - 20,
                                 st, col, 1);
    }

    /* Hotspot list header */
    {
        char hdr[64];
        snprintf(hdr, sizeof(hdr),
                 w->zh ? "可用网络 (%d)" : "Available Networks (%d)", w->ap_count);
        pxe_draw_text_small(surf, 10, WIFI_HEADER_Y, hdr, PXE_COL_BLACK);
        if (w->scanning) {
            char sp[64];
            if (w->ap_count > 0) {
                snprintf(sp, sizeof(sp),
                         w->zh ? "扫描中 (已发现 %d)" : "Scanning (%d found)",
                         w->ap_count);
            } else {
                snprintf(sp, sizeof(sp), "%s", w->zh ? "扫描中..." : "Scanning...");
            }
            int tw = pxe_text_width_small(sp);
            pxe_draw_text_small(surf, surf->width - 10 - tw, WIFI_HEADER_Y,
                                sp, PXE_COL_DARK_BLUE);
        }
    }

    /* Hotspot list box */
    pxe_draw_bevel_box(surf, L.list_x, L.list_y, L.list_w, L.list_h, 1,
                       PXE_COL_WHITE);

    if (!w->wifi_enabled && w->ap_count == 0) {
        wifi_draw_center_msg(surf, &L,
                             w->zh ? "Wi-Fi 已关闭，点击左上角开关开启"
                                   : "Wi-Fi is off. Use the switch to enable it.",
                             PXE_COL_DARK_GRAY);
    } else if (w->ap_count == 0) {
        if (w->scanning) {
            wifi_draw_center_msg(surf, &L,
                                 w->zh ? "正在扫描热点..." : "Scanning for networks...",
                                 PXE_COL_DARK_BLUE);
        } else {
            wifi_draw_center_msg(surf, &L,
                                 w->zh ? "暂无热点，点击“扫描热点”"
                                       : "No networks yet. Click Scan.",
                                 PXE_COL_DARK_GRAY);
        }
    } else {
        int has_sb = (w->ap_count > L.rows);
        if (has_sb) {
            pxe_draw_scrollbar(surf, L.scrollbar_x, L.list_y + 1, WIFI_SB_W,
                               L.list_h - 2, w->scroll_row, L.rows, w->ap_count);
        }
        int sb_reserve = has_sb ? (WIFI_SB_W + 2) : 0;
        int right = L.list_x + L.list_w - 6 - sb_reserve;
        int ch_w = 30;
        int ch_x = right - ch_w;
        int badge_w = 46;
        int badge_x = ch_x - 4 - badge_w;
        int dbm_w = 48;
        int dbm_x = badge_x - 4 - dbm_w;
        int bars_w = 20;
        int bars_x = dbm_x - 4 - bars_w;
        int ssid_x = L.list_x + 7;
        int ssid_w = bars_x - ssid_x - 6;
        if (ssid_w < 50) ssid_w = 50;

        for (int i = 0; i < L.rows; i++) {
            int idx = w->scroll_row + i;
            if (idx >= w->ap_count) break;
            const cpanel_wifi_ap_t* ap = &w->aps[idx];
            int ry = L.list_y + 2 + i * CPANEL_WIFI_ROW_H;
            int is_conn = (w->connected && w->connected_ssid[0] &&
                           strcmp(ap->ssid, w->connected_ssid) == 0);

            uint32_t ssid_col = is_conn ? PXE_COL_DARK_GREEN : PXE_COL_BLACK;
            cpanel_draw_text_clipped(surf, ssid_x, ry + 2, ssid_w,
                                     ap->ssid, ssid_col, 1);
            if (is_conn) {
                pxe_draw_text_small(surf, ssid_x, ry + 15,
                                    w->zh ? "● 已连接" : "Connected",
                                    PXE_COL_DARK_GREEN);
            }

            /* Signal bars */
            int filled = wifi_signal_bars(ap->rssi);
            int bottom = ry + CPANEL_WIFI_ROW_H / 2 + 6;
            for (int b = 0; b < 4; b++) {
                int bh = 4 + b * 3;
                uint32_t col = (b < filled) ? PXE_COL_DARK_GREEN : PXE_COL_DARK_GRAY;
                pxe_fill_rect(surf, bars_x + b * 5, bottom - bh, 3, bh, col);
            }

            /* dBm text */
            char dbm[24];
            snprintf(dbm, sizeof(dbm), "%d dBm", (int)ap->rssi);
            pxe_draw_text_small(surf, dbm_x, ry + (CPANEL_WIFI_ROW_H - 7) / 2,
                                dbm, PXE_COL_BLACK);

            /* Security badge */
            uint32_t bg = PXE_COL_DARK_BLUE, fg = PXE_COL_WHITE;
            wifi_sec_colors(ap->security, &bg, &fg);
            int by = ry + (CPANEL_WIFI_ROW_H - 14) / 2;
            pxe_fill_rect(surf, badge_x, by, badge_w, 14, bg);
            pxe_draw_rect(surf, badge_x, by, badge_w, 14, PXE_COL_DARK_GRAY);
            const char* sec = wifi_sec_text(ap->security);
            int tw = pxe_text_width_small(sec);
            pxe_draw_text_small(surf, badge_x + (badge_w - tw) / 2, by + 3,
                                sec, fg);

            /* Channel */
            char chb[16];
            snprintf(chb, sizeof(chb), "CH %u", (unsigned)ap->channel);
            int cw = pxe_text_width_small(chb);
            if (cw > ch_w) cw = ch_w;
            pxe_draw_text_small(surf, ch_x + (ch_w - cw) / 2,
                                ry + (CPANEL_WIFI_ROW_H - 7) / 2,
                                chb, PXE_COL_DARK_BLUE);

            if (i + 1 < L.rows && idx + 1 < w->ap_count) {
                pxe_draw_hline(surf, L.list_x + 3, ry + CPANEL_WIFI_ROW_H - 1,
                               L.list_w - 6, PXE_COL_LIGHT_GRAY);
            }
        }
    }

    /* Saved networks header and current entry */
    {
        char shdr[64];
        snprintf(shdr, sizeof(shdr),
                 w->zh ? "已保存网络 (%d)" : "Saved Networks (%d)", w->known_count);
        pxe_draw_text_small(surf, 10, L.saved_header_y, shdr, PXE_COL_BLACK);

        pxe_draw_bevel_box(surf, 8, L.saved_box_y, surf->width - 16, 20, 1,
                           PXE_COL_WHITE);
        int has_kn = (w->known_count > 0);
        uint32_t arrow_col = (w->known_count > 1) ? PXE_COL_BLACK : PXE_COL_DARK_GRAY;
        pxe_draw_text_small(surf, 14, cpanel_text_y(L.saved_box_y, 20, "<", 1),
                            "<", arrow_col);
        pxe_draw_text_small(surf, surf->width - 22,
                            cpanel_text_y(L.saved_box_y, 20, ">", 1),
                            ">", arrow_col);
        char kb[192];
        if (has_kn) {
            if (w->known_sel < 0) w->known_sel = 0;
            if (w->known_sel >= w->known_count) w->known_sel = w->known_count - 1;
            const cpanel_wifi_known_t* k = &w->known[w->known_sel];
            snprintf(kb, sizeof(kb),
                     w->zh ? "%s   优先级 %u   %s" : "%s   priority %u   %s",
                     k->ssid, (unsigned)k->priority,
                     k->auto_connect ? (w->zh ? "自动连接" : "auto-connect")
                                     : (w->zh ? "手动连接" : "manual"));
        } else {
            snprintf(kb, sizeof(kb), "%s",
                     w->zh ? "暂无已保存网络" : "No saved networks");
        }
        int avail = surf->width - 16 - 48;
        int ktw = pxe_text_width_small(kb);
        int kx = 32;
        if (ktw < avail) kx = 32 + (avail - ktw) / 2;
        cpanel_draw_text_clipped(surf, kx,
                                 cpanel_text_y(L.saved_box_y, 20, kb, 1),
                                 avail, kb,
                                 has_kn ? PXE_COL_BLACK : PXE_COL_DARK_GRAY, 1);
    }

    /* Saved network action buttons */
    {
        const char* bl[3];
        if (w->zh) {
            bl[0] = "优先级 -";
            bl[1] = "优先级 +";
            bl[2] = "忘记";
        } else {
            bl[0] = "Priority -";
            bl[1] = "Priority +";
            bl[2] = "Forget";
        }
        int gap = 6;
        int bw = (surf->width - 16 - 2 * gap) / 3;
        if (bw < 40) bw = 40;
        int bx0 = 8;
        int bx1 = bx0 + bw + gap;
        int bx2 = bx1 + bw + gap;
        int en = (w->known_count > 0) ? 1 : 0;
        pxe_draw_button(surf, bx0, L.saved_btn_y, bw, WIFI_SAVED_BTN_H,
                        bl[0], 0, en);
        pxe_draw_button(surf, bx1, L.saved_btn_y, bw, WIFI_SAVED_BTN_H,
                        bl[1], 0, en);
        pxe_draw_button(surf, bx2, L.saved_btn_y, bw, WIFI_SAVED_BTN_H,
                        bl[2], 0, en);
    }

    /* Status text */
    {
        uint32_t col = PXE_COL_DARK_BLUE;
        if (w->status_kind == 1) col = PXE_COL_DARK_GREEN;
        else if (w->status_kind == 2) col = PXE_COL_DARK_RED;
        cpanel_draw_text_wrapped(surf, 10, L.status_y, surf->width - 20, 2,
                                 w->status, col);
    }
}

void cpanel_wifi_render_modal(const cpanel_wifi_t* w, const pxe_win_surface_t* surf) {
    wifi_modal_layout_t M;
    wifi_modal_layout(surf->width, surf->height, &M);

    pxe_draw_bevel_box(surf, M.dx, M.dy, M.dw, M.dh, 0, PXE_COL_LIGHT_GRAY);
    pxe_fill_rect(surf, M.dx + 2, M.dy + 2, M.dw - 4, 18, PXE_COL_DARK_BLUE);
    pxe_draw_text(surf, M.dx + 8, M.dy + 3,
                  w->zh ? "连接到网络" : "Connect to Network", PXE_COL_WHITE);

    const cpanel_wifi_ap_t* ap = NULL;
    if (w->modal_ap >= 0 && w->modal_ap < w->ap_count) {
        ap = &w->aps[w->modal_ap];
    }
    char line[160];
    snprintf(line, sizeof(line), w->zh ? "网络: %s" : "Network: %s",
             ap ? ap->ssid : "?");
    cpanel_draw_text_clipped(surf, M.dx + 10, M.dy + 25, M.dw - 20, line,
                             PXE_COL_BLACK, 1);
    snprintf(line, sizeof(line), w->zh ? "安全: %s" : "Security: %s",
             wifi_sec_text(ap ? ap->security : 0));
    cpanel_draw_text_clipped(surf, M.dx + 10, M.dy + 41, M.dw - 20, line,
                             PXE_COL_DARK_BLUE, 1);

    pxe_draw_text_small(surf, M.dx + 10, M.dy + 59,
                        w->zh ? "密码:" : "Password:", PXE_COL_BLACK);
    cpanel_draw_field(surf, M.dx + 10, M.field_y, M.dw - 20, 22,
                      &w->password, !w->show_plain, 1, 0);

    wifi_draw_checkbox(surf, M.dx + 10, M.show_y, w->show_plain,
                       w->zh ? "显示密码" : "Show password");
    wifi_draw_checkbox(surf, M.dx + 10, M.auto_y, w->auto_connect,
                       w->zh ? "记住网络并自动连接" : "Remember and auto-connect");

    if (w->modal_msg[0]) {
        cpanel_draw_text_clipped(surf, M.dx + 10, M.msg_y, M.dw - 20,
                                 w->modal_msg, PXE_COL_DARK_RED, 1);
    }

    pxe_draw_button(surf, M.connect_x, M.btn_y, M.btn_w, M.btn_h,
                    w->zh ? "连接" : "Connect", 0, 1);
    pxe_draw_button(surf, M.cancel_x, M.btn_y, M.btn_w, M.btn_h,
                    w->zh ? "取消" : "Cancel", 0, 1);
}

int cpanel_wifi_event(cpanel_wifi_t* w, const pxe_event_t* ev,
                      int win_w, int win_h, int content_h) {
    if (w->modal) {
        wifi_modal_layout_t M;
        wifi_modal_layout(win_w, win_h, &M);
        if (ev->type == PXE_EV_KEY_DOWN) {
            if (ev->key == PXE_KEY_ESC) {
                wifi_close_modal(w);
                return 1;
            }
            if (ev->key == PXE_KEY_ENTER) {
                wifi_do_connect(w);
                return 1;
            }
            if (cpanel_edit_key(&w->password, ev)) {
                w->modal_msg[0] = '\0';
                return 1;
            }
            return 0;
        }
        if (ev->type == PXE_EV_MOUSE_DOWN && (ev->buttons & PXE_BTN_LEFT)) {
            int mx = ev->x, my = ev->y;
            if (pxe_point_in_rect(mx, my, M.dx + 8, M.show_y, M.dw - 16, 18)) {
                w->show_plain = !w->show_plain;
                return 1;
            }
            if (pxe_point_in_rect(mx, my, M.dx + 8, M.auto_y, M.dw - 16, 18)) {
                w->auto_connect = !w->auto_connect;
                return 1;
            }
            if (pxe_point_in_rect(mx, my, M.dx + 10, M.field_y, M.dw - 20, 22)) {
                w->password.focused = 1;
                w->password.cursor = w->password.len;
                return 1;
            }
            if (pxe_point_in_rect(mx, my, M.connect_x, M.btn_y, M.btn_w, M.btn_h)) {
                wifi_do_connect(w);
                return 1;
            }
            if (pxe_point_in_rect(mx, my, M.cancel_x, M.btn_y, M.btn_w, M.btn_h)) {
                wifi_close_modal(w);
                return 1;
            }
            return 1;
        }
        return 0;
    }

    wifi_layout_t L;
    wifi_layout(win_w, content_h, &L);
    wifi_clamp_scroll_row(w, &L);
    int lx = ev->x;
    int ly = ev->y - CPANEL_TAB_BAR_H + w->scroll_y;
    int view_h = win_h - CPANEL_TAB_BAR_H;

    if (ev->type == PXE_EV_MOUSE_WHEEL && ev->arg0 != 0) {
        int in_list = pxe_point_in_rect(lx, ly, L.list_x, L.list_y, L.list_w, L.list_h);
        if (in_list && w->ap_count > L.rows) {
            w->scroll_row -= ev->arg0;
            wifi_clamp_scroll_row(w, &L);
            return 1;
        }
        int max_scroll = content_h - view_h;
        if (max_scroll > 0) {
            int ns = w->scroll_y - ev->arg0 * 24;
            if (ns < 0) ns = 0;
            if (ns > max_scroll) ns = max_scroll;
            if (ns != w->scroll_y) {
                w->scroll_y = ns;
                return 1;
            }
            return 0;
        }
        if (w->ap_count > L.rows) {
            w->scroll_row -= ev->arg0;
            wifi_clamp_scroll_row(w, &L);
            return 1;
        }
        return 0;
    }

    if (ev->type == PXE_EV_KEY_DOWN) {
        int changed = 0;
        if (ev->key == PXE_KEY_UP) { w->scroll_row--; changed = 1; }
        else if (ev->key == PXE_KEY_DOWN) { w->scroll_row++; changed = 1; }
        else if (ev->key == PXE_KEY_PGUP) {
            w->scroll_row -= (L.rows > 1) ? (L.rows - 1) : 1;
            changed = 1;
        } else if (ev->key == PXE_KEY_PGDN) {
            w->scroll_row += (L.rows > 1) ? (L.rows - 1) : 1;
            changed = 1;
        } else if (ev->key == PXE_KEY_HOME) {
            w->scroll_row = 0;
            changed = 1;
        } else if (ev->key == PXE_KEY_END) {
            w->scroll_row = w->ap_count;
            changed = 1;
        } else if (ev->key == PXE_KEY_LEFT && w->known_count > 1) {
            w->known_sel = (w->known_sel - 1 + w->known_count) % w->known_count;
            changed = 1;
        } else if (ev->key == PXE_KEY_RIGHT && w->known_count > 1) {
            w->known_sel = (w->known_sel + 1) % w->known_count;
            changed = 1;
        }
        if (changed) {
            wifi_clamp_scroll_row(w, &L);
            return 1;
        }
        return 0;
    }

    if (ev->type != PXE_EV_MOUSE_DOWN || !(ev->buttons & PXE_BTN_LEFT)) {
        return 0;
    }

    /* Wi-Fi enable toggle */
    if (pxe_point_in_rect(lx, ly, 52, WIFI_TOP_Y, 84, 20)) {
        wifi_toggle_enabled(w);
        return 1;
    }

    /* Scan button */
    {
        int scan_w = 94;
        int scan_x = win_w - 10 - scan_w;
        if (pxe_point_in_rect(lx, ly, scan_x, WIFI_TOP_Y, scan_w, 22)) {
            if (!w->scanning) wifi_start_scan(w);
            return 1;
        }
    }

    /* Hotspot list */
    if (pxe_point_in_rect(lx, ly, L.list_x, L.list_y, L.list_w, L.list_h)) {
        if (w->ap_count > L.rows && lx >= L.scrollbar_x - 1) {
            int sb_y = L.list_y + 1;
            int sb_h = L.list_h - 2;
            if (ly < sb_y + 14) {
                w->scroll_row--;
            } else if (ly >= sb_y + sb_h - 14) {
                w->scroll_row++;
            } else if (ly < sb_y + sb_h / 2) {
                w->scroll_row -= (L.rows > 1) ? (L.rows - 1) : 1;
            } else {
                w->scroll_row += (L.rows > 1) ? (L.rows - 1) : 1;
            }
            wifi_clamp_scroll_row(w, &L);
            return 1;
        }
        int row = (ly - (L.list_y + 2)) / CPANEL_WIFI_ROW_H;
        int idx = w->scroll_row + row;
        if (row >= 0 && row < L.rows && idx >= 0 && idx < w->ap_count) {
            wifi_open_modal(w, idx);
            return 1;
        }
        return 1;
    }

    /* Saved network entry box cycling */
    if (pxe_point_in_rect(lx, ly, 8, L.saved_box_y, win_w - 16, 20)) {
        if (w->known_count > 1) {
            if (lx < 30) {
                w->known_sel = (w->known_sel - 1 + w->known_count) % w->known_count;
            } else {
                w->known_sel = (w->known_sel + 1) % w->known_count;
            }
        }
        return 1;
    }

    /* Saved network action buttons */
    {
        int gap = 6;
        int bw = (win_w - 16 - 2 * gap) / 3;
        if (bw < 40) bw = 40;
        int bx0 = 8;
        int bx1 = bx0 + bw + gap;
        int bx2 = bx1 + bw + gap;
        if (pxe_point_in_rect(lx, ly, bx0, L.saved_btn_y, bw, WIFI_SAVED_BTN_H)) {
            if (w->known_count > 0) wifi_priority_change(w, -1);
            return 1;
        }
        if (pxe_point_in_rect(lx, ly, bx1, L.saved_btn_y, bw, WIFI_SAVED_BTN_H)) {
            if (w->known_count > 0) wifi_priority_change(w, 1);
            return 1;
        }
        if (pxe_point_in_rect(lx, ly, bx2, L.saved_btn_y, bw, WIFI_SAVED_BTN_H)) {
            if (w->known_count > 0) wifi_forget(w);
            return 1;
        }
    }

    return 0;
}
