/* Persistent network configuration (system/net.ini) and NET_CTRL dispatch. */
#include "net_internal.h"
#include "vfs.h"
#include "settings.h"
#include "fat.h"
#include "log.h"
#include "string.h"
#include "cpu.h"
#include "scheduler.h"
#include "wifi.h"
#include "sntp.h"

#define NET_CFG_MAX_WIFI 16
#define NET_CFG_MAX_PROFILES 8
#define NET_CFG_BUF 8192
#define NET_NTP_DEFAULT_SERVERS "ntp.aliyun.com,ntp.tencent.com,cn.pool.ntp.org"
#define NET_NTP_DEFAULT_INTERVAL 21600u

typedef struct {
    char     name[NET_NAME_LEN];
    int      used;
    uint8_t  mode;
    uint32_t ip, netmask, gateway, dns1, dns2;
} cfg_profile_t;

typedef struct {
    int      used;
    char     ssid[33];
    char     ssid_hex[65];
    uint8_t  security;
    uint8_t  auto_connect;
    uint8_t  has_pmk;
    uint8_t  pad;
    int32_t  priority;
    uint8_t  pmk[32];
} cfg_wifi_t;

static cfg_profile_t g_profiles[NET_CFG_MAX_PROFILES];
static cfg_wifi_t g_wifi[NET_CFG_MAX_WIFI];
static char g_preferred[NET_NAME_LEN];
static int g_wifi_enabled;
static uint32_t g_proxy_type, g_proxy_port;
static char g_proxy_host[64], g_proxy_user[32], g_proxy_pass[32], g_proxy_bypass[128];
static int g_ntp_enabled;
static uint32_t g_ntp_interval;
static char g_ntp_servers[NEKO_NTP_SERVER_MAX];
static int g_config_loaded = 0;

static void cfg_copy(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) { dst[0] = 0; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static char lower_c(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static int name_eq(const char* a, const char* b) {
    while (*a && *b) {
        if (lower_c(*a++) != lower_c(*b++)) return 0;
    }
    return *a == 0 && *b == 0;
}

static uint32_t parse_ipv4(const char* s) {
    if (!s) return 0;
    uint32_t ip = 0;
    for (int part = 0; part < 4; ++part) {
        unsigned v = 0, n = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s++ - '0');
            if (++n > 3 || v > 255) return 0;
        }
        if (!n || (part < 3 && *s != '.') || (part == 3 && *s != 0)) return 0;
        if (part < 3) ++s;
        ip = (ip << 8) | v;
    }
    return ip;
}

