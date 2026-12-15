/* Host smoke test for renderer/tab_thread.c (built without the JS bridge):
 * creates a tab thread with the shell_ipc queue pair, loads a local HTML file
 * through the platform hook, waits for TITLE/URL/FRAME messages, exercises
 * BIN_SCROLL and BIN_RESIZE, and checks the returned frames. */
#include "tab_thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static bqueue_t g_in_q, g_out_q;
static binput_t g_in_slots[BIPC_IN_CAP];
static bmsg_t g_out_slots[BIPC_OUT_CAP];
static int g_title_seen, g_url_seen, g_frame_seen, g_loading_seen;

static uint64_t plat_now(void *user) { (void)user; return 0; }
static void plat_sleep(void *user, int ms)
{
    (void)user;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

static void release_buf(void *p) { free(p); }

static int plat_read_file(void *user, const char *path, const uint8_t **data, size_t *len, void **cookie,
                          void (**release)(void *))
{
    (void)user;
    FILE *f = fopen(path, "rb");
    if(!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n + 1);
    if(!buf) { fclose(f); return -1; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = 0;
    *data = buf; *len = rd; *cookie = buf; *release = release_buf;
    return 0;
}

static int is_drive(const char *p)
{
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && (p[2] == '/' || p[2] == '\\');
}

static int plat_load_resource(void *user, uint32_t tab_id, int type, const char *url, const char *referrer,
                              neko_resource_response *out)
{
    (void)user; (void)tab_id; (void)type; (void)referrer;
    if(!url || strncmp(url, "file://", 7) != 0) {
        fprintf(stderr, "tabhost: reject url=%s\n", url ? url : "(null)");
        return -1;
    }
    const char *p = url + 7;
    char path[1024];
    size_t j = 0;
    for(size_t i = 0; p[i] && j + 1 < sizeof(path); i++) path[j++] = p[i] == '\\' ? '/' : p[i];
    path[j] = 0;
    if(path[0] == '/' && is_drive(path + 1)) memmove(path, path + 1, strlen(path));
    const uint8_t *data = NULL; size_t len = 0; void *cookie = NULL; void (*release)(void *) = NULL;
    if(plat_read_file(NULL, path, &data, &len, &cookie, &release) != 0) {
        fprintf(stderr, "tabhost: load failed url=%s path=%s\n", url, path);
        return -1;
    }
    fprintf(stderr, "tabhost: load ok url=%s len=%zu\n", url, len);
    memset(out, 0, sizeof(*out));
    out->data = data; out->len = len;
    snprintf(out->final_url, sizeof(out->final_url), "%s", url);
    snprintf(out->mime, sizeof(out->mime), "%s", "text/html; charset=utf-8");
    out->status = 200; out->error = 0;
    out->release = NULL;
    return 0; /* buffer is intentionally leaked in this tiny host test */
}

static int wait_for_frame(bframe_t **out_frame, int max_ms, int *out_type, int *out_a)
{
    for(int waited = 0; waited < max_ms; waited += 5)
    {
        bmsg_t m;
        while(bq_pop(&g_out_q, &m))
        {
            if(m.type == BMSG_TITLE) g_title_seen = 1;
            if(m.type == BMSG_URL) g_url_seen = 1;
            if(m.type == BMSG_LOADING) g_loading_seen = 1;
            if(m.type == BMSG_ERROR)
                fprintf(stderr, "tabhost: BMSG_ERROR a=%d b=%d url=%s detail=%s\n",
                        (int)m.a, (int)m.b, m.text, m.text2);
            if(m.type == BMSG_FRAME)
            {
                bframe_t *f = (bframe_t *)m.ptr;
                if(out_type) *out_type = (int)m.type;
                if(out_a) *out_a = m.a;
                *out_frame = f;
                g_frame_seen = 1;
                return 1;
            }
            bmsg_free(&m);
        }
        plat_sleep(NULL, 5);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if(argc < 2)
    {
        fprintf(stderr, "usage: tab_thread_host_test file:///.../page.html\n");
        return 2;
    }
    bq_init(&g_in_q, g_in_slots, BIPC_IN_CAP, sizeof(binput_t));
    bq_init(&g_out_q, g_out_slots, BIPC_OUT_CAP, sizeof(bmsg_t));

    neko_tab_platform p;
    memset(&p, 0, sizeof(p));
    p.load_resource = plat_load_resource;
    p.read_file = plat_read_file;
    p.sleep_ms = plat_sleep;
    p.now_ms = plat_now;
    neko_tab_thread_set_platform(&p);

    bshell_tab_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.tab_id = 7;
    snprintf(cfg.url, sizeof(cfg.url), "%s", argv[1]);
    cfg.viewport_w = 800;
    cfg.viewport_h = 600;
    cfg.zoom_pct = 100;
    cfg.js_enabled = 0;
    cfg.images_enabled = 1;
    cfg.in_q = &g_in_q;
    cfg.out_q = &g_out_q;

    void *handle = neko_tab_thread_create(&cfg);
    if(!handle) { fprintf(stderr, "create failed\n"); return 1; }

    bframe_t *frame = NULL;
    int ok = 0;
    fprintf(stderr, "tabhost: cfg.url=%s\n", cfg.url);
    if(wait_for_frame(&frame, 15000, NULL, NULL) && frame)
    {
        ok = frame->width == 800 && frame->height == 600 && frame->pixels != NULL;
        int colored = 0;
        for(uint32_t i = 0; i < frame->width * frame->height; i++)
            if((frame->pixels[i] & 0x00FFFFFFu) != 0x00FFFFFFu) colored++;
        printf("frame %ux%u seq=%u nonwhite=%d title=%d url=%d loading=%d\n", frame->width, frame->height,
               frame->seq, colored, g_title_seen, g_url_seen, g_loading_seen);
        if(colored < 100) ok = 0;
        frame->release(frame);
        frame = NULL;
    }

    /* Scroll request through the shell IPC queue. */
    binput_t in;
    memset(&in, 0, sizeof(in));
    in.type = BIN_SCROLL; in.a = 0; in.b = 120;
    bq_push(&g_in_q, &in);
    int frame_a = -1;
    if(wait_for_frame(&frame, 10000, NULL, &frame_a) && frame)
    {
        printf("after BIN_SCROLL frame=%ux%u scroll=%d\n", frame->width, frame->height, frame_a);
        if(frame_a != 120) ok = 0;
        frame->release(frame);
        frame = NULL;
    }
    else ok = 0;

    /* Resize request through the shell IPC queue. */
    memset(&in, 0, sizeof(in));
    in.type = BIN_RESIZE; in.a = 400; in.b = 300;
    bq_push(&g_in_q, &in);
    if(wait_for_frame(&frame, 10000, NULL, NULL) && frame)
    {
        printf("after BIN_RESIZE frame=%ux%u\n", frame->width, frame->height);
        if(frame->width != 400 || frame->height != 300) ok = 0;
        frame->release(frame);
        frame = NULL;
    }
    else ok = 0;

    neko_tab_thread_destroy(handle);
    neko_tab_thread_shutdown(NULL);
    printf("TAB_THREAD_SMOKE_%s\n", ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}
