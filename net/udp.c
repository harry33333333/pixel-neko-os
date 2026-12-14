#include "net_internal.h"
#include "string.h"
#include "cpu.h"

struct __attribute__((packed)) udp_header {
    uint16_t src, dst, length, checksum;
};

int net_udp_send_on(netif_t* nif, uint32_t src, uint32_t dst, uint16_t sport,
                    uint16_t dport, const void* data, size_t len) {
    if (!nif) return -1;
    uint8_t packet[NET_IPV4_MTU - 20];
    struct udp_header h = { net_htons(sport), net_htons(dport), 0, 0 };
    if (len > sizeof(packet) - sizeof(h)) return -1;
    size_t total = sizeof(h) + len;
    h.length = net_htons((uint16_t)total);
    memcpy(packet, &h, sizeof(h));
    if (len) memcpy(packet + sizeof(h), data, len);
    if (!src) src = nif->ip;
    uint16_t check = net_transport_checksum(src, dst, 17, packet, total);
    if (!check) check = 0xffff;
    packet[6] = (uint8_t)(check >> 8);
    packet[7] = (uint8_t)check;

    static const uint8_t bcast[6] = NET_BROADCAST_MAC;
    const uint8_t* dst_mac = bcast;
    if (dst != 0xffffffffu && !(nif->netmask && nif->ip && dst == (nif->ip | ~nif->netmask))) {
        uint32_t hop = net_route_next_hop(nif, dst);
        if (!hop) return -1;
        if (!net_arp_resolve(nif, hop, NULL, cpu_monotonic_ns())) return -NEKO_EAGAIN;
        /* Re-fetch into a stack buffer so the ARP lookup cannot race. */
        uint8_t mac[6];
        if (!net_arp_resolve(nif, hop, mac, cpu_monotonic_ns())) return -NEKO_EAGAIN;
        uint8_t local_mac[6];
        memcpy(local_mac, mac, 6);
        return net_ipv4_send_raw(nif, src, dst, 17, packet, total, local_mac);
    }
    return net_ipv4_send_raw(nif, src, dst, 17, packet, total, dst_mac);
}

void net_udp_input(netif_t* nif, uint32_t src, uint32_t dst,
                   const void* packet, size_t len) {
    if (!nif || len < sizeof(struct udp_header)) return;
    const struct udp_header* h = packet;
    size_t total = net_ntohs(h->length);
    if (total < sizeof(*h) || total > len) return;
    if (h->checksum && net_transport_checksum(src, dst, 17, packet, total)) return;
    const uint8_t* data = (const uint8_t*)packet + sizeof(*h);
    size_t size = total - sizeof(*h);
    uint16_t sport = net_ntohs(h->src), dport = net_ntohs(h->dst);
    if (sport == 67 && dport == 68) net_dhcp_input(nif, src, data, size);
    if (sport == 53) net_dns_input(nif, src, dst, sport, dport, data, size);
    (void)net_socket_udp_deliver(nif, src, sport, dport, data, size);
}
