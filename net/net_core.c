/* Ethernet, ARP and the bounded client job scheduler. */
#include "net_internal.h"
#include "pci.h"
#include "log.h"
#include "string.h"
#include "spinlock.h"
#include "cpu.h"

#define ARP_COUNT 16
#define ARP_LIFETIME (60000 * NET_MS)

static spinlock_t net_lock = SPINLOCK_INIT;
netif_t* g_netif;
uint32_t g_ip, g_netmask, g_gateway, g_dns;
struct net_job net_job;
static uint32_t generation;
static uint64_t finished_at;
static int started;
static uint32_t rx_packets, tx_packets, rx_bytes, tx_bytes;
static struct arp_entry { uint32_t ip; uint8_t mac[6]; uint64_t updated; } arp[ARP_COUNT];

int e1000_init(void);
int rtl8139_init(void);

static const uint8_t broadcast[6] = NET_BROADCAST_MAC;
static const uint8_t zero_mac[6];

static int mac_is_unicast(const uint8_t mac[6]) {
    return !(mac[0] & 1) && memcmp(mac, zero_mac, 6) != 0;
}

int net_is_unicast(uint32_t ip) {
    return ip >= 0x01000000u && (ip >> 24) != 127 && ip < 0xe0000000u;
}

uint32_t net_next_hop(uint32_t ip) {
    if (!net_is_unicast(ip) || ip == g_ip ||
        (g_netmask && ip == (g_ip | ~g_netmask))) return 0;
    return ((ip ^ g_ip) & g_netmask) ? g_gateway : ip;
}

void net_configure(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns) {
    g_ip = ip;
    g_netmask = mask;
    g_gateway = gateway;
    g_dns = dns;
    memset(arp, 0, sizeof(arp));
}

int net_ethernet_send(const uint8_t dst[6], uint16_t type,
                      const void* data, size_t len) {
    if (len > NET_MAX_FRAME - NET_ETH_HEADER_LEN) return -1;
    uint8_t frame[NET_MAX_FRAME];
    memcpy(frame, dst, 6);
    memcpy(frame + 6, g_netif->mac, 6);
    frame[12] = (uint8_t)(type >> 8);
    frame[13] = (uint8_t)type;
    memcpy(frame + NET_ETH_HEADER_LEN, data, len);
    size_t wire = NET_ETH_HEADER_LEN + len;
    if (wire < 60) { memset(frame + wire, 0, 60 - wire); wire = 60; }
    if (g_netif->send(frame, wire) != 0) return -1;
    ++tx_packets;
    tx_bytes += (uint32_t)wire;
    return 0;
}

struct __attribute__((packed)) arp_packet {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint32_t spa;
    uint8_t tha[6];
    uint32_t tpa;
};

static void arp_send(uint16_t op, uint32_t ip, const uint8_t mac[6]) {
    struct arp_packet packet = {
        .htype = net_htons(1), .ptype = net_htons(NET_ETH_TYPE_IPV4),
        .hlen = 6, .plen = 4, .op = net_htons(op),
        .spa = net_htonl(g_ip), .tpa = net_htonl(ip)
    };
    memcpy(packet.sha, g_netif->mac, 6);
    memcpy(packet.tha, mac, 6);
    net_ethernet_send(op == 1 ? broadcast : mac, NET_ETH_TYPE_ARP, &packet, sizeof(packet));
}

static void arp_input(const uint8_t src[6], const void* data, size_t len) {
    if (!g_ip || len < sizeof(struct arp_packet)) return;
    const struct arp_packet* p = data;
    uint32_t sender = net_ntohl(p->spa);
    uint16_t op = net_ntohs(p->op);
    if (p->htype != net_htons(1) || p->ptype != net_htons(NET_ETH_TYPE_IPV4) ||
        p->hlen != 6 || p->plen != 4 || p->tpa != net_htonl(g_ip) ||
        memcmp(p->sha, src, 6) || (op != 1 && op != 2)) return;
    if (op == 1) arp_send(2, sender, src);
    /* Only learn the neighbor we're currently resolving. No IPv4-frame learning. */
    if (!net_job.handle || net_job.status || started || op != 2 ||
        memcmp(p->tha, g_netif->mac, 6)) return;
    uint32_t peer = net_job.request.operation == NEKO_NET_RESOLVE ? g_dns : net_job.request.ip;
    if (!sender || sender != net_next_hop(peer)) return;
    unsigned slot = 0;
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        if (arp[i].ip == sender) { slot = i; break; }
        if (arp[i].updated < arp[slot].updated) slot = i;
    }
    arp[slot].ip = sender;
    memcpy(arp[slot].mac, src, 6);
    arp[slot].updated = cpu_monotonic_ns();
}

