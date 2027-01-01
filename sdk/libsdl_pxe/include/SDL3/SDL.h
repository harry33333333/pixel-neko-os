#ifndef _SDL3_SDL_H
#define _SDL3_SDL_H

#include "SDL_stdinc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Init & Subsystem Flags
 * ========================================================================= */
typedef Uint32 SDL_InitFlags;
#define SDL_INIT_AUDIO    0x00000010u
#define SDL_INIT_VIDEO    0x00000020u
#define SDL_INIT_JOYSTICK 0x00000200u
#define SDL_INIT_EVENTS   0x00004000u

bool SDL_Init(SDL_InitFlags flags);
bool SDL_InitSubSystem(SDL_InitFlags flags);
void SDL_QuitSubSystem(SDL_InitFlags flags);
SDL_InitFlags SDL_WasInit(SDL_InitFlags flags);
void SDL_Quit(void);

/* =========================================================================
 * Error & Logging
 * ========================================================================= */
const char* SDL_GetError(void);
bool        SDL_SetError(const char* fmt, ...);
void        SDL_ClearError(void);

typedef enum {
    SDL_LOG_CATEGORY_APPLICATION = 0,
    SDL_LOG_CATEGORY_ERROR,
    SDL_LOG_CATEGORY_ASSERT,
    SDL_LOG_CATEGORY_SYSTEM,
    SDL_LOG_CATEGORY_AUDIO,
    SDL_LOG_CATEGORY_VIDEO,
    SDL_LOG_CATEGORY_RENDER,
    SDL_LOG_CATEGORY_INPUT
} SDL_LogCategory;

typedef enum {
    SDL_LOG_PRIORITY_TRACE = 1,
    SDL_LOG_PRIORITY_VERBOSE,
    SDL_LOG_PRIORITY_DEBUG,
    SDL_LOG_PRIORITY_INFO,
    SDL_LOG_PRIORITY_WARN,
    SDL_LOG_PRIORITY_ERROR,
    SDL_LOG_PRIORITY_CRITICAL
} SDL_LogPriority;

void SDL_LogMessage(int category, SDL_LogPriority priority, const char* fmt, ...);

/* =========================================================================
 * Hints & Properties
 * ========================================================================= */
#define SDL_HINT_APP_ID                "SDL_APP_ID"
#define SDL_HINT_ORIENTATIONS          "SDL_ORIENTATIONS"
#define SDL_HINT_EMSCRIPTEN_ASYNCIFY   "SDL_EMSCRIPTEN_ASYNCIFY"

bool        SDL_SetHint(const char* name, const char* value);
const char* SDL_GetHint(const char* name);

typedef Uint32 SDL_PropertiesID;
SDL_PropertiesID SDL_CreateProperties(void);
void             SDL_DestroyProperties(SDL_PropertiesID props);
bool             SDL_SetNumberProperty(SDL_PropertiesID props, const char* name, Sint64 value);
Sint64           SDL_GetNumberProperty(SDL_PropertiesID props, const char* name, Sint64 default_value);

/* =========================================================================
 * Geometry & Pixel Formats
 * ========================================================================= */
typedef struct SDL_Point  { int x; int y; } SDL_Point;
typedef struct SDL_FPoint { float x; float y; } SDL_FPoint;
typedef struct SDL_Rect   { int x; int y; int w; int h; } SDL_Rect;
typedef struct SDL_FRect  { float x; float y; float w; float h; } SDL_FRect;
typedef struct SDL_Color  { Uint8 r, g, b, a; } SDL_Color;
typedef struct SDL_FColor { float r, g, b, a; } SDL_FColor;

typedef struct SDL_Vertex {
    SDL_FPoint position;
    SDL_FColor color;
    SDL_FPoint tex_coord;
} SDL_Vertex;

typedef Uint32 SDL_PixelFormat;
#define SDL_PIXELFORMAT_UNKNOWN  0u
#define SDL_PIXELFORMAT_ARGB8888 0x16362004u
#define SDL_PIXELFORMAT_BGRA32   SDL_PIXELFORMAT_ARGB8888
#define SDL_PIXELFORMAT_RGBA8888 0x16462004u
#define SDL_PIXELFORMAT_ABGR8888 0x16762004u
#define SDL_PIXELFORMAT_RGBA32   SDL_PIXELFORMAT_ABGR8888

