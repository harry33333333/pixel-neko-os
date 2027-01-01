#include "syscall.h"
#include "scheduler.h"
#include "process.h"
#include "percpu.h"
#include "ipc.h"
#include "apic.h"
#include "cpu.h"
#include "gdt.h"
#include "log.h"
#include "string.h"
#include "neko_abi.h"
#include "pxe.h"
#include "net.h"
#include "wm.h"
#include "speaker.h"
#include "heap.h"
#include "audio.h"
#include "fpu.h"
#include "vfs.h"
#include "smp.h"
#include "random.h"
#include "vm.h"
#include "pmm.h"
#include "neko_time.h"
#include "sntp.h"
#include "font.h"
#include "vmm.h"
#include <stddef.h>

extern int pxe_kern_theme_ctl(process_t* proc, uint32_t op,
                              const pxe_theme_desc_t* desc,
                              const char* theme_path);
extern int pxe_kern_theme_get_current(pxe_theme_desc_t* out_desc,
                                      char* out_path, uint32_t out_path_cap);

static void syscall_pump_audio(thread_t* thread) {
    if (!audio_is_playing()) return;
    if (thread) {
        fpu_save(thread->fpu_state);
    }
    audio_poll();
    if (thread) {
        fpu_restore(thread->fpu_state);
    }
}

static bool syscall_settings_allowed(process_t* process) {
    if (!process) return false;
    return process->exec_ring != 3 ||
           (process->pxe_flags & PXE_FLAG_SYS_SETTINGS) != 0;
}

static void syscall_configure_msrs(void) {
    uint64_t efer = rdmsr(MSR_IA32_EFER);
    efer |= EFER_SCE | EFER_NXE;
    wrmsr(MSR_IA32_EFER, efer);

    /*
     * STAR[47:32] = kernel CS (0x08); STAR[63:48] = user base (0x10).
     * SYSRET applies RPL 3, loading CS=0x23 and SS=0x1b.
     */
    uint64_t star = ((uint64_t)0x10 << 48) | ((uint64_t)GDT_KERNEL_CODE_SEL << 32);
    wrmsr(MSR_IA32_STAR, star);
    wrmsr(MSR_IA32_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_IA32_FMASK, (1ULL << 9) | (1ULL << 10)); // IF=0, DF=0
}

void syscall_init(void) {
    per_cpu_init_bsp();
    syscall_configure_msrs();

    log_printf("[SYSCALL] SYSCALL/SYSRET active: LSTAR=%p FMASK=0x600\n",
               (void*)syscall_entry);
    log_printf("[SYSCALL] Per-CPU GS_BASE @ %p (max %u CPUs), paranoid NMI uses IST2.\n",
               (void*)&g_per_cpus[0], (unsigned)SMP_MAX_CPUS);
}

void syscall_init_ap(void) {
    syscall_configure_msrs();
}

uint64_t syscall_get_count(void) {
    uint64_t total = 0;
    uint32_t n = smp_get_cpu_count();
    for (uint32_t i = 0; i < n && i < SMP_MAX_CPUS; i++) {
        total += g_per_cpus[i].syscall_count;
    }
    return total;
}

uint64_t nmi_get_count(void) {
    uint64_t total = 0;
    uint32_t n = smp_get_cpu_count();
    for (uint32_t i = 0; i < n && i < SMP_MAX_CPUS; i++) {
        total += g_per_cpus[i].nmi_count;
    }
    return total;
}

void syscall_mark_reschedule(void) {
    per_cpu_request_reschedule();
}

bool syscall_reschedule_requested(void) {
    return per_cpu_reschedule_requested();
}

trap_frame_t* syscall_reschedule(trap_frame_t* frame) {
    return scheduler_reschedule_from_syscall(frame);
}

trap_frame_t* syscall_bad_return(trap_frame_t* frame) {
    log_printf("[SYSCALL] Rejected invalid return frame (RIP=0x%016llx RSP=0x%016llx RFLAGS=0x%08llx CS=0x%02llx SS=0x%02llx); terminating PID %u.\n",
               (unsigned long long)(frame ? frame->rip : 0),
               (unsigned long long)(frame ? frame->rsp : 0),
               (unsigned long long)(frame ? frame->rflags : 0),
               (unsigned long long)(frame ? frame->cs : 0),
               (unsigned long long)(frame ? frame->ss : 0),
               process_current_pid());
    process_exit_current(-1);
    return scheduler_reschedule_from_syscall(frame);
}

static int64_t syscall_write(trap_frame_t* frame) {
    char kbuf[192];
    uint64_t user_ptr = frame->rsi;
    size_t length = (size_t)frame->rdx;
    if (length == 0) return 0;
    if (length >= sizeof(kbuf)) {
        length = sizeof(kbuf) - 1;
    }
    if (!process_current() ||
        !process_copy_from_user(process_current(), kbuf,
                                user_ptr, length)) {
        return -NEKO_EFAULT;
    }

    kbuf[length] = '\0';
    log_printf("[RING3:%u] %s\n", process_current_pid(), kbuf);
    return (int64_t)length;
}

static int64_t syscall_waitpid(trap_frame_t* frame) {
    process_t* parent = process_current();
    if (!parent) return -NEKO_ECHILD;

    uint32_t pid = (uint32_t)frame->rdi;
    process_t* child = process_find_by_pid(pid);
    if (!child || child->parent != parent) return -NEKO_ECHILD;
    if (child->state != PROCESS_ZOMBIE) return -NEKO_EAGAIN;

    uint64_t status_dst = frame->rsi;
    if (status_dst && !process_copy_to_user(parent, status_dst,
                                            &child->exit_status,
                                            sizeof(child->exit_status))) {
        return -NEKO_EFAULT;
    }
    child->waited = true;
    return pid;
}

static bool copy_user_string(process_t* proc, uint64_t user_ptr, char* dst, size_t cap) {
    if (!proc || !user_ptr || !dst || cap == 0) return false;
    for (size_t i = 0; i < cap; i++) {
        char ch = 0;
        if (!process_copy_from_user(proc, &ch, user_ptr + i, 1)) {
            dst[0] = '\0';
            return false;
        }
        dst[i] = ch;
        if (ch == '\0') return true;
    }
    dst[cap - 1] = '\0';
    return true;
}

