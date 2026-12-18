/* Neko Browse v3 per-tab renderer thread.
 *
 * The shell adapter (apps/browser/shell/browser_v3.c) implements
 * bshell_backend_ops_t with these functions and provides the platform hooks
 * below (network fetch + font/system file access + sleep). Each tab owns one
 * pthread running a neko_renderer; UI input arrives through the tab's
 * in_q (binput_t) and renderer messages leave through out_q (bmsg_t),
 * following the contract in ui/shell_ipc.h.
 */
#ifndef NEKO_TAB_THREAD_H
#define NEKO_TAB_THREAD_H

#include <stddef.h>
#include <stdint.h>

#include "../ui/shell_ipc.h"
#include "../ui/browser_shell.h"
#include "renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Platform hooks. load_resource is called synchronously on the tab thread
 * for the main document (type NEKO_RES_DOCUMENT) and all subresources;
 * the implementation may block on the network thread, but must be safe to
 * call from several tab threads at once. read_file is used for fonts.ini
 * and font files (paths relative to the system drive, e.g.
 * "system/fonts/fonts.ini"). sleep_ms may be NULL (host fallback used). */
typedef struct neko_tab_platform {
    void *user;
    int (*load_resource)(void *user, uint32_t tab_id, int type, const char *url, const char *referrer,
                         neko_resource_response *out);
    int (*read_file)(void *user, const char *path, const uint8_t **data, size_t *len, void **cookie,
                     void (**release)(void *));
    void (*sleep_ms)(void *user, int ms);
    uint64_t (*now_ms)(void *user);
    void (*log)(void *user, const char *line);
    /* ---- optional hooks used by the JS bridge (may be NULL) ---- */
    /* Full HTTP request for fetch()/XHR: method, request headers, body,
     * credentials mode ("omit"/"same-origin"/"include"). When NULL, GET/HEAD
     * fall back to load_resource and other methods fail. */
    int (*http_request)(void *user, uint32_t tab_id, const char *method, const char *url,
                        const char *const *header_names, const char *const *header_values, size_t header_count,
                        const char *body, size_t body_len, const char *credentials, neko_resource_response *out);
    /* Persistent localStorage (area 0) / sessionStorage (area 1) hooks
     * (net/storage.c). storage_get returns value length or -1 when missing;
     * storage_set with value == NULL removes the key. When NULL the JS
     * runtime keeps an in-memory store for the realm. */
    int (*storage_get)(void *user, uint32_t tab_id, int area, const char *origin, const char *key, char *out, size_t cap);
    int (*storage_set)(void *user, uint32_t tab_id, int area, const char *origin, const char *key,
                       const char *value, size_t value_len);
    int (*storage_keys)(void *user, uint32_t tab_id, int area, const char *origin,
                        void (*cb)(void *cb_user, const char *key, size_t key_len), void *cb_user);
    /* crypto.getRandomValues/randomUUID; when NULL the JS runtime uses its
     * deterministic fallback (host tests only). */
    int (*random_bytes)(void *user, void *out, size_t len);
    /* JS dialogs. When NULL: alert goes to BMSG_CONSOLE, confirm returns 0,
     * prompt returns the default text. */
    void (*alert)(void *user, uint32_t tab_id, const char *message);
    int  (*confirm)(void *user, uint32_t tab_id, const char *message);
    char *(*prompt)(void *user, uint32_t tab_id, const char *message, const char *def); /* malloc'ed */
    /* Synchronous text for an http(s) cookie header pair (document.cookie read
     * and write). cookie_set stores a Set-Cookie style string. Optional. */
    char *(*cookie_get)(void *user, uint32_t tab_id, const char *url); /* malloc'ed */
    int   (*cookie_set)(void *user, uint32_t tab_id, const char *url, const char *cookie_line, size_t len);
    /* Optional allocator trim hook called after navigation, script burst
     * completion, or tab discard to return freed physical pages to the OS. */
    void  (*trim_memory)(void *user);
} neko_tab_platform;

/* Install the process-wide platform hooks before creating tabs. The struct is
 * copied; strings/context must remain valid for the process lifetime. */
void neko_tab_thread_set_platform(const neko_tab_platform *platform);

/* bshell_backend_ops_t compatible entry points. tab_create returns an opaque
 * handle (never NULL on allocation failure is reported by returning NULL). */
void *neko_tab_thread_create(const bshell_tab_config_t *cfg);
void  neko_tab_thread_destroy(void *handle);
void  neko_tab_thread_navigate(void *handle, const char *url);
void  neko_tab_thread_reload(void *handle, int bypass_cache);
void  neko_tab_thread_stop(void *handle);
void  neko_tab_thread_discard(void *handle);
void  neko_tab_thread_view_source(void *handle, const char *url);
void  neko_tab_thread_shutdown(void *backend);

#ifdef __cplusplus
}
#endif

#endif /* NEKO_TAB_THREAD_H */