typedef enum {
    SDL_BLENDMODE_NONE  = 0x00000000u,
    SDL_BLENDMODE_BLEND = 0x00000001u,
    SDL_BLENDMODE_ADD   = 0x00000002u,
    SDL_BLENDMODE_MOD   = 0x00000004u
} SDL_BlendMode;

typedef enum {
    SDL_FLIP_NONE       = 0x00000000u,
    SDL_FLIP_HORIZONTAL = 0x00000001u,
    SDL_FLIP_VERTICAL   = 0x00000002u
} SDL_FlipMode;

/* =========================================================================
 * Window, Surface, Renderer, Texture & Lightweight GL Context Shim
 * ========================================================================= */
typedef struct SDL_Window   SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture  SDL_Texture;
typedef struct SDL_Cursor   SDL_Cursor;
typedef void*               SDL_GLContext;

typedef Uint64 SDL_WindowFlags;
#define SDL_WINDOW_FULLSCREEN         0x0000000000000001ULL
#define SDL_WINDOW_OPENGL             0x0000000000000002ULL
#define SDL_WINDOW_RESIZABLE          0x0000000000000020ULL
#define SDL_WINDOW_MINIMIZED          0x0000000000000040ULL
#define SDL_WINDOW_MAXIMIZED          0x0000000000000080ULL
#define SDL_WINDOW_INPUT_FOCUS        0x0000000000000200ULL
#define SDL_WINDOW_HIGH_PIXEL_DENSITY 0x0000000000002000ULL

typedef struct SDL_Surface {
    Uint32          flags;
    SDL_PixelFormat format;
    int             w;
    int             h;
    int             pitch;
    void*           pixels;
    int             refcount;
    bool            owns_pixels;
} SDL_Surface;

SDL_Window*     SDL_CreateWindow(const char* title, int w, int h, SDL_WindowFlags flags);
void            SDL_DestroyWindow(SDL_Window* window);
bool            SDL_SetWindowTitle(SDL_Window* window, const char* title);
bool            SDL_SetWindowFullscreen(SDL_Window* window, bool fullscreen);
SDL_WindowFlags SDL_GetWindowFlags(SDL_Window* window);
bool            SDL_GetWindowSize(SDL_Window* window, int* w, int* h);
bool            SDL_GetWindowSizeInPixels(SDL_Window* window, int* w, int* h);
int             SDL_PXE_GetWindowId(SDL_Window* window);
bool            SDL_PXE_PresentARGB32(SDL_Window* window, const Uint32* src_argb,
                                      int src_w, int src_h, int src_stride_px);

SDL_Surface*    SDL_CreateSurface(int width, int height, SDL_PixelFormat format);
SDL_Surface*    SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format,
                                      void* pixels, int pitch);
void            SDL_DestroySurface(SDL_Surface* surface);

typedef enum {
    SDL_TEXTUREACCESS_STATIC = 0,
    SDL_TEXTUREACCESS_STREAMING = 1,
    SDL_TEXTUREACCESS_TARGET = 2
} SDL_TextureAccess;

SDL_Renderer* SDL_CreateRenderer(SDL_Window* window, const char* name);
void          SDL_DestroyRenderer(SDL_Renderer* renderer);
SDL_Texture*  SDL_CreateTexture(SDL_Renderer* renderer, SDL_PixelFormat format,
                                int access, int w, int h);
void          SDL_DestroyTexture(SDL_Texture* texture);
bool          SDL_UpdateTexture(SDL_Texture* texture, const SDL_Rect* rect,
                                const void* pixels, int pitch);
bool          SDL_SetTextureColorMod(SDL_Texture* texture, Uint8 r, Uint8 g, Uint8 b);
bool          SDL_SetTextureAlphaMod(SDL_Texture* texture, Uint8 alpha);
bool          SDL_SetTextureBlendMode(SDL_Texture* texture, SDL_BlendMode blendMode);
bool          SDL_SetRenderTarget(SDL_Renderer* renderer, SDL_Texture* texture);
bool          SDL_SetRenderDrawColor(SDL_Renderer* renderer, Uint8 r, Uint8 g, Uint8 b, Uint8 a);
bool          SDL_SetRenderDrawBlendMode(SDL_Renderer* renderer, SDL_BlendMode blendMode);
bool          SDL_RenderClear(SDL_Renderer* renderer);
bool          SDL_RenderFillRect(SDL_Renderer* renderer, const SDL_FRect* rect);
bool          SDL_RenderLine(SDL_Renderer* renderer, float x1, float y1, float x2, float y2);
bool          SDL_RenderTexture(SDL_Renderer* renderer, SDL_Texture* texture,
                                const SDL_FRect* srcrect, const SDL_FRect* dstrect);
