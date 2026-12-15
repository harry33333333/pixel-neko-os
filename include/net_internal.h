#ifndef _NET_INTERNAL_H
#define _NET_INTERNAL_H

#include "net.h"
#include "spinlock.h"
#include "heap.h"

#define NET_ETH_HEADER_LEN 14
#define NET_ETH_TYPE_IPV4  0x0800
#define NET_ETH_TYPE_ARP   0x0806
#define NET_ETHERNET_MTU   1500
#define NET_IPV4_MTU       1500
#define NET_MS             1000000ULL
#define NET_S              1000000000ULL
#define NET_BROADCAST_MAC  { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }

#define NET_SOCK_MAX       256
#define TCP_RX_BUF_SIZE    (128u * 1024u)
#define TCP_TX_BUF_SIZE    (64u * 1024u)
#define UDP_RX_BUF_SIZE    (32u * 1024u)
#define TCP_OOO_MAX        64

extern spinlock_t g_net_lock;
extern uint32_t g_net_generation;

static inline uint16_t net_htons(uint16_t v) { return __builtin_bswap16(v); }
static inline uint16_t net_ntohs(uint16_t v) { return net_htons(v); }
static inline uint32_t net_htonl(uint32_t v) { return __builtin_bswap32(v); }
static inline uint32_t net_ntohl(uint32_t v) { return net_htonl(v); }

uint16_t net_checksum(const void* data, size_t len);
uint16_t net_transport_checksum(uint32_t src, uint32_t dst, uint8_t proto,
                                const void* data, size_t len);
int net_is_unicast(uint32_t ip);
int net_ethernet_send(netif_t* nif, const uint8_t dst[6], uint16_t type,
                      const void* data, size_t len);
int net_ipv4_send_raw(netif_t* nif, uint32_t src, uint32_t dst, uint8_t proto,
                      const void* data, size_t len, const uint8_t dst_mac[6]);
void net_ipv4_input(netif_t* nif, const void* packet, size_t len,
                    const uint8_t src_mac[6]);
int net_arp_resolve(netif_t* nif, uint32_t ip, uint8_t mac_out[6], uint64_t now);
uint32_t net_route_next_hop(netif_t* nif, uint32_t ip);

int net_udp_send_on(netif_t* nif, uint32_t src, uint32_t dst, uint16_t sport,
                    uint16_t dport, const void* data, size_t len);
void net_udp_input(netif_t* nif, uint32_t src, uint32_t dst,
                   const void* packet, size_t len);

void net_dhcp_start(netif_t* nif, int force);
void net_dhcp_stop(netif_t* nif);
int  net_dhcp_bound(netif_t* nif);
void net_dhcp_tick_all(uint64_t now);
void net_dhcp_input(netif_t* nif, uint32_t src, const void* packet, size_t len);

void net_dns_tick_all(uint64_t now);
void net_dns_input(netif_t* nif, uint32_t src, uint32_t dst,
                   uint16_t sport, uint16_t dport,
                   const void* packet, size_t len);
int  net_dns_query_start(const char* name);
int  net_dns_query_start_auto(const char* name);
int  net_dns_query_find_pending(const char* name);
int  net_dns_query_status(int query_id, uint32_t* out_ip);
int  net_dns_query_status_all(int query_id, uint32_t* out_ips, int max_ips,
                              int* out_count, uint32_t* out_ttl);
int  net_dns_cache_resolve(const char* name, uint32_t* out_ips, int max_ips,
                           int* out_count, uint32_t* out_ttl);
void net_dns_query_close(int query_id);
int  net_dns_valid_name(const char* name, size_t len);

void net_tcp_tick_all(uint64_t now);
void net_tcp_input(netif_t* nif, uint32_t src, uint32_t dst,
                   const void* packet, size_t len);

void net_socket_init(void);
void net_socket_tick(uint64_t now);
int  net_socket_udp_deliver(netif_t* nif, uint32_t src_ip, uint16_t src_port,
                            uint16_t dst_port, const void* data, size_t len);
void net_socket_on_iface_removed(netif_t* nif);
void net_refresh_default_locked(void);
void net_dns_tcp_poll(void);

void net_legacy_tick_all(uint64_t now);
void net_legacy_ping_reply(uint32_t src, uint64_t token);
void net_legacy_on_iface_removed(netif_t* nif);
int  net_ping_send_raw(netif_t* nif, uint32_t src_ip, uint32_t dst_ip,
                       const uint8_t mac[6], uint64_t token);

/* net_config.c */
void net_config_init(void);
int  net_config_load(void);
int  net_config_save(void);
const char* net_config_path(void);
int  net_config_preferred_iface(void); /* returns iface id, -1 for auto */
int  net_config_wifi_enabled(void);
void net_config_apply_iface_profile(netif_t* nif);
void net_config_set_iface_profile(netif_t* nif, uint8_t mode, uint32_t ip,
                                  uint32_t mask, uint32_t gw,
                                  uint32_t dns1, uint32_t dns2);
void net_config_set_preferred(const char* name);
void net_config_set_wifi_enabled(int enabled);
void net_config_remember_wifi(const char* ssid, const char* ssid_hex,
                              uint8_t security, const uint8_t pmk[32],
                              int has_pmk, int auto_connect);
int  net_config_forget_wifi(const char* ssid);
int  net_config_set_wifi_priority(const char* ssid, int priority);
int  net_config_known_wifi_count(void);
int  net_config_known_wifi_get(int index, char ssid[33], int* priority,
                               int* auto_connect, uint8_t* security,
                               uint8_t pmk_out[32], int* has_pmk);
int  net_config_find_wifi(const char* ssid, uint8_t pmk_out[32], int* has_pmk);
void net_config_get_proxy(uint32_t* type, char host[64], uint32_t* port,
                          char user[32], char pass[32], char bypass[128]);
int  net_config_set_proxy(uint32_t type, const char* host, uint32_t port,
                          const char* user, const char* pass, const char* bypass);
void net_config_get_ntp(int* enabled, char servers[NEKO_NTP_SERVER_MAX],
                        uint32_t* interval_sec);
int  net_config_set_ntp(int enabled, const char* servers, uint32_t interval_sec);

#endif
