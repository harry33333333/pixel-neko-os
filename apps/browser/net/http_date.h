#ifndef BROWSER_NET_HTTP_DATE_H
#define BROWSER_NET_HTTP_DATE_H

#include "browser_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Parses an HTTP-date (RFC 1123 / RFC 850 / asctime forms). Returns 1 and
 * writes seconds since the Unix epoch (UTC) on success, 0 on failure. */
int bnet_http_date_parse(const char* text, int64_t* out_epoch);
/* Formats an epoch as an RFC 1123 date ("Sun, 06 Nov 1994 08:49:37 GMT"). */
int bnet_http_date_format(int64_t epoch, char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
