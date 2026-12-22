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

/* Phase A2: anonymous private virtual memory (Ring 3). Args: hint, length, prot[, flags] */
#define NEKO_SYSCALL_VM_MAP         93
#define NEKO_SYSCALL_VM_UNMAP       94
#define NEKO_SYSCALL_VM_PROTECT     95

/* Phase A3: multi-fd poll, eventfd-like waker, socket options */
#define NEKO_SYSCALL_SOCK_POLL_MULTI 96
#define NEKO_SYSCALL_SOCK_WAKER     97

/* Phase A4: corrected UTC time, timezone, SNTP status; NTP settings live in net.ini */
#define NEKO_SYSCALL_TIME           98

/* Phase A2: physical memory / system pressure queries */
#define NEKO_SYSCALL_SYS_QUERY      99

/* Phase A3: per-socket options (SO_RCVBUF, TCP_NODELAY, keepalive, ...) */
#define NEKO_SYSCALL_SOCK_OPT       100

/* Phase A1: set the current thread's FS/TLS base */
#define NEKO_SYSCALL_SET_FS_BASE    101

/* Phase 1 (Aero/TrueType): map shared read-only system TTF pool into Ring 3 */
#define NEKO_SYSCALL_FONT_GET_SHM   102

/* Phase 4: unified theme session / PIXE.pse v3 theme control */
#define NEKO_SYSCALL_THEME_CTL      103
#define SYS_THEME_CTL               NEKO_SYSCALL_THEME_CTL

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
/* Phase A3/A4 additions (use the appended neko_net_ctrl_t fields below) */
#define NEKO_NET_CTRL_RESOLVE_ALL    20
#define NEKO_NET_CTRL_NTP_GET        21
#define NEKO_NET_CTRL_NTP_SET        22

#define NEKO_NET_RESOLVE_MAX         8
#define NEKO_NTP_SERVER_MAX          192

/* ===== Phase A2: virtual memory ABI ===== */
#define NEKO_VM_PROT_NONE            0u
#define NEKO_VM_PROT_READ            1u
#define NEKO_VM_PROT_WRITE           2u
#define NEKO_VM_PROT_EXEC            4u

/* User VA reserved for VM_MAP allocations. Kept clear of the sbrk heap
 * (heap_base + up to 4 GiB), shared surfaces (0x6000...) and stacks. */
#define NEKO_VM_ARENA_BASE           0x0000001000000000ULL
#define NEKO_VM_ARENA_END            0x0000400000000000ULL
#define NEKO_VM_HEAP_MAX_DEFAULT     (1024ULL * 1024ULL * 1024ULL)
#define NEKO_VM_HEAP_MAX_LIMIT       (4ULL * 1024ULL * 1024ULL * 1024ULL)

/* ===== Phase A3: sockets ===== */
#define NEKO_NET_SOCK_MAX            256
#define NEKO_NET_SOCK_QUOTA          128
#define NEKO_SOCK_POLL_MAX           256
#define NEKO_WAKER_MAX               16
#define NEKO_WAKER_HANDLE_BASE       0x400
#define NEKO_WAKER_FLAG_NONBLOCK     1u

/* Socket option ids (shared by NEKO_SYSCALL_SOCK_OPT and SDK wrappers). */
#define NEKO_SO_RCVBUF               0x1001
#define NEKO_SO_TCP_NODELAY          0x1002
#define NEKO_SO_KEEPALIVE            0x1003
#define NEKO_SO_KEEPALIVE_IDLE       0x1004
#define NEKO_SO_CONNECT_TIMEOUT      0x1005
#define NEKO_SO_REUSEADDR            0x1006
#define NEKO_SO_ERROR                0x1007
#define NEKO_SO_STATE                0x1008
#define NEKO_SO_KEEPALIVE_INTVL      0x1009
#define NEKO_SO_RCVBUF_MIN           4096u
#define NEKO_SO_RCVBUF_MAX           (256u * 1024u)
#define NEKO_SO_KEEPALIVE_IDLE_DEF   60u
#define NEKO_SO_KEEPALIVE_INTVL_DEF  10u
#define NEKO_SO_CONNECT_TIMEOUT_DEF  15000u

/* Socket states returned by NEKO_SO_STATE (keep in sync with tcp_state_t). */
#define NEKO_TCP_CLOSED              0
#define NEKO_TCP_SYN_SENT            1
#define NEKO_TCP_ESTABLISHED         2
#define NEKO_TCP_FIN_WAIT_1          3
#define NEKO_TCP_FIN_WAIT_2          4
#define NEKO_TCP_CLOSE_WAIT          5
#define NEKO_TCP_LAST_ACK            6
#define NEKO_TCP_TIME_WAIT           7

