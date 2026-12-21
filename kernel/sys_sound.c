/*
 * kernel/sys_sound.c - Pixel Neko OS system power sounds (Neko Crystal plan 6)
 *
 * Two responsibilities:
 *
 *  1. Deferred startup sound (scheme B): after the desktop has presented its
 *     first frame, the WM calls sys_sound_on_first_frame() and then pumps
 *     sys_sound_poll() from its normal (non-blocking) loop, which launches
 *     audio_play_file(startup_wav).  Beeper / silent schemes keep the legacy
 *     splash chord or stay quiet; any WAV failure logs
 *     "[SOUND] fallback to beeper: <reason>" and plays speaker_boot_chord().
 *
 *  2. Resident shutdown sound: the configured shutdown WAV is decoded once
 *     into a 1.5 MiB 16-bit stereo PCM buffer (startup init + THEME_COMMIT /
 *     THEME_APPLY, never on preview) so the power path can play it after all
 *     storage has been flushed and shut down.  The decoder accepts PCM
 *     8/16/24/32-bit and IEEE float (format tag 3), mono or stereo, and any
 *     sample rate (44.1 kHz / 48 kHz kept as-is, everything else resampled to
 *     44.1 kHz with integer linear interpolation).
 *
 * Ring 0 build rules: absolutely no float/double anywhere (-mgeneral-regs-only).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "sys_sound.h"
#include "audio.h"
#include "cpu.h"
#include "font.h"
#include "log.h"
#include "percpu.h"
#include "power.h"
#include "settings.h"
#include "speaker.h"
#include "string.h"
#include "ui_compat.h"
#include "vfs.h"
#include "wm.h"
#include "compositor_gpu.h"

#ifndef PXE_SOUND_WAV
#define PXE_SOUND_WAV    0u
#define PXE_SOUND_BEEPER 1u
#define PXE_SOUND_SILENT 2u
#endif

/* Resident shutdown PCM buffer limits (plan 6.4: 1.5 MiB, 4-byte frames). */
#define SND_PCM_MAX_BYTES      1572864u
#define SND_PCM_MAX_FRAMES     (SND_PCM_MAX_BYTES / 4u)
#define SND_FADE_FRAMES        4096u
#define SND_FEED_CHUNK_FRAMES  4096u

/* Startup timing (plan 6.2): settle briefly after the first desktop frame,
 * and never wait longer than 1.5 s from arming if the frame hook is missing. */
#define SND_STARTUP_DELAY_NS   180000000ULL
#define SND_STARTUP_LATEST_NS  1500000000ULL

/* Hard cap for the shutdown sound wait loop (plan 6.4). */
#define SND_POWER_TIMEOUT_NS   6000000000ULL
#define SND_DRAIN_CAP_NS       900000000ULL
#define SND_DRAIN_MARGIN_NS    150000000ULL

#define SND_PATH_MAX           256u
#define SND_DEFAULT_VOLUME     80u

/* Privileged instructions used by the power wait loop.  They are macros so a
 * host-side unit test can neutralise them; the kernel build always uses the
 * real STI / CLI / HLT sequence. */
#ifndef SND_IRQ_ENABLE
#define SND_IRQ_ENABLE()  __asm__ volatile("sti" ::: "memory")
#endif
#ifndef SND_IRQ_DISABLE
#define SND_IRQ_DISABLE() __asm__ volatile("cli" ::: "memory")
#endif
#ifndef SND_CPU_IDLE
#define SND_CPU_IDLE()                                                    \
    do {                                                                  \
        /* The BSP always has the 1 kHz LAPIC timer, so hlt wakes        \
         * promptly.  Elsewhere fall back to pause so the 6 s cap can     \
         * never hang on a CPU that receives no timer tick. */            \
        if (this_cpu_id() == 0) __asm__ volatile("hlt" ::: "memory");     \
        else __asm__ volatile("pause" ::: "memory");                      \
    } while (0)
#endif

/* --- state ------------------------------------------------------------- */

static short g_power_pcm[SND_PCM_MAX_BYTES / 2];
static uint32_t g_power_frames;
static uint32_t g_power_rate;

static uint8_t g_scheme = (uint8_t)PXE_SOUND_WAV;
static uint8_t g_volume = (uint8_t)SND_DEFAULT_VOLUME;
static char g_startup_wav[SND_PATH_MAX];
static char g_shutdown_wav[SND_PATH_MAX];

