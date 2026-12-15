/* Neko Browse v3 UI <-> renderer IPC contract.
 *
 * One bounded, thread-safe queue pair is created per tab by the UI shell:
 *   in_q  : UI thread -> renderer thread   (binput_t)
 *   out_q : renderer thread -> UI thread   (bmsg_t)
 * The renderer owns nothing in the shell: it receives queue pointers in its
 * tab configuration, pops input events, and pushes state/frame messages.
 * Frames are immutable bframe_t objects; the renderer hands ownership to the
 * UI through BMSG_FRAME and the UI calls frame->release() when done.
 * Message payloads allocated on the heap (bmsg_t.data / binput_t.data) are
 * owned by the receiver and must be freed with free().
 *
 * The queues are fixed-capacity single-producer/single-consumer rings guarded
 * by a short atomic spinlock (the name "lock-free queue" in early notes; the
 * public API is what matters).  Producers never block: bq_push returns -1 when
 * full and the producer must drop or retry later.  This file has no OS or SDK
 * dependencies so renderer host tests and UI host tests compile it directly.
 * When a producer cannot push a BMSG_FRAME (queue full), it must call
 * frame->release(frame) itself; ownership only transfers on a successful
 * bq_push.  The same rule applies to heap strings in bmsg_t.data /
 * binput_t.data: free them if the push fails.
 */
#ifndef BUI_SHELL_IPC_H
#define BUI_SHELL_IPC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BIPC_MAX_TABS 16
#define BIPC_IN_CAP 64
#define BIPC_OUT_CAP 32
#define BIPC_MSG_TEXT 768
#define BIPC_MSG_TEXT2 256
#define BIPC_INPUT_TEXT 192

/* ------------------------------------------------------------------------- */
/* Input events: UI -> renderer                                               */
/* ------------------------------------------------------------------------- */
enum {
    BIN_NONE = 0,
    BIN_MOUSE_MOVE,      /* x,y (page-local), buttons (PXE mask: 1 left, 2 right, 4 middle) */
    BIN_MOUSE_DOWN,      /* x,y, a = button mask (1 left, 2 right, 4 middle), buttons = pressed mask */
    BIN_MOUSE_UP,
    BIN_MOUSE_WHEEL,     /* x,y, a = delta_y, b = delta_x (positive = scroll up) */
    BIN_MOUSE_LEAVE,
    BIN_KEY_DOWN,        /* key = BKEY_*, modifiers, text[text_len] UTF-8 printable */
    BIN_KEY_UP,
    BIN_FOCUS_IN,
    BIN_FOCUS_OUT,
    BIN_RESIZE,          /* a = viewport w, b = viewport h, x,y = origin in window */
    BIN_SCROLL,          /* a = scroll_x, b = scroll_y (absolute, from scrollbar) */
    BIN_FIND,            /* text = query ("" clears), a = 0 update/1 next/2 prev */
    BIN_ZOOM,            /* a = zoom percent (50..200) */
    BIN_SETTINGS,        /* a = flags (bit0 js, bit1 images, bit2 block 3p cookies),
                            b = js heap limit MiB, c = default zoom percent,
                            text = User-Agent string */
    BIN_COPY,            /* renderer replies with BMSG_CLIPBOARD when a selection exists */
    BIN_SELECT_ALL,
    BIN_PASTE,           /* data/data_len UTF-8 text (heap, receiver frees) */
    BIN_CONTEXT_MENU,    /* x,y page-local; renderer replies BMSG_CONTEXT */
    BIN_INSPECT,         /* x,y page-local; renderer replies BMSG_INSPECT */
    BIN_CERT_PROCEED,    /* retry current navigation accepting the certificate */
    BIN_STOP             /* cancel page loads / timers of current navigation */
};

#define BIPC_MOD_CTRL  (1u << 0)
#define BIPC_MOD_SHIFT (1u << 1)
#define BIPC_MOD_ALT   (1u << 2)

/* Mouse button mask values (match PXE_BTN_*). */
#define BIPC_BTN_LEFT   1u
#define BIPC_BTN_RIGHT  2u
#define BIPC_BTN_MIDDLE 4u

