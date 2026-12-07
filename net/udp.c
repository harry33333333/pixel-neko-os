#include "net_internal.h"
#include "string.h"

struct __attribute__((packed)) udp_header {
    uint16_t src, dst, length, checksum;
};

int net_udp_send(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport,
                 const void* data, size_t len, const uint8_t mac[6]) {
    uint8_t packet[NET_IPV4_MTU - 20];
    struct udp_header h = { net_htons(sport), net_htons(dport), 0, 0 };
    if (len > sizeof(packet) - sizeof(h)) return -1;
    size_t total = sizeof(h) + len;
    h.length = net_htons((uint16_t)total);
    memcpy(packet, &h, sizeof(h));
    memcpy(packet + sizeof(h), data, len);
    uint16_t check = net_transport_checksum(src, dst, 17, packet, total);
    if (!check) check = 0xffff;
    packet[6] = (uint8_t)(check >> 8);
    packet[7] = (uint8_t)check;
    return net_ipv4_send_raw(src, dst, 17, packet, total, mac);
}

void net_udp_input(uint32_t src, uint32_t dst, const void* packet, size_t len) {
    if (len < sizeof(struct udp_header)) return;
    const struct udp_header* h = packet;
    size_t total = net_ntohs(h->length);
    if (total < sizeof(*h) || total != len ||
        (h->checksum && net_transport_checksum(src, dst, 17, packet, total))) return;
    const uint8_t* data = (const uint8_t*)packet + sizeof(*h);
    size_t size = total - sizeof(*h);
    if (h->src == net_htons(67) && h->dst == net_htons(68))
        net_dhcp_input(src, data, size);
    else if (h->src == net_htons(53))
        net_dns_input(src, dst, net_ntohs(h->dst), data, size);
}
