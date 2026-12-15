/* plutosvg wrapper. */
#include "svg.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#include <plutovg.h>
#include <plutosvg.h>

struct neko_svg {
    char     *data;
    size_t    len;
    float     width, height;
    int       own_doc; /* plutosvg document loaded from data */
};

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    return p;
}

static int contains_fill_attr(const char *data, size_t len)
{
    /* Look for " fill=" before the end of the first <svg ...> tag. */
    for(size_t i = 0; i + 4 < len; i++)
    {
        if(data[i] == '>') return 0;
        if(data[i] == ' ' && i + 5 < len && strncmp(data + i + 1, "fill=", 5) == 0) return 1;
    }
    return 0;
}

neko_svg *neko_svg_load(const char *data, size_t len, float width, float height)
{
    if(!data || len == 0) return NULL;
    neko_svg *s = (neko_svg *)calloc(1, sizeof(*s));
    if(!s) return NULL;
    s->data = (char *)xmalloc(len + 1);
    if(!s->data) { free(s); return NULL; }
    memcpy(s->data, data, len);
    s->data[len] = 0;
    s->len = len;

    float w = width > 0 ? width : -1.0f;
    float h = height > 0 ? height : -1.0f;
    plutosvg_document_t *doc = plutosvg_document_load_from_data(s->data, (int)len, w, h, NULL, NULL);
    if(!doc)
    {
        free(s->data);
        free(s);
        return NULL;
    }
    float dw = plutosvg_document_get_width(doc);
    float dh = plutosvg_document_get_height(doc);
    plutosvg_document_destroy(doc);
    if(!(dw > 0)) dw = width > 0 ? width : 300.0f;
    if(!(dh > 0)) dh = height > 0 ? height : 150.0f;
    s->width = dw;
    s->height = dh;
    return s;
}

void neko_svg_destroy(neko_svg *svg)
{
    if(!svg) return;
    free(svg->data);
    free(svg);
}

int neko_svg_size(neko_svg *svg, float *w, float *h)
{
    if(!svg) return -1;
    if(w) *w = svg->width;
    if(h) *h = svg->height;
    return 0;
}

int neko_svg_render(neko_svg *svg, int width, int height, uint32_t current_color,
                    const char *fill_override, uint32_t **argb_out)
{
    if(argb_out) *argb_out = NULL;
    if(!svg || width <= 0 || height <= 0 || !argb_out) return -1;

    char *source = svg->data;
    int source_len = (int)svg->len;
    char *modified = NULL;

    /* Apply a CSS root fill override by adding a fill presentation attribute
     * to the first <svg> tag when the markup does not already set one. */
    if(fill_override && fill_override[0] && !contains_fill_attr(svg->data, svg->len))
    {
        const char *tag = strstr(svg->data, "<svg");
        if(tag)
        {
            size_t prefix = (size_t)(tag - svg->data) + 4;
            size_t add = strlen(fill_override) + 12;
            modified = (char *)xmalloc(svg->len + add + 1);
            if(modified)
            {
                memcpy(modified, svg->data, prefix);
                int n = snprintf(modified + prefix, add + 1, " fill=\"%s\"", fill_override);
                if(n > 0)
                {
                    memcpy(modified + prefix + (size_t)n, svg->data + prefix, svg->len - prefix);
                    source = modified;
                    source_len = (int)(svg->len + (size_t)n);
                    source[source_len] = 0;
                }
            }
        }
    }

    plutosvg_document_t *doc = plutosvg_document_load_from_data(source, source_len, (float)width, (float)height, NULL, NULL);
    if(!doc)
    {
        free(modified);
        return -1;
    }
    plutovg_surface_t *surface = plutovg_surface_create(width, height);
    if(!surface)
    {
        plutosvg_document_destroy(doc);
        free(modified);
        return -1;
    }
    plutovg_canvas_t *canvas = plutovg_canvas_create(surface);
    if(!canvas)
    {
        plutovg_surface_destroy(surface);
        plutosvg_document_destroy(doc);
        free(modified);
        return -1;
    }
    plutovg_color_t cc;
    cc.r = (float)((current_color >> 16) & 0xFF) / 255.0f;
    cc.g = (float)((current_color >> 8) & 0xFF) / 255.0f;
    cc.b = (float)(current_color & 0xFF) / 255.0f;
    cc.a = (float)((current_color >> 24) & 0xFF) / 255.0f;
    if(cc.a <= 0) cc.a = 1.0f;
    bool ok = plutosvg_document_render(doc, NULL, canvas, &cc, NULL, NULL);

    uint32_t *out = (uint32_t *)xmalloc((size_t)width * (size_t)height * sizeof(uint32_t));
    if(!ok || !out)
    {
        free(out);
        plutovg_canvas_destroy(canvas);
        plutovg_surface_destroy(surface);
        plutosvg_document_destroy(doc);
        free(modified);
        return -1;
    }
    const unsigned char *src = plutovg_surface_get_data(surface);
    int stride = plutovg_surface_get_stride(surface);
    for(int y = 0; y < height; y++)
    {
        const uint32_t *srow = (const uint32_t *)(src + (size_t)y * (size_t)stride);
        uint32_t *drow = out + (size_t)y * (size_t)width;
        for(int x = 0; x < width; x++)
        {
            uint32_t p = srow[x]; /* premultiplied 0xAARRGGBB */
            uint32_t a = p >> 24;
            if(a == 0) { drow[x] = 0; continue; }
            uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
            if(a < 255)
            {
                r = (r * 255 + a / 2) / a;
                g = (g * 255 + a / 2) / a;
                b = (b * 255 + a / 2) / a;
                if(r > 255) r = 255;
                if(g > 255) g = 255;
                if(b > 255) b = 255;
            }
            drow[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    plutovg_canvas_destroy(canvas);
    plutovg_surface_destroy(surface);
    plutosvg_document_destroy(doc);
    free(modified);
    *argb_out = out;
    return 0;
}
