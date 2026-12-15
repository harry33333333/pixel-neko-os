#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser_net.h"
#include "bnet_platform.h"
#include "test_util.h"

static const char* kDir = ".build-tmp/hosttest-work/cache_test";

static void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int count_cache_files(const char* name, void* user) {
    (void)name;
    (*(int*)user)++;
    return 0;
}

static int count_dir_entries(const char* dir) {
    int n = 0;
    (void)bnet_fs_listdir(dir, count_cache_files, &n);
    return n;
}

static void test_cache_control_and_meta(void) {
    bnet_cache_control_t cc;
    CHECK_INT(bnet_cache_parse_cache_control("public, max-age=3600, immutable", &cc), 0);
    CHECK_INT(cc.has_max_age, 1);
    CHECK_INT(cc.max_age, 3600);
    CHECK_INT(cc.immutable, 1);
    CHECK_INT(cc.is_public, 1);
    CHECK_INT(cc.no_store, 0);

    CHECK_INT(bnet_cache_parse_cache_control("max-age=\"60\", stale-while-revalidate=30, must-revalidate, private",
                                             &cc), 0);
    CHECK_INT(cc.max_age, 60);
    CHECK_INT(cc.has_stale_while_revalidate, 1);
    CHECK_INT(cc.stale_while_revalidate, 30);
    CHECK_INT(cc.must_revalidate, 1);
    CHECK_INT(cc.is_private, 1);

    CHECK_INT(bnet_cache_parse_cache_control("no-cache, no-store, proxy-revalidate", &cc), 0);
    CHECK_INT(cc.no_cache, 1);
    CHECK_INT(cc.no_store, 1);
    CHECK_INT(cc.proxy_revalidate, 1);
    CHECK_INT(cc.has_max_age, 0);

    /* Invalid delta-seconds directives are ignored. */
    CHECK_INT(bnet_cache_parse_cache_control("max-age=abc, stale-while-revalidate=-5, unknown=x", &cc), 0);
    CHECK_INT(cc.has_max_age, 0);
    CHECK_INT(cc.has_stale_while_revalidate, 0);

    bnet_cache_meta_t m;
    int64_t now = 1000;
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=60", NULL, NULL, "\"v1\"",
                                            "Wed, 21 Oct 2015 07:28:00 GMT", "text/html", now), 1);
    CHECK_INT(m.status, 200);
    CHECK_INT(m.fresh_until, now + 60);
    CHECK_INT(m.swr_until, now + 60);
    CHECK_STR(m.etag, "\"v1\"");
    CHECK_STR(m.content_type, "text/html");
    CHECK(bnet_cache_meta_has_validator(&m));

    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=60, stale-while-revalidate=30", NULL,
                                            NULL, NULL, NULL, "text/plain", now), 1);
    CHECK_INT(m.fresh_until, now + 60);
    CHECK_INT(m.swr_until, now + 90);

    /* Expires minus Date supplies the freshness lifetime. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, NULL,
                                            "Wed, 21 Oct 2015 08:28:00 GMT",
                                            "Wed, 21 Oct 2015 07:28:00 GMT", NULL, NULL,
                                            "text/plain", now), 1);
    CHECK_INT(m.fresh_until, now + 3600);

    /* Expires in the past => lifetime 0; storable only with a validator. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, NULL,
                                            "Thu, 01 Jan 1970 00:00:00 GMT", NULL, NULL, NULL,
                                            "text/plain", now), 0);
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, NULL,
                                            "Thu, 01 Jan 1970 00:00:00 GMT", NULL, "\"tag\"", NULL,
                                            "text/plain", now), 1);
    CHECK_INT(m.fresh_until, now);

    /* no-store / uncacheable statuses / no headers. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "no-store", NULL, NULL, NULL, NULL,
                                            "text/plain", now), 0);
    CHECK_INT(bnet_cache_meta_from_response(&m, 206, "max-age=60", NULL, NULL, NULL, NULL,
                                            "text/plain", now), 0);
    CHECK_INT(bnet_cache_meta_from_response(&m, 302, "max-age=60", NULL, NULL, NULL, NULL,
                                            "text/plain", now), 0);
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, NULL, NULL, NULL, NULL, NULL,
                                            "text/plain", now), 0);
    CHECK_INT(bnet_cache_meta_from_response(&m, 404, "max-age=10", NULL, NULL, NULL, NULL,
                                            "text/plain", now), 1);

    /* no-cache: storable with validator, never fresh. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "no-cache", NULL, NULL, "\"v1\"", NULL,
                                            "text/plain", now), 1);
    CHECK_INT(m.no_cache, 1);
    CHECK_INT(m.fresh_until, now);

    /* private => memory only. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "private, max-age=60", NULL, NULL, NULL,
                                            NULL, "text/plain", now), 1);
    CHECK_INT(m.is_private, 1);
    CHECK_INT(m.memory_only, 1);
}

static void test_lookup_freshness(void) {
    bnet_cache_t* cache = bnet_cache_new();
    CHECK(cache != NULL);
    bnet_cache_meta_t m;
    int64_t now = 1000;
    const char* url = "https://example.com/a.js";
    const uint8_t body[] = "console.log(1);";
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=60", NULL, NULL, "\"v1\"", NULL,
                                            "application/javascript", now), 1);
    CHECK_INT(bnet_cache_put(cache, url, &m, body, sizeof(body) - 1), 0);

    bnet_cache_entry_t* e = bnet_cache_lookup(cache, url, now + 30, 0);
    CHECK(e != NULL);
    if (e) {
        size_t len = 0;
        const uint8_t* b = bnet_cache_entry_body(e, &len);
        CHECK_INT(len, sizeof(body) - 1);
        CHECK(b && memcmp(b, body, len) == 0);
        CHECK_INT(bnet_cache_entry_is_fresh(e, now + 30), 1);
        CHECK_INT(bnet_cache_entry_is_usable_stale(e, now + 30), 0);
        CHECK_STR(bnet_cache_entry_meta(e)->etag, "\"v1\"");
        bnet_cache_entry_release(e);
    }
    /* At exactly fresh_until the entry is stale. */
    CHECK(bnet_cache_lookup(cache, url, now + 60, 0) == NULL);
    CHECK(bnet_cache_lookup(cache, url, now + 60, 1) == NULL);
    e = bnet_cache_lookup(cache, url, now + 60, 2);
    CHECK(e != NULL);
    if (e) {
        CHECK_INT(bnet_cache_entry_is_fresh(e, now + 60), 0);
        CHECK_INT(bnet_cache_entry_is_usable_stale(e, now + 60), 0);
        bnet_cache_entry_release(e);
    }
    /* Missing URL. */
    CHECK(bnet_cache_lookup(cache, "https://example.com/none", now, 2) == NULL);

    /* stale-while-revalidate window. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=60, stale-while-revalidate=30",
                                            NULL, NULL, NULL, NULL, "text/plain", now), 1);
    CHECK_INT(bnet_cache_put(cache, "https://example.com/swr", &m, (const uint8_t*)"swr", 3), 0);
    CHECK(bnet_cache_lookup(cache, "https://example.com/swr", now + 60, 0) == NULL);
    e = bnet_cache_lookup(cache, "https://example.com/swr", now + 75, 1);
    CHECK(e != NULL);
    if (e) {
        CHECK_INT(bnet_cache_entry_is_fresh(e, now + 75), 0);
        CHECK_INT(bnet_cache_entry_is_usable_stale(e, now + 75), 1);
        bnet_cache_entry_release(e);
    }
    CHECK(bnet_cache_lookup(cache, "https://example.com/swr", now + 90, 1) == NULL);
    e = bnet_cache_lookup(cache, "https://example.com/swr", now + 90, 2);
    CHECK(e != NULL);
    if (e) bnet_cache_entry_release(e);

    /* no-cache entry is never fresh but available for validation. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "no-cache", NULL, NULL, "\"x\"", NULL,
                                            "text/plain", now), 1);
    CHECK_INT(bnet_cache_put(cache, "https://example.com/nc", &m, (const uint8_t*)"nc", 2), 0);
    CHECK(bnet_cache_lookup(cache, "https://example.com/nc", now + 1, 0) == NULL);
    e = bnet_cache_lookup(cache, "https://example.com/nc", now + 1, 2);
    CHECK(e != NULL && bnet_cache_entry_is_fresh(e, now + 1) == 0);
    if (e) bnet_cache_entry_release(e);

    bnet_cache_free(cache);
}

static void test_memory_lru(void) {
    bnet_cache_t* cache = bnet_cache_new();
    CHECK(cache != NULL);
    bnet_cache_set_memory_limit(cache, 2500);
    bnet_cache_meta_t m;
    const uint8_t body[500];
    memset((void*)body, 'B', sizeof(body));
    const char* urls[] = { "http://example.com/a1", "http://example.com/a2",
                           "http://example.com/a3", "http://example.com/a4" };
    for (int i = 0; i < 3; i++) {
        CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=100000", NULL, NULL, NULL,
                                                NULL, "application/octet-stream", 1000 + i), 1);
        CHECK_INT(bnet_cache_put(cache, urls[i], &m, body, sizeof(body)), 0);
    }
    size_t mem_bytes = 0, mem_entries = 0, disk_bytes = 0, disk_entries = 0;
    bnet_cache_stats(cache, &mem_bytes, &mem_entries, &disk_bytes, &disk_entries);
    CHECK_INT(mem_entries, 2); /* 2 * (512 + 21 + 500) = 2066 <= 2500, 3 would exceed */
    CHECK(mem_bytes <= 2500);
    CHECK(bnet_cache_lookup(cache, urls[0], 1001, 2) == NULL); /* LRU evicted */
    /* Touch urls[1] so urls[2] becomes the LRU. */
    bnet_cache_entry_t* e = bnet_cache_lookup(cache, urls[1], 1001, 0);
    CHECK(e != NULL);
    if (e) bnet_cache_entry_release(e);
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=100000", NULL, NULL, NULL, NULL,
                                            "application/octet-stream", 1005), 1);
    CHECK_INT(bnet_cache_put(cache, urls[3], &m, body, sizeof(body)), 0);
    bnet_cache_stats(cache, NULL, &mem_entries, NULL, NULL);
    CHECK_INT(mem_entries, 2);
    CHECK(bnet_cache_lookup(cache, urls[2], 1005, 2) == NULL);
    e = bnet_cache_lookup(cache, urls[1], 1005, 0);
    CHECK(e != NULL);
    if (e) bnet_cache_entry_release(e);
    e = bnet_cache_lookup(cache, urls[3], 1005, 0);
    CHECK(e != NULL);
    if (e) bnet_cache_entry_release(e);
    bnet_cache_free(cache);
}

