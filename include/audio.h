#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Unified Kernel Audio Engine & DSP Processor
// Supported hardware: Intel HDA, C-Media CMI8738, Ensoniq ES1371/CT4810

typedef enum {
    AUDIO_STATE_STOPPED = 0,
    AUDIO_STATE_PLAYING = 1,
    AUDIO_STATE_PAUSED  = 2
} audio_state_t;

typedef struct {
    int sample_rate;     // Source sample rate (e.g. 44100, 48000, 96000, 192000)
    int channels;        // Source channels: 1 (Mono), 2 (Stereo)
    int bit_depth;       // Source bit depth: 8, 16, 24, 32
    int is_float;        // 1 if 32-bit IEEE Float PCM
    int target_rate;     // Target hardware rate: 44100 or 48000
    int total_duration_s;// Total length in seconds
    int current_time_s;  // Current playback time in seconds
    int bitrate_kbps;    // Bitrate in kbps (e.g. 320 for MP3, 1411 for CD WAV)
    int is_vbr;          // 1 if VBR
    char title[128];     // Track Title
} audio_info_t;

void audio_init(void);
void audio_poll(void); // Call in OS main loop to pump PCM to the active DMA backend
void audio_service_dma_irq(void); // Refill active DMA half-buffer from RAM PCM queue without disk/FPU I/O
int  audio_is_playing(void);
int  audio_handle_dma_half_irq(int half_idx); // Fill next DMA half from pre-decoded PCM ring in IRQ
void enable_fpu(void); // Initialize/re-enable x87 FPU and SSE

int audio_has_hardware(void);
const char* audio_get_hardware_name(void);
const char* audio_get_probe_status(void);

// High-level File Playback & Controls
int audio_play_file(const char* filepath);
void audio_pause(void);
void audio_resume(void);
void audio_stop(void);
void audio_seek_sec(unsigned int seconds);
audio_state_t audio_get_state(void);

const char* audio_get_title(void);
unsigned int audio_get_position_sec(void);
unsigned int audio_get_duration_sec(void);
void audio_set_time(int current_s);
void audio_set_bitrate(int kbps, int is_vbr);

// Volume & Mixer Controls (0 ~ 100)
void audio_set_volume(int vol);
int audio_get_volume(void);
int audio_get_master_volume(void);
void audio_set_muted(int muted);
void audio_toggle_mute(void);
int audio_is_muted(void);

// Audio stream information query
const audio_info_t* audio_get_info(void);

// DSP & Feed: Feed raw samples of any supported format into audio engine
// Input is converted via polyphase decimation / resampling & TPDF dither into 16-bit Stereo
int audio_feed_raw_pcm(const void* samples, unsigned int sample_count, int src_rate, int src_channels, int src_bits, int src_float);

// Clear audio buffer (e.g. on Seek / Stop)
void audio_flush_queue(void);

// External PCM Streaming & Microsecond Audio Master Clock (for Video / A/V Sync)
typedef struct {
    uint64_t played_frames;
    uint64_t played_us;
    uint64_t monotonic_ns;
    uint32_t sample_rate;
    uint32_t queued_bytes;
    uint32_t queued_us;
    uint32_t dma_latency_us;
    uint32_t queue_capacity;
    uint32_t underrun_count;
    uint32_t state;
} audio_timing_t;

int  audio_stream_open(int sample_rate, int channels, int bit_depth, int low_latency);
void audio_stream_flush(void);
int  audio_get_timing(audio_timing_t* out);

/* Phase P1: Multi-channel software mixer (up to 8 independent PCM streams) */
#define AUDIO_MIX_MAX_CHANNELS 8
int  audio_ch_open(uint32_t owner_pid, int sample_rate, int channels, int bit_depth, int low_latency);
int  audio_ch_write(uint32_t owner_pid, int ch_id, const void* samples, unsigned int frame_count);
int  audio_ch_close(uint32_t owner_pid, int ch_id);
int  audio_ch_set_volume(uint32_t owner_pid, int ch_id, int volume, int muted);
int  audio_ch_get_timing(uint32_t owner_pid, int ch_id, audio_timing_t* out);
void audio_ch_close_for_pid(uint32_t owner_pid);

// Audio-Visual Spectrum (10 bands, values 0..15) & VU Meter (values 0..255)
void audio_get_spectrum(unsigned char bands[10]);
void audio_get_vu(unsigned char* left_vu, unsigned char* right_vu);

#endif // AUDIO_H