static bool g_inited;
static bool g_startup_armed;
static bool g_startup_fired;
static uint64_t g_startup_arm_ns;
static uint64_t g_startup_first_frame_ns;
static volatile int g_preload_busy;

/* --- string / path helpers -------------------------------------------- */

static size_t snd_append(char* dst, size_t cap, size_t pos, const char* src) {
    if (!dst || cap == 0) return pos;
    if (!src) { dst[pos < cap ? pos : cap - 1] = '\0'; return pos; }
    while (*src && pos + 1u < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
    return pos;
}

static char snd_system_drive(void) {
    char drive = settings_get_active_drive();
    if (drive >= 'a' && drive <= 'z') drive = (char)(drive - 'a' + 'A');
    if (drive < 'A' || drive > 'Z') drive = 'C';
    return drive;
}

/* "X:\system\sounds\<leaf>" */
static void snd_default_wav_path(char* dst, size_t cap, const char* leaf) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    const char* tail = "\\system\\sounds\\";
    char prefix[24];
    size_t k = 0;
    prefix[k++] = snd_system_drive();
    prefix[k++] = ':';
    for (const char* p = tail; *p && k + 1u < sizeof(prefix); p++) prefix[k++] = *p;
    prefix[k] = '\0';
    size_t pos = snd_append(dst, cap, 0, prefix);
    (void)snd_append(dst, cap, pos, leaf);
}

static int snd_match_system_token(const char* s) {
    static const char k_tok[] = "%SYSTEM%";
    for (int i = 0; i < 8; i++) {
        char c = s[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != k_tok[i]) return 0;
    }
    return 1;
}

static int snd_is_system_subpath(const char* p) {
    if (!p || !p[0] || p[1] != ':') return 0;
    static const char k_sys[] = "\\system\\";
    for (int i = 0; k_sys[i]; i++) {
        char c = p[2 + i];
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != k_sys[i]) return 0;
    }
    return 1;
}

/* Resolve a themed sound path: empty -> default, "%SYSTEM%" -> "X:\system". */
static void snd_resolve_path(char* dst, size_t cap, const char* src,
                             const char* leaf) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) {
        snd_default_wav_path(dst, cap, leaf);
        return;
    }
    if (snd_match_system_token(src)) {
        char prefix[16];
        size_t k = 0;
        prefix[k++] = snd_system_drive();
        prefix[k++] = ':';
        prefix[k++] = '\\';
        prefix[k++] = 's';
        prefix[k++] = 'y';
        prefix[k++] = 's';
        prefix[k++] = 't';
        prefix[k++] = 'e';
        prefix[k++] = 'm';
        prefix[k] = '\0';
        size_t pos = snd_append(dst, cap, 0, prefix);
        (void)snd_append(dst, cap, pos, src + 8);
    } else {
        (void)snd_append(dst, cap, 0, src);
        /* If a system sound path points to a different partition (e.g. C: on
         * a Live CD booted from D:) and does not exist there, remap to the
         * active system partition when present. */
        if (snd_is_system_subpath(dst)) {
            char act = snd_system_drive();
            char cur = dst[0];
            if (cur >= 'a' && cur <= 'z') cur = (char)(cur - 'a' + 'A');
            if (cur != act) {
                vfs_dirent_t ent;
                if (vfs_find_file(dst, &ent) != VFS_OK || ent.is_dir) {
                    char alt[256];
                    alt[0] = act;
                    alt[1] = ':';
                    alt[2] = '\0';
                    (void)snd_append(alt, sizeof(alt), 2, dst + 2);
                    if (vfs_find_file(alt, &ent) == VFS_OK && !ent.is_dir) {
                        (void)snd_append(dst, cap, 0, alt);
                    }
                }
            }
        }
    }
    if (dst[0] == '\0') snd_default_wav_path(dst, cap, leaf);
}

/* --- friendly logging -------------------------------------------------- */

static const char* snd_scheme_name(uint8_t scheme) {
    if (scheme == PXE_SOUND_BEEPER) return "beeper";
    if (scheme == PXE_SOUND_SILENT) return "silent";
    return "wav";
}

