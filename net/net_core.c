/* Multi-interface Ethernet/ARP core and network device registry. */
#include "net_internal.h"
#include "pci.h"
#include "log.h"
#include "string.h"
#include "cpu.h"
#include "sntp.h"
#include "random.h"
#include "scheduler.h"
#include "wifi.h"

#define ARP_COUNT 32
#define ARP_LIFETIME (300000ULL * NET_MS)
#define ARP_PENDING_TTL (1200ULL * NET_MS)

spinlock_t g_net_lock = SPINLOCK_INIT;
uint32_t g_net_generation = 1;

static netif_t* g_netifs[NET_MAX_IFACES];
static int g_netif_count = 0;
static netif_t* g_default_iface;
static int g_started = 0;

static struct arp_entry {
    uint8_t  iface_id;
    uint8_t  mac[6];
    uint8_t  used;
    uint32_t ip;
    uint64_t updated;
    uint64_t requested_at;
} g_arp[ARP_COUNT];

static const uint8_t broadcast_mac[6] = NET_BROADCAST_MAC;
static const uint8_t zero_mac[6];

static int mac_is_unicast(const uint8_t mac[6]) {
    return mac && !(mac[0] & 1) && memcmp(mac, zero_mac, 6) != 0;
}

int net_is_unicast(uint32_t ip) {
    return ip >= 0x01000000u && (ip >> 24) != 127 && ip < 0xe0000000u;
}

void net_config_init(void);

void net_core_init(void) {
    static int initialized = 0;
    if (initialized) return;
    initialized = 1;
    spin_lock_init(&g_net_lock);
    memset(g_netifs, 0, sizeof(g_netifs));
    memset(g_arp, 0, sizeof(g_arp));
    g_netif_count = 0;
    g_default_iface = NULL;
    g_started = 0;
    net_socket_init();
    net_config_init();
}

static int is_broadcast_ip(uint32_t ip) { return ip == 0xffffffffu; }

uint32_t net_route_next_hop(netif_t* nif, uint32_t ip) {
    if (!nif) return 0;
    if (!net_is_unicast(ip) || ip == nif->ip) return 0;
    if (nif->netmask &&
        ((ip ^ nif->ip) & nif->netmask) == 0) return ip;
    if (is_broadcast_ip(ip)) return 0;
    return nif->gateway;
}

netif_t* net_get_default_iface(void) {
    return g_default_iface;
}

netif_t* net_find_iface_by_id(int id) {
    if (id < 0 || id >= g_netif_count) return NULL;
    return g_netifs[id];
}

netif_t* net_find_iface_by_name(const char* name) {
    if (!name) return NULL;
    for (int i = 0; i < g_netif_count; ++i) {
        if (g_netifs[i] && strcmp(g_netifs[i]->name, name) == 0) return g_netifs[i];
    }
    return NULL;
}

int net_iface_count(void) { return g_netif_count; }

static void net_select_default_locked(void) {
    netif_t* best = NULL;
    int pref = net_config_preferred_iface();
    if (pref >= 0 && pref < g_netif_count) {
        netif_t* p = g_netifs[pref];
        if (p && p->link_up && (p->flags & NEKO_NET_IFACE_RUNNING)) best = p;
    }
    if (!best) {
        /* Prefer wired link-up interfaces, then connected Wi-Fi. */
        for (int i = 0; i < g_netif_count; ++i) {
            netif_t* n = g_netifs[i];
            if (!n || !n->link_up) continue;
            if (n->type == NEKO_NET_IFACE_TYPE_ETHERNET) { best = n; break; }
        }
    }
    if (!best) {
        for (int i = 0; i < g_netif_count; ++i) {
            netif_t* n = g_netifs[i];
            if (!n || !n->link_up) continue;
            if (n->flags & NEKO_NET_IFACE_RUNNING) { best = n; break; }
        }
    }
    if (!best) {
        for (int i = 0; i < g_netif_count; ++i) {
            netif_t* n = g_netifs[i];
            if (n && n->link_up) { best = n; break; }
        }
    }
    for (int i = 0; i < g_netif_count; ++i) {
        if (g_netifs[i]) g_netifs[i]->flags &= ~NEKO_NET_IFACE_DEFAULT;
    }
    if (best) best->flags |= NEKO_NET_IFACE_DEFAULT;
    if (best != g_default_iface) {
        g_default_iface = best;
        g_net_generation++;
    }
}

void net_refresh_default_locked(void) {
    net_select_default_locked();
}

