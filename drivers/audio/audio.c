// drivers/audio/audio.c - Unified 64-Bit Audio Engine, DSP & Stream Scheduler
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "audio.h"
#include "cdda_dec.h"
#include "cpu.h"
#include "driver.h"
#include "flac_dec.h"
#include "log.h"
#include "mp3_dec.h"
#include "pdv.h"
#include "spinlock.h"
#include "wav_dec.h"
#include "string.h"
#include "ui_compat.h"

#define DEC_NONE       0
#define DEC_WAV        1
#define DEC_FLAC       2
#define DEC_MP3        3
#define DEC_CDDA       4
#define DEC_EXT_STREAM 5

#define PCM_QUEUE_SIZE          1048576
#define PCM_QUEUE_SAMPLES       (PCM_QUEUE_SIZE / sizeof(short))
#define AUDIO_DMA_HALF_BYTES    32768
#define AUDIO_DMA_BUFFER_BYTES  65536
#define AUDIO_DMA_TOTAL_FRAMES  (AUDIO_DMA_BUFFER_BYTES / 4U)
#define AUDIO_LOWLAT_HALF_BYTES 8192
#define AUDIO_CACHE_TARGET_BYTES (PCM_QUEUE_SIZE - 131072U)

#define MAX_PDV_AUDIO_DRIVERS 8

static pdv_audio_driver_t  g_pdv_audio_drivers[MAX_PDV_AUDIO_DRIVERS];
static driver_descriptor_t g_pdv_audio_descs[MAX_PDV_AUDIO_DRIVERS];
static int g_pdv_audio_count = 0;

static const pdv_audio_driver_t* g_active_driver = 0;
static int g_audio_initialized = 0;
static char g_last_probe_status[96] = "No Audio Device";

static int audio_names_equal(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return *a == *b;
}

int audio_register_pdv_driver(const pdv_audio_driver_t* drv) {
    if (!drv || !drv->name || !drv->probe) return -1;

    int slot = -1;
    for (int i = 0; i < g_pdv_audio_count; i++) {
        if (audio_names_equal(g_pdv_audio_drivers[i].name, drv->name)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (g_pdv_audio_count >= MAX_PDV_AUDIO_DRIVERS) return -1;
        slot = g_pdv_audio_count++;
    }
    g_pdv_audio_drivers[slot] = *drv;
    g_pdv_audio_descs[slot].name     = g_pdv_audio_drivers[slot].name;
    g_pdv_audio_descs[slot].category = DRIVER_CATEGORY_AUDIO;
    g_pdv_audio_descs[slot].priority = g_pdv_audio_drivers[slot].priority;
    g_pdv_audio_descs[slot].probe    = g_pdv_audio_drivers[slot].probe;
    g_pdv_audio_descs[slot].start    = 0;
    g_pdv_audio_descs[slot].stop     = 0;

    return driver_register(&g_pdv_audio_descs[slot]);
}

void audio_set_probe_status(const char* status) {
    if (!status) return;
    size_t i = 0;
    while (status[i] && i + 1 < sizeof(g_last_probe_status)) {
        g_last_probe_status[i] = status[i];
        i++;
    }
    g_last_probe_status[i] = '\0';
}

static audio_state_t g_audio_state = AUDIO_STATE_STOPPED;
static audio_info_t g_audio_info;
static int g_active_dec = DEC_NONE;

static int g_master_volume = 85;
static int g_is_muted = 0;

static int audio_requested_volume(void) {
    return g_is_muted ? 0 : g_master_volume;
}

static short g_pcm_queue[PCM_QUEUE_SIZE / sizeof(short)];
static volatile unsigned int g_queue_read_idx = 0;
static volatile unsigned int g_queue_write_idx = 0;
static volatile unsigned int g_queue_bytes = 0;

static volatile uint64_t g_total_frames_played = 0;
static volatile uint64_t g_submitted_audio_frames = 0;
static volatile uint64_t g_dac_frames_played = 0;
static volatile unsigned int g_last_dma_frame_pos = 0;
static volatile uint32_t g_stream_underruns = 0;
static volatile int g_ext_low_latency = 0;
static volatile int g_eof_reached = 0;
static volatile int g_eof_stop_pending = 0;
static volatile int g_audio_dma_servicing = 0;
static volatile int g_audio_poll_active = 0;
static spinlock_t g_audio_lock = SPINLOCK_INIT;

/* Phase P1: Multi-channel software mixer (up to AUDIO_MIX_MAX_CHANNELS).
 * Each channel owns a 128 KiB stereo 16-bit PCM ring buffer (32768 frames,
 * ~743 ms @ 44.1 kHz = 4x HDA DMA halves) to prevent DMA-half underruns.
 * All resampling & gain math uses pure integer 16.16 fixed-point arithmetic
 * to comply with Ring 0 -mgeneral-regs-only. */
#define AUDIO_MIX_RING_FRAMES  32768u
#define AUDIO_MIX_RING_MASK    (AUDIO_MIX_RING_FRAMES - 1u)
#define AUDIO_MIX_RING_SAMPLES (AUDIO_MIX_RING_FRAMES * 2u)

typedef struct {
    int          in_use;
    int          primed;
    int          prebuf_waits;
    uint32_t     owner_pid;
    int          sample_rate;
    int          channels;
    int          bit_depth;
    int          volume;       /* 0..100 */
    int          muted;
    uint32_t     read_frame;
    uint32_t     write_frame;
    uint32_t     avail_frames;
    uint32_t     frac_16;      /* 16.16 sub-frame phase accumulator */
    uint64_t     played_frames;
    uint32_t     underrun_count;
    short        pcm[AUDIO_MIX_RING_SAMPLES];
} audio_mix_channel_t;

static audio_mix_channel_t g_mix_channels[AUDIO_MIX_MAX_CHANNELS];
static int g_mix_active_count = 0;

static inline short audio_clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (short)v;
}

static int audio_mix_active_channels_locked(short* out_buf, unsigned int out_frames, int hw_rate) {
    if (g_mix_active_count <= 0 || hw_rate <= 0) return 0;
    int mixed_any = 0;
    for (int c = 0; c < AUDIO_MIX_MAX_CHANNELS; c++) {
        audio_mix_channel_t* ch = &g_mix_channels[c];
        if (!ch->in_use) continue;
        if (ch->avail_frames == 0) {
            if (ch->primed) ch->underrun_count++;
            continue;
        }
        if (!ch->primed) {
            if (ch->avail_frames < out_frames && ch->prebuf_waits < 2) {
                ch->prebuf_waits++;
                continue;
            }
            ch->primed = 1;
        }
        mixed_any = 1;
        uint32_t step_16 = (uint32_t)(((uint64_t)(unsigned int)ch->sample_rate << 16) /
                                      (uint64_t)(unsigned int)hw_rate);
        if (step_16 == 0) step_16 = 65536u;
        int vol = ch->muted ? 0 : ch->volume;
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;

        for (unsigned int i = 0; i < out_frames; i++) {
            if (ch->avail_frames == 0) {
                ch->underrun_count++;
                break;
            }
            uint32_t r0 = ch->read_frame & AUDIO_MIX_RING_MASK;
            uint32_t r1 = (ch->avail_frames > 1u) ? ((ch->read_frame + 1u) & AUDIO_MIX_RING_MASK) : r0;
            int32_t frac = (int32_t)(ch->frac_16 & 0xFFFFu);

            int32_t l0 = ch->pcm[r0 * 2u];
            int32_t r0s = ch->pcm[r0 * 2u + 1u];
            int32_t l1 = ch->pcm[r1 * 2u];
            int32_t r1s = ch->pcm[r1 * 2u + 1u];

            int32_t sl = l0 + (((l1 - l0) * frac) >> 16);
            int32_t sr = r0s + (((r1s - r0s) * frac) >> 16);

            if (vol != 100) {
                sl = (sl * vol) / 100;
                sr = (sr * vol) / 100;
            }

            out_buf[i * 2u]      = audio_clamp_s16((int32_t)out_buf[i * 2u] + sl);
            out_buf[i * 2u + 1u] = audio_clamp_s16((int32_t)out_buf[i * 2u + 1u] + sr);

            uint32_t next_frac = ch->frac_16 + step_16;
            uint32_t adv = next_frac >> 16;
            ch->frac_16 = next_frac & 0xFFFFu;
            if (adv > 0) {
                if (adv > ch->avail_frames) adv = ch->avail_frames;
                ch->read_frame += adv;
                ch->avail_frames -= adv;
                ch->played_frames += adv;
            }
        }
    }
    return mixed_any;
}