/* ===== Phase A4: time ===== */
#define NEKO_TIME_GET_UNIX_MS        0  /* -> int64 UTC milliseconds */
#define NEKO_TIME_GET_TZ_OFFSET      1  /* -> int32 minutes east of UTC */
#define NEKO_TIME_SET_TZ_OFFSET      2  /* rsi = minutes (requires SYS_SETTINGS) */
#define NEKO_TIME_GET_TZ_NAME        3  /* rsi = buf, rdx = cap -> length */
#define NEKO_TIME_SET_TZ_NAME        4  /* rsi = name (requires SYS_SETTINGS) */
#define NEKO_TIME_GET_STATUS         5  /* rsi = neko_time_status_t* */
#define NEKO_TIME_SET_UNIX_MS        6  /* rsi = UTC ms (requires SYS_SETTINGS) */
#define NEKO_TIME_DEFAULT_TZ_OFFSET  480
#define NEKO_TIME_TZ_NAME_MAX        32

typedef struct {
    uint32_t size;                 /* sizeof(neko_time_status_t) */
    uint32_t synced;               /* 1 after a successful SNTP sync */
    int64_t  last_sync_unix_ms;    /* 0 = never */
    int64_t  last_offset_ms;       /* delta applied at last sync */
    int64_t  utc_now_ms;
    int32_t  tz_offset_min;
    char     tz_name[NEKO_TIME_TZ_NAME_MAX];
    int32_t  sntp_enabled;
    int32_t  sntp_interval_sec;
    uint32_t sync_count;
    uint32_t fail_count;
    uint32_t next_sync_in_sec;
    int32_t  reserved;
    char     server[128];          /* server currently/last used */
} neko_time_status_t;

/* ===== Phase A2: system queries ===== */
#define NEKO_SYS_QUERY_MEMINFO       1

typedef struct {
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    uint64_t process_used_bytes;   /* current process mapped pages */
    uint32_t page_size;
    uint32_t reserved;
} neko_meminfo_t;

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

/* NEKO_NET_CTRL_WIFI_STATUS result bitmask (v26A453e).
 * L2_CONNECTED is set after the 4-way handshake / open association.
 * IPV4_READY is set once DHCP/static IPv4 is configured on the wlan netif.
 * ONLINE is set only after an ICMP echo probe succeeds.  The UI must only
 * show "connected" when ONLINE is set.
 * CONNECTING is set while a scan/auth/assoc/handshake is in progress.
 * For WIFI_STATUS, mode carries the last error as a signed value. */
#define NEKO_WIFI_STATE_L2_CONNECTED 0x00000001u
#define NEKO_WIFI_STATE_IPV4_READY   0x00000002u
#define NEKO_WIFI_STATE_ONLINE       0x00000004u
#define NEKO_WIFI_STATE_CONNECTING   0x00000008u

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
    /* ---- Phase A3/A4 appended fields (kernel accepts legacy shorter size) ---- */
    char     host[256];                  /* RESOLVE_ALL hostname input */
    uint32_t resolve_count;              /* RESOLVE_ALL: # A records (0 = pending if rc==-EAGAIN) */
    uint32_t resolve_ttl;                /* RESOLVE_ALL: minimum TTL seconds */
    uint32_t resolve_ip[NEKO_NET_RESOLVE_MAX];
    uint32_t ntp_enabled;                /* NTP_GET/SET */
    uint32_t ntp_synced;                 /* NTP_GET */
    uint32_t ntp_last_sync;              /* NTP_GET: unix seconds of last sync */
    uint32_t ntp_interval_sec;           /* NTP_GET/SET: refresh interval (default 21600) */
    char     ntp_servers[NEKO_NTP_SERVER_MAX]; /* NTP_GET/SET: comma-separated hosts */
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
#define NEKO_EMFILE                24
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
#define NEKO_CLIPBOARD_MAX         (64u * 1024u) /* including NUL terminator */
#define NEKO_SHM_BASE              0x0000600000000000ULL
#define NEKO_SHM_STRIDE            0x0000000004000000ULL /* 64 MB stride per mapped surface */
#define NEKO_CJK_FONT_R3_VA        0x00006F0000000000ULL /* Shared read-only CJK bitmap font */
#define NEKO_CJK_FONT_MAX_BYTES    (2U * 1024U * 1024U)
#define NEKO_TTF_FONT_R3_VA        0x00006F1000000000ULL /* Shared read-only TrueType font pool */
#define NEKO_TTF_FONT_MAX_BYTES    (8U * 1024U * 1024U)

#define NEKO_TTF_SHM_MAGIC         0x54544653u /* "TTFS" */
#define NEKO_TTF_SHM_VERSION       1u
#define NEKO_TTF_MAX_FACES         4u

#define NEKO_TTF_FACE_SANS_REG     0u
#define NEKO_TTF_FACE_SANS_BOLD    1u
#define NEKO_TTF_FACE_MONO_REG     2u
#define NEKO_TTF_FACE_CJK_REG      3u

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint32_t flags;
    uint32_t reserved;
} neko_ttf_face_entry_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t total_size;
    uint32_t face_count;
    neko_ttf_face_entry_t faces[NEKO_TTF_MAX_FACES];
} neko_ttf_shm_header_t;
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
