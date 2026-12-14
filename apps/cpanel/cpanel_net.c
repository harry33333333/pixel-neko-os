#include "cpanel_internal.h"

typedef struct {
    int w;
    int inner_x;
    int inner_w;
    int col_w;
    int col2_x;
    int field_x1;
    int field_x2;
    int field_w;

    int iface_y;
    int info1_y;
    int info2_y;
    int info3_y;
    int info4_y;
    int sep1_y;
    int mode_y;
    int row1_y;
    int row2_y;
    int row3_y;
    int sep2_y;
    int proxy_type_y;
    int proxy_row1_y;
    int proxy_row2_y;
    int proxy_row3_y;
    int btn_y;
    int btn_h;
    int status_y;

    int sel_x;
    int sel_w;
    int mode_dhcp_x;
    int mode_dhcp_w;
    int mode_static_x;
    int mode_static_w;
    int proxy_sel_x;
    int proxy_sel_w;
    int btn_x[4];
    int btn_w;
} net_layout_t;

static void net_layout(int w, net_layout_t* L) {
    memset(L, 0, sizeof(*L));
    L->w = w;
    L->inner_x = 10;
    L->inner_w = w - 20;
    if (L->inner_w < 100) L->inner_w = 100;
    L->col_w = (L->inner_w - 10) / 2;
    L->col2_x = L->inner_x + L->col_w + 10;
    L->field_x1 = L->inner_x + 68;
    L->field_w = L->col_w - 68;
    if (L->field_w < 40) L->field_w = 40;
    L->field_x2 = L->col2_x + 68;

    L->iface_y = 4;
    L->info1_y = 28;
    L->info2_y = 44;
    L->info3_y = 60;
    L->info4_y = 76;
    L->sep1_y = 94;
    L->mode_y = 100;
    L->row1_y = 124;
    L->row2_y = 148;
    L->row3_y = 172;
    L->sep2_y = 198;
    L->proxy_type_y = 204;
    L->proxy_row1_y = 228;
    L->proxy_row2_y = 252;
    L->proxy_row3_y = 276;
    L->btn_y = 302;
    L->btn_h = 24;
    L->status_y = 332;

    L->sel_x = 52;
    L->sel_w = 170;
    L->mode_dhcp_x = 82;
    L->mode_dhcp_w = 64;
    L->mode_static_x = 150;
    L->mode_static_w = 72;
    L->proxy_sel_x = 82;
    L->proxy_sel_w = 170;
    L->btn_w = (L->inner_w - 18) / 4;
    if (L->btn_w < 30) L->btn_w = 30;
    for (int i = 0; i < 4; i++) {
        L->btn_x[i] = L->inner_x + i * (L->btn_w + 6);
    }
}

static int net_field_rect(const net_layout_t* L, int idx,
                          int* fx, int* fy, int* fw, int* fh) {
    *fh = 20;
    switch (idx) {
        case CPANEL_NET_F_IP:      *fx = L->field_x1; *fy = L->row1_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_MASK:    *fx = L->field_x2; *fy = L->row1_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_GATEWAY: *fx = L->field_x1; *fy = L->row2_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_DNS1:    *fx = L->field_x2; *fy = L->row2_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_DNS2:    *fx = L->field_x1; *fy = L->row3_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PING:    *fx = L->field_x2; *fy = L->row3_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PROXY_HOST: *fx = L->field_x1; *fy = L->proxy_row1_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PROXY_PORT: *fx = L->field_x2; *fy = L->proxy_row1_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PROXY_USER: *fx = L->field_x1; *fy = L->proxy_row2_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PROXY_PASS: *fx = L->field_x2; *fy = L->proxy_row2_y; *fw = L->field_w; return 1;
        case CPANEL_NET_F_PROXY_BYPASS:
            *fx = L->field_x1; *fy = L->proxy_row3_y; *fw = L->inner_w - 68; return 1;
        default: return 0;
    }
}

static const char* net_iface_name(const cpanel_net_t* n, int idx) {
    if (idx < 0 || idx >= (int)n->iface_count) return "";
    return n->ifaces[idx].name;
}

static const char* net_target_name(const cpanel_net_t* n) {
    if (n->active_iface >= 0 && n->active_iface < (int)n->iface_count) {
        return n->ifaces[n->active_iface].name;
    }
    return "";
}

static void net_set_notice(cpanel_net_t* n, int kind, const char* text) {
    n->notice_kind = kind;
    cpanel_strlcpy(n->notice, sizeof(n->notice), text, sizeof(n->notice) - 1);
}

