#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_net.h"
#include "bnet_platform.h"
#include "test_util.h"

static const char* kDir = ".build-tmp/hosttest-work/storage_test";
static const char* kOrigin = "https://example.com";
static const char* kOrigin2 = "http://example.com:8080";

static int count_entries_cb(const char* name, void* user) {
    (void)name;
    (*(int*)user)++;
    return 0;
}

typedef struct {
    char first[128];
} name_ctx_t;

static int first_entry_cb(const char* name, void* user) {
    name_ctx_t* ctx = (name_ctx_t*)user;
    if (!ctx->first[0]) snprintf(ctx->first, sizeof(ctx->first), "%s", name);
    return 0;
}

static void test_origins(void) {
    char origin[128];
    CHECK_INT(bnet_storage_origin_from_url("https://Example.COM/path?x=1#f", origin,
                                          sizeof(origin)), 0);
    CHECK_STR(origin, "https://example.com");
    CHECK_INT(bnet_storage_origin_from_url("http://example.com:80/a", origin, sizeof(origin)), 0);
    CHECK_STR(origin, "http://example.com");
    CHECK_INT(bnet_storage_origin_from_url("http://example.com:8080/a", origin, sizeof(origin)), 0);
    CHECK_STR(origin, "http://example.com:8080");
    CHECK_INT(bnet_storage_origin_from_url("https://example.com:443/", origin, sizeof(origin)), 0);
    CHECK_STR(origin, "https://example.com");
    CHECK_INT(bnet_storage_origin_from_url("file:///etc/passwd", origin, sizeof(origin)),
              BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_origin_from_url("data:text/html,hi", origin, sizeof(origin)),
              BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_origin_from_url("about:blank", origin, sizeof(origin)),
              BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_origin_from_url("javascript:alert(1)", origin, sizeof(origin)),
              BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_origin_from_url("", origin, sizeof(origin)), BNET_ERR_INVALID);
}

static void test_local_basic(bnet_storage_t* s) {
    char* v = (char*)(uintptr_t)1;
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "missing", &v), 1);
    CHECK(v == NULL);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "k1", "v1"), 0);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "k1", &v), 0);
    CHECK_STR(v, "v1");
    free(v);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "k1", "v1b"), 0);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "k1", &v), 0);
    CHECK_STR(v, "v1b");
    free(v);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "k2", ""), 0);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "k2", &v), 0);
    CHECK_STR(v, "");
    free(v);
    size_t len = 0;
    CHECK_INT(bnet_storage_local_length(s, kOrigin, &len), 0);
    CHECK_INT(len, 2);
    char** keys = NULL;
    size_t n = 0;
    CHECK_INT(bnet_storage_local_keys(s, kOrigin, &keys, &n), 0);
    CHECK_INT(n, 2);
    int saw1 = 0, saw2 = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(keys[i], "k1") == 0) saw1 = 1;
        if (strcmp(keys[i], "k2") == 0) saw2 = 1;
    }
    CHECK(saw1 && saw2);
    bnet_storage_free_keys(keys, n);
    /* Per-origin isolation (port differs => different origin). */
    CHECK_INT(bnet_storage_local_get(s, kOrigin2, "k1", &v), 1);
    CHECK_INT(bnet_storage_local_set(s, kOrigin2, "other", "x"), 0);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "k2", "v2"), 0);
    CHECK_INT(bnet_storage_local_length(s, kOrigin2, &len), 0);
    CHECK_INT(len, 1);
    /* Remove / missing. */
    CHECK_INT(bnet_storage_local_remove(s, kOrigin, "k2"), 0);
    CHECK_INT(bnet_storage_local_remove(s, kOrigin, "k2"), 1);
    CHECK_INT(bnet_storage_local_length(s, kOrigin, &len), 0);
    CHECK_INT(len, 1);
    size_t used = 0;
    CHECK_INT(bnet_storage_local_used(s, kOrigin, &used), 0);
    CHECK_INT(used, strlen("k1") + strlen("v1b"));
    /* Clearing origin A must not touch origin B. */
    CHECK_INT(bnet_storage_local_clear(s, kOrigin), 0);
    CHECK_INT(bnet_storage_local_length(s, kOrigin, &len), 0);
    CHECK_INT(len, 0);
    CHECK_INT(bnet_storage_local_get(s, kOrigin2, "other", &v), 0);
    CHECK_STR(v, "x");
    free(v);
    /* Invalid origins are rejected. */
    CHECK_INT(bnet_storage_local_set(s, "file:///x", "a", "b"), BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_local_get(s, "file:///x", "a", &v), BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_local_remove(s, "file:///x", "a"), BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_local_clear(s, "file:///x"), BNET_ERR_INVALID);
    CHECK_INT(bnet_storage_local_set(s, "not a url", "a", "b"), BNET_ERR_INVALID);
    /* Keys accepts a full origin URL as well and canonicalises it. */
    CHECK_INT(bnet_storage_local_set(s, "https://example.com/some/path", "k3", "v3"), 0);
    CHECK_INT(bnet_storage_local_get(s, "https://example.com:443/", "k3", &v), 0);
    CHECK_STR(v, "v3");
    free(v);
    CHECK_INT(bnet_storage_local_clear(s, kOrigin), 0);
}