static void test_disk_cache(void) {
    bnet_cache_t* c1 = bnet_cache_new();
    CHECK(c1 != NULL);
    CHECK_INT(bnet_cache_set_disk_dir(c1, kDir, 0), 0);
    bnet_cache_clear(c1);
    CHECK_INT(count_dir_entries(kDir), 0);

    bnet_cache_meta_t m;
    const uint8_t body[] = "cached-body-0123456789";
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=300", NULL, NULL, "\"etag-1\"",
                                            NULL, "text/plain", 1000), 1);
    CHECK_INT(bnet_cache_put(c1, "https://example.com/disk.bin", &m, body, sizeof(body) - 1), 0);
    size_t mb = 0, me = 0, db = 0, de = 0;
    bnet_cache_stats(c1, &mb, &me, &db, &de);
    CHECK_INT(me, 1);
    CHECK_INT(de, 1);
    CHECK(db > 0);
    CHECK_INT(count_dir_entries(kDir), 1);

    /* Drop the in-memory body and reload it from disk. */
    bnet_cache_clear_memory(c1);
    bnet_cache_entry_t* e = bnet_cache_lookup(c1, "https://example.com/disk.bin", 1010, 0);
    CHECK(e != NULL);
    if (e) {
        size_t len = 0;
        const uint8_t* b = bnet_cache_entry_body(e, &len);
        CHECK_INT(len, sizeof(body) - 1);
        CHECK(b && memcmp(b, body, len) == 0);
        CHECK_INT(bnet_cache_entry_is_fresh(e, 1010), 1);
        bnet_cache_entry_release(e);
    }
    bnet_cache_free(c1); /* keeps disk files */

    /* A new cache instance scans the directory and reloads the entry. */
    bnet_cache_t* c2 = bnet_cache_new();
    CHECK_INT(bnet_cache_set_disk_dir(c2, kDir, 0), 0);
    bnet_cache_stats(c2, &mb, &me, &db, &de);
    CHECK_INT(de, 1);
    e = bnet_cache_lookup(c2, "https://example.com/disk.bin", 1020, 0);
    CHECK(e != NULL);
    if (e) {
        size_t len = 0;
        const uint8_t* b = bnet_cache_entry_body(e, &len);
        CHECK_INT(len, sizeof(body) - 1);
        CHECK(b && memcmp(b, body, len) == 0);
        CHECK_STR(bnet_cache_entry_meta(e)->etag, "\"etag-1\"");
        CHECK_INT(bnet_cache_entry_meta(e)->fresh_until, 1300);
        bnet_cache_entry_release(e);
    }

    /* Private responses stay in memory only. */
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "private, max-age=300", NULL, NULL, NULL,
                                            NULL, "text/plain", 1000), 1);
    CHECK_INT(bnet_cache_put(c2, "https://example.com/private", &m, body, sizeof(body) - 1), 0);
    bnet_cache_stats(c2, NULL, NULL, NULL, &de);
    CHECK_INT(de, 1); /* still only the public entry on disk */
    CHECK_INT(count_dir_entries(kDir), 1);
    bnet_cache_clear(c2);
    CHECK_INT(count_dir_entries(kDir), 0);
    bnet_cache_stats(c2, NULL, NULL, NULL, &de);
    CHECK_INT(de, 0);
    bnet_cache_free(c2);

    /* Disk capacity eviction (LRU). */
    bnet_cache_t* c3 = bnet_cache_new();
    CHECK_INT(bnet_cache_set_disk_dir(c3, kDir, 0), 0);
    bnet_cache_clear(c3);
    bnet_cache_set_disk_limit(c3, 1500);
    const uint8_t big[500];
    memset((void*)big, 'D', sizeof(big));
    const char* names[] = { "https://example.com/d1", "https://example.com/d2",
                            "https://example.com/d3" };
    for (int i = 0; i < 3; i++) {
        CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=300", NULL, NULL, NULL, NULL,
                                                "application/octet-stream", 2000 + i), 1);
        CHECK_INT(bnet_cache_put(c3, names[i], &m, big, sizeof(big)), 0);
    }
    bnet_cache_stats(c3, NULL, NULL, &db, &de);
    CHECK(db <= 1500);
    CHECK_INT(de, 2);
    CHECK(bnet_cache_lookup(c3, names[0], 2001, 2) == NULL);
    e = bnet_cache_lookup(c3, names[2], 2002, 0);
    CHECK(e != NULL);
    if (e) bnet_cache_entry_release(e);
    CHECK_INT(count_dir_entries(kDir), 2);
    bnet_cache_clear(c3);
    bnet_cache_free(c3);
}