static void net_fetch_ifaces(cpanel_net_t* n) {
    uint32_t count = 0;
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_GET_COUNT);
    if (pxe_net_ctrl(&req) >= 0) count = req.count;
    if (count > CPANEL_NET_MAX_IFACES) count = CPANEL_NET_MAX_IFACES;
    n->iface_count = count;

    for (uint32_t i = 0; i < count; i++) {
        memset(&n->ifaces[i], 0, sizeof(n->ifaces[i]));
        pxe_net_ctrl_init(&req, PXE_NET_CTRL_GET_IFACE);
        req.index = i;
        if (pxe_net_ctrl(&req) >= 0) {
            n->ifaces[i] = req.info;
            if (!n->ifaces[i].name[0] && req.iface[0]) {
                cpanel_strlcpy(n->ifaces[i].name, sizeof(n->ifaces[i].name),
                               req.iface, sizeof(req.iface) - 1);
            }
        }
        if (!n->ifaces[i].name[0]) {
            if (i == 0) cpanel_strlcpy(n->ifaces[i].name, sizeof(n->ifaces[i].name), "eth0", 4);
            else if (i == 1) cpanel_strlcpy(n->ifaces[i].name, sizeof(n->ifaces[i].name), "wlan0", 5);
            else snprintf(n->ifaces[i].name, sizeof(n->ifaces[i].name), "net%u", (unsigned)i);
        }
    }

    if (n->sel > (int)count) n->sel = 0;

    if (count == 0) {
        n->active_iface = -1;
        n->has_info = 0;
        memset(&n->info, 0, sizeof(n->info));
        return;
    }

    int pick = -1;
    if (n->sel > 0) {
        pick = n->sel - 1;
    } else {
        for (uint32_t i = 0; i < count; i++) {
            if (n->ifaces[i].flags & PXE_NET_IFACE_DEFAULT) {
                pick = (int)i;
                break;
            }
        }
        if (pick < 0) {
            for (uint32_t i = 0; i < count; i++) {
                if (n->ifaces[i].link_up ||
                    (n->ifaces[i].flags & (PXE_NET_IFACE_UP | PXE_NET_IFACE_RUNNING))) {
                    pick = (int)i;
                    break;
                }
            }
        }
        if (pick < 0) pick = 0;
    }
    if (pick < 0) pick = 0;
    if (pick >= (int)count) pick = (int)count - 1;
    n->active_iface = pick;
    n->info = n->ifaces[pick];
    n->has_info = 1;
}

static void net_load_fields(cpanel_net_t* n) {
    for (int i = 0; i <= CPANEL_NET_F_PING; i++) {
        cpanel_edit_set(&n->fields[i], "");
    }
    n->focus = -1;
    n->bad_mask = 0;
    n->ipv4_mode = 0;
    if (!n->has_info) return;

    char buf[32];
    n->ipv4_mode = (n->info.mode == 1) ? 1 : 0;

    if (n->info.ip) {
        cpanel_format_ipv4(n->info.ip, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_IP], buf);
    }
    if (n->info.netmask) {
        cpanel_format_ipv4(n->info.netmask, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_MASK], buf);
    }
    if (n->info.gateway) {
        cpanel_format_ipv4(n->info.gateway, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_GATEWAY], buf);
        cpanel_edit_set(&n->fields[CPANEL_NET_F_PING], buf);
    } else if (n->info.ip) {
        cpanel_format_ipv4(n->info.ip, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_PING], buf);
    }
    if (n->info.dns1) {
        cpanel_format_ipv4(n->info.dns1, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_DNS1], buf);
    }
    if (n->info.dns2) {
        cpanel_format_ipv4(n->info.dns2, buf, sizeof(buf));
        cpanel_edit_set(&n->fields[CPANEL_NET_F_DNS2], buf);
    }
    n->bad_mask = 0;
}

static void net_load_proxy(cpanel_net_t* n) {
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_GET_PROXY);
    if (pxe_net_ctrl(&req) < 0) return;
    n->proxy_loaded = 1;
    n->proxy_type = (req.proxy_type <= PXE_NET_PROXY_SOCKS5) ? (int)req.proxy_type : 0;

    char tmp[128];
    cpanel_strlcpy(tmp, sizeof(tmp), req.proxy_host, sizeof(req.proxy_host) - 1);
    cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_HOST], tmp);
    if (req.proxy_port > 0) {
        snprintf(tmp, sizeof(tmp), "%u", (unsigned)req.proxy_port);
        cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_PORT], tmp);
    } else {
        cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_PORT], "");
    }
    cpanel_strlcpy(tmp, sizeof(tmp), req.proxy_user, sizeof(req.proxy_user) - 1);
    cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_USER], tmp);
    cpanel_strlcpy(tmp, sizeof(tmp), req.proxy_pass, sizeof(req.proxy_pass) - 1);
    cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_PASS], tmp);
    cpanel_strlcpy(tmp, sizeof(tmp), req.proxy_bypass, sizeof(req.proxy_bypass) - 1);
    cpanel_edit_set(&n->fields[CPANEL_NET_F_PROXY_BYPASS], tmp);
}

