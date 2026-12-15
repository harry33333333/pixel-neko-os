#ifndef _DNS_PARSE_H
#define _DNS_PARSE_H

#include <stdint.h>
#include <stddef.h>

/* Pure DNS wire-format helpers shared by the kernel resolver and host tests. */

int  dns_hostname_valid(const char* name, size_t len);
void dns_name_normalize(const char* in, char* out, size_t cap);
int  dns_ipv4_literal(const char* s, uint32_t* out);
/*
 * Parse a DNS reply for `want` (already lowercase). Collects up to max_ips A
 * records in answer order, following CNAME chains (up to 8 hops).
 * Returns 1 when at least one address was found, 0 for a clean negative
 * (NXDOMAIN/NODATA -> *out_negative = 1, other rcode -> 2), -1 malformed.
 */
int  dns_parse_a_records(const uint8_t* p, size_t len, const char* want,
                         uint32_t* out_ips, int max_ips, int* out_count,
                         uint32_t* out_ttl, int* out_negative);

#endif /* _DNS_PARSE_H */
