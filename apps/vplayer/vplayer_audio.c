#include "vplayer_audio.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define MAAC_PUBLIC
#define MAAC_IMPLEMENTATION
#include "third_party/miniaac/maac.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "../../drivers/audio/minimp3.h"

struct vp_audio_dec {
    int            codec;
    int            sample_rate;
    int            channels;
    int            bits;
    maac_raw       aac;
    maac_channel   aac_ch[2];
    unsigned       aac_frequency_index;
    mp3dec_t       mp3;
    int16_t        mp3_scratch[MINIMP3_MAX_SAMPLES_PER_FRAME];
};

static void aac_reset(vp_audio_dec_t* dec) {
    memset(&dec->aac, 0, sizeof(dec->aac));
    memset(dec->aac_ch, 0, sizeof(dec->aac_ch));
    maac_raw_init(&dec->aac);
    dec->aac.sf_index = dec->aac_frequency_index;
    dec->aac.sample_rate = (unsigned)dec->sample_rate;
    dec->aac.channel_configuration = (unsigned)dec->channels;
    dec->aac.out_channels = dec->aac_ch;
    dec->aac.num_out_channels = (unsigned)dec->channels;
    for (int i = 0; i < dec->channels; ++i) maac_channel_init(&dec->aac_ch[i]);
}

static int16_t aac_pcm16(float sample) {
    /* miniaac outputs floating-point samples in signed 16-bit PCM units. */
    if (sample != sample) return 0;
    if (sample >= 32767.0f) return 32767;
    if (sample <= -32768.0f) return -32768;
    return (int16_t)sample;
}

vp_audio_dec_t* vp_audio_dec_create(int codec,
                                    const uint8_t* dsi, size_t dsi_len,
                                    int sample_rate, int channels, int bits) {
    if (codec != VP_ACODEC_AAC && codec != VP_ACODEC_MP3 && codec != VP_ACODEC_PCM) return NULL;
    vp_audio_dec_t* dec = (vp_audio_dec_t*)calloc(1, sizeof(vp_audio_dec_t));
    if (!dec) return NULL;
    dec->codec = codec;
    dec->sample_rate = sample_rate > 0 ? sample_rate : 44100;
    dec->channels = channels > 0 ? channels : 2;
    dec->bits = bits > 0 ? bits : 16;

    if (codec == VP_ACODEC_AAC) {
        /* AAC-LC config prefix: 1024 samples, indexed rate, mono or stereo. */
        static const int rates[] = {96000, 88200, 64000, 48000, 44100, 32000,
                                    24000, 22050, 16000, 12000, 11025, 8000, 7350};
        if (!dsi || dsi_len < 2) { free(dec); return NULL; }
        unsigned idx = ((dsi[0] & 7u) << 1) | (dsi[1] >> 7);
        unsigned layout = (dsi[1] >> 3) & 15u;
        if (idx >= sizeof(rates) / sizeof(rates[0]) || (dsi[0] >> 3) != 2 ||
            (dsi[1] & 7u) || (layout != 1 && layout != 2)) {
            free(dec);
            return NULL;
        }
        dec->sample_rate = rates[idx];
        dec->channels = (int)layout;
        dec->aac_frequency_index = idx;
        aac_reset(dec);
    } else if (codec == VP_ACODEC_MP3) {
        mp3dec_init(&dec->mp3);
    } else if (dec->bits != 16 || (dec->channels != 1 && dec->channels != 2)) {
        free(dec);
        return NULL;
    }
    return dec;
}

int vp_audio_dec_sample_rate(const vp_audio_dec_t* dec) { return dec->sample_rate; }

void vp_audio_dec_destroy(vp_audio_dec_t* dec) { free(dec); }

void vp_audio_dec_reset(vp_audio_dec_t* dec) {
    if (!dec) return;
    if (dec->codec == VP_ACODEC_AAC) {
        aac_reset(dec);
    } else if (dec->codec == VP_ACODEC_MP3) {
        mp3dec_init(&dec->mp3);
    }
}

int vp_audio_dec_decode(vp_audio_dec_t* dec,
                        const uint8_t* pkt, size_t pkt_len,
                        int16_t* out_pcm, int max_frames,
                        int* out_sample_rate) {
    if (!dec || !pkt || pkt_len == 0 || !out_pcm || max_frames <= 0) return 0;

    if (dec->codec == VP_ACODEC_AAC) {
        if (pkt_len > 8192) return 0;
        maac_bitreader reader;
        maac_bitreader_init(&reader);
        reader.data = pkt;
        reader.len = (maac_u32)pkt_len;
        dec->aac_ch[0].n_samples = dec->aac_ch[1].n_samples = 0;
        if (maac_raw_decode(&dec->aac, &reader) != MAAC_OK ||
            dec->aac_ch[0].n_samples != 1024 ||
            (dec->channels == 2 && dec->aac_ch[1].n_samples != 1024)) {
            aac_reset(dec);
            return 0;
        }
        int frames = max_frames < 1024 ? max_frames : 1024;
        const maac_flt* right = dec->aac_ch[dec->channels - 1].samples;
        for (int i = 0; i < frames; ++i) {
            out_pcm[i * 2] = aac_pcm16(dec->aac_ch[0].samples[i]);
            out_pcm[i * 2 + 1] = aac_pcm16(right[i]);
        }
        if (out_sample_rate) *out_sample_rate = dec->sample_rate;
        return frames;
    }

    if (dec->codec == VP_ACODEC_MP3) {
        if (pkt_len > INT_MAX) return 0;
        mp3dec_frame_info_t info;
        memset(&info, 0, sizeof(info));
        int samples = mp3dec_decode_frame(&dec->mp3, pkt, (int)pkt_len, dec->mp3_scratch, &info);
        if (samples <= 0 || info.channels <= 0) return 0;
        int frames = samples;
        if (frames > max_frames) frames = max_frames;
        if (info.channels == 2) {
            memcpy(out_pcm, dec->mp3_scratch, (size_t)frames * 2u * sizeof(int16_t));
        } else {
            for (int i = 0; i < frames; i++) {
                out_pcm[i * 2]     = dec->mp3_scratch[i];
                out_pcm[i * 2 + 1] = dec->mp3_scratch[i];
            }
        }
        if (out_sample_rate) *out_sample_rate = info.hz > 0 ? info.hz : dec->sample_rate;
        return frames;
    }

    if (dec->codec == VP_ACODEC_PCM) {
        int bytes_per_frame = dec->channels * (dec->bits / 8);
        if (bytes_per_frame <= 0) return 0;
        int frames = (int)(pkt_len / (size_t)bytes_per_frame);
        if (frames > max_frames) frames = max_frames;
        if (dec->bits == 16 && dec->channels == 2) {
            memcpy(out_pcm, pkt, (size_t)frames * 4u);
        } else if (dec->bits == 16 && dec->channels == 1) {
            const int16_t* s = (const int16_t*)pkt;
            for (int i = 0; i < frames; i++) {
                out_pcm[i * 2]     = s[i];
                out_pcm[i * 2 + 1] = s[i];
            }
        } else {
            return 0;
        }
        if (out_sample_rate) *out_sample_rate = dec->sample_rate;
        return frames;
    }

    return 0;
}