void cpanel_net_init(cpanel_net_t* n, int zh) {
    memset(n, 0, sizeof(*n));
    n->zh = zh;
    n->focus = -1;
    n->sel = 0;
    n->active_iface = -1;
    n->proxy_type = PXE_NET_PROXY_NONE;

    cpanel_edit_init(&n->fields[CPANEL_NET_F_IP], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_MASK], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_GATEWAY], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_DNS1], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_DNS2], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PING], "", 15);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PROXY_HOST], "", 63);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PROXY_PORT], "", 5);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PROXY_USER], "", 31);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PROXY_PASS], "", 31);
    cpanel_edit_init(&n->fields[CPANEL_NET_F_PROXY_BYPASS], "", 127);
    for (int i = 0; i < CPANEL_NET_FIELD_COUNT; i++) {
        n->fields[i].focused = (i == 0) ? 1 : 0;
    }

    net_fetch_ifaces(n);
    net_load_fields(n);
    net_load_proxy(n);
    n->initialized = 1;
    n->last_refresh_ms = pxe_get_time_ns() / 1000000ULL;
}

void cpanel_net_refresh(cpanel_net_t* n) {
    net_fetch_ifaces(n);
}

void cpanel_net_on_show(cpanel_net_t* n) {
    net_fetch_ifaces(n);
    if (!n->proxy_loaded) net_load_proxy(n);
    n->last_refresh_ms = pxe_get_time_ns() / 1000000ULL;
}

static void net_set_focus(cpanel_net_t* n, int idx) {
    n->focus = idx;
    for (int i = 0; i < CPANEL_NET_FIELD_COUNT; i++) {
        n->fields[i].focused = (i == idx) ? 1 : 0;
    }
    if (idx >= 0 && idx < CPANEL_NET_FIELD_COUNT) {
        n->fields[idx].cursor = n->fields[idx].len;
    }
}

static void net_scroll_by(cpanel_net_t* n, int delta) {
    int max_scroll = n->content_h - n->view_h;
    if (max_scroll < 0) max_scroll = 0;
    int ns = n->scroll_y + delta;
    if (ns < 0) ns = 0;
    if (ns > max_scroll) ns = max_scroll;
    n->scroll_y = ns;
}

static void net_select_iface(cpanel_net_t* n, int new_sel) {
    int total = (int)n->iface_count + 1;
    if (total < 1) total = 1;
    if (new_sel < 0) new_sel = (new_sel % total + total) % total;
    if (new_sel >= total) new_sel %= total;
    if (new_sel == n->sel) return;

    n->sel = new_sel;

    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_SET_PREFERRED);
    req.preferred_iface = (uint32_t)new_sel;
    if (new_sel > 0 && new_sel <= (int)n->iface_count) {
        req.index = (uint32_t)(new_sel - 1);
        cpanel_strlcpy(req.iface, sizeof(req.iface),
                       net_iface_name(n, new_sel - 1), sizeof(req.iface) - 1);
    } else {
        req.index = 0;
        cpanel_strlcpy(req.iface, sizeof(req.iface), "auto", 4);
    }
    (void)pxe_net_ctrl(&req);

    net_fetch_ifaces(n);
    net_load_fields(n);

    char msg[96];
    if (n->sel == 0) {
        snprintf(msg, sizeof(msg), "%s", n->zh ? "接口选择: 自动" : "Interface: Auto");
    } else {
        snprintf(msg, sizeof(msg),
                 n->zh ? "接口选择: %s" : "Interface: %s",
                 net_iface_name(n, n->sel - 1));
    }
    net_set_notice(n, 0, msg);
}