static inline uint64_t audio_irq_save(void) {
    return spin_lock_irqsave(&g_audio_lock);
}

static inline void audio_irq_restore(uint64_t flags) {
    spin_unlock_irqrestore(&g_audio_lock, flags);
}

static void audio_update_dac_clock_locked(void) {
    if (!g_active_driver || !g_active_driver->is_present()) return;
    unsigned int cur_pos = g_active_driver->get_dma_frame_pos() % AUDIO_DMA_TOTAL_FRAMES;
    unsigned int delta = (cur_pos >= g_last_dma_frame_pos)
                             ? (cur_pos - g_last_dma_frame_pos)
                             : (AUDIO_DMA_TOTAL_FRAMES - g_last_dma_frame_pos + cur_pos);
    g_last_dma_frame_pos = cur_pos;
    if (g_audio_state == AUDIO_STATE_PLAYING && delta > 0) {
        g_dac_frames_played += (uint64_t)delta;
        if (g_dac_frames_played > g_submitted_audio_frames) {
            g_dac_frames_played = g_submitted_audio_frames;
        }
    }
}

static int audio_consume_queue_half(int half_idx, short* scratch_buf) {
    if (!g_active_driver || !scratch_buf || half_idx < 0 || half_idx > 1) {
        return 0;
    }

    uint64_t irq_flags = audio_irq_save();
    audio_update_dac_clock_locked();
    unsigned int avail_bytes = g_queue_bytes;
    int eof = g_eof_reached;
    int is_ext = (g_active_dec == DEC_EXT_STREAM);
    int has_mix = (g_mix_active_count > 0);
    int hw_rate = (g_audio_info.target_rate > 0) ? g_audio_info.target_rate : 44100;
    unsigned int half_samples = AUDIO_DMA_HALF_BYTES / sizeof(short);
    unsigned int half_frames = AUDIO_DMA_HALF_BYTES / 4u;

    if (avail_bytes >= AUDIO_DMA_HALF_BYTES) {
        unsigned int first_chunk = PCM_QUEUE_SAMPLES - g_queue_read_idx;
        if (first_chunk > half_samples) first_chunk = half_samples;
        memcpy(scratch_buf, &g_pcm_queue[g_queue_read_idx], first_chunk * sizeof(short));
        if (half_samples > first_chunk) {
            memcpy(&scratch_buf[first_chunk], &g_pcm_queue[0],
                   (half_samples - first_chunk) * sizeof(short));
        }
        g_queue_read_idx = (g_queue_read_idx + half_samples) & (PCM_QUEUE_SAMPLES - 1);
        g_queue_bytes -= AUDIO_DMA_HALF_BYTES;
        g_total_frames_played += half_frames;
        g_submitted_audio_frames += half_frames;
        if (has_mix) {
            (void)audio_mix_active_channels_locked(scratch_buf, half_frames, hw_rate);
        }
        audio_irq_restore(irq_flags);

        g_active_driver->write_half(half_idx, scratch_buf, AUDIO_DMA_HALF_BYTES);
        return 1;
    }

    if (avail_bytes > 0) {
        unsigned int avail_samples = avail_bytes / sizeof(short);
        unsigned int first_chunk = PCM_QUEUE_SAMPLES - g_queue_read_idx;
        if (first_chunk > avail_samples) first_chunk = avail_samples;
        memcpy(scratch_buf, &g_pcm_queue[g_queue_read_idx], first_chunk * sizeof(short));
        if (avail_samples > first_chunk) {
            memcpy(&scratch_buf[first_chunk], &g_pcm_queue[0],
                   (avail_samples - first_chunk) * sizeof(short));
        }
        for (unsigned int i = avail_samples; i < half_samples; i++) {
            scratch_buf[i] = 0;
        }
        g_queue_read_idx = (g_queue_read_idx + avail_samples) & (PCM_QUEUE_SAMPLES - 1);
        g_queue_bytes = 0;
        g_total_frames_played += (avail_samples / 2);
        g_submitted_audio_frames += (avail_samples / 2);
        if (has_mix) {
            (void)audio_mix_active_channels_locked(scratch_buf, half_frames, hw_rate);
        }
        audio_irq_restore(irq_flags);

        g_active_driver->write_half(half_idx, scratch_buf, AUDIO_DMA_HALF_BYTES);
        return 1;
    }

    if (has_mix) {
        memset(scratch_buf, 0, AUDIO_DMA_HALF_BYTES);
        int mixed = audio_mix_active_channels_locked(scratch_buf, half_frames, hw_rate);
        g_submitted_audio_frames += half_frames;
        audio_irq_restore(irq_flags);
        if (mixed) {
            g_active_driver->write_half(half_idx, scratch_buf, AUDIO_DMA_HALF_BYTES);
            return 1;
        }
        g_active_driver->silence_half(half_idx);
        return 0;
    }

    if (is_ext) {
        g_stream_underruns++;
    }
    audio_irq_restore(irq_flags);
    g_active_driver->silence_half(half_idx);
    return (!is_ext && eof) ? -1 : 0;
}

static unsigned char g_spectrum_bands[10] = {0};
static unsigned char g_vu_l = 0, g_vu_r = 0;

static inline unsigned int xorshift32(void) {
    static unsigned int seed = 0x12345678U;
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static inline short dither_s24_to_s16(int s24) {
    int r1 = (int)(xorshift32() & 0xFFU);
    int r2 = (int)(xorshift32() & 0xFFU);
    int dither = r1 - r2;
    int out = (s24 + dither) >> 8;
    if (out > 32767) return 32767;
    if (out < -32768) return -32768;
    return (short)out;
}

static inline int ieee754_to_s24(unsigned int bits) {
    int sign = (bits & 0x80000000U) ? -1 : 1;
    int exp = (int)((bits >> 23) & 0xFFU) - 127;
    unsigned int mant = (bits & 0x7FFFFFU) | 0x800000U;
    if (exp < -23) return 0;
    if (exp >= 0) return sign * 0x7FFFFF;
    return sign * (int)(mant >> (-exp));
}

static void my_strcpy(char* dest, const char* src) {
    while (*src) *dest++ = *src++;
    *dest = '\0';
}

static int my_strlen(const char* s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

void enable_fpu(void) {
    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ULL << 2);
    cr0 |=  (1ULL << 1);
    cr0 &= ~(1ULL << 3);
    cr0 |=  (1ULL << 5);
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0));

    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9);  // OSFXSR
    cr4 |= (1ULL << 10); // OSXMMEXCPT
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4));
}

