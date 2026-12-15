#ifndef BNET_HOST_STUB_MINIZ_H
#define BNET_HOST_STUB_MINIZ_H
/* Host-test stub for the miniz inflate API referenced by net/http.c. The mock
 * backend test never enters the legacy content decoder. */
#include <stddef.h>
#include <stdint.h>
typedef struct { uint32_t state; } tinfl_decompressor;
typedef enum {
    TINFL_STATUS_FAILED = -1,
    TINFL_STATUS_NEEDS_MORE_INPUT = 0,
    TINFL_STATUS_HAS_MORE_OUTPUT = 1,
    TINFL_STATUS_DONE = 2
} tinfl_status;
#define TINFL_FLAG_HAS_MORE_INPUT 0x01
#define TINFL_FLAG_PARSE_ZLIB_HEADER 0x02
static inline void tinfl_init(tinfl_decompressor* d) { d->state = 0; }
tinfl_status tinfl_decompress(tinfl_decompressor* r, const uint8_t* in_buf,
                              size_t* in_bytes, uint8_t* out_buf, uint8_t* out_next,
                              size_t* out_bytes, uint32_t flags);
#endif