static void test_quota(bnet_storage_t* s) {
    const char* origin = "http://quota.test";
    size_t quota = BNET_STORAGE_QUOTA_BYTES;
    char* big = (char*)malloc(quota + 1);
    CHECK(big != NULL);
    if (!big) return;
    memset(big, 'a', quota);
    big[quota] = '\0';
    /* key "a" (1) + value (5 MiB - 1) == quota exactly => allowed. */
    CHECK_INT(bnet_storage_local_set(s, origin, "a", big + 1), 0);
    size_t used = 0;
    CHECK_INT(bnet_storage_local_used(s, origin, &used), 0);
    CHECK_INT(used, quota);
    /* Any additional byte exceeds the quota. */
    CHECK_INT(bnet_storage_local_set(s, origin, "b", "x"), BNET_ERR_QUOTA);
    CHECK_INT(bnet_storage_local_set(s, origin, "a", big), BNET_ERR_QUOTA);
    /* Shrinking frees room. */
    CHECK_INT(bnet_storage_local_set(s, origin, "a", "short"), 0);
    CHECK_INT(bnet_storage_local_set(s, origin, "b", "x"), 0);
    size_t len = 0;
    CHECK_INT(bnet_storage_local_length(s, origin, &len), 0);
    CHECK_INT(len, 2);
    CHECK_INT(bnet_storage_local_clear(s, origin), 0);
    free(big);
}

static void test_persistence(void) {
    (void)bnet_fs_mkdir_p(kDir);
    bnet_storage_t* s = bnet_storage_new(kDir);
    CHECK(s != NULL);
    bnet_storage_clear_all(s);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "persist", "value-1"), 0);
    CHECK_INT(bnet_storage_local_set(s, kOrigin, "k\ttab\nline%", "v\r\nline\ttab%20\xE4\xB8\xAD\xE6\x96\x87"), 0);
    CHECK_INT(bnet_storage_local_set(s, kOrigin2, "other", "x"), 0);
    CHECK_INT(bnet_storage_flush(s), 0);
    name_ctx_t nc;
    memset(&nc, 0, sizeof(nc));
    (void)bnet_fs_listdir(kDir, first_entry_cb, &nc);
    CHECK(nc.first[0] != '\0');
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", kDir, nc.first);
    void* raw = NULL;
    size_t raw_len = 0;
    CHECK_INT(bnet_fs_read(path, &raw, &raw_len, 1024 * 1024), 0);
    if (raw) {
        CHECK(raw_len > 30);
        CHECK(strncmp((const char*)raw, "# NekoBrowse localStorage v1", 28) == 0);
        free(raw);
    }
    /* No stale temp files. */
    int entries = 0;
    (void)bnet_fs_listdir(kDir, count_entries_cb, &entries);
    CHECK_INT(entries, 2); /* one .ls per origin */
    bnet_storage_free(s);

    /* Reopen and verify values and origin isolation survive. */
    s = bnet_storage_new(kDir);
    char* v = NULL;
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "persist", &v), 0);
    CHECK_STR(v, "value-1");
    free(v);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "k\ttab\nline%", &v), 0);
    CHECK_STR(v, "v\r\nline\ttab%20\xE4\xB8\xAD\xE6\x96\x87");
    free(v);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "other", &v), 1);
    CHECK_INT(bnet_storage_local_get(s, kOrigin2, "persist", &v), 1);
    CHECK_INT(bnet_storage_local_get(s, kOrigin2, "other", &v), 0);
    CHECK_STR(v, "x");
    free(v);
    /* Removal persists. */
    CHECK_INT(bnet_storage_local_remove(s, kOrigin, "persist"), 0);
    bnet_storage_free(s);
    s = bnet_storage_new(kDir);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "persist", &v), 1);
    CHECK_INT(bnet_storage_local_get(s, kOrigin, "k\ttab\nline%", &v), 0);
    free(v);
    /* clear origin persists. */
    CHECK_INT(bnet_storage_local_clear(s, kOrigin), 0);
    bnet_storage_free(s);
    s = bnet_storage_new(kDir);
    size_t len = 9;
    CHECK_INT(bnet_storage_local_length(s, kOrigin, &len), 0);
    CHECK_INT(len, 0);
    CHECK_INT(bnet_storage_local_length(s, kOrigin2, &len), 0);
    CHECK_INT(len, 1);
    bnet_storage_clear_all(s);
    entries = 0;
    (void)bnet_fs_listdir(kDir, count_entries_cb, &entries);
    CHECK_INT(entries, 0);
    bnet_storage_free(s);
}

