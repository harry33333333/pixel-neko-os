/* Decode generated AAC-LC samples through the same adapter as VPlayer. */
#include "vplayer_audio.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void check_aac(const char* path, int channels) {
    static const uint8_t lc_config[] = {0x12, 0x08, 0x10}; /* 44.1 kHz; mono/stereo */
    uint8_t config[] = {lc_config[0], lc_config[channels]};
    vp_audio_dec_t* decoder = vp_audio_dec_create(VP_ACODEC_AAC, config, sizeof(config), 48000, 0, 16);
    assert(decoder && vp_audio_dec_sample_rate(decoder) == 44100);
    FILE* file = fopen(path, "rb");
    assert(file);
    for (int pass = 0; pass < 2; ++pass) {
        uint8_t h[7], packet[8192];
        int16_t output[1024 * 2];
        int frames = 0, peak_left = 0, peak_right = 0;
        while (fread(h, 1, sizeof(h), file) == sizeof(h)) {
            assert(h[0] == 0xff && (h[1] & 0xf7) == 0xf1); /* ADTS, no CRC */
            assert((h[6] & 3) == 0); /* One raw AAC block per packet. */
            unsigned length = ((h[3] & 3u) << 11) | (h[4] << 3) | (h[5] >> 5);
            assert(length > sizeof(h));
            length -= sizeof(h);
            assert(length <= sizeof(packet) && fread(packet, 1, length, file) == length);
            int rate = 0;
            assert(vp_audio_dec_decode(decoder, packet, length, output, 1024, &rate) == 1024);
            assert(rate == 44100);
            for (int i = 0; i < 1024; ++i) {
                int l = abs(output[2 * i]), r = abs(output[2 * i + 1]);
                if (channels == 1) assert(output[2 * i] == output[2 * i + 1]);
                if (l > peak_left) peak_left = l;
                if (r > peak_right) peak_right = r;
            }
            ++frames;
        }
        assert(frames >= 5);
        assert(peak_left > 100 && peak_left < 30000 && peak_right > 100 && peak_right < 30000);
        rewind(file);
        vp_audio_dec_reset(decoder);
    }
    fclose(file);
    vp_audio_dec_destroy(decoder);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    check_aac(argv[1], 1);
    check_aac(argv[2], 2);
    static const uint8_t invalid[][2] = {{0x2a, 0x10}, {0x12, 0x30}, {0x12, 0x14}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(!vp_audio_dec_create(VP_ACODEC_AAC, invalid[i], 2, 44100, 2, 16));
    puts("PASS: mono/stereo AAC-LC PCM, decoder reset and unsupported configs");
    return 0;
}
