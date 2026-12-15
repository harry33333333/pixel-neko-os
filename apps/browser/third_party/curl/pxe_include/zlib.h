#ifndef NEKO_CURL_MINIZ_ZLIB_H
#define NEKO_CURL_MINIZ_ZLIB_H

/*
 * Minimal zlib-compatible inflate API for libcurl's content_encoding.c,
 * implemented on top of the vendored miniz (apps/browser/third_party/miniz).
 *
 * This is NOT zlib and not a drop-in replacement in general. It exists
 * because miniz 3.1.2 (a) cannot parse gzip headers (its mz_inflateInit2 only
 * accepts windowBits 15 / -15, while curl's gzip decoder passes MAX_WBITS+32)
 * and (b) has no inflateReset2(). The implementation in curl_zlib_miniz.c
 * wraps miniz's raw-deflate decoder with a gzip header/trailer state machine
 * and exposes exactly the subset curl uses.
 *
 * Only inflate* symbols are provided (curl never compresses). The API shape
 * follows the public zlib API (zlib license) for source compatibility; the
 * implementation is original to this project.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZLIB_VERSION "1.2.11-neko-miniz"
/* Reported as zlib 1.2.11 so curl's >= 1.2.5.2 gate is satisfied. */
#define ZLIB_VERNUM 0x12b0

#ifndef z_const
#  ifdef ZLIB_CONST
#    define z_const const
#  else
#    define z_const
#  endif
#endif

typedef unsigned char  Byte;
typedef unsigned int   uInt;
typedef unsigned long  uLong;
typedef Byte           Bytef;
typedef char           charf;
typedef int            intf;
typedef uInt           uIntf;
typedef uLong          uLongf;
typedef void          *voidpf;
typedef void          *voidp;
typedef voidpf (*alloc_func)(voidpf opaque, uInt items, uInt size);
typedef void   (*free_func)(voidpf opaque, voidpf address);

typedef struct z_stream_s {
    /* ZLIB_CONST is defined by curl_setup.h before <zlib.h> is included. */
#ifdef ZLIB_CONST
    const Bytef *next_in;
#else
    Bytef       *next_in;
#endif
    uInt      avail_in;
    uLong     total_in;

    Bytef    *next_out;
    uInt      avail_out;
    uLong     total_out;

    const char *msg;      /* last error description, owned by this library */
    void      *state;     /* private to curl_zlib_miniz.c */

    voidpf (*zalloc)(voidpf opaque, uInt items, uInt size);
    void   (*zfree)(voidpf opaque, voidpf address);
    voidpf   opaque;

    int       data_type;
    uLong     adler;
    uLong     reserved;
} z_stream;
typedef z_stream *z_streamp;

/* zlib return codes used by curl */
#define Z_OK            0
#define Z_STREAM_END    1
#define Z_NEED_DICT     2
#define Z_ERRNO        (-1)
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR   (-3)
#define Z_MEM_ERROR    (-4)
#define Z_BUF_ERROR    (-5)
#define Z_VERSION_ERROR (-6)

/* flush values (curl uses Z_BLOCK) */
#define Z_NO_FLUSH      0
#define Z_PARTIAL_FLUSH 1
#define Z_SYNC_FLUSH    2
#define Z_FULL_FLUSH    3
#define Z_FINISH        4
#define Z_BLOCK         5

#define MAX_WBITS 15

const char *zlibVersion(void);

/* windowBits: 15 = zlib wrapper, -15 = raw deflate,
 * 31 = gzip only, 47 = gzip (auto-detect limited to gzip; see .c file). */
int inflateInit2(z_streamp strm, int windowBits);
int inflate(z_streamp strm, int flush);
int inflateEnd(z_streamp strm);
int inflateReset2(z_streamp strm, int windowBits);

static __inline int inflateInit(z_streamp strm) {
    return inflateInit2(strm, MAX_WBITS);
}

#ifdef __cplusplus
}
#endif

#endif /* NEKO_CURL_MINIZ_ZLIB_H */
