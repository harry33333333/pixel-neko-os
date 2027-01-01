/*
 * Pixel Neko OS - libsdl_pxe AudioDevice & AudioStream (MIT)
 *
 * Bridges SDL3 AudioStream / AudioDevice onto the kernel's multi-channel
 * software mixer (pxe_audio_ch_open / pxe_audio_ch_write / pxe_audio_ch_get_timing).
 */

#include "sdl_internal.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define SDL_AUDIO_MAX_DEVS    4
#define SDL_AUDIO_MAX_STREAMS 8
#define SDL_STREAM_BUF_CAP    (128 * 1024)

struct SDL_AudioStream {
    SDL_AudioSpec           src_spec;
    SDL_AudioSpec           dst_spec;
    SDL_AudioStreamCallback get_cb;
    void*                   get_userdata;
    float                   gain;
    uint8_t*                buf;
    int                     cap;
    int                     head;
    int                     len;
    pthread_mutex_t         lock;
    int                     bound_dev;
};

typedef struct {
    bool              in_use;
    bool              paused;
    volatile bool     stop_thread;
    SDL_AudioSpec     spec;
    int               pxe_ch;
    pthread_t         thread;
    bool              thread_started;
    pthread_mutex_t   lock;
    pthread_mutex_t   pump_lock;
    SDL_AudioStream*  streams[SDL_AUDIO_MAX_STREAMS];
} sdl_audio_dev_t;

static sdl_audio_dev_t g_devs[SDL_AUDIO_MAX_DEVS];

static inline int16_t float_to_s16(float f) {
    if (f > 1.0f) f = 1.0f;
    else if (f < -1.0f) f = -1.0f;
    int v = (int)(f * 32767.0f);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return (int16_t)v;
}

static int stream_pop_bytes_locked(SDL_AudioStream* s, uint8_t* out, int want) {
    if (want > s->len) want = s->len;
    int first = s->cap - s->head;
    if (first > want) first = want;
    memcpy(out, s->buf + s->head, (size_t)first);
    if (want > first) {
        memcpy(out + first, s->buf, (size_t)(want - first));
    }
    s->head = (s->head + want) % s->cap;
    s->len -= want;
    return want;
}

static int stream_pull_frames_s16_stereo(SDL_AudioStream* s, int16_t* dst_s16, int frames) {
    int bps = (int)SDL_AUDIO_BYTESIZE(s->src_spec.format);
    if (bps <= 0) bps = 2;
    int ch = s->src_spec.channels > 0 ? s->src_spec.channels : 2;
    int frame_bytes = bps * ch;
    int want_bytes = frames * frame_bytes;

    pthread_mutex_lock(&s->lock);
    int cur_len = s->len;
    SDL_AudioStreamCallback cb = s->get_cb;
    void* ud = s->get_userdata;
    pthread_mutex_unlock(&s->lock);

    if (cb && cur_len < want_bytes) {
        cb(ud, s, want_bytes - cur_len, want_bytes);
    }

    uint8_t tmp[1024 * 8];
    if (want_bytes > (int)sizeof(tmp)) want_bytes = (int)sizeof(tmp);

    pthread_mutex_lock(&s->lock);
    int got = stream_pop_bytes_locked(s, tmp, want_bytes);
    float gain = s->gain;
    pthread_mutex_unlock(&s->lock);

    int got_frames = got / frame_bytes;
    if (got_frames <= 0) return 0;

    if (s->src_spec.format == SDL_AUDIO_F32) {
        const float* fsrc = (const float*)tmp;
        for (int i = 0; i < got_frames; i++) {
            float fl = fsrc[i * ch] * gain;
            float fr = (ch > 1 ? fsrc[i * ch + 1] : fsrc[i * ch]) * gain;
            dst_s16[i * 2]     = float_to_s16(fl);
            dst_s16[i * 2 + 1] = float_to_s16(fr);
        }
    } else {
        const int16_t* ssrc = (const int16_t*)tmp;
        for (int i = 0; i < got_frames; i++) {
            float fl = ((float)ssrc[i * ch] / 32768.0f) * gain;
            float fr = ((float)(ch > 1 ? ssrc[i * ch + 1] : ssrc[i * ch]) / 32768.0f) * gain;
            dst_s16[i * 2]     = float_to_s16(fl);
            dst_s16[i * 2 + 1] = float_to_s16(fr);
        }
    }
    return got_frames;
}