void audio_init(void) {
    if (g_audio_initialized) return;
    g_audio_initialized = 1;

    enable_fpu();
    g_audio_state = AUDIO_STATE_STOPPED;
    g_active_dec = DEC_NONE;
    g_queue_read_idx = 0;
    g_queue_write_idx = 0;
    g_queue_bytes = 0;
    g_total_frames_played = 0;
    g_submitted_audio_frames = 0;
    g_dac_frames_played = 0;
    g_last_dma_frame_pos = 0;
    g_eof_reached = 0;
    if (g_master_volume < 0) g_master_volume = 0;
    if (g_master_volume > 100) g_master_volume = 100;

    for (int i = 0; i < 10; i++) g_spectrum_bands[i] = 0;
    g_vu_l = 0;
    g_vu_r = 0;

    g_active_driver = 0;
    if (ui_install_mode_requested()) {
        audio_set_probe_status("Disabled (Installer Mode)");
        log_printf("[AUDIO] Installer mode: skipping audio driver probe.\n");
        return;
    }
    driver_probe_category(DRIVER_CATEGORY_AUDIO);

    for (int i = 0; i < g_pdv_audio_count; i++) {
        if (driver_is_active(DRIVER_CATEGORY_AUDIO,
                             g_pdv_audio_drivers[i].name)) {
            g_active_driver = &g_pdv_audio_drivers[i];
            break;
        }
    }

    if (g_active_driver) {
        int v = audio_requested_volume();
        g_active_driver->set_volume(v, v);
    }
}

int audio_has_hardware(void) {
    if (!g_audio_initialized) audio_init();
    return (g_active_driver != 0 && g_active_driver->is_present());
}

const char* audio_get_hardware_name(void) {
    if (!g_audio_initialized) audio_init();
    if (g_active_driver) {
        return g_active_driver->get_name();
    }
    return "No Audio Device";
}

const char* audio_get_probe_status(void) {
    if (!g_audio_initialized) audio_init();
    if (g_active_driver) return g_active_driver->get_name();
    return g_last_probe_status;
}

void audio_flush_queue(void) {
    uint64_t irq_flags = audio_irq_save();
    g_queue_read_idx = 0;
    g_queue_write_idx = 0;
    g_queue_bytes = 0;
    audio_irq_restore(irq_flags);
}

int audio_feed_raw_pcm(const void* samples, unsigned int sample_count,
                       int src_rate, int src_channels, int src_bits,
                       int src_float) {
    if (!samples || sample_count == 0) return 0;

    int target_rate = g_audio_info.target_rate;
    if (target_rate <= 0) target_rate = 44100;

    int decimation_ratio = 1;
    if (src_rate >= target_rate * 4) {
        decimation_ratio = 4;
    } else if (src_rate >= target_rate * 2) {
        decimation_ratio = 2;
    }

    if (decimation_ratio == 1 && src_bits == 16 && src_channels == 2 &&
        !src_float) {
        const short* src_s16 = (const short*)samples;
        uint64_t irq_flags = audio_irq_save();
        unsigned int space_frames = (PCM_QUEUE_SIZE - g_queue_bytes) / 4;
        unsigned int to_copy =
            (sample_count < space_frames) ? sample_count : space_frames;
        unsigned int samples_to_copy = to_copy * 2;
        unsigned int first_chunk = PCM_QUEUE_SAMPLES - g_queue_write_idx;
        if (first_chunk > samples_to_copy) first_chunk = samples_to_copy;
        memcpy(&g_pcm_queue[g_queue_write_idx], src_s16, first_chunk * sizeof(short));
        if (samples_to_copy > first_chunk) {
            memcpy(&g_pcm_queue[0], &src_s16[first_chunk],
                   (samples_to_copy - first_chunk) * sizeof(short));
        }
        g_queue_write_idx = (g_queue_write_idx + samples_to_copy) & (PCM_QUEUE_SAMPLES - 1);
        g_queue_bytes += to_copy * 4;
        audio_irq_restore(irq_flags);
        return (int)to_copy;
    }

    if (decimation_ratio == 2 && src_bits == 16 && src_channels == 2 &&
        !src_float) {
        const short* src_s16 = (const short*)samples;
        uint64_t irq_flags = audio_irq_save();
        unsigned int space_frames = (PCM_QUEUE_SIZE - g_queue_bytes) / 4;
        unsigned int out_frames = sample_count / 2;
        unsigned int to_copy =
            (out_frames < space_frames) ? out_frames : space_frames;
        for (unsigned int i = 0; i < to_copy; i++) {
            unsigned int idx = i * 4;
            short l = (short)(((int)src_s16[idx] + (int)src_s16[idx + 2]) >> 1);
            short r = (short)(((int)src_s16[idx + 1] + (int)src_s16[idx + 3]) >> 1);
            unsigned int w_idx = g_queue_write_idx;
            g_pcm_queue[w_idx] = l;
            g_pcm_queue[w_idx + 1] = r;
            g_queue_write_idx = (w_idx + 2) & (PCM_QUEUE_SAMPLES - 1);
            g_queue_bytes += 4;
        }
        audio_irq_restore(irq_flags);
        return (int)(to_copy * 2);
    }

    if (decimation_ratio == 4 && src_bits == 16 && src_channels == 2 &&
        !src_float) {
        const short* src_s16 = (const short*)samples;
        uint64_t irq_flags = audio_irq_save();
        unsigned int space_frames = (PCM_QUEUE_SIZE - g_queue_bytes) / 4;
        unsigned int out_frames = sample_count / 4;
        unsigned int to_copy =
            (out_frames < space_frames) ? out_frames : space_frames;
        for (unsigned int i = 0; i < to_copy; i++) {
            unsigned int idx = i * 8;
            int sum_l = (int)src_s16[idx] + (int)src_s16[idx + 2] +
                        (int)src_s16[idx + 4] + (int)src_s16[idx + 6];
            int sum_r = (int)src_s16[idx + 1] + (int)src_s16[idx + 3] +
                        (int)src_s16[idx + 5] + (int)src_s16[idx + 7];
            unsigned int w_idx = g_queue_write_idx;
            g_pcm_queue[w_idx] = (short)(sum_l >> 2);
            g_pcm_queue[w_idx + 1] = (short)(sum_r >> 2);
            g_queue_write_idx = (w_idx + 2) & (PCM_QUEUE_SAMPLES - 1);
            g_queue_bytes += 4;
        }
        audio_irq_restore(irq_flags);
        return (int)(to_copy * 4);
    }

    const unsigned char* src_bytes = (const unsigned char*)samples;
    int bytes_per_sample = (src_bits + 7) / 8;
    int frame_size = bytes_per_sample * src_channels;
    unsigned int produced_frames = 0;

    for (unsigned int i = 0; i < sample_count;
         i += (unsigned int)decimation_ratio) {
        const unsigned char* p = src_bytes + i * (unsigned int)frame_size;
        int s24_l = 0, s24_r = 0;

        if (src_float && src_bits == 32) {
            unsigned int u_l = *(const unsigned int*)p;
            s24_l = ieee754_to_s24(u_l);
            s24_r = (src_channels > 1)
                        ? ieee754_to_s24(*(const unsigned int*)(p + 4))
                        : s24_l;
        } else if (src_bits == 16) {
            s24_l = *(const short*)p << 8;
            s24_r = (src_channels > 1) ? (*(const short*)(p + 2) << 8) : s24_l;
        } else if (src_bits == 24) {
            s24_l = (int)(((unsigned int)p[0]) |
                          ((unsigned int)p[1] << 8) |
                          ((unsigned int)(signed char)p[2] << 16));
            s24_r = (src_channels > 1)
                        ? (int)(((unsigned int)p[3]) |
                                ((unsigned int)p[4] << 8) |
                                ((unsigned int)(signed char)p[5] << 16))
                        : s24_l;
        } else if (src_bits == 32) {
            s24_l = *(const int*)p >> 8;
            s24_r = (src_channels > 1) ? (*(const int*)(p + 4) >> 8) : s24_l;
        } else if (src_bits == 8) {
            s24_l = ((int)p[0] - 128) << 16;
            s24_r = (src_channels > 1) ? (((int)p[1] - 128) << 16) : s24_l;
        }

        short s16_l = dither_s24_to_s16(s24_l);
        short s16_r = dither_s24_to_s16(s24_r);

        uint64_t irq_flags = audio_irq_save();
        if (g_queue_bytes + 4 > PCM_QUEUE_SIZE) {
            audio_irq_restore(irq_flags);
            break;
        }
        unsigned int w_idx = g_queue_write_idx;
        g_pcm_queue[w_idx] = s16_l;
        g_pcm_queue[w_idx + 1] = s16_r;
        g_queue_write_idx = (w_idx + 2) & (PCM_QUEUE_SAMPLES - 1);
        g_queue_bytes += 4;
        audio_irq_restore(irq_flags);
        produced_frames++;
    }

    return (int)produced_frames;
}