void net_receive(const void* frame, size_t len) {
    if (!frame || len < NET_ETH_HEADER_LEN || len > NET_MAX_FRAME) return;
    const uint8_t* p = frame;
    if ((memcmp(p, g_netif->mac, 6) && memcmp(p, broadcast, 6)) ||
        !mac_is_unicast(p + 6)) return;
    ++rx_packets;
    rx_bytes += (uint32_t)len;
    uint16_t type = ((uint16_t)p[12] << 8) | p[13];
    const void* payload = p + NET_ETH_HEADER_LEN;
    size_t size = len - NET_ETH_HEADER_LEN;
    if (type == NET_ETH_TYPE_ARP) arp_input(p + 6, payload, size);
    if (type == NET_ETH_TYPE_IPV4) net_ipv4_input(payload, size, p + 6);
}

static void release_job(void) {
    net_tcp_reset();
    net_job.handle = 0;
    net_job.status = 0;
}

static int same_job(uint64_t owner, uint32_t handle) {
    return handle && net_job.handle == handle && net_job.owner == owner;
}

int net_begin(uint64_t owner, const neko_net_request_t* req) {
    if (!req || req->length > NEKO_NET_REQUEST_MAX || req->timeout_ms > 12000) return -NEKO_EINVAL;
    switch (req->operation) {
        case NEKO_NET_RESOLVE:
            if (!net_dns_valid_name(req->data, req->length)) return -NEKO_EINVAL;
            break;
        case NEKO_NET_TCP_EXCHANGE:
        case NEKO_NET_TCP_PROBE:
            if (!req->port || req->port > 65535 ||
                (req->operation == NEKO_NET_TCP_EXCHANGE) != (req->length != 0)) return -NEKO_EINVAL;
            /* fall through */
        case NEKO_NET_PING:
            if (!net_is_unicast(req->ip)) return -NEKO_EINVAL;
            break;
        case NEKO_NET_DHCP:
            break;
        default:
            return -NEKO_EINVAL;
    }

    uint64_t flags = spin_lock_irqsave(&net_lock);
    int rc;
    if (!g_netif || (req->operation != NEKO_NET_DHCP &&
        (!g_ip || !g_netif->link_up || !net_next_hop(req->operation == NEKO_NET_RESOLVE ? g_dns : req->ip)))) {
        rc = -NEKO_ENOENT;
    } else if (net_job.handle) {
        rc = -NEKO_EAGAIN;
    } else {
        generation = (generation % 0x7fffffffu) + 1;
        memset(&net_job, 0, sizeof(net_job));
        net_job.request = *req;
        net_job.owner = owner;
        net_job.handle = generation;
        net_job.deadline = owner ? cpu_monotonic_ns() + (req->timeout_ms ? req->timeout_ms : 4000) * NET_MS : 0;
        finished_at = 0;
        started = 0;
        if (req->operation == NEKO_NET_DHCP) net_dhcp_start();
        rc = (int)generation;
    }
    spin_unlock_irqrestore(&net_lock, flags);
    return rc;
}

int net_status(uint64_t owner, uint32_t handle, uint32_t* value) {
    uint64_t flags = spin_lock_irqsave(&net_lock);
    int rc = same_job(owner, handle) ? net_job.status : -NEKO_ENOENT;
    if (rc >= 0) *value = net_job.request.operation == NEKO_NET_TCP_EXCHANGE
        ? (uint32_t)net_tcp_received() : net_job.value;
    spin_unlock_irqrestore(&net_lock, flags);
    return rc;
}

int net_read(uint64_t owner, uint32_t handle, size_t offset, void* dst, size_t cap) {
    uint64_t flags = spin_lock_irqsave(&net_lock);
    int rc = -NEKO_ENOENT;
    if (same_job(owner, handle) && net_job.status >= 0 &&
        net_job.request.operation == NEKO_NET_TCP_EXCHANGE) {
        rc = (int)net_tcp_read(offset, dst, cap);
    }
    spin_unlock_irqrestore(&net_lock, flags);
    return rc;
}

int net_close(uint64_t owner, uint32_t handle) {
    uint64_t flags = spin_lock_irqsave(&net_lock);
    int rc = -NEKO_ENOENT;
    if (same_job(owner, handle)) { release_job(); rc = 0; }
    spin_unlock_irqrestore(&net_lock, flags);
    return rc;
}

void net_release_owner(uint64_t owner) {
    if (!owner) return;
    uint64_t flags = spin_lock_irqsave(&net_lock);
    if (net_job.handle && net_job.owner == owner) release_job();
    spin_unlock_irqrestore(&net_lock, flags);
}

static void job_tick(uint64_t now) {
    if (!net_job.handle || net_job.status) return;
    if (!net_job.deadline) net_job.deadline = now + 4500 * NET_MS;
    if (now >= net_job.deadline) { net_job.status = -NEKO_ETIMEDOUT; return; }
    uint32_t op = net_job.request.operation;
    if (op == NEKO_NET_DHCP) { net_dhcp_tick(now); return; }
    if (!g_netif->link_up) { net_job.status = -NEKO_ENOENT; return; }
    if (!started) {
        uint32_t ip = net_next_hop(op == NEKO_NET_RESOLVE ? g_dns : net_job.request.ip);
        for (unsigned i = 0; i < ARP_COUNT; ++i) {
            if (arp[i].ip == ip && now - arp[i].updated < ARP_LIFETIME) {
                memcpy(net_job.mac, arp[i].mac, 6);
                started = 1;
                net_job.retry_at = 0;
                net_job.attempts = 0;
                if (op == NEKO_NET_PING) net_ping_start(now);
                else if (op == NEKO_NET_RESOLVE) net_dns_start(now);
                else net_tcp_start(now);
                return;
            }
        }
        if (now >= net_job.retry_at) {
            arp_send(1, ip, zero_mac);
            net_job.retry_at = now + 350 * NET_MS;
        }
    } else if (op == NEKO_NET_RESOLVE) {
        net_dns_tick(now);
    } else if (op == NEKO_NET_TCP_PROBE || op == NEKO_NET_TCP_EXCHANGE) {
        net_tcp_tick(now);
    }
}

void net_poll(void) {
    uint64_t flags = irq_save_disable();
    if (spin_trylock(&net_lock)) {
        if (g_netif && g_netif->poll) g_netif->poll();
        uint64_t now = cpu_monotonic_ns();
        job_tick(now);
        if (net_job.handle && net_job.status) {
            if (!finished_at) finished_at = now;
            if (!net_job.owner || now - finished_at > 5000 * NET_MS) release_job();
        }
        spin_unlock(&net_lock);
    }
    irq_restore(flags);
}

int net_register_netif(netif_t* nif) {
    if (!nif || !nif->send || !mac_is_unicast(nif->mac)) return -1;
    uint64_t flags = spin_lock_irqsave(&net_lock);
    int rc = -1;
    if (!g_netif) { g_netif = nif; rc = 0; }
    spin_unlock_irqrestore(&net_lock, flags);
    return rc;
}

void net_init(void) {
    if (e1000_init() != 0 && rtl8139_init() != 0) {
        if (pci_find_by_id(0x1022, 0x2000)) log_printf("[NET ] AMD PCnet unsupported; select e1000 in the VM\n");
        log_printf("[NET ] no usable network interface\n");
        return;
    }
    /* The desktop worker will advance DHCP without holding up boot. */
    static const neko_net_request_t discover = { .operation = NEKO_NET_DHCP };
    (void)net_begin(0, &discover);
}

static void snapshot(net_info_t* out, struct arp_entry* entries) {
    uint64_t flags = spin_lock_irqsave(&net_lock);
    memset(out, 0, sizeof(*out));
    out->present = g_netif != NULL;
    if (g_netif) {
        out->link_up = g_netif->link_up;
        memcpy(out->driver, g_netif->name, NET_NAME_LEN);
        memcpy(out->mac, g_netif->mac, 6);
    }
    out->ip = g_ip;
    out->netmask = g_netmask;
    out->gateway = g_gateway;
    out->dns = g_dns;
    out->rx_packets = rx_packets;
    out->tx_packets = tx_packets;
    out->rx_bytes = rx_bytes;
    out->tx_bytes = tx_bytes;
    uint64_t now = cpu_monotonic_ns();
    for (unsigned i = 0; i < ARP_COUNT; ++i) {
        if (!arp[i].ip || now - arp[i].updated >= ARP_LIFETIME) continue;
        if (entries) entries[out->arp_entries] = arp[i];
        ++out->arp_entries;
    }
    spin_unlock_irqrestore(&net_lock, flags);
}

void net_get_info(net_info_t* out) { snapshot(out, NULL); }

struct net_text { char* buf; size_t cap, len; };

static void text(struct net_text* t, const char* s) {
    while (*s && t->len + 1 < t->cap) t->buf[t->len++] = *s++;
    t->buf[t->len] = '\0';
}

static void number(struct net_text* t, uint32_t n) {
    char digits[11];
    size_t pos = sizeof(digits) - 1;
    digits[pos] = 0;
    do { digits[--pos] = (char)('0' + n % 10); n /= 10; } while (n);
    text(t, digits + pos);
}

static void ipv4_text(struct net_text* t, uint32_t ip) {
    for (int i = 24; i >= 0; i -= 8) {
        number(t, (ip >> i) & 255);
        if (i) text(t, ".");
    }
}

static void mac_text(struct net_text* t, const uint8_t mac[6]) {
    static const char hex[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; ++i) {
        char pair[] = { hex[mac[i] >> 4], hex[mac[i] & 15], i == 5 ? 0 : ':', 0 };
        text(t, pair);
    }
}

int net_format_info(char* buf, size_t cap) {
    net_info_t info;
    struct arp_entry entries[ARP_COUNT];
    snapshot(&info, entries);
    if (!cap) return 0;
    if (!info.present) {
        strncpy(buf, "Network Interface\n  No network device\n", cap - 1);
        buf[cap - 1] = 0;
        return (int)strlen(buf);
    }
    struct net_text t = { buf, cap, 0 };
    text(&t, "Network Interface\n  Driver:  "); text(&t, info.driver);
    text(&t, "\n  Link:    "); text(&t, info.link_up ? "UP" : "DOWN");
    text(&t, "\n  MAC:     "); mac_text(&t, info.mac);
    text(&t, "\n  IPv4:    "); ipv4_text(&t, info.ip);
    text(&t, "\n  Netmask: "); ipv4_text(&t, info.netmask);
    text(&t, "\n  Gateway: "); ipv4_text(&t, info.gateway);
    text(&t, "\n  DNS:     "); ipv4_text(&t, info.dns);
    text(&t, "\n  RX:      "); number(&t, info.rx_packets);
    text(&t, " packets / "); number(&t, info.rx_bytes);
    text(&t, " bytes\n  TX:      "); number(&t, info.tx_packets);
    text(&t, " packets / "); number(&t, info.tx_bytes);
    text(&t, " bytes\n\nARP Table\n");
    if (!info.arp_entries) text(&t, "  (empty)\n");
    for (unsigned i = 0; i < info.arp_entries; ++i) {
        text(&t, "  "); ipv4_text(&t, entries[i].ip);
        text(&t, "  "); mac_text(&t, entries[i].mac); text(&t, "\n");
    }
    return (int)t.len;
}
