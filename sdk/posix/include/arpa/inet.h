#ifndef _PXE_ARPA_INET_H
#define _PXE_ARPA_INET_H

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* All address conversions below use network byte order (big endian). */
int       inet_pton(int af, const char* __restrict src, void* __restrict dst);
const char* inet_ntop(int af, const void* __restrict src, char* __restrict dst,
                      socklen_t size);
in_addr_t inet_addr(const char* cp);
in_addr_t inet_network(const char* cp);
int       inet_aton(const char* cp, struct in_addr* inp);
char*     inet_ntoa(struct in_addr in);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_ARPA_INET_H */