/* Apply the committed theme volume without defeating the mixer mute. */
static void snd_apply_volume(void) {
    uint8_t v = g_volume;
    if (v > 100u) v = 100u;
    if (audio_is_muted()) return;
    audio_set_volume((int)v);
}

static void snd_beeper_power(int is_reboot) {
    if (is_reboot) speaker_reboot_chord();
    else speaker_shutdown_chord();
}

/* --- little-endian readers -------------------------------------------- */

static uint16_t snd_le16(const unsigned char* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t snd_le32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* 32-bit IEEE binary32 bit pattern -> signed 16-bit, pure integer.
 * value = m24 * 2^(exp - 127 - 23); out = value * 32767. */
static short snd_f32_bits_to_s16(uint32_t bits) {
    uint32_t sign = bits >> 31;
    uint32_t exp = (bits >> 23) & 0xFFu;
    uint32_t mant = bits & 0x7FFFFFu;
    if (exp == 0u) return 0; /* +/-0 and denormals (~0.0) */
    int32_t e = (int32_t)exp - 127;
    uint64_t m24 = (uint64_t)(mant | 0x800000u); /* Q23 mantissa with implicit 1 */
    int32_t shift = 23 - e;
    if (shift <= 0) return sign ? (short)-32768 : (short)32767; /* |v| >= 2.0 */
    if (shift > 45) return 0;
    uint64_t mag = (m24 * 32767ULL) >> (uint32_t)shift;
    if (mag > 32767ULL) mag = 32767ULL;
    if (sign) return (short)(-(int32_t)mag);
    return (short)mag;
}

/* --- WAV container parsing -------------------------------------------- */

typedef struct {
    int      channels;
    int      rate;
    int      bits;
    int      f32;
    uint32_t data_offset;
    uint32_t data_size;
} snd_wav_info_t;

/* Walks the RIFF container, skipping JUNK/LIST/INFO/fact/bext/... chunks. */
static int snd_wav_parse(vfs_stream_t* st, snd_wav_info_t* out) {
    unsigned char hdr[12];
    if (!st || !out) return -1;
    memset(out, 0, sizeof(*out));

    if (vfs_stream_seek(st, 0) != 0) return -2;
    if (vfs_stream_read(st, hdr, 12) != 12) return -3;
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) return -4;

    uint64_t fsize = st->size;
    uint32_t riff_size = snd_le32(hdr + 4);
    if (riff_size >= 12u && (uint64_t)riff_size + 8ULL < fsize) {
        fsize = (uint64_t)riff_size + 8ULL;
    }

    bool have_fmt = false;
    bool have_data = false;
    uint64_t pos = 12;
    while (pos + 8u <= fsize) {
        unsigned char ch[8];
        if (vfs_stream_seek(st, pos) != 0) return -5;
        if (vfs_stream_read(st, ch, 8) != 8) break;
        uint32_t csize = snd_le32(ch + 4);
        uint64_t body = pos + 8u;
        if (body > fsize) break;
        uint64_t avail = fsize - body;
        if ((uint64_t)csize > avail) csize = (uint32_t)avail;

        if (memcmp(ch, "fmt ", 4) == 0) {
            unsigned char fmt[48];
            uint32_t want = (csize < (uint32_t)sizeof(fmt))
                                ? csize
                                : (uint32_t)sizeof(fmt);
            if (want < 16u) return -6;
            memset(fmt, 0, sizeof(fmt));
            if (vfs_stream_read(st, fmt, want) != (int)want) return -7;
            uint16_t tag = snd_le16(fmt);
            out->channels = (int)snd_le16(fmt + 2);
            out->rate = (int)snd_le32(fmt + 4);
            out->bits = (int)snd_le16(fmt + 14);
            if (tag == 1u) {
                out->f32 = 0;
            } else if (tag == 3u) {
                out->f32 = 1;
            } else if (tag == 0xFFFEu && want >= 26u) {
                /* WAVE_FORMAT_EXTENSIBLE: real tag is the first 2 GUID bytes */
                out->f32 = (snd_le16(fmt + 24) == 3u) ? 1 : 0;
            } else {
                return -8; /* compressed/unsupported container */
            }
            have_fmt = true;
        } else if (memcmp(ch, "data", 4) == 0) {
            out->data_offset = (uint32_t)body;
            out->data_size = csize;
            have_data = true;
        }

        pos = body + (uint64_t)((csize + 1u) & ~1u); /* RIFF chunks pad to even */
        if (have_fmt && have_data) break;
    }

    if (!have_fmt || !have_data) return -9;
    return 0;
}