bool          SDL_RenderTextureRotated(SDL_Renderer* renderer, SDL_Texture* texture,
                                       const SDL_FRect* srcrect, const SDL_FRect* dstrect,
                                       double angle, const SDL_FPoint* center, SDL_FlipMode flip);
bool          SDL_RenderGeometry(SDL_Renderer* renderer, SDL_Texture* texture,
                                 const SDL_Vertex* vertices, int num_vertices,
                                 const int* indices, int num_indices);
bool          SDL_RenderPresent(SDL_Renderer* renderer);

/* SDL2 convenience aliases */
bool SDL_RenderCopy(SDL_Renderer* renderer, SDL_Texture* texture,
                    const SDL_Rect* srcrect, const SDL_Rect* dstrect);
bool SDL_RenderCopyEx(SDL_Renderer* renderer, SDL_Texture* texture,
                      const SDL_Rect* srcrect, const SDL_Rect* dstrect,
                      double angle, const SDL_Point* center, SDL_FlipMode flip);

/* GL context compatibility shims */
typedef enum {
    SDL_GL_RED_SIZE = 0,
    SDL_GL_GREEN_SIZE,
    SDL_GL_BLUE_SIZE,
    SDL_GL_ALPHA_SIZE,
    SDL_GL_BUFFER_SIZE,
    SDL_GL_DOUBLEBUFFER,
    SDL_GL_DEPTH_SIZE,
    SDL_GL_STENCIL_SIZE,
    SDL_GL_CONTEXT_MAJOR_VERSION,
    SDL_GL_CONTEXT_MINOR_VERSION,
    SDL_GL_CONTEXT_PROFILE_MASK
} SDL_GLAttr;

#define SDL_GL_CONTEXT_PROFILE_CORE          0x0001
#define SDL_GL_CONTEXT_PROFILE_COMPATIBILITY 0x0002
#define SDL_GL_CONTEXT_PROFILE_ES            0x0004

bool          SDL_GL_SetAttribute(SDL_GLAttr attr, int value);
SDL_GLContext SDL_GL_CreateContext(SDL_Window* window);
bool          SDL_GL_DestroyContext(SDL_GLContext context);
bool          SDL_GL_SetSwapInterval(int interval);
bool          SDL_GL_SwapWindow(SDL_Window* window);
void*         SDL_GL_GetProcAddress(const char* proc);

/* Message Box */
#define SDL_MESSAGEBOX_ERROR       0x00000010u
#define SDL_MESSAGEBOX_WARNING     0x00000020u
#define SDL_MESSAGEBOX_INFORMATION 0x00000040u
bool SDL_ShowSimpleMessageBox(Uint32 flags, const char* title, const char* message, SDL_Window* window);

/* =========================================================================
 * Cursor & Clipboard
 * ========================================================================= */
typedef enum {
    SDL_SYSTEM_CURSOR_DEFAULT = 0,
    SDL_SYSTEM_CURSOR_TEXT,
    SDL_SYSTEM_CURSOR_WAIT,
    SDL_SYSTEM_CURSOR_CROSSHAIR,
    SDL_SYSTEM_CURSOR_PROGRESS,
    SDL_SYSTEM_CURSOR_NWSE_RESIZE,
    SDL_SYSTEM_CURSOR_NESW_RESIZE,
    SDL_SYSTEM_CURSOR_EW_RESIZE,
    SDL_SYSTEM_CURSOR_NS_RESIZE,
    SDL_SYSTEM_CURSOR_MOVE,
    SDL_SYSTEM_CURSOR_NOT_ALLOWED,
    SDL_SYSTEM_CURSOR_POINTER
} SDL_SystemCursor;

