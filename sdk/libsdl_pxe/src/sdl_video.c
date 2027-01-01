/*
 * Pixel Neko OS - libsdl_pxe Video, Surface, Renderer, Cursor & Clipboard (MIT)
 */

#include "sdl_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

SDL_Window* g_sdl_active_win = NULL;
SDL_InitFlags g_sdl_init_flags = 0;

struct SDL_Texture {
    int           w;
    int           h;
    Uint32*       pixels; /* Always stored as 0xAARRGGBB */
    SDL_BlendMode blend;
    Uint8         mod_r, mod_g, mod_b, mod_a;
};

struct SDL_Renderer {
    SDL_Window*  window;
    SDL_Texture* target;
    Uint8        draw_r, draw_g, draw_b, draw_a;
    SDL_BlendMode draw_blend;
};

struct SDL_Cursor {
    int id;
    int hot_x;
    int hot_y;
};

static SDL_Cursor g_default_cursor = { SDL_SYSTEM_CURSOR_DEFAULT, 0, 0 };

bool SDL_Init(SDL_InitFlags flags) {
    g_sdl_init_flags |= flags;
    return true;
}

bool SDL_InitSubSystem(SDL_InitFlags flags) {
    g_sdl_init_flags |= flags;
    return true;
}

void SDL_QuitSubSystem(SDL_InitFlags flags) {
    if (flags & SDL_INIT_AUDIO) sdl_audio_shutdown_all();
    g_sdl_init_flags &= ~flags;
}

SDL_InitFlags SDL_WasInit(SDL_InitFlags flags) {
    if (flags == 0) return g_sdl_init_flags;
    return g_sdl_init_flags & flags;
}

void SDL_Quit(void) {
    sdl_audio_shutdown_all();
    sdl_events_reset();
    g_sdl_init_flags = 0;
}

SDL_Window* SDL_CreateWindow(const char* title, int w, int h, SDL_WindowFlags flags) {
    if (w < 64) w = 64;
    if (h < 64) h = 64;

    SDL_Window* win = (SDL_Window*)calloc(1, sizeof(SDL_Window));
    if (!win) {
        SDL_SetError("Out of memory creating SDL_Window");
        return NULL;
    }

    pxe_win_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.x = -1;
    desc.y = -1;
    desc.w = w;
    desc.h = h;
    desc.min_w = 320;
    desc.min_h = 240;
    desc.format = PXE_CANVAS_RGB32;
    desc.flags = PXE_WIN_CENTERED | PXE_WIN_TRIPLE_BUF | PXE_WIN_ALLOW_FULLSCREEN;
    if (flags & SDL_WINDOW_RESIZABLE) {
        desc.flags |= PXE_WIN_RESIZABLE;
    }
    SDL_strlcpy(desc.title, title ? title : "Pixel Neko App", sizeof(desc.title));
    SDL_strlcpy(win->title, desc.title, sizeof(win->title));

    int wid = pxe_win_create(&desc, &win->surf);
    if (wid < 0) {
        free(win);
        SDL_SetError("pxe_win_create failed (%d)", wid);
        return NULL;
    }

    win->pxe_win_id = wid;
    win->w = win->surf.width > 0 ? win->surf.width : w;
    win->h = win->surf.height > 0 ? win->surf.height : h;
    win->flags = flags | SDL_WINDOW_INPUT_FOCUS;
    win->focused = true;
    win->cursor_visible = true;
    g_sdl_active_win = win;

    if (flags & SDL_WINDOW_FULLSCREEN) {
        SDL_SetWindowFullscreen(win, true);
    }
    return win;
}

void SDL_DestroyWindow(SDL_Window* window) {
    if (!window) return;
    if (window->pxe_win_id >= 0) {
        pxe_win_set_cursor_visible(window->pxe_win_id, 1);
        pxe_win_destroy(window->pxe_win_id);
        window->pxe_win_id = -1;
    }
    if (g_sdl_active_win == window) {
        g_sdl_active_win = NULL;
    }
    free(window);
}

bool SDL_SetWindowTitle(SDL_Window* window, const char* title) {
    if (!window || !title) return false;
    SDL_strlcpy(window->title, title, sizeof(window->title));
    return pxe_win_set_title(window->pxe_win_id, title) == 0;
}