int audio_play_file(const char* filepath) {
    if (!filepath || !filepath[0]) return -1;

    enable_fpu();
    audio_stop();

    if (!audio_has_hardware()) {
        return -2;
    }

    int len = my_strlen(filepath);
    char ext[5] = {0};
    int dot_pos = -1;
    for (int i = len - 1; i >= 0 && i >= len - 5; i--) {
        if (filepath[i] == '.') {
            dot_pos = i;
            break;
        }
    }
    if (dot_pos >= 0) {
        int k = 0;
        for (int i = dot_pos + 1; i < len && k < 4; i++) {
            char c = filepath[i];
            if (c >= 'A' && c <= 'Z') c += 32;
            ext[k++] = c;
        }
        ext[k] = '\0';
    }

    int open_ok = -1;
    g_audio_info.title[0] = '\0';
    g_audio_info.current_time_s = 0;
    g_total_frames_played = 0;
    g_submitted_audio_frames = 0;
    g_dac_frames_played = 0;
    g_last_dma_frame_pos = 0;
    g_eof_reached = 0;

    if (ext[0] == 'w' && ext[1] == 'a' && ext[2] == 'v') {
        wav_info_t wi;
        open_ok = wav_dec_open(filepath, &wi);
        if (open_ok == 0) {
            g_active_dec = DEC_WAV;
            g_audio_info.sample_rate = wi.sample_rate;
            g_audio_info.channels = wi.channels;
            g_audio_info.bit_depth = wi.bit_depth;
            g_audio_info.is_float = wi.is_float;
            g_audio_info.total_duration_s = (int)wi.duration_s;
            g_audio_info.bitrate_kbps =
                (wi.sample_rate * wi.channels * wi.bit_depth) / 1000;
            g_audio_info.is_vbr = 0;
            my_strcpy(g_audio_info.title, filepath);
        }
    } else if (ext[0] == 'f' && ext[1] == 'l' &&
               ext[2] == 'a' && ext[3] == 'c') {
        flac_info_t fi;
        open_ok = flac_dec_open(filepath, &fi);
        if (open_ok == 0) {
            g_active_dec = DEC_FLAC;
            g_audio_info.sample_rate = fi.sample_rate;
            g_audio_info.channels = 2;
            g_audio_info.bit_depth = 16;
            g_audio_info.is_float = 0;
            g_audio_info.total_duration_s = (int)fi.duration_s;
            g_audio_info.bitrate_kbps = 0;
            g_audio_info.is_vbr = 1;
            if (fi.title[0]) my_strcpy(g_audio_info.title, fi.title);
            else my_strcpy(g_audio_info.title, filepath);
        }
    } else if (ext[0] == 'm' && ext[1] == 'p' && ext[2] == '3') {
        mp3_info_t mi;
        open_ok = mp3_dec_open(filepath, &mi);
        if (open_ok == 0) {
            g_active_dec = DEC_MP3;
            g_audio_info.sample_rate = mi.sample_rate;
            g_audio_info.channels = 2;
            g_audio_info.bit_depth = 16;
            g_audio_info.is_float = 0;
            g_audio_info.total_duration_s = mi.duration_s;
            g_audio_info.bitrate_kbps = mi.bitrate_kbps;
            g_audio_info.is_vbr = mi.is_vbr;
            if (mi.title[0]) my_strcpy(g_audio_info.title, mi.title);
            else my_strcpy(g_audio_info.title, filepath);
        }
    } else if (ext[0] == 'c' && ext[1] == 'd' && ext[2] == 'a') {
        cdda_info_t ci;
        open_ok = cdda_dec_open(filepath, &ci);
        if (open_ok == 0) {
            g_active_dec = DEC_CDDA;
            g_audio_info.sample_rate = ci.sample_rate;
            g_audio_info.channels = ci.channels;
            g_audio_info.bit_depth = ci.bit_depth;
            g_audio_info.is_float = 0;
            g_audio_info.total_duration_s = (int)ci.duration_s;
            g_audio_info.bitrate_kbps = 1411;
            g_audio_info.is_vbr = 0;
            if (ci.title[0]) my_strcpy(g_audio_info.title, ci.title);
            else my_strcpy(g_audio_info.title, filepath);
        }
    }

    if (open_ok != 0) {
        g_active_dec = DEC_NONE;
        return -3;
    }

    int srate = g_audio_info.sample_rate;
    if (srate % 44100 == 0 || srate == 22050 || srate == 11025) {
        g_audio_info.target_rate = 44100;
        if (g_active_driver) g_active_driver->set_format(44100, 16, 1);
    } else {
        g_audio_info.target_rate = 48000;
        if (g_active_driver) g_active_driver->set_format(48000, 16, 1);
    }

    audio_flush_queue();
    g_total_frames_played = 0;
    g_submitted_audio_frames = 0;
    g_dac_frames_played = 0;
    g_last_dma_frame_pos = 0;
    g_eof_reached = 0;
    g_eof_stop_pending = 0;

    if (g_active_driver) {
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
    }

    static unsigned char dec_temp_buf[16384] __attribute__((aligned(16)));
    for (int pre = 0;
         pre < 32 && g_queue_bytes < AUDIO_DMA_HALF_BYTES && !g_eof_reached;
         pre++) {
        int samples_read = 0;
        if (g_active_dec == DEC_WAV) {
            samples_read = wav_dec_read_samples(dec_temp_buf, 2048);
        } else if (g_active_dec == DEC_FLAC) {
            samples_read = flac_dec_read_samples(dec_temp_buf, 4096);
        } else if (g_active_dec == DEC_MP3) {
            samples_read = mp3_dec_read_samples(dec_temp_buf, 1152);
        } else if (g_active_dec == DEC_CDDA) {
            samples_read = cdda_dec_read_samples(dec_temp_buf, 2048);
        }

        if (samples_read > 0) {
            audio_feed_raw_pcm(dec_temp_buf, (unsigned int)samples_read,
                               g_audio_info.sample_rate,
                               g_audio_info.channels,
                               g_audio_info.bit_depth,
                               g_audio_info.is_float);
        } else {
            if (samples_read < 0) g_eof_reached = 1;
            break;
        }
    }

    if (g_queue_bytes >= AUDIO_DMA_HALF_BYTES) {
        static short dma_copy_buf[AUDIO_DMA_HALF_BYTES / sizeof(short)] __attribute__((aligned(16)));
        audio_consume_queue_half(0, dma_copy_buf);
    }

    for (int pre = 0;
         pre < 32 && g_queue_bytes < AUDIO_DMA_HALF_BYTES && !g_eof_reached;
         pre++) {
        int samples_read = 0;
        if (g_active_dec == DEC_WAV) {
            samples_read = wav_dec_read_samples(dec_temp_buf, 2048);
        } else if (g_active_dec == DEC_FLAC) {
            samples_read = flac_dec_read_samples(dec_temp_buf, 4096);
        } else if (g_active_dec == DEC_MP3) {
            samples_read = mp3_dec_read_samples(dec_temp_buf, 1152);
        } else if (g_active_dec == DEC_CDDA) {
            samples_read = cdda_dec_read_samples(dec_temp_buf, 2048);
        }

        if (samples_read > 0) {
            audio_feed_raw_pcm(dec_temp_buf, (unsigned int)samples_read,
                               g_audio_info.sample_rate,
                               g_audio_info.channels,
                               g_audio_info.bit_depth,
                               g_audio_info.is_float);
        } else {
            if (samples_read < 0) g_eof_reached = 1;
            break;
        }
    }

    if (g_queue_bytes >= AUDIO_DMA_HALF_BYTES) {
        static short dma_copy_buf[AUDIO_DMA_HALF_BYTES / sizeof(short)] __attribute__((aligned(16)));
        audio_consume_queue_half(1, dma_copy_buf);
    }

    g_total_frames_played = 0;
    g_submitted_audio_frames = (AUDIO_DMA_HALF_BYTES / 4U) * 2U;
    g_dac_frames_played = 0;
    g_last_dma_frame_pos = 0;

    /* Pre-decode a short cushion (2 DMA halves) so track open returns promptly
     * on slow optical/removable drives; audio_poll() tops up to target cache. */
    for (int pre = 0;
         pre < 32 && g_queue_bytes < (AUDIO_DMA_HALF_BYTES * 2U) &&
         !g_eof_reached;
         pre++) {
        int samples_read = 0;
        if (g_active_dec == DEC_WAV) {
            samples_read = wav_dec_read_samples(dec_temp_buf, 2048);
        } else if (g_active_dec == DEC_FLAC) {
            samples_read = flac_dec_read_samples(dec_temp_buf, 4096);
        } else if (g_active_dec == DEC_MP3) {
            samples_read = mp3_dec_read_samples(dec_temp_buf, 1152);
        } else if (g_active_dec == DEC_CDDA) {
            samples_read = cdda_dec_read_samples(dec_temp_buf, 2048);
        }

        if (samples_read > 0) {
            audio_feed_raw_pcm(dec_temp_buf, (unsigned int)samples_read,
                               g_audio_info.sample_rate,
                               g_audio_info.channels,
                               g_audio_info.bit_depth,
                               g_audio_info.is_float);
        } else {
            if (samples_read < 0) g_eof_reached = 1;
            break;
        }
    }

    g_audio_state = AUDIO_STATE_PLAYING;
    if (g_active_driver) {
        int volume = audio_requested_volume();
        g_active_driver->set_volume(volume, volume);
        g_active_driver->start_dma();
    }

    return 0;
}

