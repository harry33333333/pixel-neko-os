#ifndef _SDL_PXE_INTERNAL_H
#define _SDL_PXE_INTERNAL_H

#include <SDL3/SDL.h>
#include <pxe/abi.h>
#include <pxe/gui.h>
#include <pxe/gfx.h>
#include <pxe/sys.h>
#include <pxe/audio.h>

struct SDL_Window {
    int               pxe_win_id;
    pxe_win_surface_t surf;
    int               w;
    int               h;
    SDL_WindowFlags   flags;
    bool              focused;
    bool              fullscreen;
    bool              cursor_visible;
    bool              text_input_active;
    bool              mouse_inside;
    float             mouse_x;
    float             mouse_y;
    Uint32            mouse_buttons;
    Uint64            last_click_ms;
    Uint8             last_click_btn;
    float             last_click_x;
    float             last_click_y;
    char              title[64];
};

extern SDL_Window* g_sdl_active_win;
extern SDL_InitFlags g_sdl_init_flags;

void sdl_events_reset(void);
void sdl_events_push(const SDL_Event* ev);
void sdl_audio_shutdown_all(void);

#endif /* _SDL_PXE_INTERNAL_H */