bool SDL_SetWindowFullscreen(SDL_Window* window, bool fullscreen) {
    if (!window) return false;
    int target = fullscreen ? PXE_WIN_STATE_FULLSCREEN : PXE_WIN_STATE_NORMAL;
    if (pxe_win_set_state(window->pxe_win_id, target) == 0) {
        window->fullscreen = fullscreen;
        if (fullscreen) window->flags |= SDL_WINDOW_FULLSCREEN;
        else window->flags &= ~SDL_WINDOW_FULLSCREEN;
        pxe_win_get_surface(window->pxe_win_id, &window->surf);
        window->w = window->surf.width;
        window->h = window->surf.height;
        return true;
    }
    return false;
}

SDL_WindowFlags SDL_GetWindowFlags(SDL_Window* window) {
    if (!window) return 0;
    SDL_WindowFlags f = window->flags;
    if (window->focused) f |= SDL_WINDOW_INPUT_FOCUS;
    else f &= ~SDL_WINDOW_INPUT_FOCUS;
    if (window->fullscreen) f |= SDL_WINDOW_FULLSCREEN;
    else f &= ~SDL_WINDOW_FULLSCREEN;
    return f;
}

bool SDL_GetWindowSize(SDL_Window* window, int* w, int* h) {
    if (!window) return false;
    if (w) *w = window->w;
    if (h) *h = window->h;
    return true;
}

bool SDL_GetWindowSizeInPixels(SDL_Window* window, int* w, int* h) {
    return SDL_GetWindowSize(window, w, h);
}

int SDL_PXE_GetWindowId(SDL_Window* window) {
    return window ? window->pxe_win_id : -1;
}

bool SDL_PXE_PresentARGB32(SDL_Window* window, const Uint32* src_argb,
                           int src_w, int src_h, int src_stride_px) {
    if (!window || !src_argb || src_w <= 0 || src_h <= 0) return false;
    if (pxe_win_get_surface(window->pxe_win_id, &window->surf) < 0 || !window->surf.pixels) {
        return false;
    }
    window->w = window->surf.width;
    window->h = window->surf.height;

    Uint32* dst = (Uint32*)window->surf.pixels;
    int dst_w = window->surf.width;
    int dst_h = window->surf.height;
    int dst_pitch = window->surf.pitch;
    int dst_stride = dst_pitch / 4;

    if (dst_w == src_w && dst_h == src_h) {
        pxe_blit_copy(dst, dst_pitch, src_argb, src_stride_px * 4, src_w, src_h);
    } else {
        /* Aspect-preserving letterboxed scaling into resized/fullscreen window */
        pxe_blit_fill_alpha(dst, dst_pitch, dst_w, dst_h, 0xFF000000u);
        int out_w = dst_w;
        int out_h = (dst_w * src_h) / src_w;
        if (out_h > dst_h) {
            out_h = dst_h;
            out_w = (dst_h * src_w) / src_h;
        }
        int ox = (dst_w - out_w) / 2;
        int oy = (dst_h - out_h) / 2;
        if (out_w > 0 && out_h > 0) {
            int32_t sx_step = (int32_t)(((int64_t)src_w << 16) / out_w);
            int32_t sy_step = (int32_t)(((int64_t)src_h << 16) / out_h);
            int32_t m[6] = {
                sx_step, 0, -ox * sx_step,
                0, sy_step, -oy * sy_step
            };
            pxe_blit_transform(dst, ox, oy, out_w, out_h, dst_stride, dst_w, dst_h,
                               src_argb, src_w, src_h, src_stride_px,
                               m, 0xFFFFFFFFu, PXE_BLEND_COPY, 0);
        }
    }

    pxe_win_swap_buffer(window->pxe_win_id, &window->surf);
    pxe_win_present(window->pxe_win_id);
    return true;
}

/* =========================================================================
 * Surfaces
 * ========================================================================= */
SDL_Surface* SDL_CreateSurface(int width, int height, SDL_PixelFormat format) {
    if (width <= 0 || height <= 0) return NULL;
    SDL_Surface* s = (SDL_Surface*)calloc(1, sizeof(SDL_Surface));
    if (!s) return NULL;
    s->w = width;
    s->h = height;
    s->pitch = width * 4;
    s->format = format;
    s->refcount = 1;
    s->owns_pixels = true;
    s->pixels = calloc((size_t)width * (size_t)height, 4);
    if (!s->pixels) {
        free(s);
        return NULL;
    }
    return s;
}

