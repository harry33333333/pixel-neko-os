# Phase A2–A6 kernel / SDK ABI (Neko Browse v3 preparation)

This document records the syscall, struct and file-format additions made for
Phase A2 (memory), A3 (network), A4 (time) and A6 (window/input) so browser,
runtime and control-panel work can target a stable interface.

Headers: `include/neko_abi.h` (kernel + user shared), mirrored user-side types
and wrappers in `sdk/include/pxe/{sys,mem,thread,format,abi}.h` and
`sdk/libpxe/runtime_r3.c`.  Layout parity is checked by
`scripts/test_kernel_abi.c`.

## New syscalls (93–101)

| # | Name | Arguments (rdi, rsi, rdx, r10) | Returns |
| :-- | :-- | :-- | :-- |
| 93 | `NEKO_SYSCALL_VM_MAP` | hint, length, prot, flags (must be 0) | mapped VA or negative errno |
| 94 | `NEKO_SYSCALL_VM_UNMAP` | addr (page aligned), length | 0 or negative errno |
| 95 | `NEKO_SYSCALL_VM_PROTECT` | addr, length, prot | 0 or negative errno |
| 96 | `NEKO_SYSCALL_SOCK_POLL_MULTI` | `neko_pollfd_t*`, nfds (≤256), timeout_ms | #ready, 0 (none/timeout slice), negative errno |
| 97 | `NEKO_SYSCALL_SOCK_WAKER` | op (0 create, 1 write, 2 read, 3 close), handle/value, value/out ptr | handle, 0, or negative errno |
| 98 | `NEKO_SYSCALL_TIME` | op, arg, arg | value or 0 / negative errno |
| 99 | `NEKO_SYSCALL_SYS_QUERY` | query id (1 = MEMINFO), out ptr, size | 0 or negative errno |
| 100 | `NEKO_SYSCALL_SOCK_OPT` | fd, opt, value, flags (bit0 = set) | option value / 0 / negative errno |
| 101 | `NEKO_SYSCALL_SET_FS_BASE` | base (or 0 with rsi=1 to query) | 0 / current FS base / negative errno |

