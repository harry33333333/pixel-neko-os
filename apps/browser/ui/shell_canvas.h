/* Drawing abstraction used by the Neko Browse v3 shell renderer.
 * The shell composes chrome and native pages exclusively through these calls;
 * the PXE entry implements them with pxe_fill_rect / pxe_draw_text / etc.
 * Host tests can pass NULL (bench-only) or a recording canvas. */
#ifndef BUI_SHELL_CANVAS_H
#define BUI_SHELL_CANVAS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bshell_canvas {
    void* user;
    int width;
    int height;

    void (*fill_rect)(void* user, int x, int y, int w, int h, uint32_t color);
    void (*draw_rect)(void* user, int x, int y, int w, int h, uint32_t color);
    void (*hline)(void* user, int x, int y, int w, uint32_t color);
    void (*vline)(void* user, int x, int y, int h, uint32_t color);
    /* Draws UTF-8 text clipped to max_w pixels (<= 0 means no clip). */
    void (*text)(void* user, int x, int y, int max_w, const char* text, uint32_t fg);
    int  (*text_width)(void* user, const char* text);
    /* Copies a w x h region of an XRGB8888 buffer (stride in pixels) to
     * (x,y).  src_x/src_y select the source origin. */
    void (*blit)(void* user, int x, int y, int w, int h,
                 const uint32_t* pixels, int stride, int src_x, int src_y);
} bshell_canvas_t;

#ifdef __cplusplus
}
#endif

#endif /* BUI_SHELL_CANVAS_H */