/* --- streaming frame source ------------------------------------------- */

typedef struct {
    vfs_stream_t stream;
    uint32_t     data_left;
    uint32_t     frame_bytes;
    int          channels;
    int          bits;
    int          f32;
    unsigned char buf[2048];
    uint32_t     buf_len;
    uint32_t     buf_pos;
    int          failed;
} snd_src_t;

static snd_src_t g_snd_src; /* ~2.5 KiB: never placed on a kernel stack */

static short snd_sample_to_s16(const unsigned char* p, int bits, int f32) {
    if (f32) {
        return snd_f32_bits_to_s16(snd_le32(p));
    }
    if (bits == 8) {
        return (short)(((int)p[0] - 128) << 8);
    }
    if (bits == 16) {
        return (short)snd_le16(p);
    }
    if (bits == 24) {
        int32_t v = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                              ((uint32_t)p[2] << 16));
        if (v & 0x800000) v -= 0x1000000;
        v += 128; /* round to nearest when dropping the low byte */
        v >>= 8;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        return (short)v;
    }
    if (bits == 32) {
        int32_t v = (int32_t)snd_le32(p);
        v >>= 16;
        return (short)v;
    }
    return 0;
}

/* Returns 1 and fills `out` (L,R interleaved int16) or 0 at end of data. */
static int snd_src_next_frame(snd_src_t* s, short out[2]) {
    unsigned char raw[8];
    if (!s || s->failed || s->frame_bytes == 0 || s->frame_bytes > 8u) return 0;

    if (s->buf_len - s->buf_pos < s->frame_bytes) {
        uint32_t rem = s->buf_len - s->buf_pos;
        if (rem > 0u) {
            memmove(s->buf, s->buf + s->buf_pos, rem);
        }
        s->buf_len = rem;
        s->buf_pos = 0;
        if (s->data_left > 0u) {
            uint32_t space = (uint32_t)sizeof(s->buf) - s->buf_len;
            uint32_t want = (s->data_left < space) ? s->data_left : space;
            if (want > 0u) {
                int got = vfs_stream_read(&s->stream, s->buf + s->buf_len, want);
                if (got <= 0) {
                    s->failed = 1;
                    return 0;
                }
                s->buf_len += (uint32_t)got;
                s->data_left -= (uint32_t)got;
            }
        }
    }
    if (s->buf_len - s->buf_pos < s->frame_bytes) return 0; /* tail remnant */

    memcpy(raw, s->buf + s->buf_pos, s->frame_bytes);
    s->buf_pos += s->frame_bytes;

    uint32_t sample_bytes = (uint32_t)(s->bits / 8);
    short l = snd_sample_to_s16(raw, s->bits, s->f32);
    short r = l;
    if (s->channels >= 2) {
        r = snd_sample_to_s16(raw + sample_bytes, s->bits, s->f32);
    }
    out[0] = l;
    out[1] = r;
    return 1;
}

/* --- preload ----------------------------------------------------------- */

static void snd_store_frame(uint32_t index, short l, short r) {
    g_power_pcm[index * 2u] = l;
    g_power_pcm[index * 2u + 1u] = r;
}

/* Pure integer linear fade-out over the final `SND_FADE_FRAMES` frames. */
static void snd_fade_tail(uint32_t frames) {
    if (frames == 0u) return;
    uint32_t n = (frames < SND_FADE_FRAMES) ? frames : SND_FADE_FRAMES;
    uint32_t start = frames - n;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t gain = (uint32_t)(((uint64_t)(n - i) * 65536ULL) / (uint64_t)n);
        int32_t l = g_power_pcm[(start + i) * 2u];
        int32_t r = g_power_pcm[(start + i) * 2u + 1u];
        snd_store_frame(start + i,
                        (short)(((int64_t)l * (int64_t)gain) >> 16),
                        (short)(((int64_t)r * (int64_t)gain) >> 16));
    }
}