void audio_pause(void) {
    if (g_audio_state == AUDIO_STATE_PLAYING) {
        g_audio_state = AUDIO_STATE_PAUSED;
        if (g_active_driver) {
            g_active_driver->pause_dma(1);
            g_active_driver->set_volume(0, 0);
        }
        for (int i = 0; i < 10; i++) g_spectrum_bands[i] = 0;
        g_vu_l = 0;
        g_vu_r = 0;
    }
}

void audio_resume(void) {
    if (g_audio_state == AUDIO_STATE_PAUSED) {
        if (g_active_driver) {
            int volume = audio_requested_volume();
            g_active_driver->set_volume(volume, volume);
            g_active_driver->pause_dma(0);
        }
        g_audio_state = AUDIO_STATE_PLAYING;
    }
}

void audio_stop(void) {
    if (g_audio_state != AUDIO_STATE_STOPPED) {
        if (g_active_driver) g_active_driver->stop_dma();
        g_audio_state = AUDIO_STATE_STOPPED;
        if (g_active_driver) {
            int volume = audio_requested_volume();
            g_active_driver->set_volume(volume, volume);
        }
    }
    if (g_active_dec == DEC_WAV) wav_dec_close();
    else if (g_active_dec == DEC_FLAC) flac_dec_close();
    else if (g_active_dec == DEC_MP3) mp3_dec_close();
    else if (g_active_dec == DEC_CDDA) cdda_dec_close();

    g_active_dec = DEC_NONE;
    audio_flush_queue();
    {
        uint64_t f = audio_irq_save();
        g_total_frames_played = 0;
        g_submitted_audio_frames = 0;
        g_dac_frames_played = 0;
        g_last_dma_frame_pos = 0;
        g_stream_underruns = 0;
        g_ext_low_latency = 0;
        g_eof_reached = 0;
        g_eof_stop_pending = 0;
        audio_irq_restore(f);
    }
    for (int i = 0; i < 10; i++) g_spectrum_bands[i] = 0;
    g_vu_l = 0;
    g_vu_r = 0;
}

int audio_stream_open(int sample_rate, int channels, int bit_depth, int low_latency) {
    enable_fpu();
    audio_stop();

    if (!audio_has_hardware() || !g_active_driver) {
        return -2;
    }

    if (sample_rate <= 0) sample_rate = 48000;
    if (channels < 1 || channels > 2) channels = 2;
    if (bit_depth != 8 && bit_depth != 16 && bit_depth != 24 && bit_depth != 32) {
        bit_depth = 16;
    }

    int target_rate = 48000;
    if ((sample_rate % 44100 == 0) || sample_rate == 22050 || sample_rate == 11025) {
        target_rate = 44100;
    }

    memset(&g_audio_info, 0, sizeof(g_audio_info));
    g_audio_info.sample_rate = sample_rate;
    g_audio_info.channels = channels;
    g_audio_info.bit_depth = bit_depth;
    g_audio_info.is_float = 0;
    g_audio_info.target_rate = target_rate;
    g_audio_info.bitrate_kbps = (sample_rate * channels * bit_depth) / 1000;
    my_strcpy(g_audio_info.title, "Audio Stream");

    g_active_dec = DEC_EXT_STREAM;
    g_ext_low_latency = low_latency ? 1 : 0;

    g_active_driver->set_format(target_rate, 16, 1);
    audio_flush_queue();
    g_active_driver->silence_half(0);
    g_active_driver->silence_half(1);

    uint64_t flags = audio_irq_save();
    g_total_frames_played = 0;
    g_submitted_audio_frames = 0;
    g_dac_frames_played = 0;
    g_stream_underruns = 0;
    g_eof_reached = 0;
    g_eof_stop_pending = 0;
    g_last_dma_frame_pos = 0;
    audio_irq_restore(flags);

    g_audio_state = AUDIO_STATE_PLAYING;
    int volume = audio_requested_volume();
    g_active_driver->set_volume(volume, volume);
    g_active_driver->start_dma();

    flags = audio_irq_save();
    g_last_dma_frame_pos = g_active_driver->get_dma_frame_pos() % AUDIO_DMA_TOTAL_FRAMES;
    audio_irq_restore(flags);

    log_printf("[AUD ] External PCM stream opened: %d Hz %dch %dbit -> HW %d Hz%s\n",
               sample_rate, channels, bit_depth, target_rate,
               g_ext_low_latency ? " (low-latency)" : "");
    return 0;
}