static int parse_int(const char* s, int def) {
    if (!s || !*s) return def;
    int neg = 0, v = 0;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex(const char* s, uint8_t* out, size_t bytes) {
    if (!s || strlen(s) < bytes * 2) return 0;
    for (size_t i = 0; i < bytes; ++i) {
        int hi = hex_nibble(s[i * 2]), lo = hex_nibble(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 1;
}

static void hex_encode(const uint8_t* data, size_t len, char* out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = hex[data[i] >> 4];
        out[i * 2 + 1] = hex[data[i] & 15];
    }
    out[len * 2] = 0;
}

const char* net_config_path(void) {
    static char path[64];
    char drive = settings_get_system_drive();
    if (!drive) { path[0] = 0; return path; }
    path[0] = drive; path[1] = ':'; path[2] = '\\';
    cfg_copy(path + 3, sizeof(path) - 3, "system\\net.ini");
    return path;
}

void net_config_init(void) {
    memset(g_profiles, 0, sizeof(g_profiles));
    memset(g_wifi, 0, sizeof(g_wifi));
    cfg_copy(g_preferred, sizeof(g_preferred), "auto");
    g_wifi_enabled = 1;
    g_proxy_type = NEKO_NET_PROXY_NONE;
    g_proxy_port = 0;
    g_proxy_host[0] = g_proxy_user[0] = g_proxy_pass[0] = 0;
    cfg_copy(g_proxy_bypass, sizeof(g_proxy_bypass), "localhost,127.0.0.1,192.168.*");
    g_ntp_enabled = 1;
    g_ntp_interval = NET_NTP_DEFAULT_INTERVAL;
    cfg_copy(g_ntp_servers, sizeof(g_ntp_servers), NET_NTP_DEFAULT_SERVERS);
    g_config_loaded = 0;
}

static cfg_profile_t* profile_for(const char* name, int create) {
    for (int i = 0; i < NET_CFG_MAX_PROFILES; ++i) {
        if (g_profiles[i].used && name_eq(g_profiles[i].name, name)) return &g_profiles[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < NET_CFG_MAX_PROFILES; ++i) {
        if (!g_profiles[i].used) {
            memset(&g_profiles[i], 0, sizeof(g_profiles[i]));
            g_profiles[i].used = 1;
            strncpy(g_profiles[i].name, name, NET_NAME_LEN - 1);
            return &g_profiles[i];
        }
    }
    return NULL;
}

static char* trim(char* s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}

void net_config_set_preferred(const char* name) {
    if (!name || !name[0] || strcmp(name, "auto") == 0) cfg_copy(g_preferred, sizeof(g_preferred), "auto");
    else cfg_copy(g_preferred, sizeof(g_preferred), name);
}

int net_config_preferred_iface(void) {
    if (name_eq(g_preferred, "auto") || !g_preferred[0]) return -1;
    netif_t* nif = net_find_iface_by_name(g_preferred);
    return nif ? (int)nif->id : -1;
}

int net_config_wifi_enabled(void) { return g_wifi_enabled; }

void net_config_set_wifi_enabled(int enabled) { g_wifi_enabled = enabled ? 1 : 0; }

void net_config_set_wifi_enabled(int enabled);

static int parse_ini_buffer(char* buf) {
    char section[64] = "";
    char* p = buf;
    while (*p) {
        char* line = p;
        while (*p && *p != '\n') ++p;
        if (*p) *p++ = 0;
        char* hash = strchr(line, ';');
        if (hash) *hash = 0;
        char* h2 = strchr(line, '#');
        if (h2) *h2 = 0;
        line = trim(line);
        if (!*line) continue;
        if (*line == '[') {
            char* close = strchr(line, ']');
            if (!close) continue;
            *close = 0;
            cfg_copy(section, sizeof(section), trim(line + 1));
            continue;
        }
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char* key = trim(line);
        char* val = trim(eq + 1);
        if (name_eq(section, "general")) {
            if (name_eq(key, "preferred_iface")) net_config_set_preferred(val);
            else if (name_eq(key, "wifi_enabled")) g_wifi_enabled = parse_int(val, 1) != 0;
        } else if (strncmp(section, "ipv4.", 5) == 0) {
            cfg_profile_t* prof = profile_for(section + 5, 1);
            if (!prof) continue;
            if (name_eq(key, "mode")) prof->mode = name_eq(val, "static") ? 1 : 0;
            else if (name_eq(key, "ip")) prof->ip = parse_ipv4(val);
            else if (name_eq(key, "netmask")) prof->netmask = parse_ipv4(val);
            else if (name_eq(key, "gateway")) prof->gateway = parse_ipv4(val);
            else if (name_eq(key, "dns1")) prof->dns1 = parse_ipv4(val);
            else if (name_eq(key, "dns2")) prof->dns2 = parse_ipv4(val);
        } else if (name_eq(section, "proxy")) {
            if (name_eq(key, "type")) {
                if (name_eq(val, "http")) g_proxy_type = NEKO_NET_PROXY_HTTP;
                else if (name_eq(val, "socks5")) g_proxy_type = NEKO_NET_PROXY_SOCKS5;
                else g_proxy_type = NEKO_NET_PROXY_NONE;
            } else if (name_eq(key, "host")) cfg_copy(g_proxy_host, sizeof(g_proxy_host), val);
            else if (name_eq(key, "port")) g_proxy_port = (uint32_t)parse_int(val, 0);
            else if (name_eq(key, "username")) cfg_copy(g_proxy_user, sizeof(g_proxy_user), val);
            else if (name_eq(key, "password")) cfg_copy(g_proxy_pass, sizeof(g_proxy_pass), val);
            else if (name_eq(key, "bypass")) cfg_copy(g_proxy_bypass, sizeof(g_proxy_bypass), val);
        } else if (name_eq(section, "ntp")) {
            if (name_eq(key, "enabled")) {
                g_ntp_enabled = parse_int(val, 1) != 0;
            } else if (name_eq(key, "servers")) {
                cfg_copy(g_ntp_servers, sizeof(g_ntp_servers), val);
            } else if (name_eq(key, "interval_sec")) {
                int v = parse_int(val, (int)NET_NTP_DEFAULT_INTERVAL);
                if (v < 600) v = 600;
                if (v > 7 * 24 * 3600) v = 7 * 24 * 3600;
                g_ntp_interval = (uint32_t)v;
            } else if (name_eq(key, "interval_hours")) {
                int v = parse_int(val, 6);
                if (v < 1) v = 1;
                if (v > 168) v = 168;
                g_ntp_interval = (uint32_t)v * 3600u;
            }
        } else if (strncmp(section, "wifi.known.", 11) == 0) {
            int index = parse_int(section + 11, -1);
            if (index < 0 || index >= NET_CFG_MAX_WIFI) {
                index = -1;
                for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
                    if (!g_wifi[i].used) { index = i; break; }
                }
                if (index < 0) continue;
            }
            cfg_wifi_t* w = &g_wifi[index];
            w->used = 1;
            if (name_eq(key, "ssid")) cfg_copy(w->ssid, sizeof(w->ssid), val);
            else if (name_eq(key, "ssid_hex")) cfg_copy(w->ssid_hex, sizeof(w->ssid_hex), val);
            else if (name_eq(key, "security")) {
                if (name_eq(val, "wpa2-sha256")) w->security = NEKO_WIFI_SEC_WPA2_SHA256;
                else if (name_eq(val, "wpa3-sae")) w->security = NEKO_WIFI_SEC_WPA3_SAE;
                else if (name_eq(val, "wpa2-psk")) w->security = NEKO_WIFI_SEC_WPA2_PSK;
                else w->security = NEKO_WIFI_SEC_OPEN;
            } else if (name_eq(key, "pmk_hex")) {
                w->has_pmk = (uint8_t)parse_hex(val, w->pmk, 32);
            } else if (name_eq(key, "auto_connect")) w->auto_connect = (uint8_t)(parse_int(val, 0) != 0);
            else if (name_eq(key, "priority")) w->priority = parse_int(val, 0);
        }
    }
    return 0;
}

int net_config_load(void) {
    net_config_init();
    const char* path = net_config_path();
    char fallback[64];
    if (!path[0]) {
        /* Live CD: try the boot medium read-only so an ISO-provided net.ini
         * can still be honored (saving remains disabled on read-only media). */
        char cd = vfs_get_boot_cdrom_letter();
        if (cd) {
            fallback[0] = cd; fallback[1] = ':'; fallback[2] = '\\';
            cfg_copy(fallback + 3, sizeof(fallback) - 3, "system\\net.ini");
            path = fallback;
        } else {
            g_config_loaded = 1;
            return -1;
        }
    }
    char* buf = (char*)kmalloc(NET_CFG_BUF);
    if (!buf) return -1;
    int n = vfs_read_file(path, (unsigned char*)buf, NET_CFG_BUF - 1);
    if (n <= 0) {
        kfree(buf);
        g_config_loaded = 1;
        log_printf("[NET ] No network config at %s; using defaults\n", path);
        return 0;
    }
    buf[n] = 0;
    parse_ini_buffer(buf);
    kfree(buf);
    g_config_loaded = 1;
    log_printf("[NET ] Loaded network config from %s (wifi=%s preferred=%s)\n",
               path, g_wifi_enabled ? "on" : "off", g_preferred);
    return 0;
}

void net_config_set_iface_profile(netif_t* nif, uint8_t mode, uint32_t ip,
                                  uint32_t mask, uint32_t gw,
                                  uint32_t dns1, uint32_t dns2) {
    if (!nif) return;
    cfg_profile_t* prof = profile_for(nif->name, 1);
    if (!prof) return;
    prof->mode = mode;
    prof->ip = ip; prof->netmask = mask; prof->gateway = gw;
    prof->dns1 = dns1; prof->dns2 = dns2;
}

void net_config_apply_iface_profile(netif_t* nif) {
    if (!nif) return;
    cfg_profile_t* prof = profile_for(nif->name, 0);
    if (!prof) return;
    if (prof->mode == 1 && net_is_unicast(prof->ip)) {
        net_configure_iface(nif, 1, prof->ip, prof->netmask, prof->gateway,
                            prof->dns1, prof->dns2);
    } else {
        nif->mode = 0;
        nif->ip = 0;
        nif->netmask = 0;
        nif->gateway = 0;
        nif->dns1 = prof->dns1;
        nif->dns2 = prof->dns2;
        nif->flags &= ~NEKO_NET_IFACE_RUNNING;
        nif->flags |= NEKO_NET_IFACE_DHCP;
    }
}

static int append_text(char* buf, size_t cap, size_t* len, const char* s) {
    while (*s) {
        if (*len + 1 >= cap) return -1;
        buf[(*len)++] = *s++;
    }
    buf[*len] = 0;
    return 0;
}

static int append_num(char* buf, size_t cap, size_t* len, int v) {
    char tmp[16];
    int n = 0;
    if (v < 0) { if (append_text(buf, cap, len, "-") < 0) return -1; v = -v; }
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n--) {
        if (*len + 1 >= cap) return -1;
        buf[(*len)++] = tmp[n];
    }
    buf[*len] = 0;
    return 0;
}

static int append_ip(char* buf, size_t cap, size_t* len, uint32_t ip) {
    char tmp[20];
    int n = 0;
    if (!ip) return append_text(buf, cap, len, "0.0.0.0");
    for (int i = 24; i >= 0; i -= 8) {
        int v = (int)((ip >> i) & 255);
        char d[4]; int k = 0;
        do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k--) tmp[n++] = d[k];
        if (i) tmp[n++] = '.';
    }
    tmp[n] = 0;
    return append_text(buf, cap, len, tmp);
}

