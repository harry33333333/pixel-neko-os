#ifndef _NET_H
#define _NET_H

#include <stdint.h>
#include <stddef.h>
#include "neko_abi.h"

#define NET_MAX_FRAME  2048
#define NET_MAC_LEN    6
#define NET_NAME_LEN   16

typedef struct netif {
    char     name[NET_NAME_LEN];
    uint8_t  mac[NET_MAC_LEN];
    int      link_up;
    int    (*send)(const void* data, size_t len);
    void   (*poll)(void);
} netif_t;

typedef struct net_info {
    int      present;
    int      link_up;
    char     driver[NET_NAME_LEN];
    uint8_t  mac[NET_MAC_LEN];
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint32_t rx_bytes;
    uint32_t tx_bytes;
    uint32_t arp_entries;
} net_info_t;

void net_init(void);
void net_poll(void);
void net_get_info(net_info_t* out);
int  net_format_info(char* buf, size_t cap);

int  net_begin(uint64_t owner, const neko_net_request_t* request);
int  net_status(uint64_t owner, uint32_t handle, uint32_t* value);
int  net_read(uint64_t owner, uint32_t handle, size_t offset, void* dst, size_t cap);
int  net_close(uint64_t owner, uint32_t handle);
void net_release_owner(uint64_t owner);

/* Drivers register during boot; only call receive synchronously from poll. */
int  net_register_netif(netif_t* nif);
void net_receive(const void* frame, size_t len);

#endif
