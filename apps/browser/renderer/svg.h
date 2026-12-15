/* SVG service: plutosvg wrapper for SVG images and inline <svg> elements. */
#ifndef NEKO_SVG_H
#define NEKO_SVG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct neko_svg neko_svg;

/* Parse an SVG document. width/height <= 0 use the document's intrinsic
 * size. `data` is copied. Returns NULL on parse failure. */
neko_svg *neko_svg_load(const char *data, size_t len, float width, float height);
void      neko_svg_destroy(neko_svg *svg);
/* Intrinsic size in CSS px (recommended default 300x150 when unspecified). */
int       neko_svg_size(neko_svg *svg, float *w, float *h);

/* Rasterize into straight-alpha pixels 0xAARRGGBB (word: A<<24|R<<16|G<<8|B).
 * `fill_override` is an optional CSS fill color ("#rrggbb" or "none") for the
 * root <svg> element; NULL keeps the markup fill. Returns 0 on success and
 * stores a malloc()ed buffer in *argb_out. */
int neko_svg_render(neko_svg *svg, int width, int height, uint32_t current_color,
                    const char *fill_override, uint32_t **argb_out);

#ifdef __cplusplus
}
#endif

#endif
