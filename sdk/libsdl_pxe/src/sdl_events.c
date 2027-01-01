/*
 * Pixel Neko OS - libsdl_pxe Event Queue & Input Translation (MIT)
 */

#include "sdl_internal.h"
#include <string.h>

#define SDL_EV_QUEUE_CAP 256

static SDL_Event g_ev_q[SDL_EV_QUEUE_CAP];
static int g_ev_head = 0;
static int g_ev_tail = 0;
static int g_ev_count = 0;

void sdl_events_reset(void) {
    g_ev_head = 0;
    g_ev_tail = 0;
    g_ev_count = 0;
}

void sdl_events_push(const SDL_Event* ev) {
    if (!ev || g_ev_count >= SDL_EV_QUEUE_CAP) return;
    g_ev_q[g_ev_tail] = *ev;
    if (ev->type == SDL_EVENT_TEXT_INPUT) {
        g_ev_q[g_ev_tail].text.text = g_ev_q[g_ev_tail].text._storage;
    }
    g_ev_tail = (g_ev_tail + 1) % SDL_EV_QUEUE_CAP;
    g_ev_count++;
}

static SDL_Keycode pxe_key_to_sdl(int key) {
    if (key >= 'A' && key <= 'Z') return (SDL_Keycode)(key - 'A' + SDLK_A);
    if (key >= 'a' && key <= 'z') return (SDL_Keycode)key;
    if (key >= '0' && key <= '9') return (SDL_Keycode)key;
    switch (key) {
        case PXE_KEY_BACKSPACE: return SDLK_BACKSPACE;
        case PXE_KEY_TAB:       return SDLK_TAB;
        case PXE_KEY_ENTER:
        case '\r':              return SDLK_RETURN;
        case PXE_KEY_ESC:       return SDLK_ESCAPE;
        case ' ':               return SDLK_SPACE;
        case PXE_KEY_DELETE:    return SDLK_DELETE;
        case PXE_KEY_UP:        return SDLK_UP;
        case PXE_KEY_DOWN:      return SDLK_DOWN;
        case PXE_KEY_LEFT:      return SDLK_LEFT;
        case PXE_KEY_RIGHT:     return SDLK_RIGHT;
        case PXE_KEY_HOME:      return SDLK_HOME;
        case PXE_KEY_END:       return SDLK_END;
        case PXE_KEY_PGUP:      return SDLK_PAGEUP;
        case PXE_KEY_PGDN:      return SDLK_PAGEDOWN;
        case PXE_KEY_F1:        return SDLK_F1;
        case PXE_KEY_F2:        return SDLK_F2;
        case PXE_KEY_F3:        return SDLK_F3;
        case PXE_KEY_F4:        return SDLK_F4;
        case PXE_KEY_F5:        return SDLK_F5;
        case PXE_KEY_F6:        return SDLK_F6;
        case PXE_KEY_F7:        return SDLK_F7;
        case PXE_KEY_F8:        return SDLK_F8;
        case PXE_KEY_F9:        return SDLK_F9;
        case PXE_KEY_F10:       return SDLK_F10;
        case PXE_KEY_F11:       return SDLK_F11;
        case PXE_KEY_F12:       return SDLK_F12;
        case PXE_KEY_KP0:       return SDLK_KP_0;
        case PXE_KEY_KP1:       return SDLK_KP_1;
        case PXE_KEY_KP2:       return SDLK_KP_2;
        case PXE_KEY_KP3:       return SDLK_KP_3;
        case PXE_KEY_KP4:       return SDLK_KP_4;
        case PXE_KEY_KP5:       return SDLK_KP_5;
        case PXE_KEY_KP6:       return SDLK_KP_6;
        case PXE_KEY_KP7:       return SDLK_KP_7;
        case PXE_KEY_KP8:       return SDLK_KP_8;
        case PXE_KEY_KP9:       return SDLK_KP_9;
        case '-': case '_':     return SDLK_MINUS;
        case '=': case '+':     return SDLK_EQUALS;
        case '[': case '{':     return SDLK_LEFTBRACKET;
        case ']': case '}':     return SDLK_RIGHTBRACKET;
        case '\\': case '|':    return SDLK_BACKSLASH;
        case ';': case ':':     return SDLK_SEMICOLON;
        case '\'': case '"':    return SDLK_APOSTROPHE;
        case ',': case '<':     return SDLK_COMMA;
        case '.': case '>':     return SDLK_PERIOD;
        case '/': case '?':     return SDLK_SLASH;
        case '`': case '~':     return SDLK_GRAVE;
        default:
            if (key >= 0x20 && key <= 0x7E) return (SDL_Keycode)key;
            return SDLK_UNKNOWN;
    }
}

