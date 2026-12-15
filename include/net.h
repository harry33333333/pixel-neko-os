#ifndef _NET_H
#define _NET_H

#include <stdint.h>
#include <stddef.h>
#include "neko_abi.h"

#define NET_MAX_FRAME  2048
#define NET_MAC_LEN    6
#define NET_NAME_LEN   16
#define NET_MAX_IFACES 8

typedef struct netif {
    char     name[NET_NAME_LEN];    /* logical name: eth0, wlan0 ... */
    char     driver[NET_NAME_LEN];  /* driver name: e1000, rtl8139 ... */
    uint8_t  id;
    uint8_t  type;                  /* NEKO_NET_IFACE_TYPE_* */
    uint16_t mtu;
    uint8_t  mac[NET_MAC_LEN];
    uint8_t  link_up;
    uint8_t  mode;                  /* 0 = DHCP, 1 = static */
    uint8_t  reserved[2];
    uint32_t flags;                 /* NEKO_NET_IFACE_* */
    uint32_t ip, netmask, gateway, dns1, dns2;
    uint32_t rx_packets, tx_packets;
    uint64_t rx_bytes, tx_bytes;
    void*    priv;
    int    (*send)(struct netif* nif, const void* data, size_t len);
    void   (*poll)(struct netif* nif);
} netif_t;

typedef struct net_info {
    int      present;
    int      link_up;
    char     driver[NET_NAME_LEN];
    char     name[NET_NAME_LEN];
    uint8_t  mac[NET_MAC_LEN];
    uint8_t  type;
    uint8_t  iface_count;
    uint8_t  preferred;
    uint8_t  dhcp_mode;
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;       /* primary DNS (legacy field) */
    uint32_t dns1;
    uint32_t dns2;
    uint32_t rx_packets, tx_packets;
    uint64_t rx_bytes, tx_bytes;
    uint32_t arp_entries;
    char     ssid[33];
    int32_t  wifi_rssi;
    uint32_t wifi_channel;
    uint32_t wifi_security;
    uint8_t  wifi_enabled;
} net_info_t;

void net_core_init(void);
void net_boot_start(void);
void net_init(void);            /* legacy alias: core init when not started */
void net_worker_start(void);
void net_poll(void);            /* compatibility: advances the stack one step */

void net_get_info(net_info_t* out);
int  net_format_info(char* buf, size_t cap);

/* Legacy one-shot request ABI (syscalls 80..83), kept for compatibility. */
int  net_begin(uint64_t owner, const neko_net_request_t* request);
int  net_status(uint64_t owner, uint32_t handle, uint32_t* value);
int  net_read(uint64_t owner, uint32_t handle, size_t offset, void* dst, size_t cap);
int  net_close(uint64_t owner, uint32_t handle);
void net_release_owner(uint64_t owner);

/* Full-duplex socket ABI (syscalls 84..92). */
int  net_socket_open(uint32_t owner, int type);
int  net_socket_connect(uint32_t owner, int fd, uint32_t ip, uint16_t port);
int  net_socket_send(uint32_t owner, int fd, const void* data, size_t len);
int  net_socket_recv(uint32_t owner, int fd, void* data, size_t len);
int  net_socket_shutdown(uint32_t owner, int fd, int how);
int  net_socket_close(uint32_t owner, int fd);
int  net_socket_poll(uint32_t owner, neko_pollfd_t* fds, int nfds);
void net_socket_release_owner(uint32_t owner);
int  net_socket_state(uint32_t owner, int fd, int* error_out);
int  net_socket_setopt(uint32_t owner, int fd, int opt, int value);
int  net_socket_getopt(uint32_t owner, int fd, int opt);

/* Phase A3 eventfd-like waker handles (pollable with POLLIN). */
int  net_waker_open(uint32_t owner, uint32_t flags);
int  net_waker_write(uint32_t owner, int handle, uint64_t value);
int  net_waker_read(uint32_t owner, int handle, uint64_t* out_value);
int  net_waker_close(uint32_t owner, int handle);

/* Drivers register during network boot; receive is called from poll context. */
int  net_register_netif(netif_t* nif);
void net_unregister_netif(netif_t* nif);
void net_receive(netif_t* nif, const void* frame, size_t len);
netif_t* net_get_default_iface(void);
netif_t* net_find_iface_by_id(int id);
netif_t* net_find_iface_by_name(const char* name);
int  net_iface_count(void);
void net_configure_iface(netif_t* nif, uint8_t mode, uint32_t ip, uint32_t mask,
                         uint32_t gateway, uint32_t dns1, uint32_t dns2);

/* Global network control dispatcher (syscall 91). */
int  net_ctrl_dispatch(uint32_t owner, neko_net_ctrl_t* req);

#endif
