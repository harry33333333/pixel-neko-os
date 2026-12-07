/* DHCPv4 DISCOVER/OFFER/REQUEST/ACK. Manual renewal restarts discovery. */
#include "net_internal.h"
#include "cpu.h"
#include "log.h"
#include "string.h"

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

static struct {
    uint32_t xid, ip, mask, gateway, dns, server;
    uint8_t wanted;
} dhcp;

void net_dhcp_start(void) {
    memset(&dhcp, 0, sizeof(dhcp));
    uint64_t now = cpu_monotonic_ns();
    dhcp.xid = (uint32_t)(now ^ (now >> 32)) ^ (net_job.handle * 0x9e3779b9u);
    dhcp.wanted = DHCP_OFFER;
}

int net_dhcp_active(void) {
    return net_job.handle && !net_job.status && net_job.attempts &&
           net_job.request.operation == NEKO_NET_DHCP;
}

static int send_dhcp(void) {
    static const uint8_t bcast[6] = NET_BROADCAST_MAC;
    struct dhcp_header header = {
        .op = 1, .htype = 1, .hlen = 6, .xid = net_htonl(dhcp.xid),
        .flags = net_htons(0x8000), .cookie = net_htonl(DHCP_COOKIE)
    };
    memcpy(header.chaddr, g_netif->mac, 6);
    uint8_t buf[300] = {0};
    memcpy(buf, &header, sizeof(header));
    uint8_t options[] = {53, 1, dhcp.wanted == DHCP_OFFER ? DHCP_DISCOVER : DHCP_REQUEST,
                         55, 3, 1, 3, 6, 12, 10, 'p','i','x','e','l','-','n','e','k','o'};
    memcpy(buf + sizeof(header), options, sizeof(options));
    uint8_t* o = buf + sizeof(header) + sizeof(options);
    if (dhcp.wanted == DHCP_ACK) {
        uint32_t ip = net_htonl(dhcp.ip), server = net_htonl(dhcp.server);
        *o++ = 50; *o++ = 4; memcpy(o, &ip, 4); o += 4;
        *o++ = 54; *o++ = 4; memcpy(o, &server, 4); o += 4;
    }
    *o = 255;
    return net_udp_send(0, 0xffffffffu, 68, 67, buf, sizeof(buf), bcast);
}

void net_dhcp_tick(uint64_t now) {
    if (!g_netif->link_up || now < net_job.retry_at) return;
    if (net_job.attempts == 0 && dhcp.wanted == DHCP_OFFER)
        log_printf("[NET ] DHCP discover\n");
    if (send_dhcp() == 0) ++net_job.attempts;
    net_job.retry_at = now + 850 * NET_MS;
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

void net_dhcp_input(uint32_t src, const void* packet, size_t len) {
    (void)src; /* Relays need not have the server identifier's source address. */
    if (!net_dhcp_active() || len < sizeof(struct dhcp_header)) return;
    const struct dhcp_header* h = packet;
    if (h->op != 2 || h->htype != 1 || h->hlen != 6 || h->xid != net_htonl(dhcp.xid) ||
        h->cookie != net_htonl(DHCP_COOKIE) || memcmp(h->chaddr, g_netif->mac, 6)) return;
    const uint8_t* p = (const uint8_t*)packet + sizeof(*h);
    size_t left = len - sizeof(*h);
    uint8_t msg = 0;
    uint32_t server = 0, mask = 0, gateway = 0, dns = 0;
    int end = 0;
    while (left) {
        uint8_t code = *p++; --left;
        if (!code) continue;
        if (code == 255) { end = 1; break; }
        if (!left) return;
        uint8_t size = *p++; --left;
        if (size > left) return;
        if (code == 53 && size == 1) msg = p[0];
        else if (code == 54 && size == 4) server = be32(p);
        else if (code == 1 && size == 4) mask = be32(p);
        else if (code == 3 && size && !(size & 3)) gateway = be32(p);
        else if (code == 6 && size && !(size & 3)) dns = be32(p);
        p += size; left -= size;
    }
    if (!end || !net_is_unicast(server)) return;
    uint32_t ip = net_ntohl(h->yiaddr);
    if (dhcp.wanted == DHCP_ACK && msg == DHCP_NAK && server == dhcp.server) {
        net_configure(0, 0, 0, 0);
        net_job.status = -NEKO_ENOENT;
        return;
    }
    if (!net_is_unicast(ip) || msg != dhcp.wanted) return;
    if (msg == DHCP_OFFER) {
        dhcp.server = server; dhcp.ip = ip; dhcp.mask = mask;
        dhcp.gateway = gateway; dhcp.dns = dns;
        dhcp.wanted = DHCP_ACK;
        net_job.attempts = 0;
        net_job.retry_at = 0;
    } else if (ip == dhcp.ip && server == dhcp.server) {
        if (!mask) mask = dhcp.mask;
        if (!gateway) gateway = dhcp.gateway;
        if (!dns) dns = dhcp.dns;
        if (!mask || ((~mask + 1u) & ~mask)) return;
        if (!net_is_unicast(gateway) || ((gateway ^ ip) & mask)) gateway = 0;
        if (!net_is_unicast(dns)) dns = 0;
        net_configure(ip, mask, gateway, dns);
        net_job.status = 1;
        log_printf("[NET ] DHCP lease: %u.%u.%u.%u\n", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    }
}
