#ifndef BROWSER_NET_CORS_H
#define BROWSER_NET_CORS_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True for CORS-safelisted methods GET/HEAD/POST (case-insensitive). */
int bnet_cors_method_is_simple(const char* method);
/* application/x-www-form-urlencoded, multipart/form-data, text/plain (with
 * optional parameters) are simple Content-Types. */
int bnet_cors_content_type_is_simple(const char* content_type);
/* CORS-safelisted request header (name, value). */
int bnet_cors_header_is_safelisted(const char* name, const char* value);
/* True when a fetch/XHR request needs a preflight: non-simple method, a
 * non-safelisted header in header_names (comma separated), or non-simple
 * Content-Type. header_names NULL/"" is allowed. */
int bnet_cors_request_needs_preflight(const char* method, const char* header_names,
                                      const char* content_type);

/* Checks an actual response. acao = Access-Control-Allow-Origin,
 * acac = Access-Control-Allow-Credentials. Returns 0 allowed or BNET_ERR_CORS. */
int bnet_cors_check_actual(const char* request_origin, int credentials,
                           const char* acao, const char* acac);
/* Checks a preflight response: ACAO/ACAC plus ACAM (methods) and ACAH (header
 * names). requested_headers is a comma separated list. Returns 0 or
 * BNET_ERR_CORS. */
int bnet_cors_check_preflight(const char* request_origin, int credentials,
                              const char* method, const char* requested_headers,
                              const char* acao, const char* acac,
                              const char* acam, const char* acah);
/* Builds the extra preflight request headers
 * ("Origin: ...\r\nAccess-Control-Request-Method: ...\r\n" +
 *  optional Access-Control-Request-Headers) into out. Returns length or <0. */
int bnet_cors_build_preflight_headers(const char* request_origin,
                                      const char* method,
                                      const char* requested_headers,
                                      char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
