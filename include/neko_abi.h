#ifndef _NEKO_ABI_H
#define _NEKO_ABI_H

#include <stdint.h>

/*
 * Shared kernel/user ABI. Keep this header freestanding and do not add
 * kernel-only types here because userland/init.elf and libpxe_r3 include it.
 */

/* Legacy P3 Core Syscalls (0..11) */
#define NEKO_SYSCALL_EXIT          0
#define NEKO_SYSCALL_WRITE         1
#define NEKO_SYSCALL_GETPID        2
#define NEKO_SYSCALL_YIELD         3
#define NEKO_SYSCALL_SLEEP         4
#define NEKO_SYSCALL_GETTICKS      5
#define NEKO_SYSCALL_IPC_SEND      6
#define NEKO_SYSCALL_IPC_RECV      7
#define NEKO_SYSCALL_SHM_ATTACH    8
#define NEKO_SYSCALL_WAITPID       9
#define NEKO_SYSCALL_NMI_TEST      10
#define NEKO_SYSCALL_NMI_COUNT     11

/* PXE Standard Runtime Syscalls (20+) */
#define NEKO_SYSCALL_SBRK          20
#define NEKO_SYSCALL_SPAWN         21
#define NEKO_SYSCALL_GET_RTC       22
#define NEKO_SYSCALL_GET_SYSINFO   23
#define NEKO_SYSCALL_SYS_CONFIG    24
#define NEKO_SYSCALL_GET_DISP_CAPS 25

/* PXE GUI & Compositor Syscalls (29..39) */
#define NEKO_SYSCALL_WIN_SWAP_BUF  29
#define NEKO_SYSCALL_WIN_CREATE    30
#define NEKO_SYSCALL_WIN_DESTROY   31
#define NEKO_SYSCALL_WIN_SET_TITLE 32
#define NEKO_SYSCALL_WIN_SET_MENU  33
#define NEKO_SYSCALL_WIN_PRESENT   34
#define NEKO_SYSCALL_WIN_POLL_EV   35
#define NEKO_SYSCALL_CLIPBOARD     36
#define NEKO_SYSCALL_NOTIFY_BANNER 37
#define NEKO_SYSCALL_BEEP          38
#define NEKO_SYSCALL_WIN_GET_SURF  39

/* PXE VFS Syscalls (40..54) */
#define NEKO_SYSCALL_FS_OPEN       40
#define NEKO_SYSCALL_FS_READ       41
#define NEKO_SYSCALL_FS_SEEK       42
#define NEKO_SYSCALL_FS_CLOSE      43
#define NEKO_SYSCALL_FS_STAT       44
#define NEKO_SYSCALL_FS_READ_FILE  45
#define NEKO_SYSCALL_FS_WRITE_FILE 46
#define NEKO_SYSCALL_FS_LISTDIR    47
#define NEKO_SYSCALL_FS_MKDIR      48
#define NEKO_SYSCALL_FS_UNLINK     49
#define NEKO_SYSCALL_FS_RENAME     50
#define NEKO_SYSCALL_FS_GET_DRIVES 51
#define NEKO_SYSCALL_FS_EJECT      52
#define NEKO_SYSCALL_FS_CREATE     53
#define NEKO_SYSCALL_FS_WRITE      54

/* PXE Audio Syscall (60) */
#define NEKO_SYSCALL_AUDIO_CMD     60

/* High-Precision Time Syscalls (65..66) */
#define NEKO_SYSCALL_GET_TIME_NS   65
#define NEKO_SYSCALL_SLEEP_US      66

/* Ring 3 Multithreading & Futex Syscalls (70..74) */
#define NEKO_SYSCALL_THREAD_CREATE 70
#define NEKO_SYSCALL_THREAD_EXIT   71
#define NEKO_SYSCALL_THREAD_JOIN   72
#define NEKO_SYSCALL_FUTEX_WAIT    73
#define NEKO_SYSCALL_FUTEX_WAKE    74

/* Asynchronous IPv4 diagnostics and bounded TCP exchange (Ring 3). */
#define NEKO_SYSCALL_NET_BEGIN      80
#define NEKO_SYSCALL_NET_STATUS     81
#define NEKO_SYSCALL_NET_READ       82
#define NEKO_SYSCALL_NET_CLOSE      83

/* Full-duplex socket ABI (Phase 2) */
#define NEKO_SYSCALL_SOCK_OPEN      84
#define NEKO_SYSCALL_SOCK_CONNECT   85
#define NEKO_SYSCALL_SOCK_SEND      86
#define NEKO_SYSCALL_SOCK_RECV      87
#define NEKO_SYSCALL_SOCK_CLOSE     88
#define NEKO_SYSCALL_GETRANDOM      89
#define NEKO_SYSCALL_SOCK_POLL      90
#define NEKO_SYSCALL_NET_CTRL       91
#define NEKO_SYSCALL_SOCK_SHUTDOWN  92

/* Window state ABI (Phase 1) */
#define NEKO_SYSCALL_WIN_SET_STATE  28

#define NEKO_AF_INET                2
#define NEKO_SOCK_STREAM            1
#define NEKO_SOCK_DGRAM             2
#define NEKO_SOCK_TYPE_MASK         0xFu

#define NEKO_POLLIN                 0x0001
#define NEKO_POLLOUT                0x0004
#define NEKO_POLLERR                0x0008
#define NEKO_POLLHUP                0x0010
#define NEKO_POLLNVAL               0x0020

typedef struct {
    int32_t  fd;
    int16_t  events;
    int16_t  revents;
} neko_pollfd_t;

#define NEKO_SHUT_RD                0
#define NEKO_SHUT_WR                1
#define NEKO_SHUT_RDWR              2

