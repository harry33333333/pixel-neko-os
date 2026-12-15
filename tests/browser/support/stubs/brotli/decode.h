#ifndef BNET_HOST_STUB_BROTLI_DECODE_H
#define BNET_HOST_STUB_BROTLI_DECODE_H
/* Host-test stub for the Brotli decoder API referenced by net/http.c. */
#include <stddef.h>
#include <stdint.h>
typedef struct BrotliDecoderStateStruct BrotliDecoderState;
typedef enum {
    BROTLI_DECODER_RESULT_ERROR = 0,
    BROTLI_DECODER_RESULT_SUCCESS = 1,
    BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT = 2,
    BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT = 3
} BrotliDecoderResult;
BrotliDecoderState* BrotliDecoderCreateInstance(void* alloc, void* freefunc, void* opaque);
void BrotliDecoderDestroyInstance(BrotliDecoderState* state);
BrotliDecoderResult BrotliDecoderDecompressStream(BrotliDecoderState* state,
                                                  size_t* available_in,
                                                  const uint8_t** next_in,
                                                  size_t* available_out,
                                                  uint8_t** next_out,
                                                  size_t* total_out);
#endif
