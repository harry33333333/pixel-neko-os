/* Neko Browse v3 renderer host selftest.
 *
 * Loads a local HTML file through the public neko_renderer API, resolves
 * relative image/CSS/font URLs from the file system, renders one frame into
 * an XRGB8888 buffer and writes it as PNG or BMP. Also prints a one-line
 * machine readable summary used by scripts/tests/run_renderer_selftest.sh.
 *
 * Usage:
 *   renderer_selftest --html FILE [--url URL] [--width W] [--height H]
 *                     [--scale S] [--zoom Z] [--scroll-y N] [--out FILE.png|.bmp]
 *                     [--no-images] [--no-script] [--dump-text]
 */
#include "renderer.h"

#include <plutovg.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define getcwd _getcwd
#else
#include <unistd.h>
#endif

typedef struct test_ctx {
    const char *base_dir;
} test_ctx;

static void release_data(void *p) { free(p); }

static void resp_release(const neko_resource_response *self)
{
    free((void *)self->data);
}

static int is_drive_path(const char *p)
{
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
           (p[2] == '/' || p[2] == '\\');
}

/* file:///D:/dir/a%20b.png -> D:/dir/a b.png */
static void file_url_to_path(const char *url, char *out, size_t cap)
{
    const char *p = url;
    if(strncmp(p, "file://", 7) == 0) p += 7;
    size_t j = 0;
    for(size_t i = 0; p[i] && j + 1 < cap; i++)
    {
        if(p[i] == '%' && isxdigit((unsigned char)p[i + 1]) && isxdigit((unsigned char)p[i + 2]))
        {
            char hex[3] = { p[i + 1], p[i + 2], 0 };
            out[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        }
        else out[j++] = p[i] == '\\' ? '/' : p[i];
    }
    out[j] = 0;
    if(j > 0 && out[0] == '/' && is_drive_path(out + 1)) memmove(out, out + 1, j);
}

static int read_file_to_string(const char *path, const uint8_t **data, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if(!f) return -1;
    if(fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    if(n < 0) { fclose(f); return -1; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n + 1);
    if(!buf) { fclose(f); return -1; }
    size_t rd = n > 0 ? fread(buf, 1, (size_t)n, f) : 0;
    fclose(f);
    buf[rd] = 0;
    *data = buf; *len = rd;
    return 0;
}

static const char *mime_for(const char *url)
{
    const char *dot = strrchr(url, '.');
    if(!dot) return "application/octet-stream";
    if(strcasecmp(dot, ".png") == 0) return "image/png";
    if(strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if(strcasecmp(dot, ".gif") == 0) return "image/gif";
    if(strcasecmp(dot, ".webp") == 0) return "image/webp";
    if(strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
    if(strcasecmp(dot, ".css") == 0) return "text/css";
    if(strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html";
    if(strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    if(strcasecmp(dot, ".ttf") == 0) return "font/ttf";
    if(strcasecmp(dot, ".otf") == 0) return "font/otf";
    return "application/octet-stream";
}

static int test_load_resource(void *user, int type, const char *url, const char *referrer, neko_resource_response *out)
{
    (void)user; (void)referrer;
    if(!url || !*url) return -1;
    if(strncmp(url, "data:", 5) == 0) return -1; /* handled inside the renderer where supported */
    if(strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0) return -1; /* no network in host selftest */
    char path[1200];
    file_url_to_path(url, path, sizeof(path));
    uint8_t *buf = NULL; size_t len = 0;
    if(read_file_to_string(path, (const uint8_t **)&buf, &len) != 0) return -1;
    out->data = buf; out->len = len;
    snprintf(out->final_url, sizeof(out->final_url), "%s", url);
    snprintf(out->mime, sizeof(out->mime), "%s", mime_for(url));
    out->status = 200; out->error = 0;
    out->release = resp_release;
    (void)type;
    return 0;
}

static int test_read_file(void *user, const char *path, const uint8_t **data, size_t *len, void **cookie,
                          void (**release)(void *))
{
    (void)user;
    uint8_t *buf = NULL;
    if(read_file_to_string(path, (const uint8_t **)&buf, len) != 0) return -1;
    *data = buf;
    *cookie = buf;
    *release = release_data;
    return 0;
}

static void test_console(void *user, const neko_console_message *msg)
{
    (void)user;
    fprintf(stderr, "[console:%d] %s%s%s:%d\n", msg->level, msg->text,
            msg->source && msg->source[0] ? " @ " : "", msg->source ? msg->source : "", msg->line);
}

static void test_lifecycle(void *user, const char *event, int state)
{
    (void)user;
    if(strcmp(event, "title") == 0 || strcmp(event, "cursor") == 0) return;
    fprintf(stderr, "[lifecycle] %s state=%d\n", event, state);
}

static void test_navigate(void *user, const neko_navigation *nav)
{
    (void)user;
    fprintf(stderr, "[navigate] kind=%d url=%s method=%s new_window=%d body=%zu\n", nav->kind, nav->url,
            nav->method, nav->new_window, nav->body_len);
}

static int write_bmp(const char *path, const uint32_t *pixels, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if(!f) return -1;
    int row_size = (w * 3 + 3) & ~3;
    unsigned char *row = (unsigned char *)calloc((size_t)row_size, 1);
    if(!row) { fclose(f); return -1; }
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    unsigned int file_size = 54 + (unsigned int)(row_size * h);
    memcpy(hdr + 2, &file_size, 4);
    unsigned int off = 54; memcpy(hdr + 10, &off, 4);
    unsigned int bisize = 40; memcpy(hdr + 14, &bisize, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    unsigned short planes = 1, bpp = 24;
    memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    unsigned int img_size = (unsigned int)(row_size * h); memcpy(hdr + 34, &img_size, 4);
    fwrite(hdr, 1, 54, f);
    for(int y = h - 1; y >= 0; y--)
    {
        const uint32_t *src = pixels + (size_t)y * w;
        for(int x = 0; x < w; x++)
        {
            uint32_t p = src[x];
            row[x * 3 + 0] = (unsigned char)(p & 0xFF);
            row[x * 3 + 1] = (unsigned char)((p >> 8) & 0xFF);
            row[x * 3 + 2] = (unsigned char)((p >> 16) & 0xFF);
        }
        fwrite(row, 1, (size_t)row_size, f);
    }
    free(row);
    fclose(f);
    return 0;
}

static int write_png(const char *path, const uint32_t *pixels, int w, int h)
{
    uint32_t *argb = (uint32_t *)malloc((size_t)w * (size_t)h * 4);
    if(!argb) return -1;
    for(size_t i = 0, n = (size_t)w * (size_t)h; i < n; i++) argb[i] = 0xFF000000u | (pixels[i] & 0x00FFFFFFu);
    plutovg_surface_t *s = plutovg_surface_create_for_data((unsigned char *)argb, w, h, w * 4);
    int ok = 0;
    if(s)
    {
        ok = plutovg_surface_write_to_png(s, path) ? 0 : -1;
        plutovg_surface_destroy(s);
    }
    else ok = -1;
    free(argb);
    return ok;
}

int main(int argc, char **argv)
{
    const char *html_path = NULL;
    const char *url_arg = NULL;
    const char *out_path = NULL;
    const char *content_type = "text/html";
    int width = 980, height = 660;
    float scale = 1.0f;
    float zoom = 1.0f;
    int scroll_y = 0;
    int images = 1, script = 1;
    int dump_text = 0;
    for(int i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if(strcmp(a, "--html") == 0 && i + 1 < argc) html_path = argv[++i];
        else if(strcmp(a, "--url") == 0 && i + 1 < argc) url_arg = argv[++i];
        else if(strcmp(a, "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if(strcmp(a, "--content-type") == 0 && i + 1 < argc) content_type = argv[++i];
        else if(strcmp(a, "--width") == 0 && i + 1 < argc) width = atoi(argv[++i]);
        else if(strcmp(a, "--height") == 0 && i + 1 < argc) height = atoi(argv[++i]);
        else if(strcmp(a, "--scale") == 0 && i + 1 < argc) scale = (float)atof(argv[++i]);
        else if(strcmp(a, "--zoom") == 0 && i + 1 < argc) zoom = (float)atof(argv[++i]);
        else if(strcmp(a, "--scroll-y") == 0 && i + 1 < argc) scroll_y = atoi(argv[++i]);
        else if(strcmp(a, "--no-images") == 0) images = 0;
        else if(strcmp(a, "--no-script") == 0) script = 0;
        else if(strcmp(a, "--dump-text") == 0) dump_text = 1;
        else if(strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0)
        {
            fprintf(stderr, "usage: renderer_selftest --html FILE [--url URL] [--width W] [--height H] "
                            "[--scale S] [--zoom Z] [--scroll-y N] [--out FILE.png|.bmp] [--no-images] "
                            "[--no-script] [--dump-text]\n");
            return 0;
        }
    }
    if(!html_path)
    {
        fprintf(stderr, "renderer_selftest: --html FILE is required\n");
        return 2;
    }

    char cwd[1024];
    if(!getcwd(cwd, sizeof(cwd))) strcpy(cwd, ".");
    char full[1200];
    if(is_drive_path(html_path) || html_path[0] == '/') snprintf(full, sizeof(full), "%s", html_path);
    else snprintf(full, sizeof(full), "%s/%s", cwd, html_path);
    /* normalize backslashes */
    for(char *p = full; *p; p++) if(*p == '\\') *p = '/';

    char url[1400];
    if(url_arg) snprintf(url, sizeof(url), "%s", url_arg);
    else
    {
        char tmp[1200];
        snprintf(tmp, sizeof(tmp), "%s", full);
        if(tmp[0] == '/') snprintf(url, sizeof(url), "file://%s", tmp);
        else snprintf(url, sizeof(url), "file:///%s", tmp);
    }

    uint8_t *html = NULL; size_t html_len = 0;
    if(read_file_to_string(full, (const uint8_t **)&html, &html_len) != 0)
    {
        fprintf(stderr, "renderer_selftest: cannot read %s\n", full);
        return 3;
    }

    neko_renderer_config cfg;
    neko_renderer_config_default(&cfg);
    cfg.width = width;
    cfg.height = height;
    cfg.device_scale = scale;
    cfg.scripting_enabled = script;
    cfg.images_enabled = images;
    cfg.url = url;
    cfg.locale = "zh-CN";
    cfg.fonts_dir = "system/fonts";
    cfg.fonts_ini = "system/fonts/fonts.ini";
    cfg.font_regular = "system/fonts/NotoSansSC-Regular.ttf";
    cfg.font_bold = "system/fonts/NotoSansSC-Bold.ttf";
    cfg.font_mono = "system/fonts/NotoSansMono-Regular.ttf";
    cfg.default_font_family = "Noto Sans SC";
    cfg.load_resource = test_load_resource;
    cfg.read_file = test_read_file;
    cfg.on_console = test_console;
    cfg.on_lifecycle = test_lifecycle;
    cfg.on_navigate = test_navigate;

    neko_renderer *r = neko_renderer_create(&cfg);
    if(!r) { fprintf(stderr, "renderer_selftest: create failed\n"); free(html); return 4; }
    if(zoom != 1.0f) neko_renderer_set_zoom(r, zoom);

    int rc = neko_renderer_load_html(r, html, html_len, content_type, url);
    if(rc != 0)
    {
        fprintf(stderr, "renderer_selftest: load failed: %s\n", neko_renderer_last_error(r));
        neko_renderer_destroy(r);
        free(html);
        return 5;
    }
    int dev_w = 0, dev_h = 0;
    neko_renderer_get_device_size(r, &dev_w, &dev_h);
    if(dev_w < 1) dev_w = 1;
    if(dev_h < 1) dev_h = 1;
    uint32_t *pixels = (uint32_t *)malloc((size_t)dev_w * (size_t)dev_h * 4);
    if(!pixels) { neko_renderer_destroy(r); free(html); return 6; }
    int cmds = neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, scroll_y, NULL, 0);
    if(cmds < 0)
    {
        fprintf(stderr, "renderer_selftest: render failed (%d)\n", cmds);
        free(pixels); neko_renderer_destroy(r); free(html);
        return 7;
    }

    int cw = 0, ch = 0, vw = 0, vh = 0, sx = 0, sy = 0;
    neko_renderer_get_content_size(r, &cw, &ch);
    neko_renderer_get_viewport_size(r, &vw, &vh);
    neko_renderer_get_scroll(r, &sx, &sy);

    if(out_path)
    {
        size_t n = strlen(out_path);
        int png = !(n >= 4 && strcasecmp(out_path + n - 4, ".bmp") == 0);
        int wrc = png ? write_png(out_path, pixels, dev_w, dev_h) : write_bmp(out_path, pixels, dev_w, dev_h);
        if(wrc != 0)
        {
            fprintf(stderr, "renderer_selftest: cannot write %s\n", out_path);
            free(pixels); neko_renderer_destroy(r); free(html);
            return 8;
        }
    }
    if(dump_text)
    {
        char te[256];
        size_t n = neko_renderer_get_selection(r, te, sizeof(te));
        printf("selection_bytes=%zu\n", n);
    }
    printf("RENDER_OK url=%s title=\"%s\" encoding=%s viewport_css=%dx%d content_css=%dx%d scroll=%d,%d "
           "device=%dx%d scale=%.2f zoom=%.2f cmds=%d document=%dx%d\n",
           neko_renderer_url(r), neko_renderer_title(r), neko_renderer_encoding(r), vw, vh, cw, ch, sx, sy,
           dev_w, dev_h, scale, zoom, cmds, width, height);

    free(pixels);
    neko_renderer_destroy(r);
    free(html);
    return 0;
}