static const char* proxy_type_name(uint32_t t) {
    return t == NEKO_NET_PROXY_HTTP ? "http" : t == NEKO_NET_PROXY_SOCKS5 ? "socks5" : "none";
}
static const char* sec_name(uint8_t sec) {
    return sec == NEKO_WIFI_SEC_WPA2_PSK ? "wpa2-psk" :
           sec == NEKO_WIFI_SEC_WPA2_SHA256 ? "wpa2-sha256" :
           sec == NEKO_WIFI_SEC_WPA3_SAE ? "wpa3-sae" : "open";
}

int net_config_save(void) {
    const char* path = net_config_path();
    if (!path[0]) return -NEKO_ENOENT;
    if (!settings_storage_available()) {
        /* Live media is read-only: keep the in-memory configuration only. */
        return -NEKO_EPERM;
    }
    char* buf = (char*)kmalloc(NET_CFG_BUF);
    if (!buf) return -NEKO_ENOMEM;
    size_t len = 0;
    buf[0] = 0;

#define AP(s) do { if (append_text(buf, NET_CFG_BUF - 1, &len, s) < 0) goto too_big; } while (0)
#define AN(v) do { if (append_num(buf, NET_CFG_BUF - 1, &len, v) < 0) goto too_big; } while (0)
#define AIP(v) do { if (append_ip(buf, NET_CFG_BUF - 1, &len, v) < 0) goto too_big; } while (0)
    AP("[general]\npreferred_iface="); AP(g_preferred); AP("\nwifi_enabled=");
    AN(g_wifi_enabled ? 1 : 0); AP("\n\n");
    {
        uint64_t flags = spin_lock_irqsave(&g_net_lock);
        int count = net_iface_count();
        netif_t* snap[NET_MAX_IFACES];
        memset(snap, 0, sizeof(snap));
        for (int i = 0; i < count && i < NET_MAX_IFACES; ++i) snap[i] = net_find_iface_by_id(i);
        spin_unlock_irqrestore(&g_net_lock, flags);
        for (int i = 0; i < count && i < NET_MAX_IFACES; ++i) {
            netif_t* nif = snap[i];
            if (!nif) continue;
            AP("[ipv4."); AP(nif->name); AP("]\nmode="); AP(nif->mode ? "static" : "dhcp");
            AP("\nip="); AIP(nif->ip); AP("\nnetmask="); AIP(nif->netmask);
            AP("\ngateway="); AIP(nif->gateway); AP("\ndns1="); AIP(nif->dns1);
            AP("\ndns2="); AIP(nif->dns2); AP("\n\n");
        }
    }
    AP("[proxy]\ntype="); AP(proxy_type_name(g_proxy_type));
    AP("\nhost="); AP(g_proxy_host); AP("\nport="); AN((int)g_proxy_port);
    AP("\nusername="); AP(g_proxy_user); AP("\npassword="); AP(g_proxy_pass);
    AP("\nbypass="); AP(g_proxy_bypass); AP("\n\n");
    AP("[ntp]\nenabled="); AN(g_ntp_enabled ? 1 : 0);
    AP("\nservers="); AP(g_ntp_servers);
    AP("\ninterval_sec="); AN((int)g_ntp_interval); AP("\n\n");
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        cfg_wifi_t* w = &g_wifi[i];
        if (!w->used) continue;
        AP("[wifi.known."); AN(i); AP("]\nssid="); AP(w->ssid);
        AP("\nsecurity="); AP(sec_name(w->security));
        AP("\npmk_hex=");
        if (w->has_pmk) {
            char hex[65];
            hex_encode(w->pmk, 32, hex);
            AP(hex);
        }
        AP("\nauto_connect="); AN(w->auto_connect ? 1 : 0);
        AP("\npriority="); AN(w->priority); AP("\n\n");
    }