void audio_stream_flush(void) {
    uint64_t flags = audio_irq_save();
    g_queue_read_idx = 0;
    g_queue_write_idx = 0;
    g_queue_bytes = 0;
    g_total_frames_played = 0;
    g_submitted_audio_frames = 0;
    g_dac_frames_played = 0;
    g_stream_underruns = 0;
    g_eof_reached = 0;
    g_eof_stop_pending = 0;
    audio_irq_restore(flags);

    if (g_active_driver && g_active_driver->is_present()) {
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
        flags = audio_irq_save();
        g_last_dma_frame_pos = g_active_driver->get_dma_frame_pos() % AUDIO_DMA_TOTAL_FRAMES;
        audio_irq_restore(flags);
    }
    g_audio_info.current_time_s = 0;
}

int audio_get_timing(audio_timing_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    uint64_t flags = audio_irq_save();
    audio_update_dac_clock_locked();
    uint64_t now_ns = cpu_monotonic_ns();
    uint32_t rate = (g_audio_info.target_rate > 0)
                        ? (uint32_t)g_audio_info.target_rate
                        : 48000U;
    uint64_t played = g_dac_frames_played;
    uint64_t submitted = g_submitted_audio_frames;
    uint32_t qbytes = g_queue_bytes;
    uint32_t underruns = g_stream_underruns;
    uint32_t state = (uint32_t)g_audio_state;
    audio_irq_restore(flags);

    uint64_t dma_rem_frames = (submitted > played) ? (submitted - played) : 0ULL;
    out->played_frames = played;
    out->played_us = (played * 1000000ULL) / (uint64_t)rate;
    out->monotonic_ns = now_ns;
    out->sample_rate = rate;
    out->queued_bytes = qbytes;
    out->queued_us = (uint32_t)(((uint64_t)(qbytes / 4U) * 1000000ULL) / (uint64_t)rate);
    out->dma_latency_us = (uint32_t)((dma_rem_frames * 1000000ULL) / (uint64_t)rate);
    out->queue_capacity = PCM_QUEUE_SIZE;
    out->underrun_count = underruns;
    out->state = state;
    return 0;
}

void audio_seek_sec(unsigned int seconds) {
    if (g_active_dec == DEC_NONE) return;

    enable_fpu();

    if (g_active_dec == DEC_WAV) wav_dec_seek(seconds);
    else if (g_active_dec == DEC_FLAC) flac_dec_seek(seconds);
    else if (g_active_dec == DEC_MP3) mp3_dec_seek(seconds);
    else if (g_active_dec == DEC_CDDA) cdda_dec_seek(seconds);

    audio_flush_queue();
    if (g_active_driver) {
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
    }
    g_audio_info.current_time_s = (int)seconds;
    g_total_frames_played =
        (uint64_t)seconds * (uint64_t)(unsigned int)g_audio_info.target_rate;
    g_submitted_audio_frames = g_total_frames_played;
    g_dac_frames_played = g_total_frames_played;
    g_eof_reached = 0;

    static unsigned char dec_temp_buf[16384];
    for (int pre = 0;
         pre < 16 && g_queue_bytes < AUDIO_DMA_HALF_BYTES && !g_eof_reached;
         pre++) {
        int samples_read = 0;
        if (g_active_dec == DEC_WAV) {
            samples_read = wav_dec_read_samples(dec_temp_buf, 2048);
        } else if (g_active_dec == DEC_FLAC) {
            samples_read = flac_dec_read_samples(dec_temp_buf, 4096);
        } else if (g_active_dec == DEC_MP3) {
            samples_read = mp3_dec_read_samples(dec_temp_buf, 1152);
        } else if (g_active_dec == DEC_CDDA) {
            samples_read = cdda_dec_read_samples(dec_temp_buf, 2048);
        }

        if (samples_read > 0) {
            audio_feed_raw_pcm(dec_temp_buf, (unsigned int)samples_read,
                               g_audio_info.sample_rate,
                               g_audio_info.channels,
                               g_audio_info.bit_depth,
                               g_audio_info.is_float);
        } else if (samples_read < 0) {
            g_eof_reached = 1;
            break;
        }
    }
}

audio_state_t audio_get_state(void) {
    return g_audio_state;
}

const char* audio_get_title(void) {
    return g_audio_info.title;
}

unsigned int audio_get_position_sec(void) {
    return (unsigned int)g_audio_info.current_time_s;
}

unsigned int audio_get_duration_sec(void) {
    return (unsigned int)g_audio_info.total_duration_s;
}

void audio_set_time(int current_s) {
    if (current_s >= 0) {
        g_audio_info.current_time_s = current_s;
    }
}

void audio_set_bitrate(int kbps, int is_vbr) {
    g_audio_info.bitrate_kbps = kbps;
    g_audio_info.is_vbr = is_vbr;
}

void audio_set_volume(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    g_master_volume = vol;
    if (g_is_muted) {
        g_is_muted = 0;
    }
    if (g_active_driver) {
        int v = (g_audio_state == AUDIO_STATE_PAUSED)
                    ? 0
                    : audio_requested_volume();
        g_active_driver->set_volume(v, v);
    }
}

int audio_get_volume(void) {
    return g_is_muted ? 0 : g_master_volume;
}

int audio_get_master_volume(void) {
    return g_master_volume;
}

void audio_set_muted(int muted) {
    g_is_muted = muted ? 1 : 0;
    if (g_active_driver) {
        int v = (g_audio_state == AUDIO_STATE_PAUSED)
                    ? 0
                    : audio_requested_volume();
        g_active_driver->set_volume(v, v);
    }
}

void audio_toggle_mute(void) {
    g_is_muted = !g_is_muted;
    if (g_active_driver) {
        int v = (g_audio_state == AUDIO_STATE_PAUSED)
                    ? 0
                    : audio_requested_volume();
        g_active_driver->set_volume(v, v);
    }
}

int audio_is_muted(void) {
    return g_is_muted;
}

const audio_info_t* audio_get_info(void) {
    return &g_audio_info;
}

int audio_is_playing(void) {
    return g_audio_state == AUDIO_STATE_PLAYING &&
           g_active_driver != 0 &&
           g_active_driver->is_present();
}