static int64_t syscall_spawn(process_t* process, trap_frame_t* frame) {
    char kpath[128];
    if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
        return -NEKO_EFAULT;
    }

    int argc = (int)(int64_t)frame->rsi;
    if (argc < 0) argc = 0;
    if (argc > 16) argc = 16;

    const char* kargv[16];
    char* karg_buf = NULL;
    uint64_t user_argv[16];

    if (argc > 0 && frame->rdx != 0) {
        if (!process_copy_from_user(process, user_argv, frame->rdx,
                                    (size_t)argc * sizeof(uint64_t))) {
            return -NEKO_EFAULT;
        }
        karg_buf = (char*)kmalloc((size_t)argc * 128U);
        if (!karg_buf) return -NEKO_ENOMEM;
        for (int i = 0; i < argc; i++) {
            char* slot = karg_buf + (size_t)i * 128U;
            if (!user_argv[i]) {
                slot[0] = '\0';
            } else if (!copy_user_string(process, user_argv[i], slot, 128U)) {
                kfree(karg_buf);
                return -NEKO_EFAULT;
            }
            kargv[i] = slot;
        }
    } else {
        argc = 0;
    }

    int64_t rc = pxe_spawn_file(kpath, argc, argc > 0 ? kargv : NULL, process, false);
    if (karg_buf) kfree(karg_buf);
    return rc;
}

static int64_t syscall_fs_read(process_t* process, trap_frame_t* frame) {
    int fd = (int)frame->rdi;
    uint64_t user_dst = frame->rsi;
    size_t count = (size_t)frame->rdx;
    if (count == 0) return 0;
    if (count > 8U * 1024U * 1024U) count = 8U * 1024U * 1024U;
    if (!user_dst || !process_user_range_ok(process, user_dst, count, true)) {
        return -NEKO_EFAULT;
    }

    size_t chunk_cap = (count > 262144U) ? 262144U : count;
    uint8_t* kbuf = (uint8_t*)kmalloc(chunk_cap);
    if (!kbuf && chunk_cap > 32768U) {
        chunk_cap = 32768U;
        kbuf = (uint8_t*)kmalloc(chunk_cap);
    }
    if (!kbuf) return -NEKO_ENOMEM;

    thread_t* thread = scheduler_current_thread();
    size_t total = 0;
    while (total < count) {
        size_t want = count - total;
        if (want > chunk_cap) want = chunk_cap;
        int n = pxe_kern_fs_read(process, fd, kbuf, want);
        if (n < 0) {
            kfree(kbuf);
            return total > 0 ? (int64_t)total : n;
        }
        if (n == 0) break;
        if (!process_copy_to_user(process, user_dst + total, kbuf, (size_t)n)) {
            kfree(kbuf);
            return -NEKO_EFAULT;
        }
        total += (size_t)n;
        if ((size_t)n < want) break;
        if (total < count) {
            syscall_pump_audio(thread);
        }
    }

    kfree(kbuf);
    return (int64_t)total;
}

static int64_t syscall_fs_write(process_t* process, trap_frame_t* frame) {
    int fd = (int)frame->rdi;
    uint64_t user_src = frame->rsi;
    size_t count = (size_t)frame->rdx;
    if (count == 0) return 0;
    if (count > 8U * 1024U * 1024U) count = 8U * 1024U * 1024U;
    if (!user_src || !process_user_range_ok(process, user_src, count, false)) {
        return -NEKO_EFAULT;
    }

    size_t chunk_cap = (count > 65536U) ? 65536U : count;
    uint8_t* kbuf = (uint8_t*)kmalloc(chunk_cap);
    if (!kbuf) return -NEKO_ENOMEM;

    size_t total = 0;
    while (total < count) {
        size_t want = count - total;
        if (want > chunk_cap) want = chunk_cap;
        if (!process_copy_from_user(process, kbuf, user_src + total, want)) {
            kfree(kbuf);
            return total > 0 ? (int64_t)total : -NEKO_EFAULT;
        }
        int n = pxe_kern_fs_write(process, fd, kbuf, want);
        if (n < 0) {
            kfree(kbuf);
            return total > 0 ? (int64_t)total : n;
        }
        if (n == 0) break;
        total += (size_t)n;
        if ((size_t)n < want) break;
    }

    kfree(kbuf);
    return (int64_t)total;
}

static int64_t syscall_audio_cmd(process_t* process, trap_frame_t* frame) {
    int cmd = (int)frame->rdi;
    int arg = (int)frame->rsi;
    uint64_t user_path = frame->rdx;
    uint64_t user_io = frame->r10;

    if (cmd == PXE_AUD_GET_STATUS) {
        if (!user_io) return -NEKO_EINVAL;
        pxe_audio_status_t st;
        int rc = pxe_kern_audio_cmd(PXE_AUD_GET_STATUS, 0, NULL, &st);
        if (rc < 0) return rc;
        if (!process_copy_to_user(process, user_io, &st, sizeof(st))) {
            return -NEKO_EFAULT;
        }
        return rc;
    }

    if (cmd == PXE_AUD_FEED_PCM || cmd == PXE_AUD_CH_WRITE) {
        if (!user_io) return -NEKO_EINVAL;
        pxe_pcm_chunk_t uc;
        if (!process_copy_from_user(process, &uc, user_io, sizeof(uc))) {
            return -NEKO_EFAULT;
        }
        if (!uc.samples || uc.sample_count == 0 ||
            uc.src_channels < 1 || uc.src_channels > 8 ||
            (uc.src_bits != 8 && uc.src_bits != 16 && uc.src_bits != 32)) {
            return -NEKO_EINVAL;
        }
        uint64_t bytes = (uint64_t)uc.sample_count * (uint64_t)uc.src_channels *
                         (uint64_t)(uc.src_bits / 8);
        if (bytes == 0 || bytes > 262144ULL) return -NEKO_EINVAL;

        void* ksamples = kmalloc((size_t)bytes);
        if (!ksamples) return -NEKO_ENOMEM;
        if (!process_copy_from_user(process, ksamples, (uint64_t)(uintptr_t)uc.samples,
                                    (size_t)bytes)) {
            kfree(ksamples);
            return -NEKO_EFAULT;
        }
        pxe_pcm_chunk_t kc = uc;
        kc.samples = ksamples;
        int rc = pxe_kern_audio_cmd(cmd, arg, NULL, &kc);
        kfree(ksamples);
        return rc;
    }

    if (cmd == PXE_AUD_GET_TIMING || cmd == PXE_AUD_CH_GET_TIMING) {
        if (!user_io) return -NEKO_EINVAL;
        pxe_audio_timing_t tm;
        int rc = pxe_kern_audio_cmd(cmd, arg, NULL, &tm);
        if (rc < 0) return rc;
        if (!process_copy_to_user(process, user_io, &tm, sizeof(tm))) {
            return -NEKO_EFAULT;
        }
        return rc;
    }

    if (cmd == PXE_AUD_STREAM_OPEN || cmd == PXE_AUD_CH_OPEN) {
        if (!user_io) return -NEKO_EINVAL;
        pxe_audio_stream_cfg_t cfg;
        if (!process_copy_from_user(process, &cfg, user_io, sizeof(cfg))) {
            return -NEKO_EFAULT;
        }
        return pxe_kern_audio_cmd(cmd, arg, NULL, &cfg);
    }

    if (cmd == PXE_AUD_PLAY_FILE) {
        char kpath[128];
        if (!copy_user_string(process, user_path, kpath, sizeof(kpath))) {
            return -NEKO_EFAULT;
        }
        return pxe_kern_audio_cmd(PXE_AUD_PLAY_FILE, arg, kpath, NULL);
    }

    return pxe_kern_audio_cmd(cmd, arg, NULL, NULL);
}