SDL_Cursor* SDL_CreateSystemCursor(SDL_SystemCursor id);
SDL_Cursor* SDL_CreateColorCursor(SDL_Surface* surface, int hot_x, int hot_y);
SDL_Cursor* SDL_GetDefaultCursor(void);
bool        SDL_SetCursor(SDL_Cursor* cursor);
void        SDL_DestroyCursor(SDL_Cursor* cursor);
bool        SDL_ShowCursor(void);
bool        SDL_HideCursor(void);

char* SDL_GetClipboardText(void);
bool  SDL_SetClipboardText(const char* text);

/* =========================================================================
 * Keyboard & Events
 * ========================================================================= */
typedef Uint32 SDL_Keycode;
typedef Uint16 SDL_Keymod;
typedef Uint32 SDL_MouseButtonFlags;

#define SDL_BUTTON_LEFT   1
#define SDL_BUTTON_MIDDLE 2
#define SDL_BUTTON_RIGHT  3
#define SDL_BUTTON_LMASK  (1u << 0)
#define SDL_BUTTON_MMASK  (1u << 1)
#define SDL_BUTTON_RMASK  (1u << 2)

#define SDL_KMOD_NONE   0x0000u
#define SDL_KMOD_LSHIFT 0x0001u
#define SDL_KMOD_RSHIFT 0x0002u
#define SDL_KMOD_SHIFT  (SDL_KMOD_LSHIFT | SDL_KMOD_RSHIFT)
#define SDL_KMOD_LCTRL  0x0040u
#define SDL_KMOD_RCTRL  0x0080u
#define SDL_KMOD_CTRL   (SDL_KMOD_LCTRL | SDL_KMOD_RCTRL)
#define SDL_KMOD_LALT   0x0100u
#define SDL_KMOD_RALT   0x0200u
#define SDL_KMOD_ALT    (SDL_KMOD_LALT | SDL_KMOD_RALT)
#define SDL_KMOD_LGUI   0x0400u
#define SDL_KMOD_RGUI   0x0800u
#define SDL_KMOD_GUI    (SDL_KMOD_LGUI | SDL_KMOD_RGUI)

#define SDLK_UNKNOWN       0x00000000u
#define SDLK_BACKSPACE     0x00000008u
#define SDLK_TAB           0x00000009u
#define SDLK_RETURN        0x0000000Du
#define SDLK_ESCAPE        0x0000001Bu
#define SDLK_SPACE         0x00000020u
#define SDLK_APOSTROPHE    0x00000027u
#define SDLK_PLUS          0x0000002Bu
#define SDLK_COMMA         0x0000002Cu
#define SDLK_MINUS         0x0000002Du
#define SDLK_PERIOD        0x0000002Eu
#define SDLK_SLASH         0x0000002Fu
#define SDLK_0             '0'
#define SDLK_1             '1'
#define SDLK_2             '2'
#define SDLK_3             '3'
#define SDLK_4             '4'
#define SDLK_5             '5'
#define SDLK_6             '6'
#define SDLK_7             '7'
#define SDLK_8             '8'
#define SDLK_9             '9'
#define SDLK_SEMICOLON     0x0000003Bu
#define SDLK_EQUALS        0x0000003Du
#define SDLK_LEFTBRACKET   0x0000005Bu
#define SDLK_BACKSLASH     0x0000005Cu
#define SDLK_RIGHTBRACKET  0x0000005Du
#define SDLK_GRAVE         0x00000060u
#define SDLK_A             'a'
#define SDLK_B             'b'
#define SDLK_C             'c'
#define SDLK_D             'd'
#define SDLK_E             'e'
#define SDLK_F             'f'
#define SDLK_G             'g'
#define SDLK_H             'h'
#define SDLK_I             'i'
#define SDLK_J             'j'
#define SDLK_K             'k'
#define SDLK_L             'l'
#define SDLK_M             'm'
#define SDLK_N             'n'
#define SDLK_O             'o'
#define SDLK_P             'p'
#define SDLK_Q             'q'
#define SDLK_R             'r'
#define SDLK_S             's'
#define SDLK_T             't'
#define SDLK_U             'u'
#define SDLK_V             'v'
#define SDLK_W             'w'
#define SDLK_X             'x'
#define SDLK_Y             'y'
#define SDLK_Z             'z'
#define SDLK_DELETE        0x0000007Fu