void audio_service_dma_irq(void) {
    if (g_audio_state != AUDIO_STATE_PLAYING || !g_active_driver) return;
    if (!g_active_driver->is_present()) return;

    uint64_t irq_flags = audio_irq_save();
    if (g_audio_dma_servicing || g_eof_stop_pending) {
        audio_irq_restore(irq_flags);
        return;
    }
    g_audio_dma_servicing = 1;
    audio_irq_restore(irq_flags);

    int half_needed = g_active_driver->poll_half_needed();
    if (half_needed >= 0) {
        static short irq_service_buf[AUDIO_DMA_HALF_BYTES / sizeof(short)]
            __attribute__((aligned(16)));
        int fill_rc = audio_consume_queue_half(half_needed, irq_service_buf);
        if (fill_rc < 0) {
            g_active_driver->silence_half(1 - half_needed);
            g_eof_stop_pending = 1;
        } else {
            int tr = g_audio_info.target_rate;
            if (tr > 0) {
                int sec = (int)(g_total_frames_played / (uint64_t)(unsigned int)tr);
                if (g_audio_info.total_duration_s > 0 &&
                    sec > g_audio_info.total_duration_s) {
                    sec = g_audio_info.total_duration_s;
                }
                g_audio_info.current_time_s = sec;
            }
        }
    }

    g_audio_dma_servicing = 0;
}

int audio_handle_dma_half_irq(int half_idx) {
    if (g_audio_state != AUDIO_STATE_PLAYING || !g_active_driver) return -1;
    if (half_idx < 0 || half_idx > 1) return -1;

    /* Dedicated IRQ-only scratch buffer using integer copies (no FPU/VFS in ISR). */
    static short irq_dma_copy_buf[AUDIO_DMA_HALF_BYTES / sizeof(short)] __attribute__((aligned(16)));
    int status = audio_consume_queue_half(half_idx, irq_dma_copy_buf);

    int tr = g_audio_info.target_rate;
    if (tr > 0) {
        int sec = (int)(g_total_frames_played / (uint64_t)(unsigned int)tr);
        if (g_audio_info.total_duration_s > 0 &&
            sec > g_audio_info.total_duration_s) {
            sec = g_audio_info.total_duration_s;
        }
        g_audio_info.current_time_s = sec;
    }

    if (status < 0) {
        g_eof_stop_pending = 1;
        return 1;
    }
    return 0;
}

void audio_poll(void) {
    if (g_audio_state != AUDIO_STATE_PLAYING) return;
    if (!audio_has_hardware() || !g_active_driver) return;

    uint64_t poll_flags = audio_irq_save();
    if (g_audio_poll_active) {
        audio_irq_restore(poll_flags);
        return;
    }
    g_audio_poll_active = 1;
    audio_irq_restore(poll_flags);

    if (g_eof_stop_pending) {
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
        audio_stop();
        g_audio_poll_active = 0;
        return;
    }

    enable_fpu();

    if (g_active_dec != DEC_EXT_STREAM) {
        int dec_count = 0;
        int max_dec = 0;
        if (g_queue_bytes < (AUDIO_DMA_HALF_BYTES * 8U)) {
            max_dec = 16;
        } else if (g_queue_bytes < AUDIO_CACHE_TARGET_BYTES) {
            max_dec = 8;
        }
        static unsigned char dec_temp_buf[16384] __attribute__((aligned(16)));
        while (!g_eof_reached && g_queue_bytes < (PCM_QUEUE_SIZE - 32768) &&
               dec_count < max_dec) {
            dec_count++;
            int samples_read = 0;

            if (g_active_dec == DEC_WAV) {
                samples_read = wav_dec_read_samples(dec_temp_buf, 2048);
            } else if (g_active_dec == DEC_FLAC) {
                samples_read = flac_dec_read_samples(dec_temp_buf, 4096);
            } else if (g_active_dec == DEC_MP3) {
                samples_read = mp3_dec_read_samples(dec_temp_buf, 1152);
            } else if (g_active_dec == DEC_CDDA) {
                samples_read = cdda_dec_read_samples(dec_temp_buf, 2048);
            }

            if (samples_read > 0) {
                audio_feed_raw_pcm(dec_temp_buf, (unsigned int)samples_read,
                                   g_audio_info.sample_rate,
                                   g_audio_info.channels,
                                   g_audio_info.bit_depth,
                                   g_audio_info.is_float);
            } else if (samples_read < 0) {
                g_eof_reached = 1;
                break;
            } else {
                break;
            }
        }
    }

    audio_service_dma_irq();
    if (g_eof_stop_pending) {
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
        audio_stop();
        g_audio_poll_active = 0;
        return;
    }

    unsigned int frame = g_active_driver->get_dma_frame_pos();
    unsigned int total_dma_samples = AUDIO_DMA_BUFFER_BYTES / sizeof(short);
    unsigned int sample_offset = (frame * 2) % total_dma_samples;
    const short* dma_samples = (const short*)g_active_driver->get_dma_buffer();
    if (dma_samples) {
        int peak_l = 0, peak_r = 0;
        int band_acc[10] = {0};

        for (int i = 0; i < 128; i++) {
            unsigned int idx =
                (sample_offset + (unsigned int)(i * 2)) % total_dma_samples;
            unsigned int idx_r = (idx + 1) % total_dma_samples;
            int sl = dma_samples[idx];
            int sr = dma_samples[idx_r];
            if (sl < 0) sl = -sl;
            if (sr < 0) sr = -sr;
            if (sl > peak_l) peak_l = sl;
            if (sr > peak_r) peak_r = sr;

            int diff = sl - sr;
            if (diff < 0) diff = -diff;
            int sum = (sl + sr) >> 1;
            band_acc[i % 10] += (i < 40) ? (sum >> 3) : (diff >> 2);
        }

        int cur_l = (peak_l * 255) / 32768;
        int cur_r = (peak_r * 255) / 32768;
        if (cur_l > g_vu_l) g_vu_l = (unsigned char)cur_l;
        else g_vu_l = (unsigned char)((g_vu_l * 8) / 10);
        if (cur_r > g_vu_r) g_vu_r = (unsigned char)cur_r;
        else g_vu_r = (unsigned char)((g_vu_r * 8) / 10);

        for (int b = 0; b < 10; b++) {
            int target = (band_acc[b] * 16) / 128;
            if (target > 15) target = 15;
            if (target > (int)g_spectrum_bands[b]) {
                g_spectrum_bands[b] = (unsigned char)target;
            } else if (g_spectrum_bands[b] > 0) {
                g_spectrum_bands[b]--;
            }
        }
    }
    g_audio_poll_active = 0;
}

void audio_get_spectrum(unsigned char bands[10]) {
    for (int i = 0; i < 10; i++) {
        bands[i] = g_spectrum_bands[i];
    }
}

void audio_get_vu(unsigned char* left_vu, unsigned char* right_vu) {
    if (left_vu) *left_vu = g_vu_l;
    if (right_vu) *right_vu = g_vu_r;
}

/* =========================================================================
 * Phase P1: Multi-channel Software Mixer API
 * ========================================================================= */