int net_register_netif(netif_t* nif) {
    if (!nif || !nif->send || !mac_is_unicast(nif->mac)) return -1;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < g_netif_count; ++i) {
        if (g_netifs[i] == nif) {
            spin_unlock_irqrestore(&g_net_lock, flags);
            return 0;
        }
    }
    if (g_netif_count >= NET_MAX_IFACES) {
        spin_unlock_irqrestore(&g_net_lock, flags);
        return -1;
    }
    int eth_index = 0, wifi_index = 0;
    for (int i = 0; i < g_netif_count; ++i) {
        if (!g_netifs[i]) continue;
        if (g_netifs[i]->type == NEKO_NET_IFACE_TYPE_WIFI) wifi_index++;
        else eth_index++;
    }
    nif->id = (uint8_t)g_netif_count;
    if (!nif->type) nif->type = NEKO_NET_IFACE_TYPE_ETHERNET;
    if (!nif->driver[0]) {
        strncpy(nif->driver, nif->name, NET_NAME_LEN - 1);
        nif->driver[NET_NAME_LEN - 1] = '\0';
    }
    if (nif->type == NEKO_NET_IFACE_TYPE_WIFI) {
        nif->name[0] = 'w'; nif->name[1] = 'l'; nif->name[2] = 'a'; nif->name[3] = 'n';
        nif->name[4] = (char)('0' + (wifi_index % 10));
        nif->name[5] = '\0';
    } else {
        nif->name[0] = 'e'; nif->name[1] = 't'; nif->name[2] = 'h';
        nif->name[3] = (char)('0' + (eth_index % 10));
        nif->name[4] = '\0';
    }
    if (!nif->mtu) nif->mtu = 1500;
    nif->flags = NEKO_NET_IFACE_UP;
    if (nif->link_up) nif->flags |= NEKO_NET_IFACE_RUNNING;
    g_netifs[g_netif_count++] = nif;
    net_config_apply_iface_profile(nif);
    net_select_default_locked();
    /* A network PDV may also be loaded after boot (sysinfo "Load .pdv..." or
     * PDEVICE rescan).  Start DHCP for such a late-arriving, link-up wired
     * interface; early registration is handled by net_boot_start(). */
    if (g_started && nif->link_up && nif->mode != 1) {
        net_dhcp_start(nif, 1);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    log_printf("[NET ] Registered %s (%s) %02x:%02x:%02x:%02x:%02x:%02x link=%s\n",
               nif->name, nif->driver, nif->mac[0], nif->mac[1], nif->mac[2],
               nif->mac[3], nif->mac[4], nif->mac[5],
               nif->link_up ? "up" : "down");
    return 0;
}

void net_unregister_netif(netif_t* nif) {
    if (!nif) return;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int idx = -1;
    for (int i = 0; i < g_netif_count; ++i) {
        if (g_netifs[i] == nif) { idx = i; break; }
    }
    if (idx >= 0) {
        net_socket_on_iface_removed(nif);
        for (int i = idx; i < g_netif_count - 1; ++i) g_netifs[i] = g_netifs[i + 1];
        g_netif_count--;
        g_netifs[g_netif_count] = NULL;
        for (int i = 0; i < g_netif_count; ++i) g_netifs[i]->id = (uint8_t)i;
        if (g_default_iface == nif) g_default_iface = NULL;
        net_select_default_locked();
        log_printf("[NET ] Unregistered interface %s\n", nif->name);
    }
    spin_unlock_irqrestore(&g_net_lock, flags);
    if (idx >= 0) net_legacy_on_iface_removed(nif);
}

void net_configure_iface(netif_t* nif, uint8_t mode, uint32_t ip, uint32_t mask,
                         uint32_t gateway, uint32_t dns1, uint32_t dns2) {
    if (!nif) return;
    nif->mode = mode;
    nif->ip = ip;
    nif->netmask = mask;
    nif->gateway = gateway;
    nif->dns1 = dns1;
    nif->dns2 = dns2;
    if (mode == 0) nif->flags |= NEKO_NET_IFACE_DHCP;
    else nif->flags &= ~NEKO_NET_IFACE_DHCP;
    if (ip) nif->flags |= NEKO_NET_IFACE_RUNNING;
    else nif->flags &= ~NEKO_NET_IFACE_RUNNING;
    g_net_generation++;
}

static int arp_lookup_locked(netif_t* nif, uint32_t ip, uint8_t mac_out[6], uint64_t now) {
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        struct arp_entry* e = &g_arp[i];
        if (!e->used || e->ip != ip || e->iface_id != nif->id) continue;
        if (now - e->updated > ARP_LIFETIME) continue;
        if (mac_out) memcpy(mac_out, e->mac, 6);
        return 1;
    }
    return 0;
}