static SDL_Keymod pxe_mods_to_sdl(uint32_t mods) {
    SDL_Keymod m = SDL_KMOD_NONE;
    if (mods & PXE_MOD_CTRL)  m |= SDL_KMOD_LCTRL;
    if (mods & PXE_MOD_SHIFT) m |= SDL_KMOD_LSHIFT;
    if (mods & PXE_MOD_ALT)   m |= SDL_KMOD_LALT;
    return m;
}

static Uint32 pxe_btns_to_sdl_mask(uint32_t b) {
    Uint32 m = 0;
    if (b & PXE_BTN_LEFT)   m |= SDL_BUTTON_LMASK;
    if (b & PXE_BTN_MIDDLE) m |= SDL_BUTTON_MMASK;
    if (b & PXE_BTN_RIGHT)  m |= SDL_BUTTON_RMASK;
    return m;
}

static void emit_mouse_button(SDL_Window* win, Uint8 btn, bool down, float x, float y, Uint64 ts) {
    SDL_Event se;
    memset(&se, 0, sizeof(se));
    se.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    se.button.timestamp = ts;
    se.button.windowID = (Uint32)win->pxe_win_id;
    se.button.button = btn;
    se.button.down = down;
    se.button.x = x;
    se.button.y = y;
    se.button.clicks = 1;
    if (down) {
        Uint64 now_ms = SDL_GetTicks();
        float dx = x - win->last_click_x;
        float dy = y - win->last_click_y;
        if (win->last_click_btn == btn && (now_ms - win->last_click_ms) < 400 &&
            dx * dx + dy * dy < 64.0f) {
            se.button.clicks = 2;
            win->last_click_ms = 0;
        } else {
            win->last_click_ms = now_ms;
            win->last_click_btn = btn;
            win->last_click_x = x;
            win->last_click_y = y;
        }
    }
    sdl_events_push(&se);
}

