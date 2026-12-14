/* Image decoding (stb_image) and per-document LRU image cache. */
#ifndef BENGINE_IMG_H
#define BENGINE_IMG_H

#include "dom.h"

/* Decoded image: 0xAARRGGBB pixels, row-major, w*h. */
typedef struct bimg {
    int w, h;
    uint32_t* pixels;
} bimg_t;

/* Decode raw bytes (PNG/JPEG/BMP/GIF/TGA...) into a newly allocated image.
 * Returns 0 on success and stores the image in *out (free with bimg_free). */
int  bimg_decode(const void* data, size_t len, bimg_t** out);
void bimg_free(bimg_t* img);

/* Associate image bytes (or a data: URI when data == NULL and url starts with
 * "data:") with an absolute URL in the document's image cache.  Returns 1 on
 * success, 0 when decoding failed.  The decoded image is immediately available
 * to layout and paint. */
int  bimg_set_data(bdoc_t* doc, const char* url, const void* data, size_t len);

/* Look up a decoded image by absolute URL.  Returns NULL if not loaded.
 * Updates the LRU timestamp.  The returned pointer is valid until the next
 * cache insertion that evicts an entry (callers should use it immediately). */
const bimg_t* bimg_find(bdoc_t* doc, const char* url);

/* Free the cache and all decoded images (called by bengine_free). */
void bimg_ctx_free(bdoc_t* doc);

/* Number of cached images / total pixel bytes (diagnostics). */
int  bimg_cache_count(bdoc_t* doc);

#endif /* BENGINE_IMG_H */