/* Key codes.  These intentionally match the PXE ABI (PXE_KEY_*) so the shell
 * entry can forward them without a translation table. */
#define BKEY_BACKSPACE 8
#define BKEY_TAB       9
#define BKEY_ENTER     10
#define BKEY_ESC       27
#define BKEY_UP        0x100
#define BKEY_DOWN      0x101
#define BKEY_LEFT      0x102
#define BKEY_RIGHT     0x103
#define BKEY_HOME      0x104
#define BKEY_END       0x105
#define BKEY_PGUP      0x106
#define BKEY_PGDN      0x107
#define BKEY_DELETE    0x108
#define BKEY_F2        0x109
#define BKEY_F5        0x10A
#define BKEY_F10       0x10B
#define BKEY_F11       0x10C
#define BKEY_F3        0x10D
#define BKEY_UTF8      0x1020

typedef struct binput {
    uint32_t type;
    uint32_t modifiers;
    int32_t  key;
    int32_t  x;
    int32_t  y;
    int32_t  a;
    int32_t  b;
    int32_t  c;
    uint32_t buttons;
    uint32_t text_len;
    char     text[BIPC_INPUT_TEXT];
    char*    data;      /* optional heap payload (BIN_PASTE); receiver frees */
    uint32_t data_len;
    uint32_t reserved;
} binput_t;

/* ------------------------------------------------------------------------- */
/* Messages: renderer -> UI                                                   */
/* ------------------------------------------------------------------------- */
enum {
    BMSG_NONE = 0,
    BMSG_TITLE,          /* text = document title */
    BMSG_URL,            /* text = committed document URL, a = 1 push history / 0 replace */
    BMSG_LOADING,        /* a = 1 started, 0 finished */
    BMSG_PROGRESS,       /* a = permille 0..1000, -1 unknown */
    BMSG_CURSOR,         /* a = BCURSOR_* */
    BMSG_FRAME,          /* ptr = bframe_t*, a = scroll_y, b = content_height,
                            c = scroll_x, d = content_width */
    BMSG_NAV_STATE,      /* a = can_back, b = can_forward (renderer-side history) */
    BMSG_ERROR,          /* a = BNAV_ERR_*, b = net rc, text = url, text2 = detail */
    BMSG_CERT_WARNING,   /* a = can_proceed (0/1), text = url, text2 = detail */
    BMSG_CERT_INFO,      /* text = subject, text2 = issuer; a = bit0 secure/valid,
                            b = days remaining (-1 unknown) */
    BMSG_CRASHED,        /* a = status/signal, text = detail */
    BMSG_FIND_RESULT,    /* a = total matches, b = current match (1-based, 0 none),
                            c = active (1 = query applied), text = query */
    BMSG_CLIPBOARD,      /* text or data = text to place on the clipboard */
    BMSG_CONTEXT,        /* a = BCTX_* flags, text = link URL, text2 = image URL,
                            data = selected text */
    BMSG_CONSOLE,        /* a = level (0 log,1 info,2 warn,3 error,4 debug),
                            b = line number, text = message */
    BMSG_NET,            /* a = status, b = duration ms, c = BNETLOG_* flags,
                            d = resource type, u = bytes, text = url,
                            text2 = error */
    BMSG_STATUS,         /* a = 1 hover link (text, "" clears), 0 status text */
    BMSG_INSPECT,        /* text = element path/selector, text2 = snippet */
    BMSG_MEMORY,         /* u = estimated renderer bytes for this tab */
    BMSG_OPEN_URL        /* text = URL, a = bit0 new foreground tab, bit1 background tab */
};

enum {
    BCURSOR_DEFAULT = 0,
    BCURSOR_POINTER,
    BCURSOR_TEXT,
    BCURSOR_WAIT,
    BCURSOR_MOVE,
    BCURSOR_NOT_ALLOWED
};

/* Navigation error kinds used with BMSG_ERROR.a. */
enum {
    BNAV_ERR_NONE = 0,
    BNAV_ERR_DNS = 1,
    BNAV_ERR_TIMEOUT = 2,
    BNAV_ERR_CERT = 3,
    BNAV_ERR_TLS = 4,
    BNAV_ERR_CONNECT = 5,
    BNAV_ERR_HTTP = 6,
    BNAV_ERR_OTHER = 7,
    BNAV_ERR_ABORTED = 8,
    BNAV_ERR_CRASH = 9
};