static void test_304_refresh(void) {
    bnet_cache_t* cache = bnet_cache_new();
    CHECK_INT(bnet_cache_set_disk_dir(cache, kDir, 0), 0);
    bnet_cache_clear(cache);
    bnet_cache_meta_t m;
    const char* url = "https://example.com/app.css";
    const uint8_t body[] = "body{color:red}";
    CHECK_INT(bnet_cache_meta_from_response(&m, 200, "max-age=60", NULL, NULL, "\"v1\"",
                                            "Wed, 21 Oct 2015 07:28:00 GMT",
                                            "text/css", 1000), 1);
    CHECK_INT(bnet_cache_put(cache, url, &m, body, sizeof(body) - 1), 0);
    bnet_cache_entry_t* e = bnet_cache_lookup(cache, url, 1070, 2);
    CHECK(e != NULL);
    if (!e) { bnet_cache_free(cache); return; }
    bnet_cache_meta_t nm = *bnet_cache_entry_meta(e);
    CHECK_INT(bnet_cache_entry_is_fresh(e, 1070), 0);
    bnet_cache_meta_refresh(&nm, "max-age=120", NULL, NULL, NULL, NULL, 1070);
    CHECK_INT(nm.fresh_until, 1190);
    CHECK_STR(nm.etag, "\"v1\""); /* kept when 304 omits ETag */
    CHECK_STR(nm.last_modified, "Wed, 21 Oct 2015 07:28:00 GMT");
    CHECK_INT(bnet_cache_update(cache, url, &nm, 1070), 0);
    bnet_cache_entry_release(e);
    CHECK(bnet_cache_lookup(cache, url, 1100, 0) != NULL);
    e = bnet_cache_lookup(cache, "https://example.com/app.css", 1100, 0);
    CHECK(e != NULL);
    if (e) {
        size_t len = 0;
        const uint8_t* b = bnet_cache_entry_body(e, &len);
        CHECK_INT(len, sizeof(body) - 1);
        CHECK(b && memcmp(b, body, len) == 0);
        CHECK_INT(bnet_cache_entry_meta(e)->fresh_until, 1190);
        bnet_cache_entry_release(e);
    }
    /* Meta refresh with no new freshness headers keeps the, old lifetime and
     * supports replacing the validator. */
    bnet_cache_meta_refresh(&nm, NULL, NULL, NULL, "\"v2\"", NULL, 1100);
    CHECK_STR(nm.etag, "\"v2\"");
    CHECK_INT(nm.fresh_until, 1220);
    /* Refreshed metadata was rewritten to disk by bnet_cache_update. */
    bnet_cache_free(cache);
    bnet_cache_t* c2 = bnet_cache_new();
    CHECK_INT(bnet_cache_set_disk_dir(c2, kDir, 0), 0);
    e = bnet_cache_lookup(c2, url, 1100, 0);
    CHECK(e != NULL);
    if (e) {
        CHECK_INT(bnet_cache_entry_meta(e)->status, 200);
        CHECK_INT(bnet_cache_entry_meta(e)->fresh_until, 1190);
        bnet_cache_entry_release(e);
    }
    bnet_cache_clear(c2);
    bnet_cache_free(c2);
}

