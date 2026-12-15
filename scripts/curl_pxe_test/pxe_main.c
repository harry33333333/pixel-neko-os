/*
 * PXE link smoke test for the libcurl transport (build/run tooling only; not
 * part of browser.pxe).  It simply pulls in the transport, the shared engine
 * (system CA/proxy paths), libcurl and the TLS/HTTP2/decoder backends so the
 * linker proves every required symbol exists in the PXE Ring 3 POSIX runtime.
 */
#include <stddef.h>
#include <stdint.h>

#include <curl/curl.h>
#include <pxe/sys.h>

#include "transport_curl.h"
#include <mbedtls/platform_time.h>

/* Provided for the spike link check; the real browser uses MBEDTLS_PLATFORM_MS_TIME_ALT
 * with mbedtls_ms_time() from net/tls.c. */
mbedtls_ms_time_t mbedtls_ms_time(void) {
    return (mbedtls_ms_time_t)(pxe_get_time_ns() / 1000000ULL);
}

int main(void) {
    const bnet_transport_ops_t *ops = bcurl_transport_ops();
    const char *v = curl_version();
    bcurl_engine_t *e;
    (void)v;
    if (!ops || !ops->fetch) pxe_exit(2);
    e = bcurl_engine_new_system();
    if (!e) pxe_exit(3);
    bcurl_engine_free(e);
    pxe_exit(0);
    return 0;
}

