#ifndef _SNTP_H
#define _SNTP_H

#include <stdint.h>
#include <stddef.h>
#include "neko_abi.h"

struct netif;

/* Phase A4 kernel SNTP client (RFC 4330 unicast client mode).
 * Started once networking is up; adjusts the kernel wall clock (never CMOS)
 * and refreshes every interval (default 6 hours, configurable in net.ini
 * [ntp] servers=..., interval_sec=... or interval_hours=...). */

void sntp_init(void);
void sntp_reload_config(void);
/* Called from the network worker tick (g_net_lock held). */
void sntp_tick(uint64_t now_ns);
/* Called from UDP input for replies to the SNTP client port (g_net_lock held). */
void sntp_on_udp(struct netif* nif, uint32_t src_ip, uint16_t src_port,
                 uint16_t dst_port, const void* data, size_t len);
void sntp_get_status(neko_time_status_t* out);

#endif /* _SNTP_H */