struct __attribute__((packed)) arp_packet {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint32_t spa;
    uint8_t tha[6];
    uint32_t tpa;
};

static void arp_send_locked(netif_t* nif, uint16_t op, uint32_t ip,
                            const uint8_t mac[6]) {
    struct arp_packet packet = {
        .htype = net_htons(1), .ptype = net_htons(NET_ETH_TYPE_IPV4),
        .hlen = 6, .plen = 4, .op = net_htons(op),
        .spa = net_htonl(nif->ip), .tpa = net_htonl(ip)
    };
    memcpy(packet.sha, nif->mac, 6);
    memcpy(packet.tha, mac, 6);
    net_ethernet_send(nif, op == 1 ? broadcast_mac : mac,
                      NET_ETH_TYPE_ARP, &packet, sizeof(packet));
}

int net_arp_resolve(netif_t* nif, uint32_t ip, uint8_t mac_out[6], uint64_t now) {
    if (!nif || !net_is_unicast(ip)) return 0;
    if (arp_lookup_locked(nif, ip, mac_out, now)) return 1;
    /* Send a rate-limited ARP request; the caller drops the packet until the
     * reply arrives and its retransmission timer fires again. */
    size_t slot = ARP_COUNT;
    uint64_t oldest = UINT64_MAX;
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        struct arp_entry* e = &g_arp[i];
        if (e->used && e->ip == ip && e->iface_id == nif->id) {
            if (now - e->requested_at >= 250 * NET_MS) {
                e->requested_at = now;
                arp_send_locked(nif, 1, ip, zero_mac);
            }
            return 0;
        }
        if (!e->used) { slot = i; break; }
        if (e->updated < oldest) { oldest = e->updated; slot = i; }
    }
    if (slot >= ARP_COUNT) slot = 0;
    memset(&g_arp[slot], 0, sizeof(g_arp[slot]));
    g_arp[slot].used = 1;
    g_arp[slot].iface_id = nif->id;
    g_arp[slot].ip = ip;
    g_arp[slot].updated = 0;
    g_arp[slot].requested_at = now;
    arp_send_locked(nif, 1, ip, zero_mac);
    return 0;
}

static void arp_input(netif_t* nif, const uint8_t src[6], const void* data, size_t len) {
    if (len < sizeof(struct arp_packet)) return;
    const struct arp_packet* p = data;
    if (p->htype != net_htons(1) || p->ptype != net_htons(NET_ETH_TYPE_IPV4) ||
        p->hlen != 6 || p->plen != 4) return;
    uint16_t op = net_ntohs(p->op);
    if (op != 1 && op != 2) return;
    if (memcmp(p->sha, src, 6) != 0) return;
    uint32_t spa = net_ntohl(p->spa);
    uint32_t tpa = net_ntohl(p->tpa);
    uint64_t now = cpu_monotonic_ns();
    /* Learn any sender that is on our link (RFC 826). */
    if (net_is_unicast(spa)) {
        size_t slot = ARP_COUNT;
        for (unsigned i = 0; i < ARP_COUNT; ++i) {
            if (g_arp[i].used && g_arp[i].ip == spa && g_arp[i].iface_id == nif->id) {
                slot = i;
                break;
            }
            if (!g_arp[i].used && slot == ARP_COUNT) slot = i;
        }
        if (slot < ARP_COUNT) {
            g_arp[slot].used = 1;
            g_arp[slot].iface_id = nif->id;
            g_arp[slot].ip = spa;
            memcpy(g_arp[slot].mac, src, 6);
            g_arp[slot].updated = now;
        }
    }
    if (op == 1 && nif->ip && tpa == nif->ip) {
        arp_send_locked(nif, 2, spa, src);
    }
}

int net_ethernet_send(netif_t* nif, const uint8_t dst[6], uint16_t type,
                      const void* data, size_t len) {
    if (!nif || !nif->send || !dst) return -1;
    if (len > NET_MAX_FRAME - NET_ETH_HEADER_LEN) return -1;
    uint8_t frame[NET_MAX_FRAME];
    memcpy(frame, dst, 6);
    memcpy(frame + 6, nif->mac, 6);
    frame[12] = (uint8_t)(type >> 8);
    frame[13] = (uint8_t)type;
    memcpy(frame + NET_ETH_HEADER_LEN, data, len);
    size_t wire = NET_ETH_HEADER_LEN + len;
    if (wire < 60) { memset(frame + wire, 0, 60 - wire); wire = 60; }
    if (nif->send(nif, frame, wire) != 0) return -1;
    nif->tx_packets++;
    nif->tx_bytes += (uint32_t)wire;
    return 0;
}

