/*
 * zlib-compatible inflate subset on top of miniz, for libcurl 8.24.0's
 * content_encoding.c. See pxe_include/zlib.h for the rationale.
 *
 * Supported windowBits:
 *   15  zlib wrapper (handled by miniz, including Adler-32 check)
 *  -15  raw deflate (handled by miniz)
 *   31  gzip wrapper (header/trailer handled here, deflate by miniz -15)
 *   47  gzip (curl's "gzip" decoder; zlib streams are not auto-detected here)
 *
 * inflate() is streaming: header/trailer bytes may be split across calls and
 * unconsumed input is left in strm->avail_in only when miniz cannot make
 * progress (Z_BUF_ERROR), mirroring zlib's contract as used by curl.
 */
#include "zlib.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    PH_HDR = 0,
    PH_EXTRA_LEN,
    PH_EXTRA,
    PH_NAME,
    PH_COMMENT,
    PH_HCRC,
    PH_DEFLATE,
    PH_TRAILER,
    PH_DONE
};

typedef struct zm_state {
    mz_stream     mz;
    int           window_bits;
    int           gzip;
    int           phase;
    unsigned char hdr[10];
    unsigned      hdr_have;
    unsigned char flg;
    unsigned char extra_len[2];
    unsigned      extra_len_have;
    unsigned      extra_rem;
    unsigned      hcrc_have;
    unsigned char trailer[8];
    unsigned      trailer_have;
    int           name_have; /* unused, kept for alignment/docs */
    mz_ulong      crc;
    uint32_t      out_mod32;
    int           mz_finished;
    int           done;
} zm_state;

static voidpf zm_alloc(voidpf opaque, uInt items, uInt size) {
    (void)opaque;
    return calloc(items, size);
}

static void zm_free(voidpf opaque, voidpf addr) {
    (void)opaque;
    free(addr);
}

static int zm_valid_wbits(int wb) {
    return wb == 15 || wb == -15 || wb == 31 || wb == 47;
}

static int zm_map(int rv) {
    switch (rv) {
    case MZ_OK: return Z_OK;
    case MZ_STREAM_END: return Z_STREAM_END;
    case MZ_NEED_DICT: return Z_NEED_DICT;
    case MZ_MEM_ERROR: return Z_MEM_ERROR;
    case MZ_DATA_ERROR: return Z_DATA_ERROR;
    case MZ_BUF_ERROR: return Z_BUF_ERROR;
    default: return Z_STREAM_ERROR;
    }
}

/* (Re)initialize the inner miniz stream for the given adapter mode. */
static int zm_init_inner(zm_state *s, int window_bits) {
    int mzb;
    int rv;
    memset(&s->mz, 0, sizeof(s->mz));
    /* miniz uses its own default allocator (calloc/free); the wrapper state
     * uses strm->zalloc/zfree. This avoids mixing incompatible allocator
     * function pointer types. */
    mzb = (window_bits == 15 || window_bits == -15) ? window_bits : -15;
    rv = mz_inflateInit2(&s->mz, mzb);
    if (rv != MZ_OK) return Z_MEM_ERROR;
    s->mz_finished = 0;
    return Z_OK;
}

/* Copy the public stream fields into miniz, call mz_inflate, copy back. */
static int zm_forward(z_stream *z, zm_state *s, int flush) {
    int rv;
    int mzflush = MZ_NO_FLUSH;
    if (flush == Z_SYNC_FLUSH) mzflush = MZ_SYNC_FLUSH;

    s->mz.next_in = z->next_in;
    s->mz.avail_in = z->avail_in;
    s->mz.total_in = z->total_in;
    s->mz.next_out = z->next_out;
    s->mz.avail_out = z->avail_out;
    s->mz.total_out = z->total_out;

    rv = mz_inflate(&s->mz, mzflush);

    z->next_in = s->mz.next_in;
    z->avail_in = s->mz.avail_in;
    z->total_in = s->mz.total_in;
    z->next_out = s->mz.next_out;
    z->avail_out = s->mz.avail_out;
    z->total_out = s->mz.total_out;
    z->adler = s->mz.adler;

    if (rv == MZ_DATA_ERROR) z->msg = "deflate data error";
    else if (rv == MZ_MEM_ERROR) z->msg = "out of memory";
    return zm_map(rv);
}