#define NEKO_NET_CTRL_GET_IFACE      1
#define NEKO_NET_CTRL_GET_COUNT      2
#define NEKO_NET_CTRL_SET_PREFERRED  3
#define NEKO_NET_CTRL_SET_IPV4       4
#define NEKO_NET_CTRL_DHCP_RENEW     5
#define NEKO_NET_CTRL_GET_PROXY      6
#define NEKO_NET_CTRL_SET_PROXY      7
#define NEKO_NET_CTRL_SAVE_CONFIG    8
#define NEKO_NET_CTRL_RELOAD_CONFIG  9
#define NEKO_NET_CTRL_WIFI_ENABLE    10
#define NEKO_NET_CTRL_WIFI_SCAN      11
#define NEKO_NET_CTRL_WIFI_SCAN_GET  12
#define NEKO_NET_CTRL_WIFI_CONNECT   13
#define NEKO_NET_CTRL_WIFI_DISCONNECT 14
#define NEKO_NET_CTRL_WIFI_STATUS    15
#define NEKO_NET_CTRL_WIFI_FORGET    16
#define NEKO_NET_CTRL_PING           17
#define NEKO_NET_CTRL_WIFI_KNOWN     18
#define NEKO_NET_CTRL_WIFI_SET_PRIORITY 19

#define NEKO_NET_IFACE_TYPE_ETHERNET 1
#define NEKO_NET_IFACE_TYPE_WIFI     2

#define NEKO_NET_IFACE_UP            0x01
#define NEKO_NET_IFACE_RUNNING       0x02
#define NEKO_NET_IFACE_DHCP          0x04
#define NEKO_NET_IFACE_DEFAULT       0x08

#define NEKO_NET_PROXY_NONE          0
#define NEKO_NET_PROXY_HTTP          1
#define NEKO_NET_PROXY_SOCKS5        2

#define NEKO_WIFI_SEC_OPEN           0
#define NEKO_WIFI_SEC_WPA2_PSK       1
#define NEKO_WIFI_SEC_WPA2_SHA256    2
#define NEKO_WIFI_SEC_WPA3_SAE       3

typedef struct {
    uint32_t iface_id;
    uint32_t type;
    uint32_t flags;
    uint32_t mode;          /* 0 = DHCP, 1 = static IPv4 */
    uint8_t  mac[6];
    uint8_t  pad[2];
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    int32_t  link_up;
    int32_t  rssi;
    uint32_t channel;
    uint32_t security;
    char     name[16];
    char     driver[16];
    char     ssid[33];
    char     ssid_hex[65];
} neko_net_iface_t;

typedef struct {
    uint32_t cmd;
    uint32_t index;
    uint32_t count;
    uint32_t result;
    uint32_t preferred_iface;
    uint32_t wifi_enabled;
    uint32_t proxy_type;
    uint32_t proxy_port;
    uint32_t auto_connect;
    uint32_t priority;
    uint32_t remember;
    int32_t  rssi;
    uint32_t channel;
    uint32_t security;
    uint32_t mode;
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns1;
    uint32_t dns2;
    uint32_t wpa2_sha256;
    char     iface[16];
    char     ssid[33];
    char     password[65];
    char     proxy_host[64];
    char     proxy_user[32];
    char     proxy_pass[32];
    char     proxy_bypass[128];
    neko_net_iface_t info;
} neko_net_ctrl_t;
#define NEKO_NET_PING               1
#define NEKO_NET_DHCP               2
#define NEKO_NET_RESOLVE            3
#define NEKO_NET_TCP_PROBE          4
#define NEKO_NET_TCP_EXCHANGE       5
#define NEKO_NET_REQUEST_MAX        1024
#define NEKO_NET_REPLY_MAX          65536
#define NEKO_NET_READ_MAX           1024

typedef struct {
    uint32_t operation;
    uint32_t ip;          /* IPv4 as 0xAABBCCDD for AA.BB.CC.DD. */
    uint32_t port;
    uint32_t timeout_ms;
    uint32_t length;
    char data[NEKO_NET_REQUEST_MAX];
} neko_net_request_t;

#define NEKO_EPERM                 1
#define NEKO_ENOENT                2
#define NEKO_ESRCH                 3
#define NEKO_ECHILD                10
#define NEKO_EAGAIN                11
#define NEKO_ENOMEM                12
#define NEKO_EFAULT                14
#define NEKO_EINVAL                22
#define NEKO_ENOSPC                28
#define NEKO_EPIPE                 32
#define NEKO_EAFNOSUPPORT          97
#define NEKO_ENETUNREACH           101
#define NEKO_ECONNRESET            104
#define NEKO_ENOTCONN              107
#define NEKO_ETIMEDOUT             110
#define NEKO_ECONNREFUSED          111
#define NEKO_EINPROGRESS           115

#define NEKO_USER_LIMIT            0x0000800000000000ULL
#define NEKO_SHM_BASE              0x0000600000000000ULL
#define NEKO_SHM_STRIDE            0x0000000004000000ULL /* 64 MB stride per mapped surface */
#define NEKO_CJK_FONT_R3_VA        0x00006F0000000000ULL /* Shared read-only CJK bitmap font */
#define NEKO_CJK_FONT_MAX_BYTES    (2U * 1024U * 1024U)
#define NEKO_TEST_QUEUE_ID         1ULL
#define NEKO_TEST_RESPONSE_QUEUE_ID 2ULL
#define NEKO_TEST_SHM_ID           1ULL
#define NEKO_TEST_PING             0x4e454b4f50494e47ULL
#define NEKO_TEST_PONG             0x4e454b4f504f4e47ULL

typedef struct {
    uint64_t type;
    uint64_t sender_pid;
    uint64_t arg0;
    uint64_t arg1;
    char text[32];
} neko_message_t;

#endif /* _NEKO_ABI_H */