#undef AP
#undef AN
#undef AIP

    char temp_path[80];
    cfg_copy(temp_path, sizeof(temp_path), path);
    {
        size_t n = strlen(temp_path);
        if (n + 5 < sizeof(temp_path)) cfg_copy(temp_path + n, sizeof(temp_path) - n, ".tmp");
    }
    int wr = vfs_write_file(temp_path, (const unsigned char*)buf, (unsigned int)len);
    kfree(buf);
    if (wr != VFS_OK) {
        log_printf("[NET ] failed to write %s (%d)\n", temp_path, wr);
        return -NEKO_EPERM;
    }
    fat_flush_all();
    if (vfs_rename(temp_path, path) != VFS_OK) {
        (void)vfs_unlink(temp_path);
        log_printf("[NET ] failed to commit %s\n", path);
        return -NEKO_EPERM;
    }
    fat_flush_all();
    log_printf("[NET ] Saved network configuration to %s\n", path);
    return 0;
too_big:
    kfree(buf);
    return -NEKO_ENOSPC;
}

void net_config_get_proxy(uint32_t* type, char host[64], uint32_t* port,
                          char user[32], char pass[32], char bypass[128]) {
    if (type) *type = g_proxy_type;
    if (port) *port = g_proxy_port;
    if (host) cfg_copy(host, 64, g_proxy_host);
    if (user) cfg_copy(user, 32, g_proxy_user);
    if (pass) cfg_copy(pass, 32, g_proxy_pass);
    if (bypass) cfg_copy(bypass, 128, g_proxy_bypass);
}