static void* sdl_audio_pump_thread(void* arg) {
    sdl_audio_dev_t* dev = (sdl_audio_dev_t*)arg;
    const int chunk_frames = 1024;
    int32_t mix_acc[1024 * 2];
    int16_t tmp_s16[1024 * 2];
    int16_t out_s16[1024 * 2];

    while (!dev->stop_thread) {
        if (dev->paused) {
            pxe_sleep_us(15000);
            continue;
        }

        /* Pace against kernel mixer ring: keep ~1.5x DMA-half (~300 ms for
         * 32 KiB / 185.76 ms HDA halves) queued in the kernel ring so every
         * DMA-half refill consumes a complete contiguous half without ever
         * underrunning into silence ("choppy / thumping" audio). */
        if (dev->pxe_ch >= 0) {
            pxe_audio_timing_t tm;
            if (pxe_audio_ch_get_timing(dev->pxe_ch, &tm) == 0) {
                uint32_t target_us = tm.dma_latency_us + (tm.dma_latency_us >> 1) + 20000u;
                if (target_us < 260000u) target_us = 260000u;
                if (target_us > 420000u) target_us = 420000u;
                if (tm.queued_us >= target_us) {
                    pxe_sleep_us(6000);
                    continue;
                }
            }
        }

        memset(mix_acc, 0, sizeof(mix_acc));
        int max_frames = 0;

        pthread_mutex_lock(&dev->pump_lock);
        pthread_mutex_lock(&dev->lock);
        SDL_AudioStream* local_streams[SDL_AUDIO_MAX_STREAMS];
        memcpy(local_streams, dev->streams, sizeof(local_streams));
        pthread_mutex_unlock(&dev->lock);

        for (int i = 0; i < SDL_AUDIO_MAX_STREAMS; i++) {
            if (!local_streams[i]) continue;
            int n = stream_pull_frames_s16_stereo(local_streams[i], tmp_s16, chunk_frames);
            if (n > max_frames) max_frames = n;
            for (int f = 0; f < n * 2; f++) {
                mix_acc[f] += (int32_t)tmp_s16[f];
            }
        }
        pthread_mutex_unlock(&dev->pump_lock);

        if (max_frames > 0) {
            for (int f = 0; f < max_frames * 2; f++) {
                int32_t v = mix_acc[f];
                if (v > 32767) v = 32767;
                else if (v < -32768) v = -32768;
                out_s16[f] = (int16_t)v;
            }
            if (dev->pxe_ch >= 0) {
                int written = 0;
                while (written < max_frames && !dev->stop_thread) {
                    int rc = pxe_audio_ch_write(dev->pxe_ch, out_s16 + written * 2,
                                                (uint32_t)(max_frames - written));
                    if (rc > 0) written += rc;
                    else pxe_sleep_us(5000);
                }
            } else {
                /* Headless / no-audio-HW pacing */
                pxe_sleep_us(20000);
            }
        } else {
            pxe_sleep_us(10000);
        }
    }
    return NULL;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID devid, const SDL_AudioSpec* spec) {
    (void)devid;
    int slot = -1;
    for (int i = 0; i < SDL_AUDIO_MAX_DEVS; i++) {
        if (!g_devs[i].in_use) { slot = i; break; }
    }
    if (slot < 0) return 0;

    sdl_audio_dev_t* d = &g_devs[slot];
    memset(d, 0, sizeof(*d));
    d->in_use = true;
    d->paused = false;
    d->spec.freq = (spec && spec->freq > 0) ? spec->freq : 44100;
    d->spec.channels = (spec && spec->channels > 0) ? spec->channels : 2;
    d->spec.format = (spec && spec->format != 0) ? spec->format : SDL_AUDIO_S16;
    pthread_mutex_init(&d->lock, NULL);
    pthread_mutex_init(&d->pump_lock, NULL);

    /* Open kernel mixer channel; if hardware is absent, keep pxe_ch = -1
     * so game continues running silently without crashing. */
    d->pxe_ch = pxe_audio_ch_open(d->spec.freq, 2, 16, 1);

    if (pthread_create(&d->thread, NULL, sdl_audio_pump_thread, d) == 0) {
        d->thread_started = true;
    }
    return (SDL_AudioDeviceID)(slot + 1);
}

void SDL_CloseAudioDevice(SDL_AudioDeviceID devid) {
    int slot = (int)devid - 1;
    if (slot < 0 || slot >= SDL_AUDIO_MAX_DEVS || !g_devs[slot].in_use) return;
    sdl_audio_dev_t* d = &g_devs[slot];
    d->stop_thread = true;
    if (d->thread_started) {
        pthread_join(d->thread, NULL);
        d->thread_started = false;
    }
    if (d->pxe_ch >= 0) {
        pxe_audio_ch_close(d->pxe_ch);
        d->pxe_ch = -1;
    }
    pthread_mutex_destroy(&d->pump_lock);
    pthread_mutex_destroy(&d->lock);
    d->in_use = false;
}

bool SDL_PauseAudioDevice(SDL_AudioDeviceID devid) {
    int slot = (int)devid - 1;
    if (slot < 0 || slot >= SDL_AUDIO_MAX_DEVS || !g_devs[slot].in_use) return false;
    g_devs[slot].paused = true;
    return true;
}

bool SDL_ResumeAudioDevice(SDL_AudioDeviceID devid) {
    int slot = (int)devid - 1;
    if (slot < 0 || slot >= SDL_AUDIO_MAX_DEVS || !g_devs[slot].in_use) return false;
    g_devs[slot].paused = false;
    return true;
}