#define SDLK_SCANCODE_MASK (1u << 30)
#define SDLK_CAPSLOCK      (SDLK_SCANCODE_MASK | 57u)
#define SDLK_F1            (SDLK_SCANCODE_MASK | 58u)
#define SDLK_F2            (SDLK_SCANCODE_MASK | 59u)
#define SDLK_F3            (SDLK_SCANCODE_MASK | 60u)
#define SDLK_F4            (SDLK_SCANCODE_MASK | 61u)
#define SDLK_F5            (SDLK_SCANCODE_MASK | 62u)
#define SDLK_F6            (SDLK_SCANCODE_MASK | 63u)
#define SDLK_F7            (SDLK_SCANCODE_MASK | 64u)
#define SDLK_F8            (SDLK_SCANCODE_MASK | 65u)
#define SDLK_F9            (SDLK_SCANCODE_MASK | 66u)
#define SDLK_F10           (SDLK_SCANCODE_MASK | 67u)
#define SDLK_F11           (SDLK_SCANCODE_MASK | 68u)
#define SDLK_F12           (SDLK_SCANCODE_MASK | 69u)
#define SDLK_SCROLLLOCK    (SDLK_SCANCODE_MASK | 71u)
#define SDLK_PAUSE         (SDLK_SCANCODE_MASK | 72u)
#define SDLK_INSERT        (SDLK_SCANCODE_MASK | 73u)
#define SDLK_HOME          (SDLK_SCANCODE_MASK | 74u)
#define SDLK_PAGEUP        (SDLK_SCANCODE_MASK | 75u)
#define SDLK_END           (SDLK_SCANCODE_MASK | 77u)
#define SDLK_PAGEDOWN      (SDLK_SCANCODE_MASK | 78u)
#define SDLK_RIGHT         (SDLK_SCANCODE_MASK | 79u)
#define SDLK_LEFT          (SDLK_SCANCODE_MASK | 80u)
#define SDLK_DOWN          (SDLK_SCANCODE_MASK | 81u)
#define SDLK_UP            (SDLK_SCANCODE_MASK | 82u)
#define SDLK_NUMLOCKCLEAR  (SDLK_SCANCODE_MASK | 83u)
#define SDLK_KP_DIVIDE     (SDLK_SCANCODE_MASK | 84u)
#define SDLK_KP_MULTIPLY   (SDLK_SCANCODE_MASK | 85u)
#define SDLK_KP_MINUS      (SDLK_SCANCODE_MASK | 86u)
#define SDLK_KP_PLUS       (SDLK_SCANCODE_MASK | 87u)
#define SDLK_KP_ENTER      (SDLK_SCANCODE_MASK | 88u)
#define SDLK_KP_1          (SDLK_SCANCODE_MASK | 89u)
#define SDLK_KP_2          (SDLK_SCANCODE_MASK | 90u)
#define SDLK_KP_3          (SDLK_SCANCODE_MASK | 91u)
#define SDLK_KP_4          (SDLK_SCANCODE_MASK | 92u)
#define SDLK_KP_5          (SDLK_SCANCODE_MASK | 93u)
#define SDLK_KP_6          (SDLK_SCANCODE_MASK | 94u)
#define SDLK_KP_7          (SDLK_SCANCODE_MASK | 95u)
#define SDLK_KP_8          (SDLK_SCANCODE_MASK | 96u)
#define SDLK_KP_9          (SDLK_SCANCODE_MASK | 97u)
#define SDLK_KP_0          (SDLK_SCANCODE_MASK | 98u)
#define SDLK_KP_PERIOD     (SDLK_SCANCODE_MASK | 99u)
#define SDLK_KP_EQUALS     (SDLK_SCANCODE_MASK | 103u)
#define SDLK_CLEAR         (SDLK_SCANCODE_MASK | 156u)
#define SDLK_LCTRL         (SDLK_SCANCODE_MASK | 224u)
#define SDLK_LSHIFT        (SDLK_SCANCODE_MASK | 225u)
#define SDLK_LALT          (SDLK_SCANCODE_MASK | 226u)
#define SDLK_RCTRL         (SDLK_SCANCODE_MASK | 228u)
#define SDLK_RSHIFT        (SDLK_SCANCODE_MASK | 229u)
#define SDLK_RALT          (SDLK_SCANCODE_MASK | 230u)
#define SDLK_AC_BACK       (SDLK_SCANCODE_MASK | 270u)