int net_config_set_proxy(uint32_t type, const char* host, uint32_t port,
                          const char* user, const char* pass, const char* bypass) {
    if (type > NEKO_NET_PROXY_SOCKS5) return -NEKO_EINVAL;
    if (type != NEKO_NET_PROXY_NONE && (!host || !host[0] || !port || port > 65535))
        return -NEKO_EINVAL;
    g_proxy_type = type;
    g_proxy_port = port;
    cfg_copy(g_proxy_host, sizeof(g_proxy_host), host);
    cfg_copy(g_proxy_user, sizeof(g_proxy_user), user);
    cfg_copy(g_proxy_pass, sizeof(g_proxy_pass), pass);
    cfg_copy(g_proxy_bypass, sizeof(g_proxy_bypass), bypass);
    return 0;
}

void net_config_get_ntp(int* enabled, char servers[NEKO_NTP_SERVER_MAX],
                        uint32_t* interval_sec) {
    if (enabled) *enabled = g_ntp_enabled;
    if (servers) cfg_copy(servers, NEKO_NTP_SERVER_MAX, g_ntp_servers);
    if (interval_sec) *interval_sec = g_ntp_interval;
}

int net_config_set_ntp(int enabled, const char* servers, uint32_t interval_sec) {
    if (servers) {
        if (strlen(servers) >= NEKO_NTP_SERVER_MAX) return -NEKO_EINVAL;
        /* Basic validation: comma separated hostnames / IPv4 literals. */
        for (const char* p = servers; *p; ++p) {
            char ch = *p;
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' ||
                  ch == ',' || ch == ' '))
                return -NEKO_EINVAL;
        }
        cfg_copy(g_ntp_servers, sizeof(g_ntp_servers), servers);
    }
    if (interval_sec) {
        if (interval_sec < 600u) interval_sec = 600u;
        if (interval_sec > 7u * 24u * 3600u) interval_sec = 7u * 24u * 3600u;
        g_ntp_interval = interval_sec;
    }
    if (enabled >= 0) g_ntp_enabled = enabled ? 1 : 0;
    return 0;
}

void net_config_remember_wifi(const char* ssid, const char* ssid_hex,
                              uint8_t security, const uint8_t pmk[32],
                              int has_pmk, int auto_connect) {
    if (!ssid || !ssid[0]) return;
    cfg_wifi_t* w = NULL;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        if (g_wifi[i].used && strcmp(g_wifi[i].ssid, ssid) == 0) { w = &g_wifi[i]; break; }
    }
    if (!w) {
        for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
            if (!g_wifi[i].used) {
                w = &g_wifi[i];
                memset(w, 0, sizeof(*w));
                w->used = 1;
                w->priority = 1;
                break;
            }
        }
    }
    if (!w) {
        /* Replace the lowest-priority entry. */
        w = &g_wifi[0];
        for (int i = 1; i < NET_CFG_MAX_WIFI; ++i)
            if (g_wifi[i].priority < w->priority) w = &g_wifi[i];
    }
    cfg_copy(w->ssid, sizeof(w->ssid), ssid);
    cfg_copy(w->ssid_hex, sizeof(w->ssid_hex), ssid_hex ? ssid_hex : "");
    w->security = security;
    w->auto_connect = (uint8_t)(auto_connect ? 1 : 0);
    w->has_pmk = (uint8_t)(has_pmk && pmk ? 1 : 0);
    if (w->has_pmk && pmk) memcpy(w->pmk, pmk, 32);
}

int net_config_forget_wifi(const char* ssid) {
    if (!ssid) return -NEKO_EINVAL;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        if (g_wifi[i].used && strcmp(g_wifi[i].ssid, ssid) == 0) {
            memset(&g_wifi[i], 0, sizeof(g_wifi[i]));
            return 0;
        }
    }
    return -NEKO_ENOENT;
}

int net_config_set_wifi_priority(const char* ssid, int priority) {
    if (!ssid) return -NEKO_EINVAL;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        if (g_wifi[i].used && strcmp(g_wifi[i].ssid, ssid) == 0) {
            g_wifi[i].priority = priority;
            return 0;
        }
    }
    return -NEKO_ENOENT;
}

int net_config_known_wifi_count(void) {
    int n = 0;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) if (g_wifi[i].used) n++;
    return n;
}

int net_config_known_wifi_get(int index, char ssid[33], int* priority,
                              int* auto_connect, uint8_t* security,
                              uint8_t pmk_out[32], int* has_pmk) {
    int at = 0;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        if (!g_wifi[i].used) continue;
        if (at++ != index) continue;
        cfg_wifi_t* w = &g_wifi[i];
        if (ssid) cfg_copy(ssid, 33, w->ssid);
        if (priority) *priority = w->priority;
        if (auto_connect) *auto_connect = w->auto_connect;
        if (security) *security = w->security;
        if (has_pmk) *has_pmk = w->has_pmk;
        if (pmk_out) {
            if (w->has_pmk) memcpy(pmk_out, w->pmk, 32);
            else memset(pmk_out, 0, 32);
        }
        return 0;
    }
    return -NEKO_ENOENT;
}