void net_receive(netif_t* nif, const void* frame, size_t len) {
    if (!nif || !frame || len < NET_ETH_HEADER_LEN || len > NET_MAX_FRAME) return;
    const uint8_t* p = (const uint8_t*)frame;
    if ((memcmp(p, nif->mac, 6) && memcmp(p, broadcast_mac, 6)) ||
        !mac_is_unicast(p + 6)) return;
    nif->rx_packets++;
    nif->rx_bytes += (uint32_t)len;
    uint16_t type = ((uint16_t)p[12] << 8) | p[13];
    const uint8_t* payload = p + NET_ETH_HEADER_LEN;
    size_t size = len - NET_ETH_HEADER_LEN;
    if (type == 0x8100 && size >= 4) {
        type = ((uint16_t)payload[2] << 8) | payload[3];
        payload += 4; size -= 4;
    }
    if (type == NET_ETH_TYPE_ARP) arp_input(nif, p + 6, payload, size);
    else if (type == NET_ETH_TYPE_IPV4) net_ipv4_input(nif, payload, size, p + 6);
    /* Feed timing jitter to the CSPRNG. */
    {
        uint64_t sample = cpu_monotonic_ns() ^ ((uint64_t)nif->rx_packets << 32);
        random_add_entropy(&sample, sizeof(sample));
    }
}

void net_boot_start(void) {
    if (g_started) return;
    g_started = 1;
    net_core_init();
    (void)net_config_load();
    /* Network PDVs register before net.ini is read (PDV autoload runs before
     * net_boot_start), so apply the freshly loaded per-interface profiles to
     * the already registered interfaces. */
    for (int i = 0; i < g_netif_count; i++) {
        if (g_netifs[i]) net_config_apply_iface_profile(g_netifs[i]);
    }
    /* Network drivers are ordinary PDEVICE\*.pdv modules now.  The PDV loader
     * runs before net_boot_start() and each matched module registers its
     * netif through kapi->register_netif(); nothing is built into the kernel. */
    int found = g_netif_count;
    if (!found) {
        if (pci_find_by_id(0x1022, 0x2000))
            log_printf("[NET ] AMD PCnet unsupported; select e1000 in the VM\n");
        log_printf("[NET ] no usable network interface (no network PDV matched)\n");
    }
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < g_netif_count; ++i) {
        netif_t* nif = g_netifs[i];
        if (!nif) continue;
        if (nif->mode == 1 && nif->ip) {
            nif->flags |= NEKO_NET_IFACE_RUNNING;
            log_printf("[NET ] %s static IPv4 %u.%u.%u.%u\n", nif->name,
                       nif->ip >> 24, (nif->ip >> 16) & 255,
                       (nif->ip >> 8) & 255, nif->ip & 255);
        } else if (nif->link_up) {
            net_dhcp_start(nif, 1);
        }
    }
    net_select_default_locked();
    spin_unlock_irqrestore(&g_net_lock, flags);
    /* Phase A4: SNTP client starts alongside DHCP; the worker tick only
     * transmits once the interface has a bound address. */
    sntp_init();
}

void net_init(void) {
    net_core_init();
}

/* Public snapshot used by the window manager, procfs and sysinfo. */
static void snapshot_locked(net_info_t* out) {
    memset(out, 0, sizeof(*out));
    netif_t* nif = g_default_iface;
    if (!nif) {
        for (int i = 0; i < g_netif_count; ++i) {
            if (g_netifs[i]) { nif = g_netifs[i]; break; }
        }
    }
    out->iface_count = (uint8_t)g_netif_count;
    out->preferred = (uint8_t)(net_config_preferred_iface() + 1);
    if (nif) {
        out->present = 1;
        out->link_up = nif->link_up;
        strncpy(out->driver, nif->driver, NET_NAME_LEN - 1);
        strncpy(out->name, nif->name, NET_NAME_LEN - 1);
        memcpy(out->mac, nif->mac, 6);
        out->type = nif->type;
        out->ip = nif->ip;
        out->netmask = nif->netmask;
        out->gateway = nif->gateway;
        out->dns = nif->dns1;
        out->dns1 = nif->dns1;
        out->dns2 = nif->dns2;
        out->rx_packets = nif->rx_packets;
        out->tx_packets = nif->tx_packets;
        out->rx_bytes = nif->rx_bytes;
        out->tx_bytes = nif->tx_bytes;
        out->dhcp_mode = (nif->mode == 0) ? 1 : 0;
    }
    for (int i = 0; i < g_netif_count; ++i) {
        if (g_netifs[i] && g_netifs[i]->type == NEKO_NET_IFACE_TYPE_WIFI) {
            wifi_status_t ws;
            memset(&ws, 0, sizeof(ws));
            /* g_net_lock is already held by the caller of snapshot_locked(). */
            if (wifi_get_status_locked(&ws) == 0) {
                out->wifi_enabled = ws.enabled ? 1 : 0;
                out->wifi_rssi = ws.rssi;
                out->wifi_channel = ws.channel;
                out->wifi_security = ws.security;
                if (ws.connected) strncpy(out->ssid, ws.ssid, sizeof(out->ssid) - 1);
            }
            break;
        }
    }
    uint64_t now = cpu_monotonic_ns();
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        if (!g_arp[i].used || !g_arp[i].updated) continue;
        if (now - g_arp[i].updated >= ARP_LIFETIME) continue;
        out->arp_entries++;
    }
}

