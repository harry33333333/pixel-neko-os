/* Host tests for RSN CCMP (RFC 3610 primitive, GTK KDE parse and replay
 * counters for pairwise vs group keys).  No QEMU or hardware required. */
#include "../net/wifi/rsn.c"
#include <stdio.h>
#include <string.h>

uint64_t host_monotonic_ns = 1000000000ULL;
static wifi_state_t g_st;
static wifi_dev_t g_dev;
static int failures;
void log_printf(const char* fmt, ...) { (void)fmt; }
void random_bytes(void* out, size_t len) { memset(out, 0x5a, len); }
void mlme_fail_connection(wifi_dev_t* dev, int error) { (void)dev; (void)error; }
wifi_state_t* wifi_state_for_dev(wifi_dev_t* dev) { return dev == &g_dev ? &g_st : NULL; }
int wifi_tx_data_frame(wifi_dev_t* dev, const uint8_t* dst, const uint8_t* payload,
                       size_t len, uint16_t ethertype, int encrypt, uint8_t rate) {
    (void)dev; (void)dst; (void)payload; (void)len; (void)ethertype;
    (void)encrypt; (void)rate;
    return 0;
}

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static size_t make_ccmp_frame(uint8_t* out, const uint8_t key[16], uint64_t pn,
                              const uint8_t* a1, const uint8_t* a2, const uint8_t* a3,
                              const uint8_t* payload, size_t plen) {
    uint8_t plain[512], hdr[24], aad[32], nonce[13], mic[8], ct[512];
    memset(plain, 0, sizeof(plain));
    plain[0] = 0x08; plain[1] = 0x02; /* data, FromDS */
    memcpy(plain + 4, a1, 6);
    memcpy(plain + 10, a2, 6);
    memcpy(plain + 16, a3, 6);
    memcpy(plain + 24, payload, plen);
    memcpy(hdr, plain, 24);
    hdr[1] |= WIFI_FC1_PROTECTED;
    uint8_t priority = 0;
    size_t aad_len = rsn_build_aad(hdr, 24, 0, aad, &priority);
    if (aad_len == 0) return 0;
    ccmp_make_nonce(hdr + 10, pn, 0, nonce);
    if (ccmp_ccm_encrypt(key, nonce, aad, aad_len, plain + 24, plen, ct, mic) != 0)
        return 0;
    size_t pos = 0;
    memcpy(out, hdr, 24); pos = 24;
    out[pos++] = (uint8_t)pn;
    out[pos++] = (uint8_t)(pn >> 8);
    out[pos++] = 0;
    out[pos++] = 0x20; /* key id 0, ExtIV */
    out[pos++] = (uint8_t)(pn >> 16);
    out[pos++] = (uint8_t)(pn >> 24);
    out[pos++] = (uint8_t)(pn >> 32);
    out[pos++] = (uint8_t)(pn >> 40);
    memcpy(out + pos, ct, plen); pos += plen;
    memcpy(out + pos, mic, 8); pos += 8;
    return pos;
}

static int inject(const uint8_t key[16], uint64_t pn, const uint8_t* a1,
                  const uint8_t* a2, const uint8_t* a3,
                  const uint8_t* payload, size_t plen) {
    uint8_t frame[700], out[700];
    size_t n = make_ccmp_frame(frame, key, pn, a1, a2, a3, payload, plen);
    if (n == 0) return -1;
    return rsn_rx_data(&g_dev, frame, n, out, sizeof(out));
}

