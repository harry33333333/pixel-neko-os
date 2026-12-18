/* Font service: stb_truetype faces, family aliases, @font-face (ttf/otf/woff2),
 * unicode-range fallback, measurement and glyph rasterization into ARGB32. */
#ifndef NEKO_FONT_SERVICE_H
#define NEKO_FONT_SERVICE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_font_service neko_font_service;
typedef struct neko_font neko_font;

/* Same callback type as neko_read_file_fn in renderer.h. */
typedef int (*neko_font_read_fn)(void *user, const char *path,
                                 const uint8_t **data, size_t *len,
                                 void **cookie, void (**release)(void *));

typedef struct neko_font_color { uint8_t r, g, b, a; } neko_font_color;

neko_font_service *neko_fonts_create(neko_font_read_fn read_file, void *file_user);
void neko_fonts_destroy(neko_font_service *fs);

void neko_fonts_set_default_family(neko_font_service *fs, const char *family);
const char *neko_fonts_default_family(neko_font_service *fs);

/* Load a fonts.ini file ([fonts] family=regular,bold; [aliases] name=family;
 * [defaults] sans=...). Relative file names are resolved against fonts_dir.
 * Returns 0 on success. */
int neko_fonts_load_ini(neko_font_service *fs, const char *ini_path, const char *fonts_dir);

/* Load one font file (through the read callback) and register it under
 * `family`. weight 400 = regular, 700 = bold. Returns 0 on success. */
int neko_fonts_load_file(neko_font_service *fs, const char *family, int weight, int italic, const char *path);

/* Register an in-memory face (ttf/otf/woff2). Data is copied. If
 * unicode_range is non-NULL it is a CSS unicode-range list such as
 * "U+0000-00FF, U+4E00-9FFF". Returns 0 on success. */
int neko_fonts_add_face(neko_font_service *fs, const char *family, int weight, int italic,
                        const uint8_t *data, size_t len, const char *unicode_range);

/* Release all document-scoped (@font-face) faces while keeping system faces
 * loaded from fonts.ini / fallback paths. Call on navigation after tearing
 * down the document's litehtml tree and display list. */
void neko_fonts_clear_document_faces(neko_font_service *fs);

void neko_fonts_add_alias(neko_font_service *fs, const char *alias, const char *family);

/* Convenience: register a TTF fallback under default family + common aliases
 * when fonts.ini was unavailable. */
int neko_fonts_add_system_fallback(neko_font_service *fs, const char *regular_path,
                                   const char *bold_path, const char *mono_path, const char *mono_bold_path);

/* Create/delete a font handle for litehtml's create_font/delete_font. */
neko_font *neko_font_create(neko_font_service *fs, const char *family_list, float size_px,
                            int weight, int italic);
void neko_fonts_delete_font(neko_font_service *fs, neko_font *font);

/* CSS-pixel metrics. */
float neko_font_width(const neko_font *font, const char *text, size_t len);
void  neko_font_get_metrics(const neko_font *font, float *ascent, float *descent,
                            float *height, float *x_height, float *ch_width, float *line_gap);

/* Draw UTF-8 text into an opaque ARGB32 (0xAARRGGBB) buffer, source-over.
 * (x, y) is the baseline origin in device pixels. `scale` converts CSS px to
 * device pixels (device scale * CSS transform scale). `opacity` is 0..1.
 * Clipping is [cx0, cx1) x [cy0, cy1) in device pixels. Returns the advance
 * in device pixels. */
float neko_font_draw(neko_font_service *fs, neko_font *font, const char *text, size_t len,
                     float x, float y, float scale, neko_font_color color, float opacity,
                     uint32_t *pixels, int stride, int width, int height,
                     int cx0, int cy0, int cx1, int cy1);

/* Width in CSS px of a text run, applying the CSS letter-spacing extra per
 * character (used by litehtml if needed). */
float neko_font_width_spacing(neko_font *font, const char *text, size_t len, float letter_spacing);

/* Text decoration attached to a font handle (litehtml puts text-decoration
 * into font_description). line is a bitmask: 1 underline, 2 overline,
 * 4 line-through. rgba is 0xAARRGGBB; color_is_current means the decoration
 * uses the text color. */
void neko_font_set_decoration(neko_font *font, int line, uint32_t rgba, int color_is_current, float thickness);
void neko_font_get_decoration(const neko_font *font, int *line, uint32_t *rgba, int *color_is_current, float *thickness);

#ifdef __cplusplus
}
#endif

#endif
