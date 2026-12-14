/* Software rasterizer for the layout result (RGB32, 0x00RRGGBB). */
#ifndef BENGINE_PAINT_H
#define BENGINE_PAINT_H

#include "dom.h"
#include "layout.h"
#include "style.h"

/* Paint the document into an RGB32 surface.  The viewport is first filled
 * with the canvas background (html/body background color or white), then the
 * box tree is painted with vertical scroll offset scroll_y (fixed-position
 * boxes ignore the offset).  stride is in pixels. */
void bpaint_document(bdoc_t* doc, const blayout_t* lay, uint32_t* pixels,
                     int stride, int width, int height, int scroll_y);

#endif /* BENGINE_PAINT_H */