static int net_apply(cpanel_net_t* n) {
    char msg[160];
    if (!n->has_info || n->active_iface < 0) {
        net_set_notice(n, 2, n->zh ? "未检测到可用网络接口。" : "No network interface available.");
        return 1;
    }

    uint32_t ip = 0, mask = 0, gw = 0, d1 = 0, d2 = 0;
    uint32_t bad = 0;
    if (n->ipv4_mode == 1) {
        if (n->fields[CPANEL_NET_F_IP].len == 0 ||
            cpanel_parse_ipv4(n->fields[CPANEL_NET_F_IP].text, &ip) != 0) {
            bad |= (1u << CPANEL_NET_F_IP);
        }
        if (n->fields[CPANEL_NET_F_MASK].len == 0 ||
            cpanel_parse_ipv4(n->fields[CPANEL_NET_F_MASK].text, &mask) != 0) {
            bad |= (1u << CPANEL_NET_F_MASK);
        }
        if (n->fields[CPANEL_NET_F_GATEWAY].len > 0 &&
            cpanel_parse_ipv4(n->fields[CPANEL_NET_F_GATEWAY].text, &gw) != 0) {
            bad |= (1u << CPANEL_NET_F_GATEWAY);
        }
        if (n->fields[CPANEL_NET_F_DNS1].len > 0 &&
            cpanel_parse_ipv4(n->fields[CPANEL_NET_F_DNS1].text, &d1) != 0) {
            bad |= (1u << CPANEL_NET_F_DNS1);
        }
        if (n->fields[CPANEL_NET_F_DNS2].len > 0 &&
            cpanel_parse_ipv4(n->fields[CPANEL_NET_F_DNS2].text, &d2) != 0) {
            bad |= (1u << CPANEL_NET_F_DNS2);
        }
        if (bad) {
            n->bad_mask = bad;
            net_set_notice(n, 2, n->zh
                ? "IPv4 格式无效：需要 4 段十进制数 (0-255)。"
                : "Invalid IPv4: expected four decimal octets (0-255).");
            return 1;
        }
    }

    uint32_t port = 0;
    uint32_t pbad = 0;
    if (n->proxy_type != PXE_NET_PROXY_NONE) {
        if (n->fields[CPANEL_NET_F_PROXY_HOST].len == 0) {
            pbad |= (1u << CPANEL_NET_F_PROXY_HOST);
        }
        if (cpanel_parse_port(n->fields[CPANEL_NET_F_PROXY_PORT].text, &port) != 0) {
            pbad |= (1u << CPANEL_NET_F_PROXY_PORT);
        }
        if (pbad) {
            n->bad_mask = pbad;
            net_set_notice(n, 2, n->zh
                ? "代理配置无效：请填写服务器地址与端口 (1-65535)。"
                : "Invalid proxy: enter a host and a port (1-65535).");
            return 1;
        }
    }
    n->bad_mask = 0;

    const char* ifname = net_target_name(n);

    pxe_net_ctrl_t r4;
    pxe_net_ctrl_init(&r4, PXE_NET_CTRL_SET_IPV4);
    cpanel_strlcpy(r4.iface, sizeof(r4.iface), ifname, sizeof(r4.iface) - 1);
    r4.index = (uint32_t)n->active_iface;
    r4.mode = (n->ipv4_mode == 1) ? 1u : 0u;
    if (n->ipv4_mode == 1) {
        r4.ip = ip;
        r4.netmask = mask;
        r4.gateway = gw;
        r4.dns1 = d1;
        r4.dns2 = d2;
    }
    int rc4 = pxe_net_ctrl(&r4);

    pxe_net_ctrl_t rp;
    pxe_net_ctrl_init(&rp, PXE_NET_CTRL_SET_PROXY);
    rp.proxy_type = (uint32_t)n->proxy_type;
    rp.proxy_port = (n->proxy_type == PXE_NET_PROXY_NONE) ? 0u : port;
    cpanel_strlcpy(rp.proxy_host, sizeof(rp.proxy_host),
                   n->fields[CPANEL_NET_F_PROXY_HOST].text, CPANEL_EDIT_MAX - 1);
    cpanel_strlcpy(rp.proxy_user, sizeof(rp.proxy_user),
                   n->fields[CPANEL_NET_F_PROXY_USER].text, CPANEL_EDIT_MAX - 1);
    cpanel_strlcpy(rp.proxy_pass, sizeof(rp.proxy_pass),
                   n->fields[CPANEL_NET_F_PROXY_PASS].text, CPANEL_EDIT_MAX - 1);
    cpanel_strlcpy(rp.proxy_bypass, sizeof(rp.proxy_bypass),
                   n->fields[CPANEL_NET_F_PROXY_BYPASS].text, CPANEL_EDIT_MAX - 1);
    int rcp = pxe_net_ctrl(&rp);

    net_fetch_ifaces(n);
    if (rc4 >= 0) {
        net_load_fields(n);
    }

    if (rc4 >= 0 && rcp >= 0) {
        net_set_notice(n, 1, n->zh ? "IPv4 与代理配置已应用。"
                                   : "IPv4 and proxy configuration applied.");
    } else if (rc4 < 0 && rcp < 0) {
        snprintf(msg, sizeof(msg),
                 n->zh ? "应用失败：IPv4 错误 %d，代理错误 %d。"
                       : "Apply failed: IPv4 error %d, proxy error %d.",
                 rc4, rcp);
        net_set_notice(n, 2, msg);
    } else if (rc4 < 0) {
        snprintf(msg, sizeof(msg),
                 n->zh ? "IPv4 应用失败 (错误 %d)，代理已应用。" : "IPv4 apply failed (error %d); proxy applied.",
                 rc4);
        net_set_notice(n, 2, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 n->zh ? "IPv4 已应用，代理应用失败 (错误 %d)。" : "IPv4 applied; proxy apply failed (error %d).",
                 rcp);
        net_set_notice(n, 2, msg);
    }
    return 1;
}

static int net_save_config(cpanel_net_t* n) {
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_SAVE_CONFIG);
    cpanel_strlcpy(req.iface, sizeof(req.iface), net_target_name(n),
                   sizeof(req.iface) - 1);
    if (n->active_iface >= 0) req.index = (uint32_t)n->active_iface;
    int rc = pxe_net_ctrl(&req);
    char msg[192];
    if (rc >= 0) {
        net_set_notice(n, 1, n->zh ? "配置已保存到 net.ini。" : "Configuration saved to net.ini.");
    } else {
        snprintf(msg, sizeof(msg),
                 n->zh ? "保存失败：只读介质未持久化 (错误 %d)。"
                       : "Save failed: read-only medium, not persisted (error %d).",
                 rc);
        net_set_notice(n, 2, msg);
    }
    return 1;
}

