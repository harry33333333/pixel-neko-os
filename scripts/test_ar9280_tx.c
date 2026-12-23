/* Host tests for AR9280 per-rate TX power programming and retry fallback. */
#include "../drivers/pdv/ar9280/ar9280.c"
#include <stdio.h>
#include <string.h>

static uint8_t g_mmio_buf[0x10000];
static uint8_t g_desc_mem[4096] __attribute__((aligned(4096)));
static uint8_t g_buf_mem[65536] __attribute__((aligned(4096)));
static int g_alloc_count;
static void fake_log(const char* fmt, ...) { (void)fmt; }
static int fake_dma_alloc(size_t size, uint64_t mask, size_t align, pdv_dma_buffer_t* out) {
    (void)mask; (void)align; memset(out, 0, sizeof(*out));
    if (g_alloc_count == 0) { out->virt = g_desc_mem; out->dma_addr = 0x100000; out->size = size; }
    else { out->virt = g_buf_mem; out->dma_addr = 0x200000; out->size = size; }
    g_alloc_count++; return 0;
}
static void fake_dma_free(pdv_dma_buffer_t* b) { (void)b; }
static void fake_dma_sync(pdv_dma_buffer_t* b) { (void)b; }
static uint32_t rd32(uint32_t reg) { uint32_t v; memcpy(&v, g_mmio_buf + reg, 4); return v; }

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main(void) {
    pdv_kernel_api_t kapi; memset(&kapi, 0, sizeof(kapi));
    kapi.ddk_version = PDV_DDK_VERSION_1_0;
    kapi.log_printf = fake_log;
    kapi.dma_alloc = fake_dma_alloc; kapi.dma_free = fake_dma_free;
    kapi.dma_sync_for_cpu = fake_dma_sync; kapi.dma_sync_for_device = fake_dma_sync;
    g_kapi = &kapi;
    g_mmio = g_mmio_buf;
    g_hw_ready = 1;
    g_band = PDV_WIFI_BAND_2G;
    g_eep_tx_mask = 3;
    g_wdev.channel = 11;
    g_eep_valid = 1;
    g_eep_version = 0x0e00b;
    g_eep_pwr_table_offset = 0;
    g_eep_tpow_valid = 1;
    memset(g_eep_tpow_cck, 0xff, sizeof(g_eep_tpow_cck));
    memset(g_eep_tpow2g, 0xff, sizeof(g_eep_tpow2g));
    memset(g_eep_tpow5g, 0xff, sizeof(g_eep_tpow5g));
    for (int i = 0; i < 4; i++) {
        g_eep_tpow_cck[0][1 + i] = (uint8_t)(24 + i);
        g_eep_tpow2g[0][1 + i] = (uint8_t)(20 + i);
        g_eep_tpow5g[0][1 + i] = (uint8_t)(16 + i);
    }
    g_eep_modal[1].pwr_decrease_2chain = 2;
    g_eep_modal[1].pwr_decrease_3chain = 4;
    g_eep_modal[0].pwr_decrease_2chain = 1;
    g_eep_modal[0].pwr_decrease_3chain = 3;

    const ar9280_channel_t* ch = ar9280_find_channel(11);
    ar9280_apply_txpower(ch);
    /* EEPROM v14.11 has the -5 dB default table offset -> +10 half-dB. */
    CHECK(rd32(AR_PHY_POWER_TX_RATE1) == 0x1e1e1e1eu);
    CHECK(rd32(AR_PHY_POWER_TX_RATE2) == 0x21201f1eu);
    CHECK(rd32(AR_PHY_POWER_TX_RATE3) == 0x23231e22u);
    CHECK(rd32(AR_PHY_POWER_TX_RATE4) == 0x25252424u);
    CHECK(rd32(AR_PHY_POWER_TX_SUB) == 0x102u);
    puts("2.4G TX power registers ok");

    ch = ar9280_find_channel(36);
    ar9280_apply_txpower(ch);
    CHECK(rd32(AR_PHY_POWER_TX_RATE1) == 0x1a1a1a1au);
    CHECK(rd32(AR_PHY_POWER_TX_RATE2) == 0x1d1c1b1au);
    CHECK(rd32(AR_PHY_POWER_TX_SUB) == 0xc1u);
    puts("5G TX power registers ok");

    /* Reset TX path and check retry series fallback to the base rate. */
    memset(g_mmio_buf, 0, sizeof(g_mmio_buf));
    CHECK(ar9280_tx_alloc() == 0);
    g_tx_ready = 1;
    ar9280_tx_ring_reinit();
    g_band = PDV_WIFI_BAND_2G;
    g_wdev.channel = 11;
    uint8_t frame[64]; memset(frame, 0, sizeof(frame));
    frame[0] = 0x08; frame[1] = 0x01;
    memcpy(frame + 4, (const uint8_t*)"\x4c\x49\x68\x9d\x5e\xb2", 6);
    memcpy(frame + 10, g_wdev.mac, 6);
    memcpy(frame + 16, (const uint8_t*)"\xde\xad\xbe\xef\x00\x01", 6);
    CHECK(ar9280_tx(&g_wdev, frame, sizeof(frame), 108) == 0);
    ar9280_tx_desc_t* d = &((ar9280_tx_desc_t*)g_desc_mem)[0];
    CHECK((d->ds_ctl3 & 0xFFu) == 0x0cu);          /* 54M */
    CHECK(((d->ds_ctl3 >> 8) & 0xFFu) == 0x08u);   /* 48M */
    CHECK(((d->ds_ctl3 >> 16) & 0xFFu) == 0x0du);  /* 36M */
    CHECK(((d->ds_ctl3 >> 24) & 0xFFu) == 0x1bu);  /* 1M fallback */
    puts("2.4G retry fallback ok");

    d->ds_status9 = AR_TXS9_DONE; d->ds_status1 = AR_TXS1_FRM_XMIT_OK;
    ar9280_tx_reap();
    g_band = PDV_WIFI_BAND_5G;
    g_wdev.channel = 36;
    CHECK(ar9280_tx(&g_wdev, frame, sizeof(frame), 108) == 0);
    d = &((ar9280_tx_desc_t*)g_desc_mem)[1];
    CHECK((d->ds_ctl3 & 0xFFu) == 0x0cu);
    CHECK(((d->ds_ctl3 >> 24) & 0xFFu) == 0x0bu);  /* 6M fallback */
    puts("5G retry fallback ok");

    printf(failures ? "FAILURES=%d\n" : "ALL OK\n", failures);
    return failures ? 1 : 0;
}