typedef enum {
    SDL_EVENT_FIRST                       = 0,
    SDL_EVENT_QUIT                        = 0x100,
    SDL_EVENT_WILL_ENTER_BACKGROUND       = 0x103,
    SDL_EVENT_DID_ENTER_FOREGROUND        = 0x106,
    SDL_EVENT_WINDOW_EXPOSED              = 0x204,
    SDL_EVENT_WINDOW_RESIZED              = 0x206,
    SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED   = 0x207,
    SDL_EVENT_WINDOW_MINIMIZED            = 0x209,
    SDL_EVENT_WINDOW_RESTORED             = 0x20B,
    SDL_EVENT_WINDOW_MOUSE_ENTER          = 0x20C,
    SDL_EVENT_WINDOW_MOUSE_LEAVE          = 0x20D,
    SDL_EVENT_WINDOW_FOCUS_GAINED         = 0x20E,
    SDL_EVENT_WINDOW_FOCUS_LOST           = 0x20F,
    SDL_EVENT_WINDOW_CLOSE_REQUESTED      = 0x210,
    SDL_EVENT_KEY_DOWN                    = 0x300,
    SDL_EVENT_KEY_UP                      = 0x301,
    SDL_EVENT_TEXT_INPUT                  = 0x303,
    SDL_EVENT_MOUSE_MOTION                = 0x400,
    SDL_EVENT_MOUSE_BUTTON_DOWN           = 0x401,
    SDL_EVENT_MOUSE_BUTTON_UP             = 0x402,
    SDL_EVENT_MOUSE_WHEEL                 = 0x403,
    SDL_EVENT_LAST                        = 0xFFFF
} SDL_EventType;

typedef struct SDL_KeyboardEvent {
    Uint32      type;
    Uint64      timestamp;
    Uint32      windowID;
    SDL_Keycode key;
    SDL_Keymod  mod;
    bool        down;
    bool        repeat;
} SDL_KeyboardEvent;

typedef struct SDL_TextInputEvent {
    Uint32      type;
    Uint64      timestamp;
    Uint32      windowID;
    const char* text;
    char        _storage[64];
} SDL_TextInputEvent;

typedef struct SDL_MouseMotionEvent {
    Uint32               type;
    Uint64               timestamp;
    Uint32               windowID;
    SDL_MouseButtonFlags state;
    float                x;
    float                y;
    float                xrel;
    float                yrel;
} SDL_MouseMotionEvent;

typedef struct SDL_MouseButtonEvent {
    Uint32 type;
    Uint64 timestamp;
    Uint32 windowID;
    Uint8  button;
    bool   down;
    Uint8  clicks;
    float  x;
    float  y;
} SDL_MouseButtonEvent;

typedef struct SDL_MouseWheelEvent {
    Uint32 type;
    Uint64 timestamp;
    Uint32 windowID;
    float  x;
    float  y;
    Sint32 integer_x;
    Sint32 integer_y;
} SDL_MouseWheelEvent;

typedef struct SDL_WindowEvent {
    Uint32 type;
    Uint64 timestamp;
    Uint32 windowID;
    Sint32 data1;
    Sint32 data2;
} SDL_WindowEvent;

typedef union SDL_Event {
    Uint32               type;
    SDL_WindowEvent      window;
    SDL_KeyboardEvent    key;
    SDL_TextInputEvent   text;
    SDL_MouseMotionEvent motion;
    SDL_MouseButtonEvent button;
    SDL_MouseWheelEvent  wheel;
} SDL_Event;

void SDL_PumpEvents(void);
bool SDL_PollEvent(SDL_Event* event);
bool SDL_WaitEventTimeout(SDL_Event* event, Sint32 timeoutMS);
bool SDL_HasEvents(Uint32 minType, Uint32 maxType);
SDL_MouseButtonFlags SDL_GetMouseState(float* x, float* y);
bool SDL_StartTextInput(SDL_Window* window);
bool SDL_StopTextInput(SDL_Window* window);
bool SDL_TextInputActive(SDL_Window* window);
bool SDL_SetTextInputArea(SDL_Window* window, const SDL_Rect* rect, int cursor);

/* =========================================================================
 * Audio (SDL3 AudioDevice & AudioStream)
 * ========================================================================= */