static int net_renew_dhcp(cpanel_net_t* n) {
    if (!n->has_info || n->active_iface < 0) {
        net_set_notice(n, 2, n->zh ? "未检测到可用网络接口。" : "No network interface available.");
        return 1;
    }
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_DHCP_RENEW);
    cpanel_strlcpy(req.iface, sizeof(req.iface), net_target_name(n),
                   sizeof(req.iface) - 1);
    req.index = (uint32_t)n->active_iface;
    int rc = pxe_net_ctrl(&req);
    char msg[160];
    if (rc >= 0) {
        net_fetch_ifaces(n);
        if (n->ipv4_mode == 0) net_load_fields(n);
        snprintf(msg, sizeof(msg), "%s",
                 n->zh ? "DHCP 续租成功。" : "DHCP lease renewed.");
        net_set_notice(n, 1, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 n->zh ? "DHCP 续租失败 (错误 %d)。" : "DHCP renew failed (error %d).",
                 rc);
        net_set_notice(n, 2, msg);
    }
    return 1;
}

static int net_ping_test(cpanel_net_t* n) {
    uint32_t ip = 0;
    const cpanel_edit_t* pf = &n->fields[CPANEL_NET_F_PING];
    if (pf->len == 0 || cpanel_parse_ipv4(pf->text, &ip) != 0) {
        n->bad_mask |= (1u << CPANEL_NET_F_PING);
        net_set_notice(n, 2, n->zh ? "Ping 目标地址无效 (需为 IPv4 地址)。"
                                   : "Invalid ping target (IPv4 address required).");
        return 1;
    }
    n->bad_mask &= ~(1u << CPANEL_NET_F_PING);
    pxe_net_ctrl_t req;
    pxe_net_ctrl_init(&req, PXE_NET_CTRL_PING);
    req.ip = ip;
    int rc = pxe_net_ctrl(&req);
    char ipstr[24];
    char msg[160];
    cpanel_format_ipv4(ip, ipstr, sizeof(ipstr));
    if (rc >= 0) {
        if (req.result)
            snprintf(msg, sizeof(msg),
                     n->zh ? "Ping %s 成功，结果 %u。" : "Ping %s succeeded, result %u.",
                     ipstr, (unsigned)req.result);
        else
            snprintf(msg, sizeof(msg),
                     n->zh ? "Ping %s 成功。" : "Ping %s succeeded.", ipstr);
        net_set_notice(n, 1, msg);
    } else {
        snprintf(msg, sizeof(msg),
                 n->zh ? "Ping %s 失败 (错误 %d)。" : "Ping %s failed (error %d).",
                 ipstr, rc);
        net_set_notice(n, 2, msg);
    }
    return 1;
}

static void net_draw_label(const pxe_win_surface_t* surf, int x, int y, int h,
                           const char* label) {
    pxe_draw_text_small(surf, x, cpanel_text_y(y, h, label, 1), label, PXE_COL_BLACK);
}