void SDL_PumpEvents(void) {
    SDL_Window* win = g_sdl_active_win;
    if (!win || win->pxe_win_id < 0) return;

    pxe_event_t pev;
    while (pxe_win_poll_event(win->pxe_win_id, &pev) > 0) {
        Uint64 ts = pxe_get_time_ns();
        SDL_Event se;
        memset(&se, 0, sizeof(se));

        switch (pev.type) {
            case PXE_EV_CLOSE:
                se.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
                se.window.timestamp = ts;
                se.window.windowID = (Uint32)win->pxe_win_id;
                sdl_events_push(&se);
                se.type = SDL_EVENT_QUIT;
                sdl_events_push(&se);
                break;

            case PXE_EV_REDRAW:
                se.type = SDL_EVENT_WINDOW_EXPOSED;
                se.window.timestamp = ts;
                se.window.windowID = (Uint32)win->pxe_win_id;
                sdl_events_push(&se);
                break;

            case PXE_EV_RESIZE:
                pxe_win_get_surface(win->pxe_win_id, &win->surf);
                win->w = pev.w > 0 ? pev.w : win->surf.width;
                win->h = pev.h > 0 ? pev.h : win->surf.height;
                se.type = SDL_EVENT_WINDOW_RESIZED;
                se.window.timestamp = ts;
                se.window.windowID = (Uint32)win->pxe_win_id;
                se.window.data1 = win->w;
                se.window.data2 = win->h;
                sdl_events_push(&se);
                break;

            case PXE_EV_STATE_CHANGE:
                win->fullscreen = (pev.arg0 == PXE_WIN_STATE_FULLSCREEN);
                if (win->fullscreen) win->flags |= SDL_WINDOW_FULLSCREEN;
                else win->flags &= ~SDL_WINDOW_FULLSCREEN;
                break;

            case PXE_EV_FOCUS_GAINED:
                win->focused = true;
                se.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
                se.window.timestamp = ts;
                se.window.windowID = (Uint32)win->pxe_win_id;
                sdl_events_push(&se);
                break;

            case PXE_EV_FOCUS_LOST:
                win->focused = false;
                se.type = SDL_EVENT_WINDOW_FOCUS_LOST;
                se.window.timestamp = ts;
                se.window.windowID = (Uint32)win->pxe_win_id;
                sdl_events_push(&se);
                break;

            case PXE_EV_MOUSE_MOVE: {
                float nx = (float)pev.x;
                float ny = (float)pev.y;
                if (!win->mouse_inside) {
                    win->mouse_inside = true;
                    SDL_Event ent;
                    memset(&ent, 0, sizeof(ent));
                    ent.type = SDL_EVENT_WINDOW_MOUSE_ENTER;
                    ent.window.timestamp = ts;
                    ent.window.windowID = (Uint32)win->pxe_win_id;
                    sdl_events_push(&ent);
                }
                se.type = SDL_EVENT_MOUSE_MOTION;
                se.motion.timestamp = ts;
                se.motion.windowID = (Uint32)win->pxe_win_id;
                se.motion.xrel = nx - win->mouse_x;
                se.motion.yrel = ny - win->mouse_y;
                se.motion.x = nx;
                se.motion.y = ny;
                win->mouse_x = nx;
                win->mouse_y = ny;
                win->mouse_buttons = pxe_btns_to_sdl_mask(pev.buttons);
                se.motion.state = win->mouse_buttons;
                sdl_events_push(&se);
                break;
            }

            case PXE_EV_MOUSE_DOWN: {
                float nx = (float)pev.x, ny = (float)pev.y;
                win->mouse_x = nx; win->mouse_y = ny;
                Uint32 new_mask = pxe_btns_to_sdl_mask(pev.buttons);
                Uint32 pressed = new_mask & ~win->mouse_buttons;
                if (pressed == 0) pressed = new_mask ? new_mask : SDL_BUTTON_LMASK;
                win->mouse_buttons |= pressed;
                if (pressed & SDL_BUTTON_LMASK) emit_mouse_button(win, SDL_BUTTON_LEFT, true, nx, ny, ts);
                if (pressed & SDL_BUTTON_RMASK) emit_mouse_button(win, SDL_BUTTON_RIGHT, true, nx, ny, ts);
                if (pressed & SDL_BUTTON_MMASK) emit_mouse_button(win, SDL_BUTTON_MIDDLE, true, nx, ny, ts);
                break;
            }

            case PXE_EV_MOUSE_UP: {
                float nx = (float)pev.x, ny = (float)pev.y;
                win->mouse_x = nx; win->mouse_y = ny;
                Uint32 rel = pxe_btns_to_sdl_mask(pev.buttons);
                if (rel == 0) rel = win->mouse_buttons ? win->mouse_buttons : SDL_BUTTON_LMASK;
                win->mouse_buttons &= ~rel;
                if (rel & SDL_BUTTON_LMASK) emit_mouse_button(win, SDL_BUTTON_LEFT, false, nx, ny, ts);
                if (rel & SDL_BUTTON_RMASK) emit_mouse_button(win, SDL_BUTTON_RIGHT, false, nx, ny, ts);
                if (rel & SDL_BUTTON_MMASK) emit_mouse_button(win, SDL_BUTTON_MIDDLE, false, nx, ny, ts);
                break;
            }

            case PXE_EV_MOUSE_WHEEL:
                se.type = SDL_EVENT_MOUSE_WHEEL;
                se.wheel.timestamp = ts;
                se.wheel.windowID = (Uint32)win->pxe_win_id;
                se.wheel.y = (float)pev.arg0;
                se.wheel.integer_y = pev.arg0;
                sdl_events_push(&se);
                break;

            case PXE_EV_KEY_DOWN: {
                if (pev.key == PXE_KEY_UTF8 && pev.text[0]) {
                    se.type = SDL_EVENT_TEXT_INPUT;
                    se.text.timestamp = ts;
                    se.text.windowID = (Uint32)win->pxe_win_id;
                    SDL_strlcpy(se.text._storage, pev.text, sizeof(se.text._storage));
                    se.text.text = se.text._storage;
                    sdl_events_push(&se);
                    break;
                }
                se.type = SDL_EVENT_KEY_DOWN;
                se.key.timestamp = ts;
                se.key.windowID = (Uint32)win->pxe_win_id;
                se.key.key = pxe_key_to_sdl(pev.key);
                se.key.mod = pxe_mods_to_sdl(pev.modifiers);
                se.key.down = true;
                se.key.repeat = false;
                sdl_events_push(&se);

                if (win->text_input_active && pev.key >= 0x20 && pev.key <= 0x7E &&
                    !(pev.modifiers & (PXE_MOD_CTRL | PXE_MOD_ALT))) {
                    SDL_Event te;
                    memset(&te, 0, sizeof(te));
                    te.type = SDL_EVENT_TEXT_INPUT;
                    te.text.timestamp = ts;
                    te.text.windowID = (Uint32)win->pxe_win_id;
                    te.text._storage[0] = (char)pev.key;
                    te.text._storage[1] = '\0';
                    te.text.text = te.text._storage;
                    sdl_events_push(&te);
                }
                break;
            }

            case PXE_EV_KEY_UP:
                se.type = SDL_EVENT_KEY_UP;
                se.key.timestamp = ts;
                se.key.windowID = (Uint32)win->pxe_win_id;
                se.key.key = pxe_key_to_sdl(pev.key);
                se.key.mod = pxe_mods_to_sdl(pev.modifiers);
                se.key.down = false;
                sdl_events_push(&se);
                break;

            default:
                break;
        }
    }
}