SDL_AudioStream* SDL_CreateAudioStream(const SDL_AudioSpec* src_spec, const SDL_AudioSpec* dst_spec) {
    SDL_AudioStream* s = (SDL_AudioStream*)calloc(1, sizeof(SDL_AudioStream));
    if (!s) return NULL;
    if (src_spec) s->src_spec = *src_spec;
    else { s->src_spec.format = SDL_AUDIO_S16; s->src_spec.channels = 2; s->src_spec.freq = 44100; }
    if (dst_spec) s->dst_spec = *dst_spec;
    else s->dst_spec = s->src_spec;
    s->gain = 1.0f;
    s->cap = SDL_STREAM_BUF_CAP;
    s->buf = (uint8_t*)malloc((size_t)s->cap);
    if (!s->buf) { free(s); return NULL; }
    pthread_mutex_init(&s->lock, NULL);
    s->bound_dev = 0;
    return s;
}

void SDL_DestroyAudioStream(SDL_AudioStream* stream) {
    if (!stream) return;
    SDL_UnbindAudioStream(stream);
    pthread_mutex_destroy(&stream->lock);
    free(stream->buf);
    free(stream);
}

bool SDL_BindAudioStream(SDL_AudioDeviceID devid, SDL_AudioStream* stream) {
    int slot = (int)devid - 1;
    if (!stream || slot < 0 || slot >= SDL_AUDIO_MAX_DEVS || !g_devs[slot].in_use) return false;
    sdl_audio_dev_t* d = &g_devs[slot];
    pthread_mutex_lock(&d->lock);
    for (int i = 0; i < SDL_AUDIO_MAX_STREAMS; i++) {
        if (d->streams[i] == stream) {
            pthread_mutex_unlock(&d->lock);
            return true;
        }
        if (!d->streams[i]) {
            d->streams[i] = stream;
            stream->bound_dev = (int)devid;
            pthread_mutex_unlock(&d->lock);
            return true;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return false;
}

void SDL_UnbindAudioStream(SDL_AudioStream* stream) {
    if (!stream || stream->bound_dev <= 0) return;
    int slot = stream->bound_dev - 1;
    if (slot >= 0 && slot < SDL_AUDIO_MAX_DEVS && g_devs[slot].in_use) {
        sdl_audio_dev_t* d = &g_devs[slot];
        pthread_mutex_lock(&d->pump_lock);
        pthread_mutex_lock(&d->lock);
        for (int i = 0; i < SDL_AUDIO_MAX_STREAMS; i++) {
            if (d->streams[i] == stream) d->streams[i] = NULL;
        }
        pthread_mutex_unlock(&d->lock);
        pthread_mutex_unlock(&d->pump_lock);
    }
    stream->bound_dev = 0;
}

bool SDL_SetAudioStreamGetCallback(SDL_AudioStream* stream,
                                   SDL_AudioStreamCallback callback, void* userdata) {
    if (!stream) return false;
    pthread_mutex_lock(&stream->lock);
    stream->get_cb = callback;
    stream->get_userdata = userdata;
    pthread_mutex_unlock(&stream->lock);
    return true;
}

bool SDL_PutAudioStreamData(SDL_AudioStream* stream, const void* buf, int len) {
    if (!stream || !buf || len <= 0) return false;
    pthread_mutex_lock(&stream->lock);
    int space = stream->cap - stream->len;
    if (len > space) len = space;
    int tail = (stream->head + stream->len) % stream->cap;
    int first = stream->cap - tail;
    if (first > len) first = len;
    memcpy(stream->buf + tail, buf, (size_t)first);
    if (len > first) {
        memcpy(stream->buf, (const uint8_t*)buf + first, (size_t)(len - first));
    }
    stream->len += len;
    pthread_mutex_unlock(&stream->lock);
    return true;
}

int SDL_GetAudioStreamData(SDL_AudioStream* stream, void* buf, int len) {
    if (!stream || !buf || len <= 0) return 0;
    pthread_mutex_lock(&stream->lock);
    int got = stream_pop_bytes_locked(stream, (uint8_t*)buf, len);
    pthread_mutex_unlock(&stream->lock);
    return got;
}

int SDL_GetAudioStreamQueued(SDL_AudioStream* stream) {
    if (!stream) return 0;
    pthread_mutex_lock(&stream->lock);
    int len = stream->len;
    pthread_mutex_unlock(&stream->lock);
    return len;
}

bool SDL_ClearAudioStream(SDL_AudioStream* stream) {
    if (!stream) return false;
    pthread_mutex_lock(&stream->lock);
    stream->head = 0;
    stream->len = 0;
    pthread_mutex_unlock(&stream->lock);
    return true;
}

bool SDL_SetAudioStreamGain(SDL_AudioStream* stream, float gain) {
    if (!stream) return false;
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 4.0f) gain = 4.0f;
    pthread_mutex_lock(&stream->lock);
    stream->gain = gain;
    pthread_mutex_unlock(&stream->lock);
    return true;
}

void sdl_audio_shutdown_all(void) {
    for (int i = 0; i < SDL_AUDIO_MAX_DEVS; i++) {
        if (g_devs[i].in_use) {
            SDL_CloseAudioDevice((SDL_AudioDeviceID)(i + 1));
        }
    }
}