void cpanel_net_render(const cpanel_net_t* n, const pxe_win_surface_t* surf) {
    net_layout_t L;
    net_layout(surf->width, &L);
    pxe_fill_rect(surf, 0, 0, surf->width, surf->height, PXE_COL_LIGHT_GRAY);

    /* Interface selector row */
    net_draw_label(surf, L.inner_x, L.iface_y, 20, n->zh ? "接口:" : "Interface:");
    char sel_buf[32];
    if (n->sel == 0) {
        snprintf(sel_buf, sizeof(sel_buf), "%s", n->zh ? "自动" : "Auto");
    } else {
        snprintf(sel_buf, sizeof(sel_buf), "%s", net_iface_name(n, n->sel - 1));
    }
    cpanel_draw_selector(surf, L.sel_x, L.iface_y, L.sel_w, 20, sel_buf, 1);

    /* Link status to the right of the selector */
    {
        const char* link_lbl;
        uint32_t link_col = PXE_COL_DARK_GRAY;
        char link_buf[64];
        if (!n->has_info) {
            link_lbl = n->zh ? "链路: 无接口" : "Link: no interface";
            link_col = PXE_COL_DARK_RED;
        } else {
            int up = n->info.link_up ||
                     (n->info.flags & (PXE_NET_IFACE_UP | PXE_NET_IFACE_RUNNING));
            if (up) {
                snprintf(link_buf, sizeof(link_buf), "%s%s",
                         n->zh ? "链路: 已连接" : "Link: Up",
                         (n->info.flags & PXE_NET_IFACE_DEFAULT) ? (n->zh ? " [默认]" : " [default]") : "");
                link_lbl = link_buf;
                link_col = PXE_COL_DARK_GREEN;
            } else {
                link_lbl = n->zh ? "链路: 未连接" : "Link: Down";
                link_col = PXE_COL_DARK_RED;
            }
        }
        int lx = L.sel_x + L.sel_w + 10;
        int maxw = L.inner_x + L.inner_w - lx;
        int ty = cpanel_text_y(L.iface_y, 20, link_lbl, 1);
        cpanel_draw_text_clipped(surf, lx, ty, maxw, link_lbl, link_col, 1);
    }

    /* Interface details */
    if (n->has_info) {
        char line[200];
        char b1[32], b2[32];
        snprintf(line, sizeof(line), "MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                 (unsigned)n->info.mac[0], (unsigned)n->info.mac[1],
                 (unsigned)n->info.mac[2], (unsigned)n->info.mac[3],
                 (unsigned)n->info.mac[4], (unsigned)n->info.mac[5]);
        if (n->info.driver[0]) {
            size_t cur = strlen(line);
            snprintf(line + cur, sizeof(line) - cur,
                     n->zh ? "  驱动: %s" : "  Driver: %s", n->info.driver);
        }
        cpanel_draw_text_clipped(surf, L.inner_x, L.info1_y, L.inner_w, line, PXE_COL_BLACK, 1);

        char sip[24], smask[24], sgw[24], sd1[24], sd2[24];
        cpanel_format_ipv4(n->info.ip, sip, sizeof(sip));
        cpanel_format_ipv4(n->info.netmask, smask, sizeof(smask));
        cpanel_format_ipv4(n->info.gateway, sgw, sizeof(sgw));
        cpanel_format_ipv4(n->info.dns1, sd1, sizeof(sd1));
        cpanel_format_ipv4(n->info.dns2, sd2, sizeof(sd2));
        snprintf(line, sizeof(line),
                 n->zh ? "IP: %s   掩码: %s" : "IP: %s   Mask: %s", sip, smask);
        cpanel_draw_text_clipped(surf, L.inner_x, L.info2_y, L.inner_w, line, PXE_COL_BLACK, 1);
        snprintf(line, sizeof(line),
                 n->zh ? "网关: %s   DNS1: %s   DNS2: %s"
                       : "GW: %s   DNS1: %s   DNS2: %s", sgw, sd1, sd2);
        cpanel_draw_text_clipped(surf, L.inner_x, L.info3_y, L.inner_w, line, PXE_COL_BLACK, 1);
        cpanel_format_bytes(n->info.rx_bytes, b1, sizeof(b1));
        cpanel_format_bytes(n->info.tx_bytes, b2, sizeof(b2));
        snprintf(line, sizeof(line),
                 n->zh ? "RX: %s (%u 包)   TX: %s (%u 包)"
                       : "RX: %s (%u pkts)   TX: %s (%u pkts)",
                 b1, (unsigned)n->info.rx_packets, b2, (unsigned)n->info.tx_packets);
        cpanel_draw_text_clipped(surf, L.inner_x, L.info4_y, L.inner_w, line,
                                 PXE_COL_DARK_BLUE, 1);
    } else {
        cpanel_draw_text_clipped(surf, L.inner_x, L.info1_y, L.inner_w,
                                 n->zh ? "未检测到网络接口。请检查驱动或 NET_CTRL 支持。"
                                       : "No network interface found. Check drivers or NET_CTRL support.",
                                 PXE_COL_DARK_RED, 1);
    }

    pxe_draw_hline(surf, L.inner_x, L.sep1_y, L.inner_w, PXE_COL_DARK_GRAY);
    pxe_draw_hline(surf, L.inner_x, L.sep1_y + 1, L.inner_w, PXE_COL_WHITE);

    /* IPv4 mode */
    net_draw_label(surf, L.inner_x, L.mode_y, 20, n->zh ? "IPv4 模式:" : "IPv4 Mode:");
    cpanel_draw_toggle(surf, L.mode_dhcp_x, L.mode_y, L.mode_dhcp_w, 20,
                       "DHCP", n->ipv4_mode == 0);
    cpanel_draw_toggle(surf, L.mode_static_x, L.mode_y, L.mode_static_w, 20,
                       n->zh ? "静态" : "Static", n->ipv4_mode == 1);

    /* IPv4 fields */
    struct {
        int idx;
        int label_x;
        int row_y;
        const char* zh_lbl;
        const char* en_lbl;
        int masked;
    } rows[6] = {
        { CPANEL_NET_F_IP, L.inner_x, L.row1_y, "IP 地址:", "IP:", 0 },
        { CPANEL_NET_F_MASK, L.col2_x, L.row1_y, "子网掩码:", "Netmask:", 0 },
        { CPANEL_NET_F_GATEWAY, L.inner_x, L.row2_y, "默认网关:", "Gateway:", 0 },
        { CPANEL_NET_F_DNS1, L.col2_x, L.row2_y, "主 DNS:", "DNS1:", 0 },
        { CPANEL_NET_F_DNS2, L.inner_x, L.row3_y, "备 DNS:", "DNS2:", 0 },
        { CPANEL_NET_F_PING, L.col2_x, L.row3_y, "Ping 目标:", "Ping:", 0 }
    };
    for (int i = 0; i < 6; i++) {
        int fx, fy, fw, fh;
        if (!net_field_rect(&L, rows[i].idx, &fx, &fy, &fw, &fh)) continue;
        net_draw_label(surf, rows[i].label_x, rows[i].row_y, 20,
                       n->zh ? rows[i].zh_lbl : rows[i].en_lbl);
        cpanel_draw_field(surf, fx, fy, fw, fh, &n->fields[rows[i].idx],
                          rows[i].masked, n->focus == rows[i].idx,
                          (n->bad_mask & (1u << rows[i].idx)) != 0);
    }

    pxe_draw_hline(surf, L.inner_x, L.sep2_y, L.inner_w, PXE_COL_DARK_GRAY);
    pxe_draw_hline(surf, L.inner_x, L.sep2_y + 1, L.inner_w, PXE_COL_WHITE);

    /* Proxy section */
    net_draw_label(surf, L.inner_x, L.proxy_type_y, 20, n->zh ? "代理类型:" : "Proxy Type:");
    const char* proxy_names_zh[3] = { "关闭", "HTTP", "SOCKS5" };
    const char* proxy_names_en[3] = { "None", "HTTP", "SOCKS5" };
    int ptype = n->proxy_type;
    if (ptype < 0 || ptype > 2) ptype = 0;
    cpanel_draw_selector(surf, L.proxy_sel_x, L.proxy_type_y, L.proxy_sel_w, 20,
                         n->zh ? proxy_names_zh[ptype] : proxy_names_en[ptype], 1);

    struct {
        int idx;
        int label_x;
        int row_y;
        const char* zh_lbl;
        const char* en_lbl;
        int masked;
    } prows[5] = {
        { CPANEL_NET_F_PROXY_HOST, L.inner_x, L.proxy_row1_y, "服务器:", "Host:", 0 },
        { CPANEL_NET_F_PROXY_PORT, L.col2_x, L.proxy_row1_y, "端口:", "Port:", 0 },
        { CPANEL_NET_F_PROXY_USER, L.inner_x, L.proxy_row2_y, "用户名:", "User:", 0 },
        { CPANEL_NET_F_PROXY_PASS, L.col2_x, L.proxy_row2_y, "密码:", "Pass:", 1 },
        { CPANEL_NET_F_PROXY_BYPASS, L.inner_x, L.proxy_row3_y, "绕过列表:", "Bypass:", 0 }
    };
    for (int i = 0; i < 5; i++) {
        int fx, fy, fw, fh;
        if (!net_field_rect(&L, prows[i].idx, &fx, &fy, &fw, &fh)) continue;
        net_draw_label(surf, prows[i].label_x, prows[i].row_y, 20,
                       n->zh ? prows[i].zh_lbl : prows[i].en_lbl);
        cpanel_draw_field(surf, fx, fy, fw, fh, &n->fields[prows[i].idx],
                          prows[i].masked, n->focus == prows[i].idx,
                          (n->bad_mask & (1u << prows[i].idx)) != 0);
    }

    /* Action buttons */
    const char* btn_labels[4];
    if (n->zh) {
        btn_labels[0] = "应用";
        btn_labels[1] = "保存配置";
        btn_labels[2] = "续租 DHCP";
        btn_labels[3] = "Ping 测试";
    } else {
        btn_labels[0] = "Apply";
        btn_labels[1] = "Save Config";
        btn_labels[2] = "Renew DHCP";
        btn_labels[3] = "Ping Test";
    }
    for (int i = 0; i < 4; i++) {
        pxe_draw_button(surf, L.btn_x[i], L.btn_y, L.btn_w, L.btn_h,
                        btn_labels[i], 0, 1);
    }

    /* Status line */
    {
        uint32_t col = PXE_COL_DARK_BLUE;
        if (n->notice_kind == 1) col = PXE_COL_DARK_GREEN;
        else if (n->notice_kind == 2) col = PXE_COL_DARK_RED;
        const char* txt = n->notice;
        if (!txt[0]) {
            txt = n->zh ? "点击字段编辑，Tab 切换字段，Enter 应用。"
                        : "Click a field to edit, Tab to cycle, Enter to apply.";
            col = PXE_COL_DARK_GRAY;
        }
        cpanel_draw_text_wrapped(surf, L.inner_x, L.status_y, L.inner_w, 2, txt, col);
    }
}