SDL_Surface* SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format,
                                   void* pixels, int pitch) {
    SDL_Surface* s = (SDL_Surface*)calloc(1, sizeof(SDL_Surface));
    if (!s) return NULL;
    s->w = width;
    s->h = height;
    s->pitch = pitch;
    s->format = format;
    s->pixels = pixels;
    s->refcount = 1;
    s->owns_pixels = false;
    return s;
}

void SDL_DestroySurface(SDL_Surface* surface) {
    if (!surface) return;
    if (surface->owns_pixels && surface->pixels) free(surface->pixels);
    free(surface);
}

/* =========================================================================
 * Renderer & Textures (SSE2 Software Renderer + Triangle Rasterizer)
 * ========================================================================= */
static void renderer_get_target(SDL_Renderer* r, Uint32** out_px, int* out_w, int* out_h, int* out_stride) {
    if (r->target) {
        *out_px = r->target->pixels;
        *out_w = r->target->w;
        *out_h = r->target->h;
        *out_stride = r->target->w;
    } else if (r->window && r->window->surf.pixels) {
        *out_px = (Uint32*)r->window->surf.pixels;
        *out_w = r->window->surf.width;
        *out_h = r->window->surf.height;
        *out_stride = r->window->surf.pitch / 4;
    } else {
        *out_px = NULL;
        *out_w = *out_h = *out_stride = 0;
    }
}

SDL_Renderer* SDL_CreateRenderer(SDL_Window* window, const char* name) {
    (void)name;
    if (!window) return NULL;
    SDL_Renderer* r = (SDL_Renderer*)calloc(1, sizeof(SDL_Renderer));
    if (!r) return NULL;
    r->window = window;
    r->draw_a = 255;
    r->draw_blend = SDL_BLENDMODE_NONE;
    return r;
}

void SDL_DestroyRenderer(SDL_Renderer* renderer) {
    free(renderer);
}

SDL_Texture* SDL_CreateTexture(SDL_Renderer* renderer, SDL_PixelFormat format,
                               int access, int w, int h) {
    (void)renderer; (void)format; (void)access;
    if (w <= 0 || h <= 0) return NULL;
    SDL_Texture* t = (SDL_Texture*)calloc(1, sizeof(SDL_Texture));
    if (!t) return NULL;
    t->w = w;
    t->h = h;
    t->blend = SDL_BLENDMODE_BLEND;
    t->mod_r = t->mod_g = t->mod_b = t->mod_a = 255;
    t->pixels = (Uint32*)calloc((size_t)w * (size_t)h, sizeof(Uint32));
    if (!t->pixels) {
        free(t);
        return NULL;
    }
    return t;
}

void SDL_DestroyTexture(SDL_Texture* texture) {
    if (!texture) return;
    free(texture->pixels);
    free(texture);
}

bool SDL_UpdateTexture(SDL_Texture* texture, const SDL_Rect* rect,
                       const void* pixels, int pitch) {
    if (!texture || !pixels) return false;
    int rx = rect ? rect->x : 0;
    int ry = rect ? rect->y : 0;
    int rw = rect ? rect->w : texture->w;
    int rh = rect ? rect->h : texture->h;
    if (rx < 0 || ry < 0 || rx + rw > texture->w || ry + rh > texture->h) return false;
    pxe_blit_copy(texture->pixels + (size_t)ry * (size_t)texture->w + rx,
                  texture->w * 4, (const Uint32*)pixels, pitch, rw, rh);
    return true;
}

bool SDL_SetTextureColorMod(SDL_Texture* t, Uint8 r, Uint8 g, Uint8 b) {
    if (!t) return false;
    t->mod_r = r; t->mod_g = g; t->mod_b = b;
    return true;
}

bool SDL_SetTextureAlphaMod(SDL_Texture* t, Uint8 alpha) {
    if (!t) return false;
    t->mod_a = alpha;
    return true;
}

bool SDL_SetTextureBlendMode(SDL_Texture* t, SDL_BlendMode blendMode) {
    if (!t) return false;
    t->blend = blendMode;
    return true;
}