bool SDL_PollEvent(SDL_Event* event) {
    SDL_PumpEvents();
    if (g_ev_count <= 0) return false;
    if (event) {
        *event = g_ev_q[g_ev_head];
        if (event->type == SDL_EVENT_TEXT_INPUT) {
            event->text.text = event->text._storage;
        }
    }
    g_ev_head = (g_ev_head + 1) % SDL_EV_QUEUE_CAP;
    g_ev_count--;
    return true;
}

bool SDL_WaitEventTimeout(SDL_Event* event, Sint32 timeoutMS) {
    if (SDL_PollEvent(event)) return true;
    Uint64 start = SDL_GetTicks();
    for (;;) {
        if (SDL_PollEvent(event)) return true;
        if (timeoutMS >= 0 && (Sint64)(SDL_GetTicks() - start) >= (Sint64)timeoutMS) {
            return false;
        }
        pxe_sleep_us(2000);
    }
}

bool SDL_HasEvents(Uint32 minType, Uint32 maxType) {
    SDL_PumpEvents();
    for (int i = 0; i < g_ev_count; i++) {
        Uint32 t = g_ev_q[(g_ev_head + i) % SDL_EV_QUEUE_CAP].type;
        if (t >= minType && t <= maxType) return true;
    }
    return false;
}

SDL_MouseButtonFlags SDL_GetMouseState(float* x, float* y) {
    SDL_Window* win = g_sdl_active_win;
    if (!win) {
        if (x) *x = 0.0f;
        if (y) *y = 0.0f;
        return 0;
    }
    if (x) *x = win->mouse_x;
    if (y) *y = win->mouse_y;
    return win->mouse_buttons;
}

bool SDL_StartTextInput(SDL_Window* window) {
    if (window) window->text_input_active = true;
    return true;
}

bool SDL_StopTextInput(SDL_Window* window) {
    if (window) window->text_input_active = false;
    return true;
}

bool SDL_TextInputActive(SDL_Window* window) {
    return window ? window->text_input_active : false;
}

bool SDL_SetTextInputArea(SDL_Window* window, const SDL_Rect* rect, int cursor) {
    (void)window; (void)cursor;
    if (rect) {
        pxe_ime_set_cursor_pos(rect->x, rect->y + rect->h);
    }
    return true;
}