typedef struct {
    bnet_cache_t* cache;
    const char* url;
    int became_owner;
    int enter_rc;
} waiter_ctx_t;

static void* inflight_waiter(void* arg) {
    waiter_ctx_t* w = (waiter_ctx_t*)arg;
    bnet_cache_inflight_wait(w->cache, w->url, 5000);
    w->enter_rc = bnet_cache_inflight_enter(w->cache, w->url);
    if (w->enter_rc == 1) {
        w->became_owner = 1;
        bnet_cache_inflight_leave(w->cache, w->url);
    }
    return NULL;
}

static void test_inflight(void) {
    bnet_cache_t* cache = bnet_cache_new();
    const char* url = "https://example.com/inflight";
    CHECK_INT(bnet_cache_inflight_enter(cache, url), 1);
    CHECK_INT(bnet_cache_inflight_enter(cache, url), 2);
    CHECK_INT(bnet_cache_inflight_enter(cache, "https://example.com/other"), 1);
    bnet_cache_inflight_leave(cache, "https://example.com/other");
    waiter_ctx_t w;
    memset(&w, 0, sizeof(w));
    w.cache = cache;
    w.url = url;
    pthread_t th;
    CHECK_INT(pthread_create(&th, NULL, inflight_waiter, &w), 0);
    sleep_ms(80);
    CHECK_INT(w.became_owner, 0); /* still blocked behind the owner */
    bnet_cache_inflight_leave(cache, url);
    pthread_join(th, NULL);
    CHECK_INT(w.enter_rc, 1);
    CHECK_INT(w.became_owner, 1);
    /* Table is empty again: we can enter as owner. */
    CHECK_INT(bnet_cache_inflight_enter(cache, url), 1);
    bnet_cache_inflight_leave(cache, url);
    bnet_cache_free(cache);
}

int main(void) {
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    test_cache_control_and_meta();
    test_lookup_freshness();
    test_memory_lru();
    test_disk_cache();
    test_304_refresh();
    test_inflight();
    TEST_SUMMARY("cache");
}
