#ifndef _PXE_AUDIO_H
#define _PXE_AUDIO_H

#include "abi.h"

int  pxe_audio_play_file(const char* path);
void pxe_audio_pause(void);
void pxe_audio_resume(void);
void pxe_audio_stop(void);
void pxe_audio_seek(uint32_t seconds);
void pxe_audio_set_volume(int volume);
void pxe_audio_toggle_mute(void);
int  pxe_audio_get_status(pxe_audio_status_t* out_status);
int  pxe_audio_feed_pcm(const void* samples, uint32_t sample_count,
                        int src_rate, int src_channels, int src_bits, int src_float);
int  pxe_audio_stream_open(int sample_rate, int channels, int bit_depth, int low_latency);
void pxe_audio_stream_flush(void);
int  pxe_audio_get_timing(pxe_audio_timing_t* out_timing);

/* Multi-channel software mixer API (up to 8 concurrent streams) */
int  pxe_audio_ch_open(int sample_rate, int channels, int bit_depth, int low_latency);
int  pxe_audio_ch_write(int ch_id, const void* samples, uint32_t frame_count);
int  pxe_audio_ch_close(int ch_id);
int  pxe_audio_ch_set_volume(int ch_id, int volume, int muted);
int  pxe_audio_ch_get_timing(int ch_id, pxe_audio_timing_t* out_timing);

#endif /* _PXE_AUDIO_H */