typedef Uint32 SDL_AudioDeviceID;
typedef Uint16 SDL_AudioFormat;

#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ((SDL_AudioDeviceID)0xFFFFFFFFu)
#define SDL_AUDIO_U8   0x0008u
#define SDL_AUDIO_S8   0x8008u
#define SDL_AUDIO_S16  0x8010u
#define SDL_AUDIO_S32  0x8020u
#define SDL_AUDIO_F32  0x8120u
#define SDL_AUDIO_BYTESIZE(x) (((x) & 0xFFu) / 8u)

typedef struct SDL_AudioSpec {
    SDL_AudioFormat format;
    int             channels;
    int             freq;
} SDL_AudioSpec;

typedef struct SDL_AudioStream SDL_AudioStream;
typedef void (SDLCALL *SDL_AudioStreamCallback)(void* userdata, SDL_AudioStream* stream,
                                                int additional_amount, int total_amount);

SDL_AudioDeviceID SDL_OpenAudioDevice(SDL_AudioDeviceID devid, const SDL_AudioSpec* spec);
void              SDL_CloseAudioDevice(SDL_AudioDeviceID devid);
bool              SDL_PauseAudioDevice(SDL_AudioDeviceID devid);
bool              SDL_ResumeAudioDevice(SDL_AudioDeviceID devid);

SDL_AudioStream*  SDL_CreateAudioStream(const SDL_AudioSpec* src_spec, const SDL_AudioSpec* dst_spec);
void              SDL_DestroyAudioStream(SDL_AudioStream* stream);
bool              SDL_BindAudioStream(SDL_AudioDeviceID devid, SDL_AudioStream* stream);
void              SDL_UnbindAudioStream(SDL_AudioStream* stream);
bool              SDL_SetAudioStreamGetCallback(SDL_AudioStream* stream,
                                                SDL_AudioStreamCallback callback, void* userdata);
bool              SDL_PutAudioStreamData(SDL_AudioStream* stream, const void* buf, int len);
int               SDL_GetAudioStreamData(SDL_AudioStream* stream, void* buf, int len);
int               SDL_GetAudioStreamQueued(SDL_AudioStream* stream);
bool              SDL_ClearAudioStream(SDL_AudioStream* stream);
bool              SDL_SetAudioStreamGain(SDL_AudioStream* stream, float gain);

/* =========================================================================
 * Timers
 * ========================================================================= */
Uint64 SDL_GetTicks(void);
Uint64 SDL_GetTicks64(void);
Uint64 SDL_GetPerformanceCounter(void);
Uint64 SDL_GetPerformanceFrequency(void);
void   SDL_Delay(Uint32 ms);
void   SDL_DelayNS(Uint64 ns);

/* =========================================================================
 * IOStream & Paths
 * ========================================================================= */
typedef struct SDL_IOStream SDL_IOStream;
typedef enum {
    SDL_IO_SEEK_SET = 0,
    SDL_IO_SEEK_CUR = 1,
    SDL_IO_SEEK_END = 2
} SDL_IOWhence;

SDL_IOStream* SDL_IOFromFile(const char* file, const char* mode);
SDL_IOStream* SDL_IOFromMem(void* mem, size_t size);
SDL_IOStream* SDL_IOFromConstMem(const void* mem, size_t size);
size_t        SDL_ReadIO(SDL_IOStream* context, void* ptr, size_t size);
size_t        SDL_WriteIO(SDL_IOStream* context, const void* ptr, size_t size);
Sint64        SDL_SeekIO(SDL_IOStream* context, Sint64 offset, SDL_IOWhence whence);
Sint64        SDL_TellIO(SDL_IOStream* context);
Sint64        SDL_GetIOSize(SDL_IOStream* context);
bool          SDL_CloseIO(SDL_IOStream* context);

typedef enum {
    SDL_FOLDER_HOME = 0,
    SDL_FOLDER_DESKTOP,
    SDL_FOLDER_DOCUMENTS,
    SDL_FOLDER_SAVEDGAMES
} SDL_Folder;

const char* SDL_GetBasePath(void);
char*       SDL_GetPrefPath(const char* org, const char* app);
const char* SDL_GetUserFolder(SDL_Folder folder);

#ifdef __cplusplus
}
#endif

#endif /* _SDL3_SDL_H */