int audio_ch_open(uint32_t owner_pid, int sample_rate, int channels,
                  int bit_depth, int low_latency) {
    (void)low_latency;
    if (!audio_has_hardware() || !g_active_driver) return -2;
    if (sample_rate < 8000 || sample_rate > 192000) sample_rate = 44100;
    if (channels < 1 || channels > 2) channels = 2;
    if (bit_depth != 8 && bit_depth != 16) bit_depth = 16;

    uint64_t flags = audio_irq_save();
    int slot = -1;
    for (int i = 0; i < AUDIO_MIX_MAX_CHANNELS; i++) {
        if (!g_mix_channels[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        audio_irq_restore(flags);
        return -1;
    }
    audio_mix_channel_t* ch = &g_mix_channels[slot];
    memset(ch, 0, sizeof(*ch));
    ch->in_use = 1;
    ch->owner_pid = owner_pid;
    ch->sample_rate = sample_rate;
    ch->channels = channels;
    ch->bit_depth = bit_depth;
    ch->volume = 100;
    ch->muted = 0;
    g_mix_active_count++;

    int need_start_dma = (g_audio_state != AUDIO_STATE_PLAYING);
    if (need_start_dma) {
        int target_rate = (sample_rate % 44100 == 0 || sample_rate == 22050) ? 44100 : 48000;
        if (g_audio_info.target_rate <= 0) g_audio_info.target_rate = target_rate;
        g_active_dec = DEC_EXT_STREAM;
        g_audio_state = AUDIO_STATE_PLAYING;
        g_eof_reached = 0;
        g_eof_stop_pending = 0;
    }
    audio_irq_restore(flags);

    if (need_start_dma) {
        g_active_driver->set_format(g_audio_info.target_rate, 16, 1);
        g_active_driver->silence_half(0);
        g_active_driver->silence_half(1);
        int vol = audio_requested_volume();
        g_active_driver->set_volume(vol, vol);
        g_active_driver->start_dma();
        flags = audio_irq_save();
        g_last_dma_frame_pos = g_active_driver->get_dma_frame_pos() % AUDIO_DMA_TOTAL_FRAMES;
        audio_irq_restore(flags);
    }

    log_printf("[AUD ] Mixer channel %d opened (pid=%u %dHz %dch %dbit -> HW %dHz)\n",
               slot, owner_pid, sample_rate, channels, bit_depth, g_audio_info.target_rate);
    return slot;
}

int audio_ch_write(uint32_t owner_pid, int ch_id, const void* samples,
                   unsigned int frame_count) {
    if (!samples || frame_count == 0 || ch_id < 0 || ch_id >= AUDIO_MIX_MAX_CHANNELS) {
        return -1;
    }
    uint64_t flags = audio_irq_save();
    audio_mix_channel_t* ch = &g_mix_channels[ch_id];
    if (!ch->in_use || (owner_pid != 0 && ch->owner_pid != owner_pid)) {
        audio_irq_restore(flags);
        return -1;
    }
    uint32_t space = AUDIO_MIX_RING_FRAMES - ch->avail_frames;
    uint32_t n = (frame_count < space) ? frame_count : space;

    if (ch->bit_depth == 16 && ch->channels == 2) {
        const short* src = (const short*)samples;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = (ch->write_frame + i) & AUDIO_MIX_RING_MASK;
            ch->pcm[w * 2u]      = src[i * 2u];
            ch->pcm[w * 2u + 1u] = src[i * 2u + 1u];
        }
    } else if (ch->bit_depth == 16 && ch->channels == 1) {
        const short* src = (const short*)samples;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = (ch->write_frame + i) & AUDIO_MIX_RING_MASK;
            ch->pcm[w * 2u]      = src[i];
            ch->pcm[w * 2u + 1u] = src[i];
        }
    } else if (ch->bit_depth == 8) {
        const uint8_t* src = (const uint8_t*)samples;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t w = (ch->write_frame + i) & AUDIO_MIX_RING_MASK;
            short l = (short)(((int)src[i * (uint32_t)ch->channels] - 128) << 8);
            short r = (ch->channels > 1)
                          ? (short)(((int)src[i * 2u + 1u] - 128) << 8)
                          : l;
            ch->pcm[w * 2u]      = l;
            ch->pcm[w * 2u + 1u] = r;
        }
    }
    ch->write_frame += n;
    ch->avail_frames += n;
    int ready_to_service = (n > 0) &&
                           (ch->primed || ch->avail_frames >= (AUDIO_DMA_HALF_BYTES / 4u));
    audio_irq_restore(flags);

    if (ready_to_service) {
        audio_service_dma_irq();
    }
    return (int)n;
}

int audio_ch_close(uint32_t owner_pid, int ch_id) {
    if (ch_id < 0 || ch_id >= AUDIO_MIX_MAX_CHANNELS) return -1;
    uint64_t flags = audio_irq_save();
    audio_mix_channel_t* ch = &g_mix_channels[ch_id];
    if (!ch->in_use || (owner_pid != 0 && ch->owner_pid != owner_pid)) {
        audio_irq_restore(flags);
        return -1;
    }
    ch->in_use = 0;
    ch->avail_frames = 0;
    if (g_mix_active_count > 0) g_mix_active_count--;
    int should_stop = (g_mix_active_count == 0 && g_queue_bytes == 0 && g_active_dec == DEC_EXT_STREAM);
    audio_irq_restore(flags);

    if (should_stop) {
        audio_stop();
    }
    return 0;
}

int audio_ch_set_volume(uint32_t owner_pid, int ch_id, int volume, int muted) {
    if (ch_id < 0 || ch_id >= AUDIO_MIX_MAX_CHANNELS) return -1;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    uint64_t flags = audio_irq_save();
    audio_mix_channel_t* ch = &g_mix_channels[ch_id];
    if (!ch->in_use || (owner_pid != 0 && ch->owner_pid != owner_pid)) {
        audio_irq_restore(flags);
        return -1;
    }
    ch->volume = volume;
    ch->muted = muted ? 1 : 0;
    audio_irq_restore(flags);
    return 0;
}

int audio_ch_get_timing(uint32_t owner_pid, int ch_id, audio_timing_t* out) {
    if (!out || ch_id < 0 || ch_id >= AUDIO_MIX_MAX_CHANNELS) return -1;
    memset(out, 0, sizeof(*out));
    uint64_t flags = audio_irq_save();
    audio_mix_channel_t* ch = &g_mix_channels[ch_id];
    if (!ch->in_use || (owner_pid != 0 && ch->owner_pid != owner_pid)) {
        audio_irq_restore(flags);
        return -1;
    }
    uint32_t rate = (ch->sample_rate > 0) ? (uint32_t)ch->sample_rate : 44100u;
    uint64_t played = ch->played_frames;
    uint32_t avail = ch->avail_frames;
    uint32_t underruns = ch->underrun_count;
    uint32_t state = (uint32_t)g_audio_state;
    uint64_t now_ns = cpu_monotonic_ns();
    audio_irq_restore(flags);

    out->played_frames = played;
    out->played_us = (played * 1000000ULL) / (uint64_t)rate;
    out->monotonic_ns = now_ns;
    out->sample_rate = rate;
    out->queued_bytes = avail * 4u;
    out->queued_us = (uint32_t)(((uint64_t)avail * 1000000ULL) / (uint64_t)rate);
    out->dma_latency_us = (uint32_t)(((uint64_t)(AUDIO_DMA_HALF_BYTES / 4u) * 1000000ULL) / (uint64_t)rate);
    out->queue_capacity = AUDIO_MIX_RING_FRAMES * 4u;
    out->underrun_count = underruns;
    out->state = state;
    return 0;
}

void audio_ch_close_for_pid(uint32_t owner_pid) {
    if (owner_pid == 0) return;
    int closed = 0;
    uint64_t flags = audio_irq_save();
    for (int i = 0; i < AUDIO_MIX_MAX_CHANNELS; i++) {
        if (g_mix_channels[i].in_use && g_mix_channels[i].owner_pid == owner_pid) {
            g_mix_channels[i].in_use = 0;
            g_mix_channels[i].avail_frames = 0;
            if (g_mix_active_count > 0) g_mix_active_count--;
            closed++;
        }
    }
    int should_stop = (closed > 0 && g_mix_active_count == 0 && g_queue_bytes == 0 && g_active_dec == DEC_EXT_STREAM);
    audio_irq_restore(flags);
    if (should_stop) {
        audio_stop();
    }
}