static void test_rfc3610(void) {
    static const uint8_t key[16] = {0xC0,0xC1,0xC2,0xC3,0xC4,0xC5,0xC6,0xC7,
                                    0xC8,0xC9,0xCA,0xCB,0xCC,0xCD,0xCE,0xCF};
    static const uint8_t nonce[13] = {0,0,0,3,2,1,0,0xA0,0xA1,0xA2,0xA3,0xA4,0xA5};
    static const uint8_t aad[8] = {0,1,2,3,4,5,6,7};
    static const uint8_t exp_ct[23] = {0x58,0x8C,0x97,0x9A,0x61,0xC6,0x63,0xD2,
        0xF0,0x66,0xD0,0xC2,0xC0,0xF9,0x89,0x80,0x6D,0x5F,0x6B,0x61,0xDA,0xC3,0x84};
    static const uint8_t exp_mic[8] = {0x17,0xE8,0xD1,0x2C,0xFD,0xF9,0x26,0xE0};
    uint8_t data[23], out[32], mic[8], dec[32];
    for (int i = 0; i < 23; i++) data[i] = (uint8_t)(8 + i);
    CHECK(ccmp_ccm_encrypt(key, nonce, aad, sizeof(aad), data, sizeof(data),
                           out, mic) == 0);
    CHECK(memcmp(out, exp_ct, sizeof(exp_ct)) == 0);
    CHECK(memcmp(mic, exp_mic, sizeof(exp_mic)) == 0);
    CHECK(ccmp_ccm_decrypt(key, nonce, aad, sizeof(aad), out, sizeof(data),
                           mic, dec, sizeof(dec)) == 0);
    CHECK(memcmp(dec, data, sizeof(data)) == 0);
    puts("ok RFC 3610 CCM vector #1");
}

static void test_gtk_and_replay(void) {
    static const uint8_t ap[6] = {0x50,0x46,0x5d,0x11,0x22,0x33};
    static const uint8_t sta[6] = {0x00,0x26,0x82,0xd2,0xf7,0x71};
    static const uint8_t bcast[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
    static const uint8_t tk[16] = {0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
                                   0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f};
    static const uint8_t gtk[16] = {0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
                                    0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f};
    uint8_t payload[64];
    for (int i = 0; i < 64; i++) payload[i] = (uint8_t)(0x80 + i);

    uint8_t kde[24];
    kde[0] = 0xdd; kde[1] = 22;
    kde[2] = 0x00; kde[3] = 0x0f; kde[4] = 0xac; kde[5] = 0x01;
    kde[6] = 1; kde[7] = 0;
    memcpy(kde + 8, gtk, 16);
    memset(&g_st, 0, sizeof(g_st));
    rsn_parse_key_data(&g_st.rsn, kde, sizeof(kde));
    CHECK(g_st.rsn.gtk_len == 16);
    CHECK(g_st.rsn.gtk_key_id == 1);
    CHECK(memcmp(g_st.rsn.gtk, gtk, 16) == 0);
    puts("ok GTK KDE parse");

    memset(&g_st, 0, sizeof(g_st));
    memset(&g_dev, 0, sizeof(g_dev));
    g_st.used = 1; g_st.dev = &g_dev; g_dev.present = 1;
    g_st.rsn.keys_installed = 1;
    g_st.rsn.state = RSN_STATE_DONE;
    memcpy(g_st.rsn.tk, tk, 16);
    memcpy(g_st.rsn.gtk, gtk, 16);
    g_st.rsn.gtk_len = 16;
    g_st.rsn.gtk_key_id = 0;

    /* A group frame must not advance the pairwise replay window. */
    CHECK(inject(gtk, 5, bcast, ap, ap, payload, sizeof(payload)) > 0);
    CHECK(inject(tk, 1, sta, ap, bcast, payload, sizeof(payload)) > 0);
    CHECK(inject(tk, 4, sta, ap, bcast, payload, sizeof(payload)) > 0);
    CHECK(inject(gtk, 6, bcast, ap, ap, payload, sizeof(payload)) > 0);
    CHECK(inject(gtk, 5, bcast, ap, ap, payload, sizeof(payload)) < 0);
    CHECK(inject(gtk, 6, bcast, ap, ap, payload, sizeof(payload)) < 0);
    CHECK(inject(tk, 4, sta, ap, bcast, payload, sizeof(payload)) < 0);
    CHECK(inject(tk, 5, sta, ap, bcast, payload, sizeof(payload)) > 0);
    puts("ok pairwise/group replay counters");
}

int main(void) {
    test_rfc3610();
    test_gtk_and_replay();
    printf(failures ? "FAILURES=%d\n" : "ALL OK\n", failures);
    return failures ? 1 : 0;
}