bool SDL_SetRenderTarget(SDL_Renderer* r, SDL_Texture* t) {
    if (!r) return false;
    r->target = t;
    return true;
}

bool SDL_SetRenderDrawColor(SDL_Renderer* r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca) {
    if (!r) return false;
    r->draw_r = cr; r->draw_g = cg; r->draw_b = cb; r->draw_a = ca;
    return true;
}

bool SDL_SetRenderDrawBlendMode(SDL_Renderer* r, SDL_BlendMode blendMode) {
    if (!r) return false;
    r->draw_blend = blendMode;
    return true;
}

bool SDL_RenderClear(SDL_Renderer* r) {
    if (!r) return false;
    Uint32* dst; int dw, dh, stride;
    renderer_get_target(r, &dst, &dw, &dh, &stride);
    if (!dst || dw <= 0 || dh <= 0) return false;
    Uint32 col = 0xFF000000u | ((Uint32)r->draw_r << 16) | ((Uint32)r->draw_g << 8) | r->draw_b;
    pxe_blit_fill_alpha(dst, stride * 4, dw, dh, col);
    return true;
}

bool SDL_RenderFillRect(SDL_Renderer* r, const SDL_FRect* rect) {
    if (!r) return false;
    Uint32* dst; int dw, dh, stride;
    renderer_get_target(r, &dst, &dw, &dh, &stride);
    if (!dst) return false;
    int x = rect ? (int)rect->x : 0;
    int y = rect ? (int)rect->y : 0;
    int w = rect ? (int)rect->w : dw;
    int h = rect ? (int)rect->h : dh;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > dw) w = dw - x;
    if (y + h > dh) h = dh - y;
    if (w <= 0 || h <= 0) return true;
    Uint8 a = (r->draw_blend == SDL_BLENDMODE_NONE) ? 255 : r->draw_a;
    Uint32 col = ((Uint32)a << 24) | ((Uint32)r->draw_r << 16) | ((Uint32)r->draw_g << 8) | r->draw_b;
    pxe_blit_fill_alpha(dst + (size_t)y * (size_t)stride + x, stride * 4, w, h, col);
    return true;
}

