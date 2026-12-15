#ifndef _PXE_SYS_SOCKET_H
#define _PXE_SYS_SOCKET_H

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _SOCKLEN_T_DECLARED
#define _SOCKLEN_T_DECLARED
typedef uint32_t socklen_t;
#endif
#ifndef _SA_FAMILY_T_DECLARED
#define _SA_FAMILY_T_DECLARED
typedef uint16_t sa_family_t;
#endif

#define AF_UNSPEC 0
#define AF_INET   2
#define AF_INET6  10
#define PF_UNSPEC AF_UNSPEC
#define PF_INET   AF_INET
#define PF_INET6  AF_INET6
#define AF_MAX    16

#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
#define SOCK_NONBLOCK  0x0800
#define SOCK_CLOEXEC   0x80000

/* Levels */
#define SOL_SOCKET 1

/* SOL_SOCKET options (Linux numbering so portable code needs no translation) */
#define SO_DEBUG       1
#define SO_REUSEADDR   2
#define SO_TYPE        3
#define SO_ERROR       4
#define SO_DONTROUTE   5
#define SO_BROADCAST   6
#define SO_SNDBUF      7
#define SO_RCVBUF      8
#define SO_KEEPALIVE   9
#define SO_OOBINLINE   10
#define SO_LINGER      13
#define SO_REUSEPORT   15
#define SO_RCVTIMEO    20
#define SO_SNDTIMEO    21
#define SO_ACCEPTCONN  30
#define SO_PROTOCOL    38
#define SO_DOMAIN      39

/* TCP level option */
#define TCP_NODELAY 1

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

/* Message flags */
#define MSG_OOB       0x0001
#define MSG_PEEK      0x0002
#define MSG_DONTROUTE 0x0004
#define MSG_DONTWAIT  0x0040
#define MSG_NOSIGNAL  0x4000

struct sockaddr {
    sa_family_t sa_family;
    char        sa_data[14];
};

struct sockaddr_storage {
    sa_family_t ss_family;
    char        __ss_pad[126];
};

int     socket(int domain, int type, int protocol);
int     socketpair(int domain, int type, int protocol, int sv[2]);
int     connect(int sockfd, const struct sockaddr* addr, socklen_t addrlen);
int     bind(int sockfd, const struct sockaddr* addr, socklen_t addrlen);
int     listen(int sockfd, int backlog);
int     accept(int sockfd, struct sockaddr* addr, socklen_t* addrlen);
int     shutdown(int sockfd, int how);

ssize_t send(int sockfd, const void* buf, size_t len, int flags);
ssize_t recv(int sockfd, void* buf, size_t len, int flags);
ssize_t sendto(int sockfd, const void* buf, size_t len, int flags,
               const struct sockaddr* dest_addr, socklen_t addrlen);
ssize_t recvfrom(int sockfd, void* buf, size_t len, int flags,
                 struct sockaddr* src_addr, socklen_t* addrlen);

int     getsockopt(int sockfd, int level, int optname, void* optval,
                   socklen_t* optlen);
int     setsockopt(int sockfd, int level, int optname, const void* optval,
                   socklen_t optlen);
int     getsockname(int sockfd, struct sockaddr* addr, socklen_t* addrlen);
int     getpeername(int sockfd, struct sockaddr* addr, socklen_t* addrlen);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_SYS_SOCKET_H */
