// Small C++ bridge so the C font service can use google/woff2 (decode only).
// The woff2 library is C++ and links against the Brotli decoder already
// vendored in third_party/brotli.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <woff2/decode.h>

extern "C" int neko_woff2_decode(const uint8_t *data, size_t len, uint8_t **out, size_t *out_len);

extern "C" int neko_woff2_decode(const uint8_t *data, size_t len, uint8_t **out, size_t *out_len)
{
    if(out) *out = nullptr;
    if(out_len) *out_len = 0;
    if(!data || len < 4 || !out || !out_len) return -1;
    if(!(data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == '2')) return -1;

    size_t final_size = woff2::ComputeWOFF2FinalSize(data, len);
    if(final_size == 0 || final_size > (64u * 1024u * 1024u)) return -1;
    uint8_t *buffer = static_cast<uint8_t *>(malloc(final_size));
    if(!buffer) return -1;
    if(!woff2::ConvertWOFF2ToTTF(buffer, final_size, data, len))
    {
        free(buffer);
        return -1;
    }
    *out = buffer;
    *out_len = final_size;
    return 0;
}