static void zm_after_extra(zm_state *s) {
    if (s->flg & 0x08) s->phase = PH_NAME;
    else if (s->flg & 0x10) s->phase = PH_COMMENT;
    else if (s->flg & 0x02) s->phase = PH_HCRC;
    else s->phase = PH_DEFLATE;
}

static void zm_after_name(zm_state *s) {
    if (s->flg & 0x10) s->phase = PH_COMMENT;
    else if (s->flg & 0x02) s->phase = PH_HCRC;
    else s->phase = PH_DEFLATE;
}

static void zm_after_comment(zm_state *s) {
    if (s->flg & 0x02) s->phase = PH_HCRC;
    else s->phase = PH_DEFLATE;
}

static uint32_t zm_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

const char *zlibVersion(void) {
    return ZLIB_VERSION;
}

int inflateInit2(z_streamp strm, int windowBits) {
    zm_state *s;
    int rv;
    if (!strm) return Z_STREAM_ERROR;
    strm->msg = NULL;
    strm->state = NULL;
    if (!zm_valid_wbits(windowBits)) return Z_STREAM_ERROR;
    if (!strm->zalloc) strm->zalloc = zm_alloc;
    if (!strm->zfree) strm->zfree = zm_free;

    s = (zm_state *)strm->zalloc(strm->opaque, 1, (uInt)sizeof(*s));
    if (!s) {
        strm->msg = "out of memory";
        return Z_MEM_ERROR;
    }
    memset(s, 0, sizeof(*s));
    s->window_bits = windowBits;
    s->gzip = (windowBits == 31 || windowBits == 47);
    s->phase = s->gzip ? PH_HDR : PH_DEFLATE;
    s->crc = mz_crc32(0, NULL, 0);

    rv = zm_init_inner(s, windowBits);
    if (rv != Z_OK) {
        strm->zfree(strm->opaque, s);
        strm->msg = "out of memory";
        return rv;
    }
    strm->state = s;
    strm->total_in = 0;
    strm->total_out = 0;
    strm->adler = 0;
    return Z_OK;
}

int inflateEnd(z_streamp strm) {
    zm_state *s;
    if (!strm) return Z_STREAM_ERROR;
    s = (zm_state *)strm->state;
    if (!s) return Z_OK;
    mz_inflateEnd(&s->mz);
    strm->zfree(strm->opaque, s);
    strm->state = NULL;
    strm->msg = NULL;
    return Z_OK;
}

int inflateReset2(z_streamp strm, int windowBits) {
    zm_state *s;
    int rv;
    if (!strm || !strm->state) return Z_STREAM_ERROR;
    if (!zm_valid_wbits(windowBits)) return Z_STREAM_ERROR;
    s = (zm_state *)strm->state;
    mz_inflateEnd(&s->mz);
    memset(s, 0, sizeof(*s));
    s->window_bits = windowBits;
    s->gzip = (windowBits == 31 || windowBits == 47);
    s->phase = s->gzip ? PH_HDR : PH_DEFLATE;
    s->crc = mz_crc32(0, NULL, 0);
    rv = zm_init_inner(s, windowBits);
    if (rv != Z_OK) return rv;
    strm->msg = NULL;
    strm->total_in = 0;
    strm->total_out = 0;
    strm->adler = 0;
    return Z_OK;
}

