#ifndef BROWSER_NET_PROXY_H
#define BROWSER_NET_PROXY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BNET_PROXY_NONE   0
#define BNET_PROXY_HTTP   1
#define BNET_PROXY_SOCKS5 2

typedef struct {
    int      type;        /* effective type after bypass: NONE/HTTP/SOCKS5 */
    int      configured;  /* kernel proxy_type before bypass */
    char     host[64];    /* proxy host */
    uint16_t port;        /* proxy port */
    int      has_auth;
    char     user[33];
    char     pass[33];
    char     bypass[128];
} bnet_proxy_t;

/* Reads PXE_NET_CTRL_GET_PROXY into cfg. Returns 1 when a proxy is configured
 * (type 1 or 2 with a non-empty host and port), 0 otherwise. */
int  bnet_proxy_read_config(bnet_proxy_t* cfg);
/* Applies bypass rules for target_host: out->type is NONE when bypassed. */
void bnet_proxy_select(const bnet_proxy_t* cfg, const char* target_host, bnet_proxy_t* out);
/* Convenience: read config + apply bypass for target_host. */
void bnet_proxy_resolve(const char* target_host, bnet_proxy_t* out);
/* Returns 1 if host matches a bypass rule list. Supports exact names and
 * subdomains, "*.domain", leading "*" suffix, trailing "*" prefix,
 * "192.168.*", dotted prefixes "192.168." and CIDR "192.168.0.0/16". */
int  bnet_proxy_bypass_match(const char* rules, const char* host);
/* Builds "Basic <base64(user:pass)>" into out. */
int  bnet_proxy_basic_auth(const char* user, const char* pass, char* out, size_t cap);
void bnet_proxy_format_key(const bnet_proxy_t* proxy, char* out, size_t cap);

/* Opens a TCP connection to the proxy and performs an HTTP CONNECT tunnel to
 * target_host:target_port. Returns connected fd (>0) or negative BNET_ERR_*. */
int bnet_proxy_http_tunnel_open(const bnet_proxy_t* proxy,
                                const char* target_host, uint16_t target_port,
                                uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                                char* err, size_t err_cap);
/* Opens a TCP connection to the proxy and performs a SOCKS5 CONNECT handshake
 * (RFC 1928, no-auth or username/password auth per RFC 1929). The target host
 * name is sent to the proxy as ATYP=3 (domain) so DNS happens proxy-side. */
int bnet_proxy_socks5_open(const bnet_proxy_t* proxy,
                           const char* target_host, uint16_t target_port,
                           uint64_t deadline_ms, int (*canceled)(void*), void* cu,
                           char* err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif
