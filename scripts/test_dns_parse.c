/* Host test for net/dns_parse.c: multi-A answers, CNAME chains, negative and
 * malformed replies, plus hostname/IPv4 literal validation. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "dns_parse.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static size_t put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return 2; }
static size_t put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; return 4;
}
static size_t put_name(uint8_t* p, size_t off, const char* name) {
    while (*name) {
        const char* dot = strchr(name, '.');
        size_t len = dot ? (size_t)(dot - name) : strlen(name);
        p[off++] = (uint8_t)len;
        memcpy(p + off, name, len);
        off += len;
        name += len;
        if (*name == '.') name++;
    }
    p[off++] = 0;
    return off;
}
static size_t put_header(uint8_t* p, uint16_t flags, uint16_t qd, uint16_t an) {
    size_t off = 0;
    off += put16(p + off, 0x1234);
    off += put16(p + off, flags);
    off += put16(p + off, qd);
    off += put16(p + off, an);
    off += put16(p + off, 0);
    off += put16(p + off, 0);
    return off;
}
static size_t put_question(uint8_t* p, size_t off, const char* name) {
    off = put_name(p, off, name);
    off += put16(p + off, 1);
    off += put16(p + off, 1);
    return off;
}
static size_t put_a(uint8_t* p, size_t off, const uint8_t nameptr[2], uint32_t ttl,
                    uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    if (nameptr) { p[off++] = nameptr[0]; p[off++] = nameptr[1]; }
    else { off = put_name(p, off, "target.example.com"); }
    off += put16(p + off, 1);
    off += put16(p + off, 1);
    off += put32(p + off, ttl);
    off += put16(p + off, 4);
    p[off++] = a; p[off++] = b; p[off++] = c; p[off++] = d;
    return off;
}

int main(void) {
    uint8_t pkt[512];
    uint32_t ips[8];
    int count = 0, neg = 0;
    uint32_t ttl = 0;
    size_t off;

    /* 1) Multi-A answer with compression pointer, duplicate and loopback
     *    addresses skipped, minimum TTL selected. */
    memset(pkt, 0, sizeof(pkt));
    off = put_header(pkt, 0x8180, 1, 5);
    off = put_question(pkt, off, "www.example.com");
    static const uint8_t ptrq[2] = { 0xC0, 0x0C };
    off = put_a(pkt, off, ptrq, 300, 1, 2, 3, 4);
    off = put_a(pkt, off, ptrq, 120, 5, 6, 7, 8);
    off = put_a(pkt, off, ptrq, 60, 127, 0, 0, 1);   /* loopback: unusable */
    off = put_a(pkt, off, ptrq, 90, 1, 2, 3, 4);     /* duplicate */
    off = put_a(pkt, off, ptrq, 45, 9, 9, 9, 9);
    CHECK(dns_parse_a_records(pkt, off, "www.example.com", ips, 8, &count, &ttl, &neg) == 1);
    CHECK(count == 3 && ttl == 45 && neg == 0);
    CHECK(ips[0] == 0x01020304u && ips[1] == 0x05060708u && ips[2] == 0x09090909u);
    /* max_ips caps the list */
    CHECK(dns_parse_a_records(pkt, off, "www.example.com", ips, 2, &count, &ttl, &neg) == 1);
    CHECK(count == 2 && ips[1] == 0x05060708u);

    /* 2) CNAME chain followed to A records. */
    memset(pkt, 0, sizeof(pkt));
    off = put_header(pkt, 0x8180, 1, 3);
    off = put_question(pkt, off, "alias.example.com");
    /* CNAME alias.example.com -> target.example.com */
    pkt[off++] = 0xC0; pkt[off++] = 0x0C;
    off += put16(pkt + off, 5);      /* type CNAME */
    off += put16(pkt + off, 1);      /* class IN */
    off += put32(pkt + off, 60);     /* ttl */
    {
        uint8_t rdata[64];
        size_t rlen = put_name(rdata, 0, "target.example.com");
        off += put16(pkt + off, (uint16_t)rlen);
        memcpy(pkt + off, rdata, rlen);
        off += rlen;
    }
    off = put_a(pkt, off, NULL, 90, 9, 10, 11, 12);
    off = put_a(pkt, off, NULL, 150, 9, 10, 11, 13);
    CHECK(dns_parse_a_records(pkt, off, "alias.example.com", ips, 8, &count, &ttl, &neg) == 1);
    CHECK(count == 2 && ttl == 90);
    CHECK(ips[0] == 0x090A0B0Cu && ips[1] == 0x090A0B0Du);

    /* 3) NXDOMAIN -> clean negative. */
    memset(pkt, 0, sizeof(pkt));
    off = put_header(pkt, 0x8183, 1, 0);
    off = put_question(pkt, off, "nope.example.com");
    CHECK(dns_parse_a_records(pkt, off, "nope.example.com", ips, 8, &count, &ttl, &neg) == 0);
    CHECK(count == 0 && neg == 1);
    /* SERVFAIL is a temporary negative (2), not cacheable as NXDOMAIN. */
    pkt[3] = 0x82;
    CHECK(dns_parse_a_records(pkt, off, "nope.example.com", ips, 8, &count, &ttl, &neg) == 0 && neg == 2);

    /* 4) NODATA (NOERROR, zero answers) -> clean negative. */
    memset(pkt, 0, sizeof(pkt));
    off = put_header(pkt, 0x8180, 1, 0);
    off = put_question(pkt, off, "empty.example.com");
    CHECK(dns_parse_a_records(pkt, off, "empty.example.com", ips, 8, &count, &ttl, &neg) == 0 && neg == 1);

    /* 5) Malformed / truncated packets. */
    CHECK(dns_parse_a_records(pkt, 8, "empty.example.com", ips, 8, &count, &ttl, &neg) == -1);
    CHECK(dns_parse_a_records(pkt, off - 3, "empty.example.com", ips, 8, &count, &ttl, &neg) == -1);
    pkt[2] = 0x01; /* QR=0 (a query, not a response) */
    CHECK(dns_parse_a_records(pkt, off, "empty.example.com", ips, 8, &count, &ttl, &neg) == -1);

    /* 6) Name and IPv4 literal validation shared with SNTP/config. */
    CHECK(dns_hostname_valid("www.example.com", 15));
    CHECK(dns_hostname_valid("A-B.C0.Example.COM.", 19));
    CHECK(!dns_hostname_valid("bad..name", 9));
    CHECK(!dns_hostname_valid("-bad.example.com", 16));
    CHECK(!dns_hostname_valid("bad-.example.com", 16));
    CHECK(!dns_hostname_valid("bad_name.example.com", 20));
    char norm[64];
    dns_name_normalize("WWW.Example.COM.", norm, sizeof(norm));
    CHECK(strcmp(norm, "www.example.com") == 0);
    uint32_t ip = 0;
    CHECK(dns_ipv4_literal("192.168.1.20", &ip) && ip == 0xC0A80114u);
    CHECK(!dns_ipv4_literal("256.1.1.1", &ip));
    CHECK(!dns_ipv4_literal("1.2.3", &ip));
    CHECK(!dns_ipv4_literal("host.example", &ip));

    if (failures) { printf("test_dns_parse: %d failure(s)\n", failures); return 1; }
    printf("test_dns_parse: OK\n");
    return 0;
}
