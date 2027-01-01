#include <SDL3/SDL.h>
#include <math.h>
#include <stdint.h>

static double g_phase1 = 0.0;
static double g_phase2 = 0.0;

static void tone_cb(void* ud, SDL_AudioStream* stream, int add, int total) {
    (void)total;
    int which = *(int*)ud;
    int frames = add / 4;
    if (frames <= 0) return;
    if (frames > 1024) frames = 1024;
    int16_t buf[1024 * 2];
    double freq = which ? 659.25 : 440.0;
    double* ph = which ? &g_phase2 : &g_phase1;
    for (int i = 0; i < frames; i++) {
        int16_t s = (int16_t)(sin(*ph) * 4000.0);
        buf[i * 2] = s;
        buf[i * 2 + 1] = s;
        *ph += 6.28318530718 * freq / 44100.0;
        if (*ph > 6.28318530718) *ph -= 6.28318530718;
    }
    SDL_PutAudioStreamData(stream, buf, frames * 4);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS)) return 1;

    SDL_Window* win = SDL_CreateWindow("Pixel Neko SDL Demo", 800, 600, SDL_WINDOW_RESIZABLE);
    if (!win) { SDL_Quit(); return 1; }
    SDL_Renderer* ren = SDL_CreateRenderer(win, NULL);

    SDL_HideCursor();

    SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, 44100 };
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    int ch0 = 0, ch1 = 1;
    SDL_AudioStream* s0 = SDL_CreateAudioStream(&spec, &spec);
    SDL_AudioStream* s1 = SDL_CreateAudioStream(&spec, &spec);
    SDL_SetAudioStreamGetCallback(s0, tone_cb, &ch0);
    SDL_SetAudioStreamGetCallback(s1, tone_cb, &ch1);
    if (dev) {
        SDL_BindAudioStream(dev, s0);
        SDL_BindAudioStream(dev, s1);
    }

    bool running = true;
    bool paused = false;
    float mx = 400.0f, my = 300.0f;
    Uint8 bg_r = 24, bg_g = 52, bg_b = 36;
    Uint64 t0 = SDL_GetTicks();

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) running = false;
            else if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE) running = false;
            else if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) { paused = true; SDL_PauseAudioDevice(dev); }
            else if (ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED) { paused = false; SDL_ResumeAudioDevice(dev); }
            else if (ev.type == SDL_EVENT_MOUSE_MOTION) { mx = ev.motion.x; my = ev.motion.y; }
            else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_RIGHT) {
                bg_r = (Uint8)(bg_r ^ 40);
                bg_b = (Uint8)(bg_b ^ 64);
            }
        }
        if (paused) { SDL_Delay(16); continue; }

        double t = (double)(SDL_GetTicks() - t0) * 0.002;
        SDL_SetRenderDrawColor(ren, bg_r, bg_g, bg_b, 255);
        SDL_RenderClear(ren);

        /* Animated colored triangle via SDL_RenderGeometry */
        SDL_Vertex verts[3] = {
            { { mx + (float)cos(t) * 90.0f, my + (float)sin(t) * 90.0f }, { 1.0f, 0.2f, 0.2f, 0.9f }, { 0, 0 } },
            { { mx + (float)cos(t + 2.094) * 90.0f, my + (float)sin(t + 2.094) * 90.0f }, { 0.2f, 1.0f, 0.3f, 0.9f }, { 0, 0 } },
            { { mx + (float)cos(t + 4.188) * 90.0f, my + (float)sin(t + 4.188) * 90.0f }, { 0.2f, 0.5f, 1.0f, 0.9f }, { 0, 0 } },
        };
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        SDL_RenderGeometry(ren, NULL, verts, 3, NULL, 0);

        /* Custom crosshair cursor */
        SDL_SetRenderDrawColor(ren, 255, 255, 80, 255);
        SDL_RenderLine(ren, mx - 10, my, mx + 10, my);
        SDL_RenderLine(ren, mx, my - 10, mx, my + 10);

        SDL_RenderPresent(ren);
        SDL_Delay(16);
    }

    SDL_DestroyAudioStream(s0);
    SDL_DestroyAudioStream(s1);
    if (dev) SDL_CloseAudioDevice(dev);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