/* BMSG_CONTEXT flags. */
#define BCTX_LINK      (1u << 0)
#define BCTX_IMAGE     (1u << 1)
#define BCTX_SELECTION (1u << 2)
#define BCTX_EDITABLE  (1u << 3)

/* BMSG_NET flags (cookie / cache / TLS visibility for neko://net-internals). */
#define BNETLOG_COOKIE_SENT          (1u << 0)
#define BNETLOG_SET_COOKIE           (1u << 1)
#define BNETLOG_FROM_CACHE           (1u << 2)
#define BNETLOG_TLS                  (1u << 3)
#define BNETLOG_ERROR                (1u << 4)
#define BNETLOG_THIRD_PARTY_BLOCKED  (1u << 5)
#define BNETLOG_REDIRECT             (1u << 6)

/* Resource types used with BMSG_NET.d.  The numeric values intentionally
 * match BNET_RT_* in browser_net.h and NEKO_RES_* in renderer/renderer.h. */
enum {
    BIPC_RT_DOCUMENT = 0,
    BIPC_RT_STYLESHEET = 1,
    BIPC_RT_SCRIPT = 2,
    BIPC_RT_IMAGE = 3,
    BIPC_RT_FONT = 4,
    BIPC_RT_XHR = 5,
    BIPC_RT_OTHER = 6
};

/* A rendered viewport frame.  pixels is a tightly packed XRGB8888 buffer
 * (same layout as the PXE RGB32 canvas: 0x00RRGGBB) of stride pixels per row.
 * The renderer allocates it and sets release() to free it; the UI calls
 * release() when it replaces or drops the frame.  The UI never modifies it. */
typedef struct bframe {
    uint32_t  width;
    uint32_t  height;
    uint32_t  stride;
    uint32_t  seq;
    uint32_t* pixels;
    void*     user;
    void      (*release)(struct bframe* self);
} bframe_t;

typedef struct bmsg {
    uint32_t type;
    uint32_t tab_id;
    int32_t  a;
    int32_t  b;
    int32_t  c;
    int32_t  d;
    uint64_t u;
    void*    ptr;       /* BMSG_FRAME: bframe_t* */
    char*    data;      /* optional heap payload, freed by the UI with free() */
    uint32_t data_len;
    char     text[BIPC_MSG_TEXT];
    char     text2[BIPC_MSG_TEXT2];
} bmsg_t;

/* ------------------------------------------------------------------------- */
/* Bounded thread-safe queue                                                  */
/* ------------------------------------------------------------------------- */
typedef struct bqueue {
    volatile uint32_t lock;
    uint32_t head;
    uint32_t tail;
    uint32_t cap;
    uint32_t mask;
    uint32_t slot_size;
    uint32_t dropped;
    uint8_t* slots;
} bqueue_t;

/* storage must hold at least cap * slot_size bytes and be suitably aligned
 * (e.g. a static array of bmsg_t / binput_t).  cap must be a power of two. */
int      bq_init(bqueue_t* q, void* storage, uint32_t cap, uint32_t slot_size);
void     bq_reset(bqueue_t* q);
int      bq_push(bqueue_t* q, const void* item);  /* 0 pushed, -1 full */
int      bq_pop(bqueue_t* q, void* out);          /* 1 popped, 0 empty */
uint32_t bq_count(const bqueue_t* q);
uint32_t bq_dropped(const bqueue_t* q);

/* Copy helpers for message text (always NUL terminated, UTF-8 safe cut). */
void bmsg_set_text(bmsg_t* m, const char* s);
void bmsg_set_text2(bmsg_t* m, const char* s);
void bmsg_set_data(bmsg_t* m, const char* data, uint32_t len); /* mallocs copy */
void bmsg_free(bmsg_t* m);       /* frees data only, does not release frames */
void bmsg_free_all(bmsg_t* m);   /* frees data and releases frame ptr */

#ifdef __cplusplus
}
#endif

#endif /* BUI_SHELL_IPC_H */