void net_get_info(net_info_t* out) {
    if (!out) return;
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    snapshot_locked(out);
    spin_unlock_irqrestore(&g_net_lock, flags);
}

struct net_text { char* buf; size_t cap, len; };

static void text(struct net_text* t, const char* s) {
    while (*s && t->len + 1 < t->cap) t->buf[t->len++] = *s++;
    t->buf[t->len] = '\0';
}

static void number(struct net_text* t, uint32_t n) {
    char digits[11];
    size_t pos = sizeof(digits) - 1;
    digits[pos] = 0;
    do { digits[--pos] = (char)('0' + n % 10); n /= 10; } while (n);
    text(t, digits + pos);
}

static void ipv4_text(struct net_text* t, uint32_t ip) {
    for (int i = 24; i >= 0; i -= 8) {
        number(t, (ip >> i) & 255);
        if (i) text(t, ".");
    }
}

static void mac_text(struct net_text* t, const uint8_t mac[6]) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; ++i) {
        char pair[] = { hex[mac[i] >> 4], hex[mac[i] & 15], i == 5 ? 0 : ':', 0 };
        text(t, pair);
    }
}

int net_format_info(char* buf, size_t cap) {
    if (!buf || !cap) return 0;
    net_info_t info;
    net_get_info(&info);
    if (!info.present) {
        strncpy(buf, "Network Interface\n  No network device\n", cap - 1);
        buf[cap - 1] = 0;
        return (int)strlen(buf);
    }
    struct net_text t = { buf, cap, 0 };
    text(&t, "Network Interfaces\n");
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    for (int i = 0; i < g_netif_count; ++i) {
        netif_t* nif = g_netifs[i];
        if (!nif) continue;
        text(&t, "  ["); number(&t, (uint32_t)i); text(&t, "] "); text(&t, nif->name);
        text(&t, " ("); text(&t, nif->driver); text(&t, nif->type == NEKO_NET_IFACE_TYPE_WIFI ? " wifi" : " eth");
        text(&t, nif->flags & NEKO_NET_IFACE_DEFAULT ? ", default" : "");
        text(&t, ")\n    Link: "); text(&t, nif->link_up ? "UP" : "DOWN");
        text(&t, "  MAC: "); mac_text(&t, nif->mac);
        text(&t, "\n    IPv4: "); ipv4_text(&t, nif->ip);
        text(&t, "  Mask: "); ipv4_text(&t, nif->netmask);
        text(&t, "  GW: "); ipv4_text(&t, nif->gateway);
        text(&t, "\n    DNS1: "); ipv4_text(&t, nif->dns1);
        text(&t, "  DNS2: "); ipv4_text(&t, nif->dns2);
        text(&t, "\n    RX: "); number(&t, nif->rx_packets);
        text(&t, " packets / "); number(&t, (uint32_t)nif->rx_bytes);
        text(&t, " bytes  TX: "); number(&t, nif->tx_packets);
        text(&t, " packets / "); number(&t, (uint32_t)nif->tx_bytes);
        text(&t, " bytes\n");
    }
    uint64_t now = cpu_monotonic_ns();
    text(&t, "ARP Table\n");
    int arp_count = 0;
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        struct arp_entry* e = &g_arp[i];
        if (!e->used || !e->updated || now - e->updated >= ARP_LIFETIME) continue;
        text(&t, "  "); ipv4_text(&t, e->ip);
        text(&t, "  "); mac_text(&t, e->mac); text(&t, "\n");
        arp_count++;
    }
    if (!arp_count) text(&t, "  (empty)\n");
    spin_unlock_irqrestore(&g_net_lock, flags);
    return (int)t.len;
}