int cpanel_net_event(cpanel_net_t* n, const pxe_event_t* ev,
                     int win_w, int content_h) {
    (void)content_h;
    net_layout_t L;
    net_layout(win_w, &L);
    int lx = ev->x;
    int ly = ev->y - CPANEL_TAB_BAR_H + n->scroll_y;

    if (ev->type == PXE_EV_MOUSE_WHEEL) {
        int before = n->scroll_y;
        net_scroll_by(n, -ev->arg0 * 20);
        return n->scroll_y != before;
    }

    if (ev->type == PXE_EV_KEY_DOWN) {
        int changed = 0;
        if (n->focus >= 0 && n->focus < CPANEL_NET_FIELD_COUNT) {
            if (ev->key == PXE_KEY_ESC) {
                net_set_focus(n, -1);
                return 1;
            }
            if (ev->key == PXE_KEY_TAB) {
                int dir = (ev->modifiers & PXE_MOD_SHIFT) ? -1 : 1;
                int nf = (n->focus + dir + CPANEL_NET_FIELD_COUNT) % CPANEL_NET_FIELD_COUNT;
                net_set_focus(n, nf);
                return 1;
            }
            if (ev->key == PXE_KEY_ENTER) {
                return net_apply(n);
            }
            if (cpanel_edit_key(&n->fields[n->focus], ev)) {
                n->bad_mask &= ~(1u << n->focus);
                changed = 1;
            }
        } else if (ev->key == PXE_KEY_TAB) {
            net_set_focus(n, 0);
            return 1;
        }

        int before = n->scroll_y;
        int page = n->view_h > 60 ? (n->view_h - 40) : 40;
        if (ev->key == PXE_KEY_UP) net_scroll_by(n, -20);
        else if (ev->key == PXE_KEY_DOWN) net_scroll_by(n, 20);
        else if (ev->key == PXE_KEY_PGUP) net_scroll_by(n, -page);
        else if (ev->key == PXE_KEY_PGDN) net_scroll_by(n, page);
        else if (ev->key == PXE_KEY_HOME && n->focus < 0) net_scroll_by(n, -100000);
        else if (ev->key == PXE_KEY_END && n->focus < 0) net_scroll_by(n, 100000);
        if (n->scroll_y != before) changed = 1;
        return changed;
    }

    if (ev->type != PXE_EV_MOUSE_DOWN || !(ev->buttons & PXE_BTN_LEFT)) {
        return 0;
    }

    /* Interface selector */
    int hit = cpanel_selector_hit(lx, ly, L.sel_x, L.iface_y, L.sel_w, 20);
    if (hit >= 0) {
        int total = (int)n->iface_count + 1;
        if (total < 1) total = 1;
        int ns = n->sel;
        if (hit == 1) ns = (ns - 1 + total) % total;
        else ns = (ns + 1) % total;
        net_select_iface(n, ns);
        return 1;
    }

    /* IPv4 mode buttons */
    if (pxe_point_in_rect(lx, ly, L.mode_dhcp_x, L.mode_y, L.mode_dhcp_w, 20)) {
        n->ipv4_mode = 0;
        n->bad_mask = 0;
        return 1;
    }
    if (pxe_point_in_rect(lx, ly, L.mode_static_x, L.mode_y, L.mode_static_w, 20)) {
        n->ipv4_mode = 1;
        n->bad_mask = 0;
        return 1;
    }

    /* Editable fields */
    for (int i = 0; i < CPANEL_NET_FIELD_COUNT; i++) {
        int fx, fy, fw, fh;
        if (!net_field_rect(&L, i, &fx, &fy, &fw, &fh)) continue;
        if (pxe_point_in_rect(lx, ly, fx, fy, fw, fh)) {
            net_set_focus(n, i);
            return 1;
        }
    }

    /* Proxy type selector */
    hit = cpanel_selector_hit(lx, ly, L.proxy_sel_x, L.proxy_type_y, L.proxy_sel_w, 20);
    if (hit >= 0) {
        if (hit == 1) n->proxy_type = (n->proxy_type + 2) % 3;
        else n->proxy_type = (n->proxy_type + 1) % 3;
        return 1;
    }

    /* Action buttons */
    for (int i = 0; i < 4; i++) {
        if (pxe_point_in_rect(lx, ly, L.btn_x[i], L.btn_y, L.btn_w, L.btn_h)) {
            if (i == 0) return net_apply(n);
            if (i == 1) return net_save_config(n);
            if (i == 2) return net_renew_dhcp(n);
            return net_ping_test(n);
        }
    }

    /* Click elsewhere: drop keyboard focus */
    if (n->focus >= 0) {
        net_set_focus(n, -1);
        return 1;
    }
    return 0;
}

int cpanel_net_tick(cpanel_net_t* n) {
    uint64_t now_ms = pxe_get_time_ns() / 1000000ULL;
    if (now_ms < n->last_refresh_ms) n->last_refresh_ms = now_ms;
    if (now_ms - n->last_refresh_ms < 1000ULL) return 0;
    n->last_refresh_ms = now_ms;

    pxe_net_iface_t old_info = n->info;
    int old_had = n->has_info;
    int old_active = n->active_iface;
    net_fetch_ifaces(n);
    if (old_had != n->has_info || old_active != n->active_iface ||
        memcmp(&old_info, &n->info, sizeof(old_info)) != 0) {
        return 1;
    }
    return 0;
}
