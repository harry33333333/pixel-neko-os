/* Independent Ring 0 network worker thread. The compositor no longer polls
 * the NICs; protocol state machines and socket timers run here. */
#include "net_internal.h"
#include "process.h"
#include "scheduler.h"
#include "cpu.h"
#include "log.h"
#include "string.h"
#include "sntp.h"
#include "wifi.h"

static volatile int g_worker_started = 0;
static volatile uint64_t g_worker_steps = 0;

void net_worker_step(void) {
    uint64_t now = cpu_monotonic_ns();
    uint64_t flags = spin_lock_irqsave(&g_net_lock);
    int count = net_iface_count();
    for (int i = 0; i < count; ++i) {
        netif_t* nif = net_find_iface_by_id(i);
        if (!nif) continue;
        if (nif->poll) nif->poll(nif);
        if (nif->link_up) nif->flags |= NEKO_NET_IFACE_RUNNING | NEKO_NET_IFACE_UP;
        else nif->flags &= ~NEKO_NET_IFACE_RUNNING;
    }
    net_socket_tick(now);
    net_dhcp_tick_all(now);
    net_dns_tick_all(now);
    sntp_tick(now);
    wifi_connectivity_tick_all(now);
    net_refresh_default_locked();
    spin_unlock_irqrestore(&g_net_lock, flags);
    /* TCP DNS fallback uses the socket API, which acquires g_net_lock itself. */
    net_dns_tcp_poll();
    net_legacy_tick_all(cpu_monotonic_ns());
    g_worker_steps++;
}

void net_poll(void) {
    net_worker_step();
}

static void net_worker_entry(int argc, char** argv, void* api) {
    (void)argc; (void)argv; (void)api;
    int burst = 0;
    for (;;) {
        uint32_t gen_before = g_net_generation;
        net_worker_step();
        if (g_net_generation != gen_before && burst < 8) {
            burst++;
            scheduler_yield_kernel();
            continue;
        }
        burst = 0;
        uint64_t wake = cpu_monotonic_ns() + 1ULL * NET_MS;
        scheduler_block_current_ns(wake);
    }
}

void net_worker_start(void) {
    if (g_worker_started) return;
    process_t* proc = process_create_r0_empty("net-worker", NULL);
    if (!proc) {
        log_printf("[NET ] failed to allocate network worker process\n");
        return;
    }
    proc->is_system_daemon = true;
    process_register(proc);
    thread_t* th = process_create_r0_thread(proc, (uint64_t)(uintptr_t)net_worker_entry,
                                            0, NULL, 0, 32);
    if (!th) {
        log_printf("[NET ] failed to create network worker thread\n");
        return;
    }
    g_worker_started = 1;
    log_printf("[NET ] Network worker thread started (PID=%u)\n", proc->pid);
}