/* Linear resample from src_rate to out_rate using Q32 positions. */
static uint32_t snd_resample_into_pcm(snd_src_t* s, uint32_t src_rate,
                                      uint32_t out_rate, bool* truncated) {
    short cur[2];
    short nxt[2];

    if (!snd_src_next_frame(s, cur)) return 0;
    uint32_t cur_idx = 0;
    bool have_nxt = snd_src_next_frame(s, nxt) != 0;

    uint64_t step = ((uint64_t)src_rate << 32) / (uint64_t)out_rate;
    if (step == 0ULL) step = 1ULL;

    uint64_t pos = 0;
    uint32_t out_frames = 0;
    for (;;) {
        uint32_t i0 = (uint32_t)(pos >> 32);
        while (cur_idx < i0) {
            if (!have_nxt) break;
            cur[0] = nxt[0];
            cur[1] = nxt[1];
            cur_idx++;
            have_nxt = snd_src_next_frame(s, nxt) != 0;
        }
        if (cur_idx < i0) break; /* source exhausted */

        if (out_frames >= SND_PCM_MAX_FRAMES) {
            *truncated = true;
            break;
        }
        uint32_t frac = (uint32_t)((pos >> 16) & 0xFFFFu);
        short s0l = cur[0], s0r = cur[1];
        short s1l = have_nxt ? nxt[0] : cur[0];
        short s1r = have_nxt ? nxt[1] : cur[1];
        int32_t lv = (int32_t)s0l +
                     ((((int32_t)s1l - (int32_t)s0l) * (int32_t)frac) >> 16);
        int32_t rv = (int32_t)s0r +
                     ((((int32_t)s1r - (int32_t)s0r) * (int32_t)frac) >> 16);
        snd_store_frame(out_frames, (short)lv, (short)rv);
        out_frames++;
        pos += step;
    }
    return out_frames;
}