bool SDL_RenderLine(SDL_Renderer* r, float fx1, float fy1, float fx2, float fy2) {
    if (!r) return false;
    Uint32* dst; int dw, dh, stride;
    renderer_get_target(r, &dst, &dw, &dh, &stride);
    if (!dst) return false;
    int x0 = (int)fx1, y0 = (int)fy1, x1 = (int)fx2, y1 = (int)fy2;
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    Uint32 col = 0xFF000000u | ((Uint32)r->draw_r << 16) | ((Uint32)r->draw_g << 8) | r->draw_b;
    for (;;) {
        if (x0 >= 0 && x0 < dw && y0 >= 0 && y0 < dh) {
            dst[(size_t)y0 * (size_t)stride + x0] = col;
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    return true;
}

bool SDL_RenderTexture(SDL_Renderer* r, SDL_Texture* tex,
                       const SDL_FRect* srcrect, const SDL_FRect* dstrect) {
    if (!r || !tex) return false;
    Uint32* dst; int dw, dh, dstride;
    renderer_get_target(r, &dst, &dw, &dh, &dstride);
    if (!dst) return false;

    int sx = srcrect ? (int)srcrect->x : 0;
    int sy = srcrect ? (int)srcrect->y : 0;
    int sw = srcrect ? (int)srcrect->w : tex->w;
    int sh = srcrect ? (int)srcrect->h : tex->h;
    int dx = dstrect ? (int)dstrect->x : 0;
    int dy = dstrect ? (int)dstrect->y : 0;
    int rw = dstrect ? (int)dstrect->w : sw;
    int rh = dstrect ? (int)dstrect->h : sh;
    if (sw <= 0 || sh <= 0 || rw <= 0 || rh <= 0) return true;

    Uint32 tint = ((Uint32)tex->mod_a << 24) | ((Uint32)tex->mod_r << 16) |
                  ((Uint32)tex->mod_g << 8) | (Uint32)tex->mod_b;
    int bmode = (tex->blend == SDL_BLENDMODE_ADD) ? PXE_BLEND_ADDITIVE :
                (tex->blend == SDL_BLENDMODE_NONE) ? PXE_BLEND_COPY : PXE_BLEND_ALPHA;

    if (sw == rw && sh == rh) {
        /* Fast clipped 1:1 SSE2 path */
        if (dx < 0) { sx -= dx; rw += dx; dx = 0; }
        if (dy < 0) { sy -= dy; rh += dy; dy = 0; }
        if (sx < 0) { dx -= sx; rw += sx; sx = 0; }
        if (sy < 0) { dy -= sy; rh += sy; sy = 0; }
        if (dx + rw > dw) rw = dw - dx;
        if (dy + rh > dh) rh = dh - dy;
        if (sx + rw > tex->w) rw = tex->w - sx;
        if (sy + rh > tex->h) rh = tex->h - sy;
        if (rw <= 0 || rh <= 0) return true;

        Uint32* dptr = dst + (size_t)dy * (size_t)dstride + dx;
        const Uint32* sptr = tex->pixels + (size_t)sy * (size_t)tex->w + sx;
        if (bmode == PXE_BLEND_COPY && tint == 0xFFFFFFFFu) {
            pxe_blit_copy(dptr, dstride * 4, sptr, tex->w * 4, rw, rh);
        } else if (bmode == PXE_BLEND_ADDITIVE) {
            pxe_blit_additive(dptr, dstride * 4, sptr, tex->w * 4, rw, rh, tint);
        } else {
            pxe_blit_tint_alpha(dptr, dstride * 4, sptr, tex->w * 4, rw, rh, tint);
        }
        return true;
    }

    int32_t step_x = (int32_t)(((int64_t)sw << 16) / rw);
    int32_t step_y = (int32_t)(((int64_t)sh << 16) / rh);
    int32_t m[6] = {
        step_x, 0, (sx << 16) - dx * step_x,
        0, step_y, (sy << 16) - dy * step_y
    };
    pxe_blit_transform(dst, dx, dy, rw, rh, dstride, dw, dh,
                       tex->pixels, tex->w, tex->h, tex->w, m, tint, bmode, 0);
    return true;
}

bool SDL_RenderTextureRotated(SDL_Renderer* r, SDL_Texture* tex,
                              const SDL_FRect* srcrect, const SDL_FRect* dstrect,
                              double angle, const SDL_FPoint* center, SDL_FlipMode flip) {
    if (!r || !tex) return false;
    if (angle == 0.0 && flip == SDL_FLIP_NONE) {
        return SDL_RenderTexture(r, tex, srcrect, dstrect);
    }
    Uint32* dst; int dw, dh, dstride;
    renderer_get_target(r, &dst, &dw, &dh, &dstride);
    if (!dst) return false;

    float sx = srcrect ? srcrect->x : 0.0f;
    float sy = srcrect ? srcrect->y : 0.0f;
    float sw = srcrect ? srcrect->w : (float)tex->w;
    float sh = srcrect ? srcrect->h : (float)tex->h;
    float dx = dstrect ? dstrect->x : 0.0f;
    float dy = dstrect ? dstrect->y : 0.0f;
    float rw = dstrect ? dstrect->w : sw;
    float rh = dstrect ? dstrect->h : sh;
    if (rw <= 0.0f || rh <= 0.0f) return true;

    float cx = center ? (dx + center->x) : (dx + rw * 0.5f);
    float cy = center ? (dy + center->y) : (dy + rh * 0.5f);
    double rad = -angle * 3.14159265358979323846 / 180.0;
    float cs = (float)cos(rad);
    float sn = (float)sin(rad);

    float scx = sw / rw;
    float scy = sh / rh;
    if (flip & SDL_FLIP_HORIZONTAL) scx = -scx;
    if (flip & SDL_FLIP_VERTICAL)   scy = -scy;

    float ox = (flip & SDL_FLIP_HORIZONTAL) ? (sx + sw - 1.0f) : sx;
    float oy = (flip & SDL_FLIP_VERTICAL)   ? (sy + sh - 1.0f) : sy;

    /* Compute rotated bounding box in dst space */
    float p_x[4] = { dx, dx + rw, dx + rw, dx };
    float p_y[4] = { dy, dy, dy + rh, dy + rh };
    float rcs = (float)cos(-rad), rsn = (float)sin(-rad);
    float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
    for (int i = 0; i < 4; i++) {
        float lx = p_x[i] - cx, ly = p_y[i] - cy;
        float wx = cx + lx * rcs - ly * rsn;
        float wy = cy + lx * rsn + ly * rcs;
        if (wx < minx) minx = wx;
        if (wy < miny) miny = wy;
        if (wx > maxx) maxx = wx;
        if (wy > maxy) maxy = wy;
    }

    /* Inverse map: dst (x,y) -> unrotated local -> src (u,v) */
    float a00 =  cs * scx, a01 = -sn * scx;
    float a10 =  sn * scy, a11 =  cs * scy;
    float tx_base = (cx - dx) * scx + ox;
    float ty_base = (cy - dy) * scy + oy;
    float c0 = tx_base - a00 * cx - a01 * cy;
    float c1 = ty_base - a10 * cx - a11 * cy;

    int32_t m[6] = {
        (int32_t)(a00 * 65536.0f), (int32_t)(a01 * 65536.0f), (int32_t)(c0 * 65536.0f),
        (int32_t)(a10 * 65536.0f), (int32_t)(a11 * 65536.0f), (int32_t)(c1 * 65536.0f)
    };
    Uint32 tint = ((Uint32)tex->mod_a << 24) | ((Uint32)tex->mod_r << 16) |
                  ((Uint32)tex->mod_g << 8) | (Uint32)tex->mod_b;
    int bmode = (tex->blend == SDL_BLENDMODE_ADD) ? PXE_BLEND_ADDITIVE :
                (tex->blend == SDL_BLENDMODE_NONE) ? PXE_BLEND_COPY : PXE_BLEND_ALPHA;
    pxe_blit_transform(dst, (int)floorf(minx), (int)floorf(miny),
                       (int)ceilf(maxx - minx) + 1, (int)ceilf(maxy - miny) + 1,
                       dstride, dw, dh, tex->pixels, tex->w, tex->h, tex->w,
                       m, tint, bmode, 1);
    return true;
}

static inline Uint32 clamp_u8_f(float f) {
    int v = (int)(f * 255.0f + 0.5f);
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (Uint32)v;
}

bool SDL_RenderGeometry(SDL_Renderer* r, SDL_Texture* tex,
                        const SDL_Vertex* vertices, int num_vertices,
                        const int* indices, int num_indices) {
    if (!r || !vertices || num_vertices < 3) return false;
    Uint32* dst; int dw, dh, dstride;
    renderer_get_target(r, &dst, &dw, &dh, &dstride);
    if (!dst) return false;

    int tri_count = (indices && num_indices >= 3) ? (num_indices / 3) : (num_vertices / 3);
    SDL_BlendMode bmode = tex ? tex->blend : r->draw_blend;

    for (int t = 0; t < tri_count; t++) {
        int i0 = indices ? indices[t * 3 + 0] : (t * 3 + 0);
        int i1 = indices ? indices[t * 3 + 1] : (t * 3 + 1);
        int i2 = indices ? indices[t * 3 + 2] : (t * 3 + 2);
        if (i0 < 0 || i0 >= num_vertices || i1 < 0 || i1 >= num_vertices ||
            i2 < 0 || i2 >= num_vertices) continue;

        const SDL_Vertex* v0 = &vertices[i0];
        const SDL_Vertex* v1 = &vertices[i1];
        const SDL_Vertex* v2 = &vertices[i2];

        float x0 = v0->position.x, y0 = v0->position.y;
        float x1 = v1->position.x, y1 = v1->position.y;
        float x2 = v2->position.x, y2 = v2->position.y;
        float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
        if (fabsf(area) < 1e-4f) continue;
        float inv_area = 1.0f / area;

        int minx = (int)floorf(fminf(x0, fminf(x1, x2)));
        int maxx = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
        int miny = (int)floorf(fminf(y0, fminf(y1, y2)));
        int maxy = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
        if (minx < 0) minx = 0;
        if (miny < 0) miny = 0;
        if (maxx >= dw) maxx = dw - 1;
        if (maxy >= dh) maxy = dh - 1;

        for (int py = miny; py <= maxy; py++) {
            float fy = (float)py + 0.5f;
            Uint32* row = dst + (size_t)py * (size_t)dstride;
            for (int px = minx; px <= maxx; px++) {
                float fx = (float)px + 0.5f;
                float w0 = ((x1 - fx) * (y2 - fy) - (y1 - fy) * (x2 - fx)) * inv_area;
                float w1 = ((x2 - fx) * (y0 - fy) - (y2 - fy) * (x0 - fx)) * inv_area;
                float w2 = 1.0f - w0 - w1;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                Uint32 cr = clamp_u8_f(w0 * v0->color.r + w1 * v1->color.r + w2 * v2->color.r);
                Uint32 cg = clamp_u8_f(w0 * v0->color.g + w1 * v1->color.g + w2 * v2->color.g);
                Uint32 cb = clamp_u8_f(w0 * v0->color.b + w1 * v1->color.b + w2 * v2->color.b);
                Uint32 ca = clamp_u8_f(w0 * v0->color.a + w1 * v1->color.a + w2 * v2->color.a);

                if (tex) {
                    float u = w0 * v0->tex_coord.x + w1 * v1->tex_coord.x + w2 * v2->tex_coord.x;
                    float v = w0 * v0->tex_coord.y + w1 * v1->tex_coord.y + w2 * v2->tex_coord.y;
                    int tx = (int)(u * (float)tex->w);
                    int ty = (int)(v * (float)tex->h);
                    if (tx < 0) tx = 0; else if (tx >= tex->w) tx = tex->w - 1;
                    if (ty < 0) ty = 0; else if (ty >= tex->h) ty = tex->h - 1;
                    Uint32 tp = tex->pixels[(size_t)ty * (size_t)tex->w + tx];
                    ca = (ca * ((tp >> 24) & 0xFFu) * tex->mod_a) / 65025u;
                    cr = (cr * ((tp >> 16) & 0xFFu) * tex->mod_r) / 65025u;
                    cg = (cg * ((tp >> 8)  & 0xFFu) * tex->mod_g) / 65025u;
                    cb = (cb * (tp & 0xFFu)         * tex->mod_b) / 65025u;
                }
                if (ca == 0u) continue;
                Uint32 d = row[px];
                if (bmode == SDL_BLENDMODE_ADD) {
                    Uint32 dr = ((d >> 16) & 0xFFu) + (cr * ca) / 255u; if (dr > 255u) dr = 255u;
                    Uint32 dg = ((d >> 8)  & 0xFFu) + (cg * ca) / 255u; if (dg > 255u) dg = 255u;
                    Uint32 db = (d & 0xFFu)         + (cb * ca) / 255u; if (db > 255u) db = 255u;
                    row[px] = 0xFF000000u | (dr << 16) | (dg << 8) | db;
                } else if (bmode == SDL_BLENDMODE_NONE || ca == 255u) {
                    row[px] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
                } else {
                    Uint32 inv = 255u - ca;
                    Uint32 dr = (cr * ca + ((d >> 16) & 0xFFu) * inv) / 255u;
                    Uint32 dg = (cg * ca + ((d >> 8)  & 0xFFu) * inv) / 255u;
                    Uint32 db = (cb * ca + (d & 0xFFu)         * inv) / 255u;
                    row[px] = 0xFF000000u | (dr << 16) | (dg << 8) | db;
                }
            }
        }
    }
    return true;
}

bool SDL_RenderPresent(SDL_Renderer* r) {
    if (!r || !r->window) return false;
    pxe_win_swap_buffer(r->window->pxe_win_id, &r->window->surf);
    pxe_win_present(r->window->pxe_win_id);
    r->window->w = r->window->surf.width;
    r->window->h = r->window->surf.height;
    return true;
}

bool SDL_RenderCopy(SDL_Renderer* r, SDL_Texture* tex,
                    const SDL_Rect* srcrect, const SDL_Rect* dstrect) {
    SDL_FRect sf, df;
    if (srcrect) { sf.x = (float)srcrect->x; sf.y = (float)srcrect->y; sf.w = (float)srcrect->w; sf.h = (float)srcrect->h; }
    if (dstrect) { df.x = (float)dstrect->x; df.y = (float)dstrect->y; df.w = (float)dstrect->w; df.h = (float)dstrect->h; }
    return SDL_RenderTexture(r, tex, srcrect ? &sf : NULL, dstrect ? &df : NULL);
}

bool SDL_RenderCopyEx(SDL_Renderer* r, SDL_Texture* tex,
                      const SDL_Rect* srcrect, const SDL_Rect* dstrect,
                      double angle, const SDL_Point* center, SDL_FlipMode flip) {
    SDL_FRect sf, df;
    SDL_FPoint cf;
    if (srcrect) { sf.x = (float)srcrect->x; sf.y = (float)srcrect->y; sf.w = (float)srcrect->w; sf.h = (float)srcrect->h; }
    if (dstrect) { df.x = (float)dstrect->x; df.y = (float)dstrect->y; df.w = (float)dstrect->w; df.h = (float)dstrect->h; }
    if (center)  { cf.x = (float)center->x;  cf.y = (float)center->y; }
    return SDL_RenderTextureRotated(r, tex, srcrect ? &sf : NULL, dstrect ? &df : NULL,
                                    angle, center ? &cf : NULL, flip);
}

/* =========================================================================
 * GL Context Shim (Software framebuffer presentation)
 * ========================================================================= */
bool SDL_GL_SetAttribute(SDL_GLAttr attr, int value) {
    (void)attr; (void)value;
    return true;
}

SDL_GLContext SDL_GL_CreateContext(SDL_Window* window) {
    return (SDL_GLContext)window;
}

bool SDL_GL_DestroyContext(SDL_GLContext context) {
    (void)context;
    return true;
}

bool SDL_GL_SetSwapInterval(int interval) {
    (void)interval;
    return true;
}

bool SDL_GL_SwapWindow(SDL_Window* window) {
    if (!window) return false;
    pxe_win_swap_buffer(window->pxe_win_id, &window->surf);
    pxe_win_present(window->pxe_win_id);
    return true;
}

void* SDL_GL_GetProcAddress(const char* proc) {
    (void)proc;
    return NULL;
}

bool SDL_ShowSimpleMessageBox(Uint32 flags, const char* title, const char* message, SDL_Window* window) {
    (void)flags; (void)window;
    char banner[128];
    banner[0] = '\0';
    if (title && title[0]) {
        SDL_strlcpy(banner, title, sizeof(banner));
        SDL_strlcat(banner, ": ", sizeof(banner));
    }
    if (message) {
        SDL_strlcat(banner, message, sizeof(banner));
    }
    pxe_notify_banner(banner);
    pxe_debug_log(banner);
    pxe_debug_log("\n");
    return true;
}

/* =========================================================================
 * Cursor & Clipboard
 * ========================================================================= */
SDL_Cursor* SDL_CreateSystemCursor(SDL_SystemCursor id) {
    SDL_Cursor* c = (SDL_Cursor*)calloc(1, sizeof(SDL_Cursor));
    if (c) c->id = (int)id;
    return c;
}

SDL_Cursor* SDL_CreateColorCursor(SDL_Surface* surface, int hot_x, int hot_y) {
    (void)surface;
    SDL_Cursor* c = (SDL_Cursor*)calloc(1, sizeof(SDL_Cursor));
    if (c) { c->id = -1; c->hot_x = hot_x; c->hot_y = hot_y; }
    return c;
}

SDL_Cursor* SDL_GetDefaultCursor(void) {
    return &g_default_cursor;
}

bool SDL_SetCursor(SDL_Cursor* cursor) {
    (void)cursor;
    return true;
}

void SDL_DestroyCursor(SDL_Cursor* cursor) {
    if (cursor && cursor != &g_default_cursor) free(cursor);
}

bool SDL_ShowCursor(void) {
    if (g_sdl_active_win) {
        g_sdl_active_win->cursor_visible = true;
        pxe_win_set_cursor_visible(g_sdl_active_win->pxe_win_id, 1);
    }
    return true;
}

bool SDL_HideCursor(void) {
    if (g_sdl_active_win) {
        g_sdl_active_win->cursor_visible = false;
        pxe_win_set_cursor_visible(g_sdl_active_win->pxe_win_id, 0);
    }
    return true;
}

char* SDL_GetClipboardText(void) {
    char* buf = (char*)calloc(1, 4096);
    if (!buf) return NULL;
    if (pxe_clipboard_get(buf, 4096) < 0) buf[0] = '\0';
    return buf;
}

bool SDL_SetClipboardText(const char* text) {
    return pxe_clipboard_set(text ? text : "") >= 0;
}