int inflate(z_streamp strm, int flush) {
    zm_state *s;
    if (!strm || !strm->state) return Z_STREAM_ERROR;
    s = (zm_state *)strm->state;
    strm->msg = NULL;
    if (s->done) return Z_STREAM_END;

    if (!s->gzip) {
        return zm_forward(strm, s, flush);
    }

    /* ---- gzip wrapper ------------------------------------------------ */
    if (s->phase < PH_DEFLATE) {
        for (;;) {
            switch (s->phase) {
            case PH_HDR: {
                while (s->hdr_have < 10 && strm->avail_in > 0) {
                    s->hdr[s->hdr_have++] = *strm->next_in++;
                    strm->avail_in--;
                    strm->total_in++;
                }
                if (s->hdr_have < 10) return Z_BUF_ERROR; /* no output yet */
                if (s->hdr[0] != 0x1f || s->hdr[1] != 0x8b) {
                    strm->msg = "incorrect gzip header";
                    return Z_DATA_ERROR;
                }
                if (s->hdr[2] != 8) {
                    strm->msg = "unknown gzip compression method";
                    return Z_DATA_ERROR;
                }
                s->flg = s->hdr[3];
                if (s->flg & 0xe0) {
                    strm->msg = "reserved gzip header flags set";
                    return Z_DATA_ERROR;
                }
                if (s->flg & 0x04) s->phase = PH_EXTRA_LEN;
                else if (s->flg & 0x08) s->phase = PH_NAME;
                else if (s->flg & 0x10) s->phase = PH_COMMENT;
                else if (s->flg & 0x02) s->phase = PH_HCRC;
                else s->phase = PH_DEFLATE;
                break;
            }
            case PH_EXTRA_LEN:
                while (s->extra_len_have < 2 && strm->avail_in > 0) {
                    s->extra_len[s->extra_len_have++] = *strm->next_in++;
                    strm->avail_in--;
                    strm->total_in++;
                }
                if (s->extra_len_have < 2) return Z_BUF_ERROR;
                s->extra_rem = (unsigned)s->extra_len[0] | ((unsigned)s->extra_len[1] << 8);
                if (s->extra_rem) s->phase = PH_EXTRA;
                else zm_after_extra(s);
                break;
            case PH_EXTRA: {
                while (s->extra_rem > 0 && strm->avail_in > 0) {
                    strm->next_in++;
                    strm->avail_in--;
                    strm->total_in++;
                    s->extra_rem--;
                }
                if (s->extra_rem > 0) return Z_BUF_ERROR;
                zm_after_extra(s);
                break;
            }
            case PH_NAME:
            case PH_COMMENT: {
                int found = 0;
                while (strm->avail_in > 0) {
                    unsigned char c = *strm->next_in++;
                    strm->avail_in--;
                    strm->total_in++;
                    if (c == 0) { found = 1; break; }
                }
                if (!found) return Z_BUF_ERROR;
                if (s->phase == PH_NAME) zm_after_name(s);
                else zm_after_comment(s);
                break;
            }
            case PH_HCRC:
                while (strm->avail_in > 0) {
                    strm->next_in++;
                    strm->avail_in--;
                    strm->total_in++;
                    if (++s->hcrc_have >= 2) {
                        s->phase = PH_DEFLATE;
                        break;
                    }
                }
                if (s->phase != PH_DEFLATE) return Z_BUF_ERROR;
                break;
            default:
                s->phase = PH_DEFLATE;
                break;
            }
            if (s->phase == PH_DEFLATE) break;
        }
    }

    {
        size_t last_produced = 0;

    if (s->phase == PH_DEFLATE) {
        const unsigned char *out_start = strm->next_out;
        uInt in_before = strm->avail_in;
        uInt out_before = strm->avail_out;
        size_t produced;
        int rv = zm_forward(strm, s, flush);
        produced = (size_t)(strm->next_out - out_start);
        last_produced = produced;
        if (produced) {
            s->crc = mz_crc32(s->crc, out_start, produced);
            s->out_mod32 += (uint32_t)produced;
        }
        if (rv == Z_STREAM_END) {
            s->mz_finished = 1;
            s->phase = PH_TRAILER;
            s->trailer_have = 0;
        } else if (rv == Z_OK) {
            if (produced || in_before != strm->avail_in || out_before != strm->avail_out)
                return Z_OK;
            return Z_BUF_ERROR;
        } else if (rv == Z_BUF_ERROR) {
            return produced ? Z_OK : Z_BUF_ERROR;
        } else {
            return rv;
        }
    }

    if (s->phase == PH_TRAILER) {
        while (s->trailer_have < 8 && strm->avail_in > 0) {
            s->trailer[s->trailer_have++] = *strm->next_in++;
            strm->avail_in--;
            strm->total_in++;
        }
        if (s->trailer_have < 8) {
            /* Flush any output produced by the call that hit the end of the
             * deflate stream before asking curl for more input. */
            return last_produced ? Z_OK : Z_BUF_ERROR;
        }
        {
            uint32_t crc = zm_le32(s->trailer);
            uint32_t isize = zm_le32(s->trailer + 4);
            if ((mz_ulong)crc != s->crc) {
                strm->msg = "incorrect gzip data check";
                return Z_DATA_ERROR;
            }
            if (isize != s->out_mod32) {
                strm->msg = "incorrect gzip length check";
                return Z_DATA_ERROR;
            }
        }
        s->phase = PH_DONE;
        s->done = 1;
        return Z_STREAM_END;
    }
    }

    return Z_STREAM_END;
}