/* Decode the theme's shutdown WAV into the resident PCM buffer. */
static void snd_preload_shutdown(void) {
    if (__atomic_exchange_n(&g_preload_busy, 1, __ATOMIC_ACQ_REL) != 0) {
        return; /* another CPU is already decoding the shutdown WAV */
    }
    g_power_frames = 0;
    g_power_rate = 0;

    if (!g_shutdown_wav[0]) {
        log_printf("[SOUND] shutdown wav preload skipped: no path configured\n");
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }

    snd_src_t* s = &g_snd_src;
    memset(s, 0, sizeof(*s));

    if (vfs_stream_open(g_shutdown_wav, &s->stream) != 0) {
        log_printf("[SOUND] shutdown wav preload failed: cannot open %s\n",
                   g_shutdown_wav);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }

    snd_wav_info_t wi;
    int prc = snd_wav_parse(&s->stream, &wi);
    if (prc != 0) {
        log_printf("[SOUND] shutdown wav preload failed: unsupported RIFF/wav "
                   "layout (%d) in %s\n", prc, g_shutdown_wav);
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    if (wi.channels < 1 || wi.channels > 2) {
        log_printf("[SOUND] shutdown wav preload failed: %d channels "
                   "(mono/stereo only)\n", wi.channels);
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    if (wi.bits != 8 && wi.bits != 16 && wi.bits != 24 && wi.bits != 32) {
        log_printf("[SOUND] shutdown wav preload failed: %d-bit samples\n",
                   wi.bits);
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    if (wi.f32 && wi.bits != 32) {
        log_printf("[SOUND] shutdown wav preload failed: f32 container is "
                   "%d-bit\n", wi.bits);
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    if (wi.rate < 4000 || wi.rate > 192000) {
        log_printf("[SOUND] shutdown wav preload failed: unusable sample rate "
                   "%d Hz\n", wi.rate);
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }

    s->channels = wi.channels;
    s->bits = wi.bits;
    s->f32 = wi.f32;
    s->frame_bytes = (uint32_t)((wi.bits / 8) * wi.channels);
    s->data_left = wi.data_size;
    s->buf_len = 0;
    s->buf_pos = 0;
    s->failed = 0;

    if (vfs_stream_seek(&s->stream, wi.data_offset) != 0) {
        log_printf("[SOUND] shutdown wav preload failed: cannot seek to data\n");
        vfs_stream_close(&s->stream);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }

    /* 44.1 kHz / 48 kHz are kept untouched (audio_stream_open handles both);
     * every other rate is resampled so nothing ever plays at the wrong pitch. */
    uint32_t src_rate = (uint32_t)wi.rate;
    uint32_t out_rate = (src_rate == 44100u || src_rate == 48000u)
                            ? src_rate
                            : 44100u;

    bool truncated = false;
    uint32_t out_frames = 0;
    if (out_rate == src_rate) {
        short f[2];
        while (snd_src_next_frame(s, f)) {
            if (out_frames >= SND_PCM_MAX_FRAMES) {
                truncated = true;
                break;
            }
            snd_store_frame(out_frames, f[0], f[1]);
            out_frames++;
        }
    } else {
        out_frames = snd_resample_into_pcm(s, src_rate, out_rate, &truncated);
    }

    vfs_stream_close(&s->stream);
    s->failed = 0;

    if (out_frames == 0u) {
        log_printf("[SOUND] shutdown wav preload failed: no decodable frames in "
                   "%s\n", g_shutdown_wav);
        __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
        return;
    }
    if (truncated) {
        snd_fade_tail(out_frames);
    }

    g_power_frames = out_frames;
    g_power_rate = out_rate;
    __atomic_store_n(&g_preload_busy, 0, __ATOMIC_RELEASE);
    log_printf("[SOUND] shutdown wav preloaded: %s (%d Hz %dch %d-bit%s -> "
               "%u Hz stereo 16-bit, %u frames = %u bytes%s)\n",
               g_shutdown_wav, wi.rate, wi.channels, wi.bits,
               wi.f32 ? " f32" : "", out_rate, out_frames,
               out_frames * 4u, truncated ? ", truncated+faded" : "");
}

/* --- startup sound ----------------------------------------------------- */

static void snd_fire_startup(void) {
    if (g_shutting_down) return;
    if (g_scheme == PXE_SOUND_SILENT) return;
    if (g_scheme == PXE_SOUND_BEEPER) return; /* splash already chimed */

    /* WAV scheme from here on. Installer mode never probes audio hardware
     * (see audio_init), so at the moment the WAV would have played we fall
     * back to the beeper chord, exactly like the other failure reasons
     * (plan 6.3). */
    if (ui_install_mode_requested()) {
        log_printf("[SOUND] fallback to beeper: installer mode\n");
        speaker_boot_chord();
        return;
    }

    if (!audio_has_hardware()) {
        log_printf("[SOUND] fallback to beeper: no audio hardware\n");
        speaker_boot_chord();
        return;
    }
    if (!g_startup_wav[0]) {
        log_printf("[SOUND] fallback to beeper: no startup wav path\n");
        speaker_boot_chord();
        return;
    }

    int rc = audio_play_file(g_startup_wav);
    if (rc != 0) {
        const char* why = "wav decode/open failed";
        if (rc == -1) why = "invalid wav path";
        else if (rc == -2) why = "no audio hardware";
        log_printf("[SOUND] fallback to beeper: %s (%s)\n", why, g_startup_wav);
        speaker_boot_chord();
        return;
    }
    log_printf("[SOUND] startup wav playing: %s\n", g_startup_wav);
}

/* --- power sound ------------------------------------------------------- */

static void snd_draw_power_screen(int is_reboot) {
    if (!backbuffer) return;
    for (int y = 0; y < screen_h; y++) {
        for (int x = 0; x < screen_w; x++) {
            PUT_PIXEL(backbuffer, x, y, 0);
        }
    }
    /* UTF-8 escapes keep the glyph bytes independent of source encoding:
     *   "正在关机…" / "正在重启…" */
    const char* zh = is_reboot
        ? "\xE6\xAD\xA3\xE5\x9C\xA8\xE9\x87\x8D\xE5\x90\xAF\xE2\x80\xA6"
        : "\xE6\xAD\xA3\xE5\x9C\xA8\xE5\x85\xB3\xE6\x9C\xBA\xE2\x80\xA6";
    const char* en = is_reboot ? "Restarting..." : "Shutting down...";
    int en_w = 0;
    while (en[en_w]) en_w++;
    int zh_w = 5 * 16; /* 4 CJK ideographs + ellipsis, 16 px each */
    int ty = (screen_h - 40) / 2;
    font_draw_text(backbuffer, (screen_w - zh_w) / 2, ty, zh, 14);
    font_draw_text(backbuffer, (screen_w - en_w * 8) / 2, ty + 24, en, 14);
    copy_fullscreen_to_lfb(backbuffer);
    /* In Tier 2 the SVGA3D STDU scanout shows the GPU Back RT, not the CPU
     * backbuffer/LFB.  Present this shutdown screen through the GPU too so
     * the yellow "正在关机…" / "Shutting down..." hint stays visible. */
    if (wm_gpu_compositor_is_active()) {
        (void)wm_gpu_compositor_present_cpu_frame(backbuffer, screen_w, screen_h,
                                                  screen_pitch);
    }
}

static void snd_play_preloaded(int is_reboot) {
    uint32_t total = g_power_frames;
    int rate = (int)g_power_rate;

    if (audio_stream_open(rate, 2, 16, 0) != 0) {
        log_printf("[SOUND] fallback to beeper: audio stream open failed\n");
        snd_beeper_power(is_reboot);
        return;
    }

    /* Only hardware IRQs may interrupt this wait: the LAPIC timer keeps
     * calling audio_service_dma_irq() to refill DMA halves while the scheduler
     * refuses to switch threads because g_shutting_down is latched. */
    SND_IRQ_ENABLE();

    uint32_t fed = 0;
    uint64_t start_ns = cpu_monotonic_ns();
    uint64_t drain_start_ns = 0;
    uint64_t drain_cap_ns = 0;
    audio_timing_t tm;
    bool completed = false;

    for (;;) {
        while (fed < total) {
            uint32_t chunk = total - fed;
            if (chunk > SND_FEED_CHUNK_FRAMES) chunk = SND_FEED_CHUNK_FRAMES;
            int accepted = audio_feed_raw_pcm(&g_power_pcm[fed * 2u], chunk,
                                              rate, 2, 16, 0);
            if (accepted <= 0) break;
            fed += (uint32_t)accepted;
        }

        audio_poll();

        uint64_t now = cpu_monotonic_ns();
        if (fed >= total && audio_get_timing(&tm) == 0 && tm.queued_bytes == 0u) {
            if (drain_start_ns == 0) {
                uint64_t tail = (uint64_t)tm.dma_latency_us * 1000ULL;
                if (tail > SND_DRAIN_CAP_NS) tail = SND_DRAIN_CAP_NS;
                drain_cap_ns = tail + SND_DRAIN_MARGIN_NS;
                drain_start_ns = now;
            }
            if (tm.dma_latency_us == 0u || (now - drain_start_ns) >= drain_cap_ns) {
                completed = true;
                break;
            }
        }

        if ((now - start_ns) >= SND_POWER_TIMEOUT_NS) {
            log_printf("[SOUND] power wav hard timeout (6s): %u/%u frames fed\n",
                       fed, total);
            break;
        }

        SND_CPU_IDLE();
    }

    audio_stop();
    SND_IRQ_DISABLE();

    log_printf("[SOUND] power wav %s: %u frames at %d Hz\n",
               completed ? "finished" : "stopped",
               fed, rate);
}

/* --- public API -------------------------------------------------------- */

void sys_sound_init(void) {
    g_inited = true;
    g_scheme = (uint8_t)PXE_SOUND_WAV;
    g_volume = (uint8_t)SND_DEFAULT_VOLUME;
    snd_default_wav_path(g_startup_wav, sizeof(g_startup_wav), "startup.wav");
    snd_default_wav_path(g_shutdown_wav, sizeof(g_shutdown_wav), "shutdown.wav");
    g_power_frames = 0;
    g_power_rate = 0;
    g_startup_armed = false;
    g_startup_fired = false;
    g_startup_arm_ns = 0;
    g_startup_first_frame_ns = 0;

    /* Pre-read the committed sound scheme byte before any full settings load
     * has been relied upon (same helper the splash screen uses). */
    uint8_t peek = settings_peek_sound_scheme();
    if (peek <= (uint8_t)PXE_SOUND_SILENT) g_scheme = peek;

    const pxe_theme_desc_t* desc = settings_get_committed_theme();
    if (desc && desc->size == (uint16_t)sizeof(pxe_theme_desc_t) &&
        desc->version == PXE_THEME_DESC_VERSION) {
        if (desc->sound_scheme <= (uint8_t)PXE_SOUND_SILENT) {
            g_scheme = desc->sound_scheme;
        }
        if (desc->sound_volume <= 100u) g_volume = desc->sound_volume;
        snd_resolve_path(g_startup_wav, sizeof(g_startup_wav),
                         desc->startup_wav, "startup.wav");
        snd_resolve_path(g_shutdown_wav, sizeof(g_shutdown_wav),
                         desc->shutdown_wav, "shutdown.wav");
    }

    if (!ui_install_mode_requested()) {
        snd_apply_volume();
        snd_preload_shutdown();
    }

    log_printf("[SOUND] init: scheme=%s volume=%u startup=%s shutdown=%s "
               "power_pcm=%u frames@%u Hz\n",
               snd_scheme_name(g_scheme), (unsigned)g_volume,
               g_startup_wav, g_shutdown_wav,
               g_power_frames, g_power_rate);
}

void sys_sound_schedule_startup(void) {
    g_startup_armed = true;
    g_startup_fired = false;
    g_startup_first_frame_ns = 0;
    g_startup_arm_ns = cpu_monotonic_ns();
}

void sys_sound_on_first_frame(void) {
    if (g_startup_first_frame_ns == 0) {
        g_startup_first_frame_ns = cpu_monotonic_ns();
    }
}

void sys_sound_poll(void) {
    if (!g_inited || !g_startup_armed || g_startup_fired) return;
    if (g_shutting_down) {
        g_startup_armed = false;
        return;
    }

    uint64_t now = cpu_monotonic_ns();
    bool ready = false;
    if (g_startup_first_frame_ns != 0) {
        ready = (now - g_startup_first_frame_ns) >= SND_STARTUP_DELAY_NS;
    } else if (g_startup_arm_ns != 0) {
        /* The first frame was never reported; still fire after the deadline. */
        ready = (now - g_startup_arm_ns) >= SND_STARTUP_LATEST_NS;
    }
    if (!ready) return;

    g_startup_armed = false;
    g_startup_fired = true;
    snd_fire_startup();
}

void sys_sound_on_theme_commit(const pxe_theme_desc_t* desc) {
    if (!desc) return;
    if (desc->size != (uint16_t)sizeof(pxe_theme_desc_t)) return;
    if (desc->version != PXE_THEME_DESC_VERSION) return;

    if (desc->sound_scheme <= (uint8_t)PXE_SOUND_SILENT) {
        g_scheme = desc->sound_scheme;
    }
    if (desc->sound_volume <= 100u) g_volume = desc->sound_volume;
    snd_resolve_path(g_startup_wav, sizeof(g_startup_wav),
                     desc->startup_wav, "startup.wav");
    snd_resolve_path(g_shutdown_wav, sizeof(g_shutdown_wav),
                     desc->shutdown_wav, "shutdown.wav");

    if (!ui_install_mode_requested()) {
        snd_apply_volume();
        snd_preload_shutdown();
    }

    log_printf("[SOUND] theme commit: scheme=%s volume=%u shutdown_pcm=%u "
               "frames@%u Hz\n",
               snd_scheme_name(g_scheme), (unsigned)g_volume,
               g_power_frames, g_power_rate);
}

void sys_sound_play_power(int is_reboot) {
    if (g_scheme == PXE_SOUND_SILENT) {
        log_printf("[SOUND] power sound skipped: silent scheme\n");
        return;
    }
    if (g_scheme == PXE_SOUND_BEEPER) {
        snd_beeper_power(is_reboot);
        return;
    }

    /* WAV scheme below. */
    if (ui_install_mode_requested()) {
        log_printf("[SOUND] fallback to beeper: installer mode\n");
        snd_beeper_power(is_reboot);
        return;
    }
    if (!audio_has_hardware()) {
        log_printf("[SOUND] fallback to beeper: no audio hardware\n");
        snd_beeper_power(is_reboot);
        return;
    }
    if (g_power_frames == 0u || g_power_rate == 0u) {
        log_printf("[SOUND] fallback to beeper: shutdown wav not preloaded\n");
        snd_beeper_power(is_reboot);
        return;
    }

    snd_draw_power_screen(is_reboot);
    snd_play_preloaded(is_reboot);
    return;
}
