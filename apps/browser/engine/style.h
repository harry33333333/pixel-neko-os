/* CSS parsing, selector matching and computed styles for Neko Browse v2. */
#ifndef BENGINE_STYLE_H
#define BENGINE_STYLE_H

#include "dom.h"

/* ---- length / enum types ---- */
enum { BLEN_AUTO = 0, BLEN_PX = 1, BLEN_PCT = 2 };
typedef struct blen {
    float v;
    uint8_t unit;
    uint8_t pad[3];
} blen_t;

static inline blen_t blen_auto(void) { blen_t l; l.v = 0; l.unit = BLEN_AUTO; l.pad[0] = l.pad[1] = l.pad[2] = 0; return l; }
static inline blen_t blen_px(float v) { blen_t l; l.v = v; l.unit = BLEN_PX; l.pad[0] = l.pad[1] = l.pad[2] = 0; return l; }
static inline blen_t blen_pct(float v) { blen_t l; l.v = v; l.unit = BLEN_PCT; l.pad[0] = l.pad[1] = l.pad[2] = 0; return l; }

enum {
    BDISPLAY_BLOCK = 0, BDISPLAY_INLINE, BDISPLAY_INLINE_BLOCK, BDISPLAY_NONE,
    BDISPLAY_FLEX, BDISPLAY_TABLE, BDISPLAY_TABLE_ROW, BDISPLAY_TABLE_CELL,
    BDISPLAY_TABLE_ROW_GROUP, BDISPLAY_TABLE_HEADER_GROUP, BDISPLAY_TABLE_FOOTER_GROUP,
    BDISPLAY_LIST_ITEM
};
enum { BPOS_STATIC = 0, BPOS_RELATIVE, BPOS_ABSOLUTE, BPOS_FIXED };
enum { BFLOAT_NONE = 0, BFLOAT_LEFT, BFLOAT_RIGHT };
enum { BCLEAR_NONE = 0, BCLEAR_LEFT, BCLEAR_RIGHT, BCLEAR_BOTH };
enum { BBOX_CONTENT = 0, BBOX_BORDER };
enum { BTALIGN_LEFT = 0, BTALIGN_CENTER, BTALIGN_RIGHT };
enum { BWS_NORMAL = 0, BWS_PRE, BWS_NOWRAP, BWS_PRE_WRAP, BWS_PRE_LINE };
enum { BOVERFLOW_VISIBLE = 0, BOVERFLOW_HIDDEN };
enum { BFSTYLE_NORMAL = 0, BFSTYLE_ITALIC };
enum { BFLEX_ROW = 0, BFLEX_ROW_REVERSE, BFLEX_COLUMN, BFLEX_COLUMN_REVERSE };
enum { BWRAP_NOWRAP = 0, BWRAP_WRAP };
enum { BJUSTIFY_START = 0, BJUSTIFY_END, BJUSTIFY_CENTER, BJUSTIFY_BETWEEN, BJUSTIFY_AROUND, BJUSTIFY_EVENLY };
enum { BALIGN_STRETCH = 0, BALIGN_START, BALIGN_END, BALIGN_CENTER, BALIGN_BASELINE };
enum { BVALIGN_BASELINE = 0, BVALIGN_TOP, BVALIGN_MIDDLE, BVALIGN_BOTTOM, BVALIGN_SUB, BVALIGN_SUPER };
enum { BBORDER_NONE = 0, BBORDER_SOLID };

#define BDEC_UNDERLINE    1u
#define BDEC_LINE_THROUGH 2u
#define BDEC_OVERLINE     4u

#define BCOLOR_CURRENT 0xFFFFFFFEu
#define BCOLOR_TRANSPARENT 0x00000000u

typedef struct bstyle {
    uint8_t display;
    uint8_t position;
    uint8_t float_mode;
    uint8_t clear_mode;
    uint8_t box_sizing;
    uint8_t text_align;
    uint8_t white_space;
    uint8_t overflow_x;
    uint8_t overflow_y;
    uint8_t font_style;
    uint8_t text_decoration;
    uint8_t visibility;            /* 0 visible, 1 hidden */
    uint8_t border_style[4];       /* TRBL: BBORDER_* */
    uint8_t flex_direction;
    uint8_t flex_wrap;
    uint8_t justify_content;
    uint8_t align_items;
    uint8_t vertical_align;
    uint8_t line_height_normal;
    uint8_t border_radius;         /* px, uniform */
    uint8_t reserved;
    uint16_t font_weight;          /* 100..900 */
    float font_size;
    float line_height;             /* resolved px */
    float flex_grow;
    float flex_shrink;
    float border_width[4];         /* TRBL px */
    blen_t width, height;
    blen_t min_width, max_width, min_height, max_height;
    blen_t margin[4];              /* TRBL */
    blen_t padding[4];             /* TRBL */
    blen_t top, right, bottom, left;
    blen_t flex_basis;
    blen_t gap_row, gap_col;
    uint32_t color;
    uint32_t background_color;
    uint32_t border_color[4];      /* TRBL */
    char* background_image;        /* resolved absolute URL or NULL */
} bstyle_t;

/* ---- document style context ---- */
void bcss_doc_free(bdoc_t* doc);
/* Parse and register an external/author stylesheet (e.g. fetched <link> CSS).
 * base_url is used to resolve relative url() references.  Returns 0 on success. */
int  bcss_add_sheet(bdoc_t* doc, const char* css, const char* base_url);
/* Compute/recompute node->style for every element in the document using the
 * registered sheets, <style> blocks and inline style attributes. */
void bcss_compute_document(bdoc_t* doc);
void bstyle_destroy(struct bstyle* style);

/* ---- CSS selector queries ---- */
/* Query descendants of root (elements only).  include_root also tests root
 * itself when it is an element.  query_first returns the first match or NULL;
 * query_all returns the number written (up to max). */
bnode_t* bcss_query_first(bnode_t* root, const char* selector, int include_root);
int      bcss_query_all(bnode_t* root, const char* selector, bnode_t** out, int max, int include_root);
/* Non-zero when node (an element) matches the selector list. */
int      bcss_matches(const bnode_t* node, const char* selector);

#endif /* BENGINE_STYLE_H */