static void test_session_storage(void) {
    bnet_session_storage_t* s1 = bnet_session_storage_new();
    bnet_session_storage_t* s2 = bnet_session_storage_new();
    CHECK(s1 && s2);
    char* v = NULL;
    CHECK_INT(bnet_session_storage_set(s1, kOrigin, "a", "1"), 0);
    CHECK_INT(bnet_session_storage_get(s1, kOrigin, "a", &v), 0);
    CHECK_STR(v, "1");
    free(v);
    /* Per-tab isolation and no leak into localStorage. */
    CHECK_INT(bnet_session_storage_get(s2, kOrigin, "a", &v), 1);
    (void)bnet_storage_local_clear(bnet_storage_global(), kOrigin);
    CHECK_INT(bnet_storage_local_get(bnet_storage_global(), kOrigin, "a", &v), 1);
    CHECK_INT(bnet_session_storage_set(s2, kOrigin, "a", "2"), 0);
    CHECK_INT(bnet_session_storage_get(s1, kOrigin, "a", &v), 0);
    CHECK_STR(v, "1");
    free(v);
    size_t len = 0;
    CHECK_INT(bnet_session_storage_length(s1, kOrigin, &len), 0);
    CHECK_INT(len, 1);
    char** keys = NULL;
    size_t n = 0;
    CHECK_INT(bnet_session_storage_keys(s1, kOrigin, &keys, &n), 0);
    CHECK_INT(n, 1);
    if (n == 1) CHECK_STR(keys[0], "a");
    bnet_storage_free_keys(keys, n);
    /* Per-origin isolation. */
    CHECK_INT(bnet_session_storage_set(s1, kOrigin2, "b", "2"), 0);
    CHECK_INT(bnet_session_storage_get(s1, kOrigin, "b", &v), 1);
    CHECK_INT(bnet_session_storage_remove(s1, kOrigin, "a"), 0);
    CHECK_INT(bnet_session_storage_remove(s1, kOrigin, "a"), 1);
    CHECK_INT(bnet_session_storage_clear(s1, kOrigin2), 0);
    CHECK_INT(bnet_session_storage_length(s1, kOrigin2, &len), 0);
    CHECK_INT(len, 0);
    CHECK_INT(bnet_session_storage_set(s1, "file:///x", "a", "b"), BNET_ERR_INVALID);
    /* Session data disappears with the tab object. */
    bnet_session_storage_free(s1);
    bnet_session_storage_free(s2);
}

static void test_global_and_idb(void) {
    CHECK(bnet_storage_global() != NULL);
    const char* origin = "http://global-storage-test.example";
    char* v = NULL;
    CHECK_INT(bnet_local_storage_set(origin, "g", "1"), 0);
    CHECK_INT(bnet_local_storage_get(origin, "g", &v), 0);
    CHECK_STR(v, "1");
    free(v);
    CHECK_INT(bnet_local_storage_set(origin, "g2", "2"), 0);
    size_t len = 0;
    CHECK_INT(bnet_local_storage_length(origin, &len), 0);
    CHECK_INT(len, 2);
    CHECK_INT(bnet_local_storage_remove(origin, "g"), 0);
    char** keys = NULL;
    size_t n = 0;
    CHECK_INT(bnet_local_storage_keys(origin, &keys, &n), 0);
    CHECK_INT(n, 1);
    bnet_storage_free_keys(keys, n);
    CHECK_INT(bnet_local_storage_clear(origin), 0);
    CHECK_INT(bnet_local_storage_length(origin, &len), 0);
    CHECK_INT(len, 0);

    CHECK_INT(bnet_storage_indexeddb_available(), BNET_HAS_FAKE_INDEXEDDB);
    bnet_storage_set_indexeddb_available(1);
    CHECK_INT(bnet_storage_indexeddb_available(), 1);
    bnet_storage_set_indexeddb_available(0);
    CHECK_INT(bnet_storage_indexeddb_available(), 0);
}

int main(void) {
    setenv("BNET_HOST_SYSTEM_ROOT", ".build-tmp/hosttest-work/sysroot", 1);
    test_origins();
    (void)bnet_fs_mkdir_p(kDir);
    bnet_storage_t* s = bnet_storage_new(kDir);
    CHECK(s != NULL);
    bnet_storage_clear_all(s);
    test_local_basic(s);
    test_quota(s);
    bnet_storage_free(s);
    test_persistence();
    test_session_storage();
    test_global_and_idb();
    TEST_SUMMARY("storage");
}
