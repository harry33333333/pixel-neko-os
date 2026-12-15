#ifndef BROWSER_NET_PSL_MIN_H
#define BROWSER_NET_PSL_MIN_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Original, compact public-suffix table (no Mozilla PSL data, which is
 * MPL-2.0). Any single-label suffix is treated as a public suffix through the
 * implicit "*" rule; this table only lists multi-label public suffixes and a
 * few exceptions. Covers all ccTLDs, generic TLDs, cn second-level suffixes
 * (including all provincial xx.cn), com.hk/com.tw/co.jp/co.uk and similar.
 */
const char* bnet_psl_table_version(void);

/* Returns 1 when domain (lowercase, no leading/trailing dot) is itself a
 * public suffix ("com", "com.cn", "co.uk", ...), 0 otherwise. */
int bnet_psl_is_public_suffix(const char* domain);

/* Returns 1 for dotted-quad IPv4 literals. */
int bnet_psl_is_ip(const char* host);

/* Writes the registrable domain (eTLD+1) of host. For IPs and single-label
 * hosts writes the host itself. Returns 0 on success, -1 for empty/invalid
 * hosts or when the host is itself a public suffix without registrable label. */
int bnet_psl_registrable_domain(const char* host, char* out, size_t cap);

/* Domain-match: host equals domain or is a subdomain of it. */
int bnet_psl_domain_matches(const char* host, const char* domain);

#ifdef __cplusplus
}
#endif

#endif
