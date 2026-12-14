/* DHCPv4 with multiple DNS servers, lease timers and T1/T2 renewal. */
#include "net_internal.h"
#include "cpu.h"
#include "log.h"
#include "string.h"
#include "random.h"

#define DHCP_COOKIE 0x63825363u
#define DHCP_DISCOVER 1
#define DHCP_OFFER 2
#define DHCP_REQUEST 3
#define DHCP_ACK 5
#define DHCP_NAK 6

struct __attribute__((packed)) dhcp_header {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16], sname[64], file[128];
    uint32_t cookie;
};

typedef struct {
    netif_t* nif;
    int active;
    int bound;
    uint32_t xid;
    uint8_t wanted;       /* expected server message */
    uint8_t request_is_renew;
    uint32_t ip, mask, gateway, dns1, dns2, server;
    uint32_t lease_sec;
    uint64_t lease_until, t1_at, t2_at;
    uint64_t retry_at;
    int attempts;
    int renewing;
} dhcp_inst_t;

static dhcp_inst_t g_dhcp[NET_MAX_IFACES];

static dhcp_inst_t* dchp_for(netif_t* nif, int create) {
    if (!nif) return NULL;
    for (int i = 0; i < NET_MAX_IFACES; ++i) {
        if (g_dhcp[i].active && g_dhcp[i].nif == nif) return &g_dhcp[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < NET_MAX_IFACES; ++i) {
        if (!g_dhcp[i].active) {
            memset(&g_dhcp[i], 0, sizeof(g_dhcp[i]));
            g_dhcp[i].nif = nif;
            g_dhcp[i].active = 1;
            return &g_dhcp[i];
        }
    }
    return NULL;
}

void net_dhcp_start(netif_t* nif, int force) {
    if (!nif) return;
    if (nif->mode == 1 && force <= 0) return;
    dhcp_inst_t* d = dchp_for(nif, 1);
    if (!d) return;
    if (!force && d->bound) {
        d->renewing = 1;
        d->wanted = DHCP_ACK;
        d->retry_at = 0;
        d->attempts = 0;
        d->request_is_renew = 1;
        return;
    }
    memset(d, 0, sizeof(*d));
    d->nif = nif;
    d->active = 1;
    d->bound = 0;
    d->xid = random_u32();
    d->wanted = DHCP_OFFER;
    d->renewing = 0;
    d->request_is_renew = 0;
    nif->ip = 0;
    nif->flags &= ~(NEKO_NET_IFACE_RUNNING | NEKO_NET_IFACE_DHCP);
    log_printf("[NET ] DHCP discover on %s\n", nif->name);
}

void net_dhcp_stop(netif_t* nif) {
    dhcp_inst_t* d = dchp_for(nif, 0);
    if (d) memset(d, 0, sizeof(*d));
}

int net_dhcp_bound(netif_t* nif) {
    dhcp_inst_t* d = dchp_for(nif, 0);
    return d && d->bound;
}

static int send_dhcp(dhcp_inst_t* d) {
    netif_t* nif = d->nif;
    static const uint8_t bcast[6] = NET_BROADCAST_MAC;
    (void)bcast;
    struct dhcp_header header;
    memset(&header, 0, sizeof(header));
    header.op = 1; header.htype = 1; header.hlen = 6;
    header.xid = net_htonl(d->xid);
    header.flags = net_htons(0x8000);
    header.cookie = net_htonl(DHCP_COOKIE);
    if (d->wanted == DHCP_ACK && d->request_is_renew && nif->ip)
        header.ciaddr = net_htonl(nif->ip);
    memcpy(header.chaddr, nif->mac, 6);
    uint8_t buf[400];
    memset(buf, 0, sizeof(buf));
    memcpy(buf, &header, sizeof(header));
    uint8_t* o = buf + sizeof(header);
    uint8_t msg = (d->wanted == DHCP_OFFER) ? DHCP_DISCOVER : DHCP_REQUEST;
    *o++ = 53; *o++ = 1; *o++ = msg;
    *o++ = 55; *o++ = 4; *o++ = 1; *o++ = 3; *o++ = 6; *o++ = 51;
    static const char host[] = "pixel-neko";
    *o++ = 12; *o++ = (uint8_t)(sizeof(host) - 1);
    memcpy(o, host, sizeof(host) - 1); o += sizeof(host) - 1;
    if (d->wanted == DHCP_ACK) {
        uint32_t ip = net_htonl(d->ip);
        *o++ = 50; *o++ = 4; memcpy(o, &ip, 4); o += 4;
        uint32_t server = net_htonl(d->server);
        *o++ = 54; *o++ = 4; memcpy(o, &server, 4); o += 4;
    }
    *o++ = 255;
    uint32_t dst = 0xffffffffu;
    uint32_t src = 0;
    if (d->wanted == DHCP_ACK && d->request_is_renew && d->server && nif->ip) {
        /* First try unicast renewal to the configured server. */
        src = nif->ip;
        dst = d->server;
        int rc = net_udp_send_on(nif, src, dst, 68, 67, buf, sizeof(buf));
        if (rc == 0) return 0;
        dst = 0xffffffffu;
        src = nif->ip;
    }
    return net_udp_send_on(nif, src, dst, 68, 67, buf, sizeof(buf));
}

void net_dhcp_tick_all(uint64_t now) {
    for (int i = 0; i < NET_MAX_IFACES; ++i) {
        dhcp_inst_t* d = &g_dhcp[i];
        if (!d->active || !d->nif) continue;
        netif_t* nif = d->nif;
        if (!nif->link_up) continue;
        if (d->bound) {
            if (d->lease_until && now >= d->lease_until) {
                d->bound = 0;
                d->wanted = DHCP_OFFER;
                d->renewing = 0;
                d->request_is_renew = 0;
                d->retry_at = 0;
                d->attempts = 0;
                nif->ip = 0;
                nif->flags &= ~(NEKO_NET_IFACE_RUNNING | NEKO_NET_IFACE_DHCP);
                log_printf("[NET ] DHCP lease expired on %s\n", nif->name);
                continue;
            }
            if (now >= d->t1_at && !d->renewing) {
                d->renewing = 1;
                d->wanted = DHCP_ACK;
                d->request_is_renew = 1;
                d->retry_at = 0;
                d->attempts = 0;
            }
            if (d->renewing) {
                if (now >= d->t2_at && d->wanted == DHCP_ACK) {
                    /* T2: rebind using broadcast. */
                    d->request_is_renew = 0;
                }
                if (now >= d->retry_at) {
                    if (send_dhcp(d) == 0) { d->attempts++; }
                    d->retry_at = now + 2000 * NET_MS;
                }
            }
            continue;
        }
        if (now < d->retry_at) continue;
        if (send_dhcp(d) == 0) d->attempts++;
        d->retry_at = now + (d->attempts < 3 ? 1000u : 2500u) * NET_MS;
    }
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

void net_dhcp_input(netif_t* nif, uint32_t src, const void* packet, size_t len) {
    (void)src;
    dhcp_inst_t* d = dchp_for(nif, 0);
    if (!d || !d->active || len < sizeof(struct dhcp_header)) return;
    const struct dhcp_header* h = (const struct dhcp_header*)packet;
    if (h->op != 2 || h->htype != 1 || h->hlen != 6 ||
        h->xid != net_htonl(d->xid) || h->cookie != net_htonl(DHCP_COOKIE) ||
        memcmp(h->chaddr, nif->mac, 6) != 0) return;
    const uint8_t* p = (const uint8_t*)packet + sizeof(*h);
    size_t left = len - sizeof(*h);
    uint8_t msg = 0;
    uint32_t server = 0, mask = 0, gateway = 0, dns1 = 0, dns2 = 0;
    uint32_t lease = 0, t1 = 0, t2 = 0;
    int end = 0;
    while (left) {
        uint8_t code = *p++;
        left--;
        if (!code) continue;
        if (code == 255) { end = 1; break; }
        if (!left) return;
        uint8_t size = *p++; --left;
        if (size > left) return;
        if (code == 53 && size == 1) msg = p[0];
        else if (code == 54 && size == 4) server = be32(p);
        else if (code == 1 && size == 4) mask = be32(p);
        else if (code == 3 && size >= 4) gateway = be32(p);
        else if (code == 6 && size >= 4) {
            dns1 = be32(p);
            if (size >= 8) dns2 = be32(p + 4);
        } else if (code == 51 && size == 4) lease = be32(p);
        else if (code == 58 && size == 4) t1 = be32(p);
        else if (code == 59 && size == 4) t2 = be32(p);
        p += size; left -= size;
    }
    if (!end) return;
    if (!net_is_unicast(server)) server = d->server;
    uint32_t ip = net_ntohl(h->yiaddr);
    uint64_t now = cpu_monotonic_ns();

    if (msg == DHCP_NAK && d->wanted == DHCP_ACK) {
        log_printf("[NET ] DHCP NAK on %s\n", nif->name);
        d->bound = 0; d->renewing = 0; d->request_is_renew = 0;
        d->wanted = DHCP_OFFER; d->retry_at = 0; d->attempts = 0;
        nif->ip = 0;
        nif->flags &= ~(NEKO_NET_IFACE_RUNNING | NEKO_NET_IFACE_DHCP);
        return;
    }
    if (msg == DHCP_OFFER && d->wanted == DHCP_OFFER) {
        if (!net_is_unicast(ip) || !net_is_unicast(server)) return;
        d->ip = ip; d->mask = mask; d->gateway = gateway;
        d->dns1 = dns1; d->dns2 = dns2; d->server = server;
        d->wanted = DHCP_ACK;
        d->attempts = 0;
        d->retry_at = 0;
        return;
    }
    if (msg == DHCP_ACK && d->wanted == DHCP_ACK &&
        (ip == d->ip || (ip == 0 && d->request_is_renew && nif->ip == d->ip)) &&
        server == d->server) {
        if (!ip) ip = d->ip;
        if (!mask) mask = d->mask;
        if (!gateway) gateway = d->gateway;
        if (!dns1) { dns1 = d->dns1; dns2 = d->dns2; }
        if (!mask || ((~mask + 1u) & ~mask)) return;
        if (!net_is_unicast(gateway) || ((gateway ^ ip) & mask)) gateway = 0;
        if (!net_is_unicast(dns1)) dns1 = 0;
        if (!net_is_unicast(dns2)) dns2 = 0;
        d->mask = mask; d->gateway = gateway; d->dns1 = dns1; d->dns2 = dns2;
        if (!lease) lease = 3600;
        if (lease < 60) lease = 60;
        if (lease > 7u * 24u * 3600u) lease = 7u * 24u * 3600u;
        d->lease_sec = lease;
        d->lease_until = now + (uint64_t)lease * NET_S;
        if (!t1) t1 = lease / 2;
        if (!t2) t2 = lease - lease / 8;
        d->t1_at = now + (uint64_t)t1 * NET_S;
        d->t2_at = now + (uint64_t)t2 * NET_S;
        d->bound = 1;
        d->renewing = 0;
        d->request_is_renew = 0;
        net_configure_iface(nif, 0, ip, mask, gateway, dns1, dns2);
        nif->flags |= NEKO_NET_IFACE_DHCP;
        log_printf("[NET ] DHCP lease: %u.%u.%u.%u on %s\n", ip >> 24,
                   (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, nif->name);
    }
}