int64_t syscall_dispatcher(trap_frame_t* frame) {
    if (!frame) return -NEKO_EINVAL;

    process_t* process = process_current();
    thread_t* thread = scheduler_current_thread();
    if (!process || !thread || process->terminating ||
        process->state == PROCESS_ZOMBIE || thread->state == THREAD_ZOMBIE) {
        per_cpu_request_reschedule();
        return -NEKO_EPERM;
    }
    thread->resume_frame = frame;

    int64_t result = 0;
    bool preserve_frame_rax = false;
    switch (frame->rax) {
        case NEKO_SYSCALL_EXIT:
            process_exit_current((int)frame->rdi);
            result = 0;
            break;

        case NEKO_SYSCALL_WRITE:
            result = syscall_write(frame);
            break;

        case NEKO_SYSCALL_GETPID:
            result = process->pid;
            break;

        case NEKO_SYSCALL_YIELD:
            scheduler_mark_current_ready();
            syscall_mark_reschedule();
            result = 0;
            break;

        case NEKO_SYSCALL_SLEEP: {
            uint64_t ticks = frame->rdi;
            if (ticks == 0) {
                result = 0;
                break;
            }
            // Resume at the instruction after SYSCALL; user wrappers execute
            // their own RET immediately after the syscall instruction.
            scheduler_block_current(scheduler_get_ticks() + ticks);
            result = 0;
            break;
        }

        case NEKO_SYSCALL_GETTICKS:
            result = (int64_t)scheduler_get_ticks();
            break;

        case NEKO_SYSCALL_IPC_SEND: {
            neko_message_t message;
            if (!process_copy_from_user(process, &message, frame->rsi,
                                        sizeof(message))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = ipc_send(frame->rdi, &message, process->pid);
            break;
        }

        case NEKO_SYSCALL_IPC_RECV: {
            frame->rax = 0;
            result = ipc_recv_block(process, thread, frame->rdi, frame->rsi);
            if (result == 0) {
                preserve_frame_rax = true;
                result = (int64_t)frame->rax;
            }
            break;
        }

        case NEKO_SYSCALL_SHM_ATTACH:
            result = ipc_shm_attach(process, frame->rdi);
            break;

        case NEKO_SYSCALL_WAITPID:
            result = syscall_waitpid(frame);
            break;

        case NEKO_SYSCALL_NET_BEGIN: {
            neko_net_request_t request;
            if (!process_copy_from_user(process, &request, frame->rdi, sizeof(request))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = net_begin(process->pid, &request);
            break;
        }

        case NEKO_SYSCALL_NET_STATUS: {
            uint32_t value;
            result = net_status(process->pid, (uint32_t)frame->rdi, &value);
            if (result >= 0 && !process_copy_to_user(process, frame->rsi, &value, sizeof(value)))
                result = -NEKO_EFAULT;
            break;
        }

        case NEKO_SYSCALL_NET_READ: {
            uint8_t data[NEKO_NET_READ_MAX];
            if (!frame->r10 || frame->r10 > sizeof(data) || frame->rsi > NEKO_NET_REPLY_MAX) {
                result = -NEKO_EINVAL;
                break;
            }
            result = net_read(process->pid, (uint32_t)frame->rdi, frame->rsi, data, frame->r10);
            if (result > 0 && !process_copy_to_user(process, frame->rdx, data, (size_t)result))
                result = -NEKO_EFAULT;
            break;
        }

        case NEKO_SYSCALL_NET_CLOSE:
            result = net_close(process->pid, (uint32_t)frame->rdi);
            break;

        case NEKO_SYSCALL_WIN_SET_STATE:
            result = wm_pxe_win_set_state(process ? process->pid : 0,
                                          (int)frame->rdi, (int)frame->rsi);
            break;

        case NEKO_SYSCALL_SOCK_OPEN: {
            if (frame->rdi != NEKO_AF_INET) {
                result = -NEKO_EAFNOSUPPORT;
                break;
            }
            result = net_socket_open(process->pid, (int)frame->rsi);
            break;
        }

        case NEKO_SYSCALL_SOCK_CONNECT:
            result = net_socket_connect(process->pid, (int)frame->rdi,
                                        (uint32_t)frame->rsi, (uint16_t)frame->rdx);
            break;

        case NEKO_SYSCALL_SOCK_SEND: {
            uint64_t fd = frame->rdi, src = frame->rsi, len = frame->rdx;
            if (len > 65536u) len = 65536u;
            if (!len) { result = 0; break; }
            if (!src) { result = -NEKO_EFAULT; break; }
            uint8_t* buf = (uint8_t*)kmalloc((size_t)len);
            if (!buf) { result = -NEKO_ENOMEM; break; }
            if (!process_copy_from_user(process, buf, src, (size_t)len)) {
                kfree(buf);
                result = -NEKO_EFAULT;
                break;
            }
            result = net_socket_send(process->pid, (int)fd, buf, (size_t)len);
            kfree(buf);
            break;
        }

        case NEKO_SYSCALL_SOCK_RECV: {
            uint64_t fd = frame->rdi, dst = frame->rsi, len = frame->rdx;
            if (len > 65536u) len = 65536u;
            if (!len) { result = 0; break; }
            if (!dst) { result = -NEKO_EFAULT; break; }
            uint8_t* buf = (uint8_t*)kmalloc((size_t)len);
            if (!buf) { result = -NEKO_ENOMEM; break; }
            int n = net_socket_recv(process->pid, (int)fd, buf, (size_t)len);
            if (n > 0 && !process_copy_to_user(process, dst, buf, (size_t)n)) n = -NEKO_EFAULT;
            kfree(buf);
            result = n;
            break;
        }

        case NEKO_SYSCALL_SOCK_CLOSE:
            result = net_socket_close(process->pid, (int)frame->rdi);
            break;

        case NEKO_SYSCALL_SOCK_SHUTDOWN:
            result = net_socket_shutdown(process->pid, (int)frame->rdi, (int)frame->rsi);
            break;

        case NEKO_SYSCALL_SOCK_POLL: {
            uint64_t user_fds = frame->rdi;
            int nfds = (int)frame->rsi;
            uint64_t timeout_ms = frame->rdx;
            if (nfds < 0 || nfds > 32 || (nfds && !user_fds)) {
                result = -NEKO_EINVAL;
                break;
            }
            neko_pollfd_t fds[32];
            if (nfds && !process_copy_from_user(process, fds, user_fds,
                                                (size_t)nfds * sizeof(fds[0]))) {
                result = -NEKO_EFAULT;
                break;
            }
            int ready = net_socket_poll(process->pid, fds, nfds);
            if (ready > 0 && nfds &&
                !process_copy_to_user(process, user_fds, fds,
                                      (size_t)nfds * sizeof(fds[0]))) {
                result = -NEKO_EFAULT;
                break;
            }
            if (ready == 0 && timeout_ms > 0) {
                if (timeout_ms > 2) timeout_ms = 2;
                scheduler_block_current_ns(cpu_monotonic_ns() +
                                           timeout_ms * 1000000ULL);
            }
            result = ready > 0 ? ready : 0;
            break;
        }

        case NEKO_SYSCALL_NET_CTRL: {
            uint64_t cmd = frame->rdi;
            uint64_t user_req = frame->rsi;
            uint64_t size = frame->rdx;
            /* Backward compatibility: legacy callers pass the pre-A3 struct
             * size (everything up to and including .info). */
            const size_t legacy_size = offsetof(neko_net_ctrl_t, host);
            if (!user_req || size < legacy_size) {
                result = -NEKO_EINVAL;
                break;
            }
            size_t copy_size = size < sizeof(neko_net_ctrl_t)
                ? (size_t)size : sizeof(neko_net_ctrl_t);
            neko_net_ctrl_t* req = (neko_net_ctrl_t*)kmalloc(sizeof(*req));
            if (!req) { result = -NEKO_ENOMEM; break; }
            memset(req, 0, sizeof(*req));
            if (!process_copy_from_user(process, req, user_req, copy_size)) {
                kfree(req);
                result = -NEKO_EFAULT;
                break;
            }
            req->cmd = (uint32_t)cmd;
            int rc = net_ctrl_dispatch(process->pid, req);
            if (!process_copy_to_user(process, user_req, req, copy_size)) {
                kfree(req);
                result = -NEKO_EFAULT;
                break;
            }
            kfree(req);
            result = rc;
            break;
        }

        case NEKO_SYSCALL_GETRANDOM: {
            uint64_t dst = frame->rdi;
            uint64_t len = frame->rsi;
            uint64_t flags = frame->rdx;
            if (flags != 0 || (len && !dst)) {
                result = -NEKO_EINVAL;
                break;
            }
            uint8_t chunk[256];
            uint64_t done = 0;
            while (done < len) {
                uint64_t n = len - done;
                if (n > sizeof(chunk)) n = sizeof(chunk);
                random_bytes(chunk, (size_t)n);
                if (!process_copy_to_user(process, dst + done, chunk, (size_t)n)) {
                    result = -NEKO_EFAULT;
                    break;
                }
                done += n;
            }
            if (result != -NEKO_EFAULT) result = (int64_t)len;
            break;
        }

        case NEKO_SYSCALL_NMI_TEST:
            this_cpu()->nmi_test_pending = 1;
            result = 0;
            break;

        case NEKO_SYSCALL_NMI_COUNT:
            result = (int64_t)nmi_get_count();
            break;

        case NEKO_SYSCALL_SBRK:
            result = process_sbrk(process, (int64_t)frame->rdi);
            break;

        case NEKO_SYSCALL_SPAWN:
            result = syscall_spawn(process, frame);
            break;

        case NEKO_SYSCALL_GET_RTC: {
            if (!frame->rdi) { result = -NEKO_EINVAL; break; }
            pxe_rtc_time_t rtc;
            result = pxe_kern_get_rtc(&rtc);
            if (result >= 0 && !process_copy_to_user(process, frame->rdi, &rtc, sizeof(rtc))) {
                result = -NEKO_EFAULT;
            }
            break;
        }

        case NEKO_SYSCALL_GET_SYSINFO: {
            if (!frame->rdi) { result = -NEKO_EINVAL; break; }
            pxe_basic_sysinfo_t si;
            result = pxe_kern_get_basic_sysinfo(&si);
            if (result >= 0 && !process_copy_to_user(process, frame->rdi, &si, sizeof(si))) {
                result = -NEKO_EFAULT;
            }
            break;
        }

        case NEKO_SYSCALL_GET_DISP_CAPS: {
            if (!frame->rdi) { result = -NEKO_EINVAL; break; }
            pxe_display_caps_t caps;
            result = pxe_kern_get_display_caps(&caps);
            if (result >= 0 && !process_copy_to_user(process, frame->rdi, &caps, sizeof(caps))) {
                result = -NEKO_EFAULT;
            }
            break;
        }

        case NEKO_SYSCALL_SYS_CONFIG: {
            char str_arg[128];
            const char* kstr = NULL;
            if (frame->r10 != 0) {
                if (!copy_user_string(process, frame->r10, str_arg, sizeof(str_arg))) {
                    result = -NEKO_EFAULT;
                    break;
                }
                kstr = str_arg;
            }
            result = pxe_kern_sys_config(process, (int)frame->rdi, (int)frame->rsi,
                                         (int)frame->rdx, kstr);
            break;
        }

        case NEKO_SYSCALL_WIN_SWAP_BUF: {
            pxe_win_surface_t surf;
            memset(&surf, 0, sizeof(surf));
            result = wm_pxe_win_swap_buffer(process, (int)frame->rdi,
                                            frame->rsi ? &surf : NULL);
            if (result == 0 && frame->rsi &&
                !process_copy_to_user(process, frame->rsi, &surf, sizeof(surf))) {
                result = -NEKO_EFAULT;
            }
            break;
        }

        case NEKO_SYSCALL_WIN_CREATE: {
            if (!frame->rdi || !frame->rsi) { result = -NEKO_EINVAL; break; }
            pxe_win_desc_t desc;
            pxe_win_surface_t surf;
            if (!process_copy_from_user(process, &desc, frame->rdi, sizeof(desc))) {
                result = -NEKO_EFAULT;
                break;
            }
            int wid = wm_pxe_win_create(process, &desc, &surf);
            if (wid >= 0 && !process_copy_to_user(process, frame->rsi, &surf, sizeof(surf))) {
                wm_pxe_win_destroy(process->pid, wid);
                result = -NEKO_EFAULT;
                break;
            }
            result = wid;
            break;
        }

        case NEKO_SYSCALL_WIN_DESTROY:
            result = wm_pxe_win_destroy(process->pid, (int)frame->rdi);
            break;

        case NEKO_SYSCALL_WIN_SET_TITLE: {
            char title[48];
            if (!copy_user_string(process, frame->rsi, title, sizeof(title))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = wm_pxe_win_set_title(process->pid, (int)frame->rdi, title);
            break;
        }

        case NEKO_SYSCALL_WIN_SET_MENU: {
            if (frame->rsi == 0) {
                result = wm_pxe_win_set_menu(process->pid, (int)frame->rdi, NULL);
                break;
            }
            pxe_menu_bar_t* kmenu = (pxe_menu_bar_t*)kmalloc(sizeof(pxe_menu_bar_t));
            if (!kmenu) { result = -NEKO_ENOMEM; break; }
            if (!process_copy_from_user(process, kmenu, frame->rsi, sizeof(pxe_menu_bar_t))) {
                kfree(kmenu);
                result = -NEKO_EFAULT;
                break;
            }
            result = wm_pxe_win_set_menu(process->pid, (int)frame->rdi, kmenu);
            kfree(kmenu);
            break;
        }

        case NEKO_SYSCALL_WIN_PRESENT:
            result = wm_pxe_win_present(process->pid, (int)frame->rdi,
                                        (int)frame->rsi, (int)frame->rdx,
                                        (int)frame->r10, (int)frame->r8);
            break;

        case NEKO_SYSCALL_WIN_POLL_EV: {
            if (!frame->rsi ||
                !process_user_range_ok(process, frame->rsi, sizeof(pxe_event_t), true)) {
                result = -NEKO_EFAULT;
                break;
            }
            pxe_event_t ev;
            int wid = (int)frame->rdi;
            int block = (int)frame->rdx;
            int rc = wm_pxe_win_poll_event(process->pid, wid, &ev);
            if (rc > 0) {
                if (!process_copy_to_user(process, frame->rsi, &ev, sizeof(ev))) {
                    result = -NEKO_EFAULT;
                    break;
                }
            } else if (rc == 0 && block) {
                scheduler_block_on_window(wid, 5);
            }
            result = rc;
            break;
        }

        case NEKO_SYSCALL_CLIPBOARD: {
            int is_set = (int)frame->rdi;
            uint64_t ubuf = frame->rsi;
            size_t max_len = (size_t)frame->rdx;
            if (!ubuf) { result = -NEKO_EINVAL; break; }
            if (is_set) {
                char* kbuf = (char*)kmalloc(NEKO_CLIPBOARD_MAX);
                if (!kbuf) { result = -NEKO_ENOMEM; break; }
                if (!copy_user_string(process, ubuf, kbuf, NEKO_CLIPBOARD_MAX)) {
                    kfree(kbuf);
                    result = -NEKO_EFAULT;
                    break;
                }
                result = pxe_kern_clipboard_op(1, kbuf, NEKO_CLIPBOARD_MAX);
                kfree(kbuf);
            } else {
                if (max_len == 0) { result = 0; break; }
                if (max_len > NEKO_CLIPBOARD_MAX) max_len = NEKO_CLIPBOARD_MAX;
                char* kbuf = (char*)kmalloc(max_len);
                if (!kbuf) { result = -NEKO_ENOMEM; break; }
                int rc = pxe_kern_clipboard_op(0, kbuf, max_len);
                if (rc >= 0) {
                    size_t cpy = (size_t)rc + 1U;
                    if (cpy > max_len) cpy = max_len;
                    if (!process_copy_to_user(process, ubuf, kbuf, cpy)) {
                        rc = -NEKO_EFAULT;
                    }
                }
                kfree(kbuf);
                result = rc;
            }
            break;
        }

        case NEKO_SYSCALL_NOTIFY_BANNER: {
            char msg[48];
            if (!copy_user_string(process, frame->rdi, msg, sizeof(msg))) {
                result = -NEKO_EFAULT;
                break;
            }
            wm_notify_banner(msg);
            result = 0;
            break;
        }

        case NEKO_SYSCALL_BEEP:
            speaker_beep();
            result = 0;
            break;

        case NEKO_SYSCALL_WIN_GET_SURF: {
            if (!frame->rsi) { result = -NEKO_EINVAL; break; }
            pxe_win_surface_t surf;
            int rc = wm_pxe_win_get_surface(process, (int)frame->rdi, &surf);
            if (rc >= 0 && !process_copy_to_user(process, frame->rsi, &surf, sizeof(surf))) {
                rc = -NEKO_EFAULT;
            }
            result = rc;
            break;
        }

        case NEKO_SYSCALL_FS_OPEN: {
            char kpath[256];
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = pxe_kern_fs_open(process, kpath);
            break;
        }

        case NEKO_SYSCALL_FS_CREATE: {
            char kpath[256];
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = pxe_kern_fs_create(process, kpath);
            break;
        }

        case NEKO_SYSCALL_FS_READ:
            result = syscall_fs_read(process, frame);
            break;

        case NEKO_SYSCALL_FS_WRITE:
            result = syscall_fs_write(process, frame);
            break;

        case NEKO_SYSCALL_FS_SEEK:
            result = pxe_kern_fs_seek(process, (int)frame->rdi, frame->rsi);
            break;

        case NEKO_SYSCALL_FS_CLOSE:
            result = pxe_kern_fs_close(process, (int)frame->rdi);
            break;

        case NEKO_SYSCALL_FS_STAT: {
            if (!frame->rsi) { result = -NEKO_EINVAL; break; }
            char kpath[256];
            pxe_dirent_t ent;
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            int rc = pxe_kern_fs_stat(kpath, &ent);
            if (rc >= 0 && !process_copy_to_user(process, frame->rsi, &ent, sizeof(ent))) {
                rc = -NEKO_EFAULT;
            }
            result = rc;
            break;
        }

        case NEKO_SYSCALL_FS_READ_FILE: {
            char kpath[256];
            uint64_t ubuf = frame->rsi;
            size_t max_size = (size_t)frame->rdx;
            if (!ubuf || max_size == 0) { result = -NEKO_EINVAL; break; }
            if (max_size > 8U * 1024U * 1024U) max_size = 8U * 1024U * 1024U;
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            pxe_dirent_t st;
            if (pxe_kern_fs_stat(kpath, &st) != 0 || st.is_dir) {
                result = -1;
                break;
            }
            if (st.size == 0) {
                result = 0;
                break;
            }
            size_t alloc_sz = (st.size < max_size) ? (size_t)st.size : max_size;
            if (!process_user_range_ok(process, ubuf, alloc_sz, true)) {
                result = -NEKO_EFAULT;
                break;
            }
            if (alloc_sz <= 32768U) {
                uint8_t* kbuf = (uint8_t*)kmalloc(alloc_sz);
                if (!kbuf) { result = -NEKO_ENOMEM; break; }
                int n = pxe_kern_fs_read_file(kpath, kbuf, alloc_sz);
                if (n > 0 && !process_copy_to_user(process, ubuf, kbuf, (size_t)n)) {
                    n = -NEKO_EFAULT;
                }
                kfree(kbuf);
                result = n;
                break;
            }
            vfs_stream_t* stream = (vfs_stream_t*)kmalloc(sizeof(vfs_stream_t));
            uint8_t* kbuf = (uint8_t*)kmalloc(32768U);
            if (!stream || !kbuf) {
                if (stream) kfree(stream);
                if (kbuf) kfree(kbuf);
                result = -NEKO_ENOMEM;
                break;
            }
            if (vfs_stream_open(kpath, stream) != 0) {
                kfree(stream);
                kfree(kbuf);
                uint8_t* fbuf = (uint8_t*)kmalloc(alloc_sz);
                if (!fbuf) { result = -NEKO_ENOMEM; break; }
                int n = pxe_kern_fs_read_file(kpath, fbuf, alloc_sz);
                if (n > 0 && !process_copy_to_user(process, ubuf, fbuf, (size_t)n)) {
                    n = -NEKO_EFAULT;
                }
                kfree(fbuf);
                result = n;
                break;
            }
            size_t total = 0;
            int n_err = 0;
            while (total < alloc_sz) {
                size_t want = alloc_sz - total;
                if (want > 32768U) want = 32768U;
                int r = vfs_stream_read(stream, kbuf, (unsigned int)want);
                if (r < 0) {
                    n_err = r;
                    break;
                }
                if (r == 0) break;
                if (!process_copy_to_user(process, ubuf + total, kbuf, (size_t)r)) {
                    n_err = -NEKO_EFAULT;
                    break;
                }
                total += (size_t)r;
                if ((size_t)r < want) break;
                if (total < alloc_sz) {
                    syscall_pump_audio(thread);
                }
            }
            vfs_stream_close(stream);
            kfree(stream);
            kfree(kbuf);
            result = (n_err < 0 && total == 0) ? n_err : (int64_t)total;
            break;
        }

        case NEKO_SYSCALL_FS_WRITE_FILE: {
            char kpath[256];
            uint64_t ubuf = frame->rsi;
            size_t sz = (size_t)frame->rdx;
            if (sz > 8U * 1024U * 1024U) { result = -NEKO_EINVAL; break; }
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            if (sz == 0) {
                result = pxe_kern_fs_write_file(kpath, NULL, 0);
                break;
            }
            if (!ubuf || !process_user_range_ok(process, ubuf, sz, false)) {
                result = -NEKO_EFAULT;
                break;
            }
            uint8_t* kbuf = (uint8_t*)kmalloc(sz);
            if (!kbuf) { result = -NEKO_ENOMEM; break; }
            if (!process_copy_from_user(process, kbuf, ubuf, sz)) {
                kfree(kbuf);
                result = -NEKO_EFAULT;
                break;
            }
            int rc = pxe_kern_fs_write_file(kpath, kbuf, sz);
            kfree(kbuf);
            result = rc;
            break;
        }

        case NEKO_SYSCALL_FS_LISTDIR: {
            char kpath[256];
            uint64_t uout = frame->rsi;
            int max_entries = (int)frame->rdx;
            if (!uout || max_entries <= 0) { result = -NEKO_EINVAL; break; }
            if (max_entries > 512) max_entries = 512;
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            size_t bytes = (size_t)max_entries * sizeof(pxe_dirent_t);
            if (!process_user_range_ok(process, uout, bytes, true)) {
                result = -NEKO_EFAULT;
                break;
            }
            pxe_dirent_t* kout = (pxe_dirent_t*)kmalloc(bytes);
            if (!kout) { result = -NEKO_ENOMEM; break; }
            int cnt = pxe_kern_fs_listdir(kpath, kout, max_entries);
            if (cnt > 0 &&
                !process_copy_to_user(process, uout, kout, (size_t)cnt * sizeof(pxe_dirent_t))) {
                cnt = -NEKO_EFAULT;
            }
            kfree(kout);
            result = cnt;
            break;
        }

        case NEKO_SYSCALL_FS_MKDIR: {
            char kpath[256];
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = pxe_kern_fs_mkdir(kpath);
            break;
        }

        case NEKO_SYSCALL_FS_UNLINK: {
            char kpath[256];
            if (!copy_user_string(process, frame->rdi, kpath, sizeof(kpath))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = pxe_kern_fs_unlink(kpath);
            break;
        }

        case NEKO_SYSCALL_FS_RENAME: {
            char kold[256], knew[256];
            if (!copy_user_string(process, frame->rdi, kold, sizeof(kold)) ||
                !copy_user_string(process, frame->rsi, knew, sizeof(knew))) {
                result = -NEKO_EFAULT;
                break;
            }
            result = pxe_kern_fs_rename(kold, knew);
            break;
        }

        case NEKO_SYSCALL_FS_GET_DRIVES: {
            uint64_t uout = frame->rdi;
            int max_drives = (int)frame->rsi;
            if (!uout || max_drives <= 0) { result = -NEKO_EINVAL; break; }
            if (max_drives > 26) max_drives = 26;
            size_t bytes = (size_t)max_drives * sizeof(pxe_drive_info_t);
            if (!process_user_range_ok(process, uout, bytes, true)) {
                result = -NEKO_EFAULT;
                break;
            }
            pxe_drive_info_t* kout = (pxe_drive_info_t*)kmalloc(bytes);
            if (!kout) { result = -NEKO_ENOMEM; break; }
            int cnt = pxe_kern_fs_get_drives(kout, max_drives);
            if (cnt > 0 &&
                !process_copy_to_user(process, uout, kout, (size_t)cnt * sizeof(pxe_drive_info_t))) {
                cnt = -NEKO_EFAULT;
            }
            kfree(kout);
            result = cnt;
            break;
        }

        case NEKO_SYSCALL_FS_EJECT:
            result = pxe_kern_fs_eject((char)frame->rdi);
            break;

        case NEKO_SYSCALL_AUDIO_CMD:
            result = syscall_audio_cmd(process, frame);
            break;

        case NEKO_SYSCALL_GET_TIME_NS:
            result = (int64_t)cpu_monotonic_ns();
            break;

        case NEKO_SYSCALL_SLEEP_US: {
            uint64_t us = frame->rdi;
            if (us == 0) {
                scheduler_mark_current_ready();
                scheduler_request_reschedule();
                result = 0;
            } else {
                uint64_t deadline = cpu_monotonic_ns() + us * 1000ULL;
                scheduler_block_current_ns(deadline);
                result = 0;
            }
            break;
        }

        case NEKO_SYSCALL_THREAD_CREATE: {
            uint64_t entry    = frame->rdi;
            uint64_t arg      = frame->rsi;
            uint64_t sp_top   = frame->rdx;
            uint64_t tls_base = frame->r10;
            if (!process || process->exec_ring != 3 || !entry || !sp_top) {
                result = -NEKO_EINVAL;
                break;
            }
            thread_t* nt = process_create_user_subthread(process, entry, arg, sp_top, tls_base);
            result = nt ? (int64_t)nt->tid : -NEKO_ENOMEM;
            break;
        }

        case NEKO_SYSCALL_THREAD_EXIT:
            process_thread_exit_current((int)frame->rdi);
            result = 0;
            break;

        case NEKO_SYSCALL_THREAD_JOIN: {
            uint64_t target_tid = frame->rdi;
            uint64_t status_ptr = frame->rsi;
            int st_val = 0;
            int rc = process_thread_join(process, target_tid, &st_val);
            if (rc == 0 && status_ptr) {
                if (!process_copy_to_user(process, status_ptr, &st_val, sizeof(st_val))) {
                    rc = -NEKO_EFAULT;
                }
            }
            result = rc;
            break;
        }

        case NEKO_SYSCALL_FUTEX_WAIT:
            frame->rax = 0;
            result = scheduler_futex_wait(process, frame->rdi, (uint32_t)frame->rsi, frame->rdx);
            if (result == 0) {
                preserve_frame_rax = true;
                result = (int64_t)frame->rax;
            }
            break;

        case NEKO_SYSCALL_FUTEX_WAKE:
            result = scheduler_futex_wake(process, frame->rdi, (int)frame->rsi);
            break;

        case NEKO_SYSCALL_VM_MAP: {
            uint64_t hint = frame->rdi;
            uint64_t length = frame->rsi;
            uint32_t prot = (uint32_t)frame->rdx;
            uint64_t flags = frame->r10;
            uint64_t addr = 0;
            if (flags != 0 || length == 0) { result = -NEKO_EINVAL; break; }
            int rc = process_vm_map(process, hint, length, prot, &addr);
            result = rc < 0 ? (int64_t)rc : (int64_t)addr;
            break;
        }

        case NEKO_SYSCALL_VM_UNMAP:
            result = process_vm_unmap(process, frame->rdi, frame->rsi);
            break;

        case NEKO_SYSCALL_VM_PROTECT:
            result = process_vm_protect(process, frame->rdi, frame->rsi,
                                        (uint32_t)frame->rdx);
            break;

        case NEKO_SYSCALL_SOCK_POLL_MULTI: {
            uint64_t user_fds = frame->rdi;
            int nfds = (int)frame->rsi;
            int64_t timeout_ms = (int64_t)frame->rdx;
            if (nfds < 0 || nfds > NEKO_SOCK_POLL_MAX || (nfds && !user_fds)) {
                result = -NEKO_EINVAL;
                break;
            }
            if (nfds == 0) {
                if (timeout_ms != 0) {
                    uint64_t slice_ms = timeout_ms < 0 ? 5u :
                        ((uint64_t)timeout_ms > 5ULL ? 5u : (uint64_t)timeout_ms);
                    if (slice_ms == 0) slice_ms = 1;
                    scheduler_block_current_ns(cpu_monotonic_ns() + slice_ms * 1000000ULL);
                }
                result = 0;
                break;
            }
            neko_pollfd_t* fds = (neko_pollfd_t*)kmalloc((size_t)nfds * sizeof(neko_pollfd_t));
            if (!fds) { result = -NEKO_ENOMEM; break; }
            if (!process_copy_from_user(process, fds, user_fds,
                                        (size_t)nfds * sizeof(neko_pollfd_t))) {
                kfree(fds);
                result = -NEKO_EFAULT;
                break;
            }
            int ready = net_socket_poll(process->pid, fds, nfds);
            if (ready > 0) {
                if (!process_copy_to_user(process, user_fds, fds,
                                          (size_t)nfds * sizeof(neko_pollfd_t))) {
                    kfree(fds);
                    result = -NEKO_EFAULT;
                    break;
                }
                kfree(fds);
                result = ready;
                break;
            }
            kfree(fds);
            if (timeout_ms != 0) {
                /* Raw syscall returns 0 after one short wait slice; the SDK
                 * wrapper re-polls against its absolute deadline. */
                uint64_t slice_ms = 1u;
                scheduler_block_current_ns(cpu_monotonic_ns() + slice_ms * 1000000ULL);
            }
            result = 0;
            break;
        }

        case NEKO_SYSCALL_SOCK_WAKER: {
            int op = (int)frame->rdi;
            if (op == 0) {
                result = net_waker_open(process->pid, (uint32_t)frame->rsi);
            } else if (op == 1) {
                result = net_waker_write(process->pid, (int)frame->rsi,
                                         (uint64_t)frame->rdx);
            } else if (op == 2) {
                uint64_t value = 0;
                int rc = net_waker_read(process->pid, (int)frame->rsi, &value);
                if (rc == 0 && frame->rdx) {
                    if (!process_copy_to_user(process, frame->rdx, &value, sizeof(value)))
                        rc = -NEKO_EFAULT;
                }
                result = rc;
            } else if (op == 3) {
                result = net_waker_close(process->pid, (int)frame->rsi);
            } else {
                result = -NEKO_EINVAL;
            }
            break;
        }

        case NEKO_SYSCALL_TIME: {
            int op = (int)frame->rdi;
            switch (op) {
                case NEKO_TIME_GET_UNIX_MS:
                    result = (int64_t)time_get_unix_ms();
                    break;
                case NEKO_TIME_GET_TZ_OFFSET:
                    result = time_get_tz_offset_min();
                    break;
                case NEKO_TIME_SET_TZ_OFFSET: {
                    if (!syscall_settings_allowed(process)) { result = -NEKO_EPERM; break; }
                    int minutes = (int)(int64_t)frame->rsi;
                    result = time_set_tz_offset_min(minutes) == 0 ? 0 : -NEKO_EINVAL;
                    /* RTC holds local time: rewrite it for the new timezone. */
                    if (result == 0) pxe_kern_sync_rtc_from_local();
                    break;
                }
                case NEKO_TIME_GET_TZ_NAME: {
                    uint64_t dst = frame->rsi;
                    size_t cap = (size_t)frame->rdx;
                    if (!dst || cap == 0) { result = -NEKO_EINVAL; break; }
                    const char* name = time_get_tz_name();
                    size_t need = strlen(name) + 1;
                    size_t copy = need > cap ? cap : need;
                    if (!process_copy_to_user(process, dst, name, copy)) {
                        result = -NEKO_EFAULT;
                        break;
                    }
                    result = (int64_t)(copy - 1);
                    break;
                }
                case NEKO_TIME_SET_TZ_NAME: {
                    if (!syscall_settings_allowed(process)) { result = -NEKO_EPERM; break; }
                    char kname[NEKO_TIME_TZ_NAME_MAX];
                    if (!copy_user_string(process, frame->rsi, kname, sizeof(kname))) {
                        result = -NEKO_EFAULT;
                        break;
                    }
                    result = time_set_tz_name(kname) == 0 ? 0 : -NEKO_EINVAL;
                    if (result == 0) pxe_kern_sync_rtc_from_local();
                    break;
                }
                case NEKO_TIME_GET_STATUS: {
                    if (!frame->rsi) { result = -NEKO_EINVAL; break; }
                    neko_time_status_t st;
                    sntp_get_status(&st);
                    if (!process_copy_to_user(process, frame->rsi, &st, sizeof(st)))
                        result = -NEKO_EFAULT;
                    else
                        result = 0;
                    break;
                }
                case NEKO_TIME_SET_UNIX_MS: {
                    if (!syscall_settings_allowed(process)) { result = -NEKO_EPERM; break; }
                    int64_t ms = (int64_t)frame->rsi;
                    if (ms < 946684800000LL) { result = -NEKO_EINVAL; break; }
                    time_set_utc_ms(ms);
                    pxe_kern_sync_rtc_from_local();
                    result = 0;
                    break;
                }
                default:
                    result = -NEKO_EINVAL;
                    break;
            }
            break;
        }

        case NEKO_SYSCALL_SYS_QUERY: {
            uint32_t qid = (uint32_t)frame->rdi;
            uint64_t out_ptr = frame->rsi;
            size_t out_size = (size_t)frame->rdx;
            if (qid != NEKO_SYS_QUERY_MEMINFO) { result = -NEKO_EINVAL; break; }
            if (!out_ptr || out_size < sizeof(neko_meminfo_t)) {
                result = -NEKO_EINVAL;
                break;
            }
            neko_meminfo_t mi;
            memset(&mi, 0, sizeof(mi));
            uint64_t total = pmm_get_total_page_count();
            uint64_t free_pages = pmm_get_free_page_count();
            mi.total_bytes = total * PAGE_SIZE;
            mi.free_bytes = free_pages * PAGE_SIZE;
            mi.used_bytes = (total > free_pages ? total - free_pages : 0) * PAGE_SIZE;
            mi.process_used_bytes = process->mem_pages_used * PAGE_SIZE;
            mi.page_size = PAGE_SIZE;
            if (!process_copy_to_user(process, out_ptr, &mi, sizeof(mi)))
                result = -NEKO_EFAULT;
            else
                result = 0;
            break;
        }

        case NEKO_SYSCALL_SOCK_OPT: {
            int fd = (int)frame->rdi;
            int opt = (int)frame->rsi;
            int value = (int)frame->rdx;
            int is_set = (frame->r10 & 1) != 0;
            result = is_set
                ? net_socket_setopt(process->pid, fd, opt, value)
                : net_socket_getopt(process->pid, fd, opt);
            break;
        }

        case NEKO_SYSCALL_SET_FS_BASE: {
            if (frame->rsi == 1) {
                result = (int64_t)thread->fs_base;
                break;
            }
            uint64_t base = frame->rdi;
            if (base >= NEKO_USER_LIMIT) { result = -NEKO_EINVAL; break; }
            thread->fs_base = base;
            wrmsr(MSR_FS_BASE, base);
            result = 0;
            break;
        }

        case NEKO_SYSCALL_FONT_GET_SHM: {
            uint64_t out_size_va = frame->rdi;
            phys_addr_t phys = (phys_addr_t)font_ttf_get_shm_phys();
            size_t pages = font_ttf_get_shm_pages();
            uint64_t shm_size = (uint64_t)font_ttf_get_shm_size();
            if (!phys || pages == 0 || shm_size == 0 || !process->pml4) {
                result = -NEKO_ENOENT;
                break;
            }
            bool map_ok = true;
            for (size_t pg = 0; pg < pages; pg++) {
                if (!vmm_map_page(process->pml4,
                                  NEKO_TTF_FONT_R3_VA + pg * PAGE_SIZE,
                                  phys + pg * PAGE_SIZE,
                                  PTE_PRESENT | PTE_USER | PTE_NX)) {
                    map_ok = false;
                    break;
                }
            }
            if (!map_ok) {
                result = -NEKO_ENOMEM;
                break;
            }
            if (out_size_va) {
                if (!process_copy_to_user(process, out_size_va, &shm_size, sizeof(shm_size))) {
                    result = -NEKO_EFAULT;
                    break;
                }
            }
            result = (int64_t)NEKO_TTF_FONT_R3_VA;
            break;
        }

        case NEKO_SYSCALL_THEME_CTL: {
            uint32_t op = (uint32_t)frame->rdi;
            if (op == PXE_THEME_GET_CURRENT) {
                pxe_theme_desc_t out_desc;
                memset(&out_desc, 0, sizeof(out_desc));
                char out_path[256];
                out_path[0] = '\0';
                int rc = pxe_kern_theme_get_current(&out_desc, out_path,
                                                    (uint32_t)sizeof(out_path));
                if (rc < 0) { result = rc; break; }
                if (frame->rsi &&
                    !process_copy_to_user(process, frame->rsi, &out_desc,
                                          sizeof(out_desc))) {
                    result = -NEKO_EFAULT;
                    break;
                }
                uint64_t cap = frame->r10;
                if (frame->rdx && cap > 0) {
                    size_t len = strlen(out_path) + 1;
                    if (len > cap) len = (size_t)cap;
                    if (!process_copy_to_user(process, frame->rdx, out_path, len)) {
                        result = -NEKO_EFAULT;
                        break;
                    }
                }
                result = PXE_THEME_RC_OK;
                break;
            }
            pxe_theme_desc_t desc;
            memset(&desc, 0, sizeof(desc));
            const pxe_theme_desc_t* dptr = NULL;
            if (frame->rsi) {
                if (!process_copy_from_user(process, &desc, frame->rsi,
                                            sizeof(desc))) {
                    result = -NEKO_EFAULT;
                    break;
                }
                dptr = &desc;
            }
            char kpath[256];
            kpath[0] = '\0';
            const char* pptr = NULL;
            if (frame->rdx) {
                if (!copy_user_string(process, frame->rdx, kpath, sizeof(kpath))) {
                    result = -NEKO_EFAULT;
                    break;
                }
                pptr = kpath;
            }
            result = pxe_kern_theme_ctl(process, op, dptr, pptr);
            break;
        }

        default:
            result = -NEKO_EINVAL;
            break;
    }

    if (!preserve_frame_rax) {
        frame->rax = (uint64_t)result;
    } else {
        result = (int64_t)frame->rax;
    }
    return result;
}

void c_nmi_handler(trap_frame_t* frame) {
    per_cpu_t* cpu = this_cpu();
    cpu->nmi_count++;

    uint64_t kernel_gs = rdmsr(MSR_GS_BASE);
    if (kernel_gs != (uint64_t)cpu) {
        log_printf("[NMI CRITICAL] CPU%u GS_BASE identity mismatch: 0x%016llx != %p\n",
                   cpu->cpu_id, (unsigned long long)kernel_gs, (void*)cpu);
    }

    if (cpu->nmi_count <= 4) {
        log_printf("[NMI] CPU%u Paranoid entry #%llu RIP=0x%016llx CS=0x%04llx GS=%s\n",
                   cpu->cpu_id,
                   (unsigned long long)cpu->nmi_count,
                   (unsigned long long)(frame ? frame->rip : 0),
                   (unsigned long long)(frame ? frame->cs : 0),
                   kernel_gs == (uint64_t)cpu ? "kernel" : "invalid");
    }
}
