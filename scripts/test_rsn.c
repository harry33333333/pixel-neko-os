/*
 * Host regression tests for the WPA2-PSK / RSN implementation.
 *
 * No QEMU or Wi-Fi hardware is required: rsn.c is included directly so the
 * static PRF / AES key-unwrap helpers can be exercised, and the few kernel
 * services it calls are replaced by local stubs.
 *
 * Build:
 *   gcc -std=gnu11 -O2 -Iinclude -Inet -Inet/wifi scripts/test_rsn.c \
 *       -o /tmp/test_rsn && /tmp/test_rsn
 */
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

#include "../net/wifi/rsn.c"

/* ------------------------------------------------------------------ */
/* Kernel stubs                                                       */
/* ------------------------------------------------------------------ */
static wifi_state_t g_state;
static wifi_dev_t g_dev;
static uint8_t g_last_tx[256];
static size_t g_last_tx_len;
static int g_tx_count;

wifi_state_t* wifi_state_for_dev(wifi_dev_t* dev) { (void)dev; return &g_state; }

int wifi_tx_data_frame(wifi_dev_t* dev, const uint8_t* dst,
                       const uint8_t* payload, size_t len, uint16_t ethertype,
                       int encrypt, uint8_t rate) {
    (void)dev; (void)dst; (void)ethertype; (void)encrypt; (void)rate;
    if (len <= sizeof(g_last_tx)) {
        memcpy(g_last_tx, payload, len);
        g_last_tx_len = len;
    }
    g_tx_count++;
    return 0;
}

void mlme_fail_connection(wifi_dev_t* dev, int error) { (void)dev; (void)error; }

void log_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

void random_bytes(void* out, size_t len) { memset(out, 0x5a, len); }
uint64_t cpu_monotonic_ns(void) { return 0; }

/* ------------------------------------------------------------------ */
/* Small test helpers                                                 */
/* ------------------------------------------------------------------ */
static int g_checks;
static int g_failures;

static int hex_nibble_local(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_decode(const char* hex, uint8_t* out, size_t cap) {
    size_t n = strlen(hex);
    if (n % 2 || n / 2 > cap) return -1;
    for (size_t i = 0; i < n / 2; i++) {
        int hi = hex_nibble_local(hex[i * 2]);
        int lo = hex_nibble_local(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)(n / 2);
}

static void check(int ok, const char* what) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL  %s\n", what);
    } else {
        printf("ok    %s\n", what);
    }
}

static void check_hex(const char* what, const uint8_t* got, size_t len,
                      const char* want_hex) {
    uint8_t want[1024];
    int n = hex_decode(want_hex, want, sizeof(want));
    check(n == (int)len && memcmp(got, want, len) == 0, what);
    if (n != (int)len || memcmp(got, want, len) != 0) {
        printf("      got  ");
        for (size_t i = 0; i < len; i++) printf("%02x", got[i]);
        printf("\n      want %s\n", want_hex);
    }
}

/* ------------------------------------------------------------------ */
/* Deterministic inputs shared by the reference vectors below         */
/* ------------------------------------------------------------------ */
static const uint8_t k_aa[6] = { 0x4c, 0x49, 0x68, 0x9d, 0x5e, 0xb3 };
static const uint8_t k_spa[6] = { 0x00, 0x26, 0x82, 0xd2, 0xf7, 0x71 };

static void init_ptk_inputs(void) {
    memset(&g_state, 0, sizeof(g_state));
    memset(&g_dev, 0, sizeof(g_dev));
    for (int i = 0; i < 32; i++) {
        g_state.rsn.pmk[i] = (uint8_t)(i + 1);
        g_state.rsn.anonce[i] = (uint8_t)(0xa0 + i);
        g_state.rsn.snonce[i] = (uint8_t)(0x10 + i);
    }
    memcpy(g_state.rsn.bssid, k_aa, 6);
    memcpy(g_state.rsn.sta, k_spa, 6);
    memcpy(g_dev.mac, k_spa, 6);
    memcpy(g_state.mlme.bssid, k_aa, 6);
    memcpy(g_state.mlme.ssid, "ASUS-6600", 9);
    g_state.mlme.ssid_len = 9;
    g_state.mlme.phase = MLME_WAIT_M1;
    g_state.target_security = NEKO_WIFI_SEC_WPA2_PSK;
    g_state.rsn.has_pmk = 1;
    g_state.rsn.security = NEKO_WIFI_SEC_WPA2_PSK;
    g_state.rsn.state = RSN_STATE_WAIT_M3;
    g_state.rsn.active = 1;
    g_state.rsn.key_version = 2;
}