int net_config_find_wifi(const char* ssid, uint8_t pmk_out[32], int* has_pmk) {
    if (!ssid) return 0;
    for (int i = 0; i < NET_CFG_MAX_WIFI; ++i) {
        cfg_wifi_t* w = &g_wifi[i];
        if (!w->used || strcmp(w->ssid, ssid) != 0) continue;
        if (pmk_out) memcpy(pmk_out, w->pmk, 32);
        if (has_pmk) *has_pmk = w->has_pmk;
        return w->security;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* NET_CTRL syscall dispatch                                          */
/* ------------------------------------------------------------------ */
static void fill_iface_info(netif_t* nif, neko_net_iface_t* info) {
    memset(info, 0, sizeof(*info));
    info->iface_id = nif->id;
    info->type = nif->type;
    info->flags = nif->flags;
    info->mode = nif->mode;
    memcpy(info->mac, nif->mac, 6);
    info->ip = nif->ip; info->netmask = nif->netmask;
    info->gateway = nif->gateway; info->dns1 = nif->dns1; info->dns2 = nif->dns2;
    info->rx_packets = nif->rx_packets; info->tx_packets = nif->tx_packets;
    info->rx_bytes = nif->rx_bytes; info->tx_bytes = nif->tx_bytes;
    info->link_up = nif->link_up;
    cfg_copy(info->name, sizeof(info->name), nif->name);
    cfg_copy(info->driver, sizeof(info->driver), nif->driver);
    if (nif->type == NEKO_NET_IFACE_TYPE_WIFI) {
        wifi_status_t ws;
        memset(&ws, 0, sizeof(ws));
        if (wifi_get_status(&ws) == 0) {
            info->rssi = ws.rssi;
            info->channel = ws.channel;
            info->security = ws.security;
            if (ws.connected) {
                cfg_copy(info->ssid, sizeof(info->ssid), ws.ssid);
            }
        }
    }
}

static netif_t* iface_from_req(neko_net_ctrl_t* req) {
    netif_t* nif = NULL;
    if (req->iface[0]) nif = net_find_iface_by_name(req->iface);
    if (!nif && req->preferred_iface > 0)
        nif = net_find_iface_by_id((int)req->preferred_iface - 1);
    if (!nif) nif = net_get_default_iface();
    if (!nif) nif = net_find_iface_by_id(0);
    return nif;
}

int net_ctrl_dispatch(uint32_t owner, neko_net_ctrl_t* req) {
    if (!req) return -NEKO_EINVAL;
    switch (req->cmd) {
        case NEKO_NET_CTRL_GET_COUNT:
            req->count = (uint32_t)net_iface_count();
            return 0;
        case NEKO_NET_CTRL_GET_IFACE: {
            netif_t* nif = net_find_iface_by_id((int)req->index);
            req->count = (uint32_t)net_iface_count();
            if (!nif) return -NEKO_ENOENT;
            fill_iface_info(nif, &req->info);
            return 0;
        }
        case NEKO_NET_CTRL_SET_PREFERRED: {
            if (req->iface[0]) net_config_set_preferred(req->iface);
            else if (req->preferred_iface == 0) net_config_set_preferred("auto");
            else {
                netif_t* nif = net_find_iface_by_id((int)req->preferred_iface - 1);
                net_config_set_preferred(nif ? nif->name : "auto");
            }
            uint64_t flags = spin_lock_irqsave(&g_net_lock);
            net_refresh_default_locked();
            spin_unlock_irqrestore(&g_net_lock, flags);
            return 0;
        }
        case NEKO_NET_CTRL_SET_IPV4: {
            netif_t* nif = iface_from_req(req);
            if (!nif) return -NEKO_ENOENT;
            if (req->mode == 1) {
                if (!net_is_unicast(req->ip) || !req->netmask) return -NEKO_EINVAL;
                uint64_t flags = spin_lock_irqsave(&g_net_lock);
                net_dhcp_stop(nif);
                net_configure_iface(nif, 1, req->ip, req->netmask, req->gateway,
                                    req->dns1, req->dns2);
                net_refresh_default_locked();
                spin_unlock_irqrestore(&g_net_lock, flags);
                net_config_set_iface_profile(nif, 1, req->ip, req->netmask,
                                             req->gateway, req->dns1, req->dns2);
            } else if (req->mode == 0) {
                net_config_set_iface_profile(nif, 0, 0, 0, 0, req->dns1, req->dns2);
                uint64_t flags = spin_lock_irqsave(&g_net_lock);
                net_dhcp_start(nif, 1);
                spin_unlock_irqrestore(&g_net_lock, flags);
            } else return -NEKO_EINVAL;
            return 0;
        }
        case NEKO_NET_CTRL_DHCP_RENEW: {
            netif_t* nif = iface_from_req(req);
            if (!nif) return -NEKO_ENOENT;
            uint64_t flags = spin_lock_irqsave(&g_net_lock);
            net_dhcp_start(nif, 1);
            spin_unlock_irqrestore(&g_net_lock, flags);
            return 0;
        }
        case NEKO_NET_CTRL_GET_PROXY:
            req->proxy_type = g_proxy_type;
            req->proxy_port = g_proxy_port;
            cfg_copy(req->proxy_host, sizeof(req->proxy_host), g_proxy_host);
            cfg_copy(req->proxy_user, sizeof(req->proxy_user), g_proxy_user);
            cfg_copy(req->proxy_pass, sizeof(req->proxy_pass), g_proxy_pass);
            cfg_copy(req->proxy_bypass, sizeof(req->proxy_bypass), g_proxy_bypass);
            return 0;
        case NEKO_NET_CTRL_SET_PROXY:
            return net_config_set_proxy(req->proxy_type, req->proxy_host,
                                        req->proxy_port, req->proxy_user,
                                        req->proxy_pass, req->proxy_bypass);
        case NEKO_NET_CTRL_SAVE_CONFIG:
            return net_config_save();
        case NEKO_NET_CTRL_RELOAD_CONFIG: {
            int rc = net_config_load();
            uint64_t flags = spin_lock_irqsave(&g_net_lock);
            int count = net_iface_count();
            for (int i = 0; i < count; ++i) {
                netif_t* nif = net_find_iface_by_id(i);
                if (nif) net_config_apply_iface_profile(nif);
            }
            net_refresh_default_locked();
            spin_unlock_irqrestore(&g_net_lock, flags);
            sntp_reload_config();
            return rc;
        }
        case NEKO_NET_CTRL_PING: {
            neko_net_request_t nr;
            memset(&nr, 0, sizeof(nr));
            nr.operation = NEKO_NET_PING;
            nr.ip = req->ip;
            nr.timeout_ms = 2000;
            int h = net_begin(owner, &nr);
            if (h < 0) return h;
            uint32_t val = 0;
            int st = 0;
            uint64_t deadline = cpu_monotonic_ns() + 2500ULL * NET_MS;
            while ((st = net_status(owner, (uint32_t)h, &val)) == 0 &&
                   cpu_monotonic_ns() < deadline) {
                /* Poll in short slices, matching the proven user-mode wait
                 * loop (pxe_net_ping).  A single 1.6s block can be woken by
                 * unrelated scheduler activity before the echo reply lands,
                 * which made the control-panel test report ETIMEDOUT. */
                scheduler_block_current_ns(cpu_monotonic_ns() + 10ULL * NET_MS);
            }
            (void)net_close(owner, (uint32_t)h);
            req->result = val;
            if (st == 1) return 0;
            return st < 0 ? st : -NEKO_ETIMEDOUT;
        }
        case NEKO_NET_CTRL_WIFI_ENABLE:
            net_config_set_wifi_enabled(req->wifi_enabled ? 1 : 0);
            wifi_set_enabled(req->wifi_enabled ? 1 : 0);
            return 0;
        case NEKO_NET_CTRL_WIFI_SCAN: {
            int rc = wifi_scan_start();
            if (rc >= 0) {
                wifi_status_t ws;
                memset(&ws, 0, sizeof(ws));
                (void)wifi_get_status(&ws);
                req->count = (uint32_t)ws.scan_count;
                req->result = (uint32_t)(ws.scanning ? 1 : 0);
            }
            return rc;
        }
        case NEKO_NET_CTRL_WIFI_SCAN_GET: {
            wifi_status_t ws;
            memset(&ws, 0, sizeof(ws));
            (void)wifi_get_status(&ws);
            req->count = (uint32_t)ws.scan_count;
            req->result = (uint32_t)(ws.scanning ? 1 : 0);
            uint8_t sec = 0;
            int32_t rssi = 0;
            uint32_t channel = 0;
            int rc = wifi_scan_get((int)req->index, req->ssid, &sec,
                                   &rssi, &channel);
            req->security = sec;
            req->rssi = rssi;
            req->channel = channel;
            return rc;
        }
        case NEKO_NET_CTRL_WIFI_CONNECT:
            return wifi_connect(req->ssid, req->password, (uint8_t)req->security,
                                req->remember ? 1 : 0, req->auto_connect ? 1 : 0);
        case NEKO_NET_CTRL_WIFI_DISCONNECT:
            return wifi_disconnect();
        case NEKO_NET_CTRL_WIFI_STATUS: {
            wifi_status_t ws;
            memset(&ws, 0, sizeof(ws));
            (void)wifi_get_status(&ws);
            req->wifi_enabled = ws.enabled ? 1 : 0;
            req->count = (uint32_t)ws.scan_count;
            uint32_t state = 0;
            if (ws.connected) state |= NEKO_WIFI_STATE_L2_CONNECTED;
            if (ws.connected && ws.ip) state |= NEKO_WIFI_STATE_IPV4_READY;
            if (ws.online) state |= NEKO_WIFI_STATE_ONLINE;
            if (ws.connecting) state |= NEKO_WIFI_STATE_CONNECTING;
            req->result = state;
            /* WIFI_STATUS carries the last error in mode (signed) so the
             * control panel can show why an attempt failed without changing
             * the public neko_net_ctrl_t layout. */
            req->mode = (uint32_t)(int32_t)ws.last_error;
            req->ssid[0] = 0;
            cfg_copy(req->ssid, sizeof(req->ssid), ws.ssid);
            req->security = ws.security;
            req->rssi = ws.rssi;
            req->channel = ws.channel;
            req->ip = ws.ip;
            req->netmask = ws.netmask;
            req->gateway = ws.gateway;
            req->dns1 = ws.dns1;
            req->dns2 = ws.dns2;
            return 0;
        }
        case NEKO_NET_CTRL_WIFI_FORGET:
            if (!req->ssid[0]) return -NEKO_EINVAL;
            wifi_forget(req->ssid);
            return net_config_forget_wifi(req->ssid);
        case NEKO_NET_CTRL_WIFI_KNOWN: {
            req->count = (uint32_t)net_config_known_wifi_count();
            char ssid[33];
            int priority = 0, auto_connect = 0, has_pmk = 0;
            uint8_t sec = 0, pmk[32];
            memset(ssid, 0, sizeof(ssid));
            int rc = net_config_known_wifi_get((int)req->index, ssid, &priority,
                                               &auto_connect, &sec, pmk, &has_pmk);
            if (rc < 0) return rc;
            cfg_copy(req->ssid, sizeof(req->ssid), ssid);
            req->priority = (uint32_t)priority;
            req->auto_connect = (uint32_t)auto_connect;
            req->security = sec;
            req->result = (uint32_t)has_pmk;
            return 0;
        }
        case NEKO_NET_CTRL_WIFI_SET_PRIORITY:
            return net_config_set_wifi_priority(req->ssid, (int)req->priority);
        case NEKO_NET_CTRL_RESOLVE_ALL: {
            if (!req->host[0]) return -NEKO_EINVAL;
            req->resolve_count = 0;
            req->resolve_ttl = 0;
            memset(req->resolve_ip, 0, sizeof(req->resolve_ip));
            uint32_t literal = parse_ipv4(req->host);
            if (literal && net_is_unicast(literal)) {
                req->resolve_count = 1;
                req->resolve_ip[0] = literal;
                return 0;
            }
            uint32_t ips[NEKO_NET_RESOLVE_MAX];
            int count = 0;
            uint32_t ttl = 0;
            uint64_t flags = spin_lock_irqsave(&g_net_lock);
            int hit = net_dns_cache_resolve(req->host, ips, NEKO_NET_RESOLVE_MAX,
                                            &count, &ttl);
            int start_rc = 0;
            if (hit == 0) {
                if (!net_dns_query_find_pending(req->host)) {
                    start_rc = net_dns_query_start_auto(req->host);
                }
            }
            spin_unlock_irqrestore(&g_net_lock, flags);
            if (hit > 0) {
                if (count > NEKO_NET_RESOLVE_MAX) count = NEKO_NET_RESOLVE_MAX;
                req->resolve_count = (uint32_t)count;
                req->resolve_ttl = ttl;
                for (int i = 0; i < count; ++i) req->resolve_ip[i] = ips[i];
                return 0;
            }
            if (hit < 0) return -NEKO_ENOENT;
            if (start_rc < 0) return start_rc;
            return -NEKO_EAGAIN;
        }
        case NEKO_NET_CTRL_NTP_GET: {
            neko_time_status_t st;
            sntp_get_status(&st);
            req->ntp_enabled = (uint32_t)(st.sntp_enabled ? 1 : 0);
            req->ntp_synced = st.synced;
            req->ntp_last_sync = st.last_sync_unix_ms > 0
                ? (uint32_t)((uint64_t)st.last_sync_unix_ms / 1000ULL) : 0;
            req->ntp_interval_sec = (uint32_t)st.sntp_interval_sec;
            net_config_get_ntp(NULL, req->ntp_servers, NULL);
            return 0;
        }
        case NEKO_NET_CTRL_NTP_SET: {
            int rc = net_config_set_ntp(req->ntp_enabled ? 1 : 0,
                                        req->ntp_servers[0] ? req->ntp_servers : NULL,
                                        req->ntp_interval_sec);
            if (rc == 0) sntp_reload_config();
            return rc;
        }
        default:
            return -NEKO_EINVAL;
    }
}
