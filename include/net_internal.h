#ifndef _NET_INTERNAL_H
#define _NET_INTERNAL_H

#include "net.h"

#define NET_ETH_HEADER_LEN 14
#define NET_ETH_TYPE_IPV4  0x0800
#define NET_ETH_TYPE_ARP   0x0806
#define NET_IPV4_MTU       1500
#define NET_MS             1000000ULL
#define NET_BROADCAST_MAC  { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }

/* Hardware, protocol globals and the single client job share one IRQ-safe
 * lock. Internal callbacks run under that lock and never call net_poll. */
extern netif_t* g_netif;
extern uint32_t g_ip, g_netmask, g_gateway, g_dns;

extern struct net_job {
    neko_net_request_t request;
    uint64_t owner, deadline, retry_at;
    uint32_t handle, value;
    int status; /* 0 pending, 1 success, negative errno */
    uint8_t mac[6];
    unsigned attempts;
} net_job;

static inline uint16_t net_htons(uint16_t v) { return __builtin_bswap16(v); }
static inline uint16_t net_ntohs(uint16_t v) { return net_htons(v); }
static inline uint32_t net_htonl(uint32_t v) { return __builtin_bswap32(v); }
static inline uint32_t net_ntohl(uint32_t v) { return net_htonl(v); }

uint16_t net_checksum(const void* data, size_t len);
uint16_t net_transport_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                const void* data, size_t len);
int net_is_unicast(uint32_t ip);
uint32_t net_next_hop(uint32_t ip);
int net_ethernet_send(const uint8_t dst[6], uint16_t type, const void* data, size_t len);
int net_ipv4_send_raw(uint32_t src, uint32_t dst, uint8_t proto,
                      const void* data, size_t len, const uint8_t dst_mac[6]);
void net_ipv4_input(const void* packet, size_t len, const uint8_t src_mac[6]);
void net_configure(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns);
int net_udp_send(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport,
                 const void* data, size_t len, const uint8_t mac[6]);
void net_udp_input(uint32_t src, uint32_t dst, const void* packet, size_t len);
int net_dhcp_active(void);
void net_dhcp_start(void);
void net_dhcp_tick(uint64_t now);
void net_dhcp_input(uint32_t src, const void* packet, size_t len);
int net_dns_valid_name(const char* name, size_t len);
void net_dns_start(uint64_t now);
void net_dns_tick(uint64_t now);
void net_dns_input(uint32_t src, uint32_t dst, uint16_t port, const void* packet, size_t len);
void net_ping_start(uint64_t now);
void net_tcp_start(uint64_t now);
void net_tcp_tick(uint64_t now);
void net_tcp_input(uint32_t src, uint32_t dst, const void* packet, size_t len);
void net_tcp_reset(void);
size_t net_tcp_received(void);
size_t net_tcp_read(size_t offset, void* dst, size_t cap);

#endif