/* Reference values were produced with Python's hmac/hashlib and
 * cryptography AES key wrap (OpenSSL), not with the code under test. */
static const char k_ptk_hex[] =
    "69ea490b1a429793cf1f5e702d0b3396"
    "344e1b2541d55196250aff7e9f5efb04"
    "8ad4699b252f9753c5353f40e29c6937";
static const char k_kek_hex[] =
    "344e1b2541d55196250aff7e9f5efb04";
static const char k_wrapped_key_data_hex[] =
    "88e1d81ec9079ea131256e6d5cf13d66"
    "e5af98ea98d74032a0a8ab3965fdb1e7"
    "f850bc73c6e6964fc9b91fa5d7cf8883"
    "748473fca8921edf";
static const char k_m3_eapol_hex[] =
    "020300970213ca001000000000000000"
    "01a0a1a2a3a4a5a6a7a8a9aaabacadae"
    "afb0b1b2b3b4b5b6b7b8b9babbbcbdbe"
    "bf000000000000000000000000000000"
    "00000000000000000000000000000000"
    "00911780c477719e334d3b42d9b273f3"
    "f2003888e1d81ec9079ea131256e6d5c"
    "f13d66e5af98ea98d74032a0a8ab3965"
    "fdb1e7f850bc73c6e6964fc9b91fa5d7"
    "cf8883748473fca8921edf";
static const char k_m4_eapol_hex[] =
    "0203005f02030a001000000000000000"
    "01000000000000000000000000000000"
    "00000000000000000000000000000000"
    "00000000000000000000000000000000"
    "00000000000000000000000000000000"
    "002b80aec0d5253f5712e414287b0f80"
    "e00000";

static void test_ptk_vector(void) {
    init_ptk_inputs();
    rsn_derive_ptk(&g_state.rsn);
    check_hex("PTK matches independent reference (KCK/KEK/TK all correct)",
              g_state.rsn.ptk, 48, k_ptk_hex);
    check_hex("KEK is PTK[16..31]", g_state.rsn.kek, 16, k_kek_hex);
}

static void test_pmk_vector(void) {
    /* IEEE 802.11i WPA2 PSK test vector: passphrase "password", SSID "IEEE". */
    uint8_t pmk[32];
    int rc = wifi_derive_pmk("password", (const uint8_t*)"IEEE", 4, pmk);
    check(rc == 0, "wifi_derive_pmk password/IEEE succeeds");
    check_hex("PBKDF2-SHA1 PMK matches IEEE 802.11i test vector", pmk, 32,
              "f42c6fc52df0ebef9ebb4b90b38a5f90"
              "2e83fe1b135a70e23aed762e9710a12e");
}

static void test_aes_key_unwrap_vectors(void) {
    /* RFC 3394 section 4.1 (128-bit KEK, 128-bit key data). */
    uint8_t kek[16];
    for (int i = 0; i < 16; i++) kek[i] = (uint8_t)i;
    uint8_t wrapped[24], out[512];
    check(hex_decode("1fa68b0a8112b447aef34bd8fb5a7b82"
                     "9d3e862371d2cfe5", wrapped, sizeof(wrapped)) == 24,
          "RFC 3394 wrapped vector decodes");
    int n = rsn_aes_key_unwrap(kek, wrapped, sizeof(wrapped), out, sizeof(out));
    check(n == 16, "RFC 3394 128-bit KEK unwrap returns 16 bytes");
    check_hex("RFC 3394 unwrap plaintext", out, 16,
              "00112233445566778899aabbccddeeff");

    /* n = 43 blocks: the RFC 3394 step counter t exceeds 255, which the old
     * uint8_t truncation broke.  Plaintext is 0x00..0x57 repeated to 344 B. */
    static const char large_wrapped_hex[] =
        "ffd0999566ccee80a3a6dbe3c771984b"
        "efbaab34c3ec152563cc3e223c520115"
        "baa1819c878a8f1c4b56a96308a39a1a"
        "93a7e2035a514aedf691d54be2472c4e"
        "ef5f63af83e09a11e45a6544e103e01c"
        "f1ccb5dd2591ddf4d291a73bf9a4fb5c"
        "656a125a5bdb176e537c7c36910d45b1"
        "063398789d8e5ed166aee0de5134d415"
        "786597a4ca90d610b0905c671f3e1d73"
        "fe0aa1602056bd3c430bc04c379c6c8b"
        "b93f7a8a3e4d49588701e427698aec88"
        "4b7dfb8bf6221ee836a93ff8f8e89a64"
        "e032bfe4ad51513afc469192636f3f7f"
        "7ae321a8c5f8fc007978e787b27a5178"
        "b6d7724b429833568cded8330c1c5e4d"
        "289941d52ef5fbe89cffaf1af65cf20c"
        "6662995fe2ca66721b60d20b57ab12c2"
        "c9bb779da682e8b57092f05a8c2ec6a7"
        "066ee6bf6dc0a5e6a9638ec3ba05e0f5"
        "2515e8c1d95f4edcdcb55b47a94a4511"
        "430a6ecc151deecc0491987d848c7354"
        "181749e3fa2c62c9db4393c05cd8c9be";
    uint8_t large_wrapped[352];
    check(hex_decode(large_wrapped_hex, large_wrapped,
                     sizeof(large_wrapped)) == 352,
          "large RFC 3394 wrapped vector decodes");
    n = rsn_aes_key_unwrap(kek, large_wrapped, sizeof(large_wrapped),
                           out, sizeof(out));
    check(n == 344, "n=43 AES key unwrap returns 344 bytes");
    int ok = (n == 344);
    if (ok) {
        for (int i = 0; i < 344; i++) {
            if (out[i] != (uint8_t)i) { ok = 0; break; }
        }
    }
    check(ok, "n=43 AES key unwrap plaintext matches reference");
}