`VM_MAP` is anonymous private memory in `[0x1000000000, 0x400000000000)`
(`NEKO_VM_ARENA_BASE..END`).  Pages are lazily allocated and zero-filled on
first user access (#PF handler) or when the kernel prefaults a user range.
`prot` is `NEKO_VM_PROT_{READ=1,WRITE=2,EXEC=4}`; `NEKO_VM_PROT_NONE` is only
valid for `VM_PROTECT`.  Pages return to the PMM on unmap and process exit.
User wrappers: `pxe_vm_map_ex`, `pxe_vm_map`, `pxe_vm_unmap`, `pxe_vm_protect`.

`SOCK_POLL_MULTI` is a blocking wrapper in the SDK
(`pxe_sock_poll_multi(fds, nfds, timeout_ms)`, `pxe_sock_poll_multi_until`).
The raw syscall returns 0 after one ≤5 ms wait slice when nothing is ready;
the wrapper re-polls until its absolute deadline.  Socket fds (1..256) and
waker handles (≥`NEKO_WAKER_HANDLE_BASE` = 0x400) are accepted; unknown fds
produce `NEKO_POLLNVAL`.

Waker (eventfd-like, counter + pollable `POLLIN`): 16 global slots, owner
checked, reclaimed on process exit.  Wrappers: `pxe_sock_waker_open`,
`pxe_sock_waker_write`, `pxe_sock_waker_read`, `pxe_sock_waker_close`.

### Socket options (`NEKO_SYSCALL_SOCK_OPT`)

| Option | ID | Notes |
| :-- | :-- | :-- |
| `SO_RCVBUF` | 0x1001 | 4 KiB..256 KiB (default 128 KiB); resizes the RX ring and window |
| `SO_TCP_NODELAY` | 0x1002 | stored; the sender never delays small writes |
| `SO_KEEPALIVE` | 0x1003 | idle established connections send probes |
| `SO_KEEPALIVE_IDLE` | 0x1004 | seconds (5..7200, default 60) |
| `SO_CONNECT_TIMEOUT` | 0x1005 | ms (500..120000, default 15000) |
| `SO_REUSEADDR` | 0x1006 | default 1; TIME_WAIT ports are reusable |
| `SO_ERROR` | 0x1007 | get: 0 or negative errno (connection error) |
| `SO_STATE` | 0x1008 | get: `NEKO_TCP_*` (0..7) |
| `SO_KEEPALIVE_INTVL` | 0x1009 | seconds between probes (1..600, default 10) |

Wrappers: `pxe_sock_setopt`, `pxe_sock_getopt`, `pxe_sock_get_error`.
Sockets: 256 global, 128 per process (`NEKO_EMFILE` when the quota is hit),
reclaimed automatically when the process is reaped.

### Time (`NEKO_SYSCALL_TIME`)

| Op | Name | Result |
| :-- | :-- | :-- |
| 0 | `NEKO_TIME_GET_UNIX_MS` | int64 UTC milliseconds (SNTP-corrected) |
| 1 | `NEKO_TIME_GET_TZ_OFFSET` | minutes east of UTC |
| 2 | `NEKO_TIME_SET_TZ_OFFSET` | requires `PXE_FLAG_SYS_SETTINGS` |
| 3 | `NEKO_TIME_GET_TZ_NAME` | rsi = buf, rdx = cap → length |
| 4 | `NEKO_TIME_SET_TZ_NAME` | rsi = name, requires settings flag |
| 5 | `NEKO_TIME_GET_STATUS` | rsi = `neko_time_status_t*` |
| 6 | `NEKO_TIME_SET_UNIX_MS` | rsi = UTC ms, requires settings flag |

Wrappers: `pxe_get_unix_time_ms`, `pxe_time_get_tz_offset_min`,
`pxe_time_set_tz_offset_min`, `pxe_time_set_timezone`,
`pxe_time_get_timezone`, `pxe_time_get_status`, `pxe_time_timezone_lookup`,
`pxe_time_set_unix_ms`.

**Important:** `pxe_get_rtc_time()` / syscall 22 now return the SNTP-corrected
**local** wall clock (UTC + timezone offset; default Asia/Shanghai, UTC+8).
TLS certificate validation and Cookie `Expires`/`Max-Age` must use
`pxe_get_unix_time_ms()` (UTC), not `pxe_get_rtc_time()`.

**CMOS RTC is local time (v26A452f):** the BIOS RTC stores **local wall
time**, not UTC.  At boot `time_init_local()` seeds the UTC base as
`RTC fields − timezone offset`, so with the default UTC+8 the desktop clock
shows exactly the BIOS time (before v26A452f the RTC was treated as UTC and
the +8 offset was added on display, showing the BIOS time 8 hours ahead).
After a successful `pxe_time_set_timezone` / `pxe_time_set_tz_offset_min`,
`pxe_time_set_unix_ms` or an SNTP correction the kernel calls
`pxe_kern_sync_rtc_from_local()` and writes the new
`local = UTC + offset` fields back to the CMOS RTC (24-hour mode, BCD or
binary as configured), so the BIOS time stays aligned across reboots.

Timezone is persisted in `system\PIXEL.pse` (v2, appends `tz_offset_min`,
`tz_valid`, `tz_name[24]` before the CRC; v1 records remain readable and load
the default Asia/Shanghai).  Kernel SNTP: `kernel/time/sntp.c`; RTC time logic:
`kernel/time/time.c`.  It is started from `net_boot_start()` and driven by the
network worker.  NTP servers/interval live in `system\net.ini`:

```ini
[ntp]
enabled=1
servers=ntp.aliyun.com,ntp.tencent.com,cn.pool.ntp.org
interval_sec=21600
```

Control-panel API (later UI work): `PXE_NET_CTRL_NTP_GET` (21) fills
`ntp_enabled`, `ntp_synced`, `ntp_last_sync`, `ntp_interval_sec`,
`ntp_servers[192]`; `PXE_NET_CTRL_NTP_SET` (22) accepts the same fields and
updates the in-memory SNTP config (call `PXE_NET_CTRL_SAVE_CONFIG` to write
net.ini); timezone via the `pxe_time_*` calls above (and `pxe_settings_save`
via `PXE_CFG_SAVE_SETTINGS` for PIXEL.pse).

### Memory pressure (`NEKO_SYSCALL_SYS_QUERY`, id 1)

`neko_meminfo_t` (40 bytes): `total_bytes`, `free_bytes`, `used_bytes`,
`process_used_bytes`, `page_size`, `reserved`.  Wrapper
`pxe_sys_query_meminfo(pxe_meminfo_t*)`.

## `.pxi` heap_max

`pxe_header_t` remains 128 bytes.  The last 8 bytes of the former
`reserved[28]` are now `uint64_t heap_max_size` at offset **0x78** (packed,
little-endian).  Zero (all legacy images) means the default **1 GiB**; the
kernel caps the value at **4 GiB** and computes `heap_limit = heap_base +
heap_max`.  `sdk/tools/mkpxe.py` accepts `heap_max = 4G` (K/M/G suffixes) and
rejects values outside 1 MiB..4 GiB.

## Network control additions (`neko_net_ctrl_t`)

`neko_net_ctrl_t`/`pxe_net_ctrl_t` grew from 680 to 1184 bytes.  All new
fields are appended after `.info`; the kernel accepts the legacy 680-byte
request size and copies/returns only the supplied size, so old binaries keep
working.  New commands:

* `NEKO_NET_CTRL_RESOLVE_ALL` (20): input `host[256]`; output
  `resolve_ip[8]`, `resolve_count`, `resolve_ttl`.  Returns 0 when resolved
  (cache/literal), `-NEKO_EAGAIN` while a shared async lookup is pending, and
  `-NEKO_ENOENT` for negative/NXDOMAIN.  Wrapper
  `pxe_net_resolve_all(host, ips, max_ips, timeout_ms)` blocks up to the
  timeout and follows CNAME chains.  DNS cache: 256 names × up to 8 A records,
  30 s negative cache, 32 concurrent queries.  IPv4 only.
* `NEKO_NET_CTRL_NTP_GET` (21) / `NEKO_NET_CTRL_NTP_SET` (22): see above.

Legacy syscalls 80–92 are unchanged; `SOCK_POLL` still accepts up to 32 fds.

## Clipboard and partial present (A6)

`NEKO_CLIPBOARD_MAX` is 64 KiB including the NUL terminator (was 4 KiB).
`pxe_win_present_rect` already existed in the SDK and the WM implements true
partial present (dirty-rect merge, clipping, direct scanout, occlusion
fallback); the WM now clips the requested rectangle with 64-bit arithmetic.
Note: `pxe_win_swap_buffer` marks a full-window dirty rect, so apps that want
partial present should draw into the single (default) buffer and call
`pxe_win_present_rect`.
