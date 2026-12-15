#ifndef _NET_SOCKET_INTERNAL_H
#define _NET_SOCKET_INTERNAL_H

#include "net_internal.h"

typedef enum {
    TCP_CLOSED = 0,
    TCP_SYN_SENT,
    TCP_ESTABLISHED,
    TCP_FIN_WAIT_1,
    TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT,
    TCP_LAST_ACK,
    TCP_TIME_WAIT
} tcp_state_t;

typedef struct {
    uint32_t seq;
    uint16_t len;
    uint8_t  used;
    uint8_t* data;
} tcp_ooo_seg_t;

typedef struct net_socket {
    int      used;
    int      type;
    uint32_t owner;
    int      user_closed;
    uint8_t  iface_id;
    uint32_t local_ip, remote_ip;
    uint16_t local_port, remote_port;
    int      error;

    /* TCP state */
    int      state;
    uint8_t* rx_buf;
    size_t   rx_cap, rx_head, rx_len;
    uint8_t* tx_buf;
    size_t   tx_cap, tx_head, tx_len;
    uint32_t iss, snd_una, snd_nxt, snd_wnd, rcv_nxt;
    uint32_t snd_wl1, snd_wl2;
    uint16_t peer_mss, our_mss;
    uint8_t  rcv_wscale, snd_wscale, wscale_ok;
    uint32_t cwnd, ssthresh, dupacks;
    uint32_t srtt, rttvar, rto;       /* milliseconds */
    uint64_t rtt_ts, rtt_seq;
    int      rtt_active;
    uint64_t rtx_at;
    int      rtx_count;
    uint8_t  rtx_flag;
    int      fin_pending, fin_sent, fin_acked;
    uint32_t fin_seq;
    int      peer_fin_pending;
    uint32_t peer_fin_seq;
    int      rx_eof;
    int      close_requested;
    uint64_t timewait_until;
    uint64_t last_ack_sent;
    tcp_ooo_seg_t ooo[TCP_OOO_MAX];
    int      ooo_count;
    uint64_t last_rx_ns;

    /* Phase A3 socket options / TCP tuning */
    uint8_t  tcp_nodelay;
    uint8_t  keepalive;
    uint8_t  reuseaddr;
    uint8_t  in_recovery;         /* NewReno fast recovery */
    uint8_t  keepalive_probes;
    uint32_t keepalive_idle_sec;
    uint32_t keepalive_intvl_sec;
    uint32_t connect_timeout_ms;
    uint64_t connect_started_ns;
    uint64_t connect_deadline_ns;
    uint64_t last_keepalive_ns;
    uint32_t recover_seq;         /* snd_nxt at the time loss was detected */
    uint32_t ss_thresh_saved;
} net_socket_t;

extern net_socket_t g_sockets[NET_SOCK_MAX];

/* tcp.c helpers operating on a socket while the network lock is held. */
void net_tcp_socket_init(net_socket_t* s);
void net_tcp_socket_release(net_socket_t* s);
int  net_tcp_connect_socket(net_socket_t* s);
int  net_tcp_write_socket(net_socket_t* s, const void* data, size_t len);
void net_tcp_output(net_socket_t* s);
void net_tcp_window_update(net_socket_t* s);
void net_tcp_shutdown_write(net_socket_t* s);
void net_tcp_close_socket(net_socket_t* s, int rst);
void net_tcp_tick_socket(net_socket_t* s, uint64_t now);
int  net_tcp_can_write(const net_socket_t* s);
int  net_tcp_can_read(const net_socket_t* s);

#endif