static void test_m3_handshake(void) {
    init_ptk_inputs();
    rsn_derive_ptk(&g_state.rsn);
    check_hex("M3 test uses expected KEK", g_state.rsn.kek, 16, k_kek_hex);

    uint8_t wrapped[64];
    int wn = hex_decode(k_wrapped_key_data_hex, wrapped, sizeof(wrapped));
    uint8_t plain[64];
    int pn = rsn_aes_key_unwrap(g_state.rsn.kek, wrapped, (size_t)wn,
                                plain, sizeof(plain));
    check(wn == 56 && pn == 48,
          "M3 key data unwraps to the 48-byte GTK key-data block");

    uint8_t eapol[155];
    int en = hex_decode(k_m3_eapol_hex, eapol, sizeof(eapol));
    check(en == 155, "synthetic M3 EAPOL decodes");

    /* Wrap M3 in a minimal 802.11 data header + LLC/SNAP. */
    uint8_t frame[24 + 8 + 155];
    memset(frame, 0, sizeof(frame));
    frame[0] = 0x08;           /* data */
    frame[1] = 0x01;           /* ToDS */
    memcpy(frame + 4, k_aa, 6);
    memcpy(frame + 10, k_spa, 6);
    memcpy(frame + 16, k_aa, 6);
    static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00,
                                     0x88, 0x8e };
    memcpy(frame + 24, snap, 8);
    memcpy(frame + 32, eapol, sizeof(eapol));
    memcpy(g_state.rsn.replay_ctr, eapol + 9, 8);

    g_tx_count = 0;
    g_last_tx_len = 0;
    memset(g_last_tx, 0, sizeof(g_last_tx));
    int rc = rsn_rx_eapol(&g_dev, frame, sizeof(frame));
    check(rc == 0, "rsn_rx_eapol accepts synthetic M3");
    check(g_state.rsn.m3_count == 1, "M3 counted");
    check(g_state.rsn.state == RSN_STATE_DONE &&
              g_state.rsn.keys_installed,
          "M3 -> M4 completes the handshake and installs keys");
    check(g_state.rsn.gtk_len == 16 && g_state.rsn.gtk_key_id == 1,
          "GTK KDE parsed (16 bytes, key id 1)");
    check(memcmp(g_state.rsn.gtk, "\xa0\xa1\xa2\xa3\xa4\xa5\xa6\xa7"
                                 "\xa8\xa9\xaa\xab\xac\xad\xae\xaf", 16) == 0,
          "GTK bytes match the wrapped KDE");
    check(g_dev.connected == 1, "device marked connected after M4");
    check(g_tx_count == 1 && g_last_tx_len == 99, "M4 transmitted (99 bytes)");
    check_hex("M4 EAPOL-Key matches independent reference", g_last_tx, 99,
              k_m4_eapol_hex);
}

int main(void) {
    printf("== RSN / WPA2-PSK host regression tests ==\n");
    test_ptk_vector();
    test_pmk_vector();
    test_aes_key_unwrap_vectors();
    test_m3_handshake();
    printf("== %d checks, %d failure(s) ==\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
