/* IPv4 framing, transport checksums and ICMP echo. */
#include "net_internal.h"
#include "string.h"
#include "cpu.h"
#include "random.h"
#include "wifi.h"

struct __attribute__((packed)) ipv4_header {
    uint8_t version_ihl, tos;
    uint16_t total, id, fragment;
    uint8_t ttl, protocol;
    uint16_t checksum;
    uint32_t src, dst;
};

struct __attribute__((packed)) icmp_echo {
    uint8_t type, code;
    uint16_t checksum;
    uint16_t id, seq;
    uint64_t token;
    uint8_t data[16];
};

static uint16_t ip_id;

static uint32_t add_words(uint32_t sum, const uint8_t* p, size_t len) {
    while (len >= 2) { sum += ((uint16_t)p[0] << 8) | p[1]; p += 2; len -= 2; }
    if (len) sum += (uint16_t)*p << 8;
    return sum;
}

static uint16_t finish_checksum(uint32_t sum) {
    while (sum >> 16) sum = (sum & 65535) + (sum >> 16);
    return (uint16_t)~sum;
}

uint16_t net_checksum(const void* data, size_t len) {
    return finish_checksum(add_words(0, data, len));
}

uint16_t net_transport_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                const void* data, size_t len) {
    uint32_t sum = (src >> 16) + (src & 65535) + (dst >> 16) + (dst & 65535) + proto + (uint32_t)len;
    return finish_checksum(add_words(sum, data, len));
}

int net_ipv4_send_raw(netif_t* nif, uint32_t src, uint32_t dst, uint8_t proto,
                      const void* data, size_t len, const uint8_t mac[6]) {
    if (!nif || !mac) return -1;
    if (len > NET_IPV4_MTU - sizeof(struct ipv4_header)) return -1;
    uint8_t buffer[NET_IPV4_MTU];
    struct ipv4_header header = {
        .version_ihl = 0x45, .total = net_htons((uint16_t)(sizeof(header) + len)),
        .id = net_htons(++ip_id), .fragment = net_htons(0x4000), .ttl = 64,
        .protocol = proto, .src = net_htonl(src), .dst = net_htonl(dst)
    };
    header.checksum = net_htons(net_checksum(&header, sizeof(header)));
    memcpy(buffer, &header, sizeof(header));
    memcpy(buffer + sizeof(header), data, len);
    return net_ethernet_send(nif, mac, NET_ETH_TYPE_IPV4, buffer, sizeof(header) + len);
}

int net_ping_send_raw(netif_t* nif, uint32_t src_ip, uint32_t dst_ip,
                      const uint8_t mac[6], uint64_t token) {
    struct icmp_echo ping;
    memset(&ping, 0, sizeof(ping));
    ping.type = 8;
    ping.id = (uint16_t)(0x4e45u);
    ping.seq = (uint16_t)(token & 0xffffu);
    ping.token = token;
    ping.checksum = net_htons(net_checksum(&ping, sizeof(ping)));
    return net_ipv4_send_raw(nif, src_ip, dst_ip, 1, &ping, sizeof(ping), mac);
}

static void icmp_input(netif_t* nif, uint32_t src, const uint8_t mac[6],
                       const void* data, size_t len) {
    if (len < 8 || net_checksum(data, len)) return;
    const struct icmp_echo* icmp = (const struct icmp_echo*)data;
    if (icmp->code) return;
    if (icmp->type == 8) {
        uint8_t reply[NET_IPV4_MTU - sizeof(struct ipv4_header)];
        if (len > sizeof(reply)) return;
        memcpy(reply, data, len);
        reply[0] = 0;
        reply[2] = reply[3] = 0;
        uint16_t check = net_checksum(reply, len);
        reply[2] = (uint8_t)(check >> 8);
        reply[3] = (uint8_t)check;
        net_ipv4_send_raw(nif, nif->ip, src, 1, reply, len, mac);
    } else if (icmp->type == 0 && len >= sizeof(*icmp)) {
        net_legacy_ping_reply(src, icmp->token);
        wifi_ping_reply(src, icmp->token);
    }
}

void net_ipv4_input(netif_t* nif, const void* packet, size_t len,
                    const uint8_t mac[6]) {
    if (!nif || len < sizeof(struct ipv4_header)) return;
    const struct ipv4_header* ip = packet;
    unsigned ihl = (ip->version_ihl & 15u) * 4u;
    unsigned total = net_ntohs(ip->total);
    if ((ip->version_ihl >> 4) != 4 || ihl < sizeof(*ip) || total < ihl || total > len ||
        total > NET_IPV4_MTU || (net_ntohs(ip->fragment) & 0x3fffu) ||
        net_checksum(ip, ihl)) return;
    uint32_t src = net_ntohl(ip->src), dst = net_ntohl(ip->dst);
    const uint8_t* payload = (const uint8_t*)packet + ihl;
    unsigned plen = total - ihl;
    uint32_t my_ip = nif->ip;
    int for_us = my_ip && dst == my_ip;
    int broadcast = dst == 0xffffffffu || (nif->netmask && my_ip &&
                    dst == (my_ip | ~nif->netmask));
    if (ip->protocol == 17 && (for_us || broadcast || !my_ip || net_dhcp_bound(nif) == 0))
        net_udp_input(nif, src, dst, payload, plen);
    if (!for_us) return;
    if (ip->protocol == 1) icmp_input(nif, src, mac, payload, plen);
    else if (ip->protocol == 6) net_tcp_input(nif, src, dst, payload, plen);
}
