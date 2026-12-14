/* Box tree, inline formatting, flexbox, tables and layout results. */
#ifndef BENGINE_LAYOUT_H
#define BENGINE_LAYOUT_H

#include "dom.h"
#include "style.h"
#include "img.h"

/* Text fragment: a run of bytes rendered with one style on one line. */
typedef struct blat_frag {
    bnode_t* node;            /* DOM node that owns the text (text node or img for alt) */
    const char* src;          /* pointer to the source text (node->text or attr value) */
    uint32_t start, len;      /* byte range inside src */
    bnode_t* element;         /* element that is the event target for this text */
    bnode_t* link;            /* nearest ancestor <a href> or NULL */
    float x, baseline;        /* document coordinates */
    float width;
    float top;                /* baseline - font ascent */
    float height;             /* font ascent + descent */
    float font_size;
    uint32_t color;           /* 0xAARRGGBB */
    uint8_t bold, italic, decoration;
    int next;                 /* next fragment owned by the same box, -1 = end */
} blat_frag_t;

typedef struct blayout_box {
    bnode_t* node;
    bstyle_t* style;
    int parent;
    int first_child, last_child;
    int next_sibling, prev_sibling;
    int first_frag, last_frag;
    int abs_head, abs_tail;   /* out-of-flow boxes whose containing block is this box */
    int abs_next;             /* sibling chain for abs/fixed lists */
    float x, y, w, h;         /* border box (document coords; viewport for fixed boxes) */
    float content_x, content_y, content_w, content_h;
    float margin[4];          /* top, right, bottom, left used px */
    float border[4];
    float padding[4];
    uint8_t is_fixed;
    uint8_t is_positioned;
    uint8_t is_abs;
    uint8_t is_control;
    uint8_t overflow_hidden;
    uint8_t is_root;
    uint8_t reserved[2];
} blayout_box_t;

typedef struct blayout {
    blayout_box_t* boxes;
    int box_count, box_cap;
    blat_frag_t* frags;
    int frag_count, frag_cap;
    int* fixed_boxes;         /* fixed-position boxes painted last, in order */
    int fixed_count, fixed_cap;
    int root;                 /* root box index (html), -1 if empty */
    int content_height;
    int viewport_w, viewport_h;
} blayout_t;

/* Run style computation + layout.  Allocates and returns a new layout result
 * (the caller stores it in doc->layout and frees the previous one). */
blayout_t* blayout_run(bdoc_t* doc, int viewport_w, int viewport_h);
void       blayout_destroy(blayout_t* lay);
int        blayout_content_height(const blayout_t* lay);

#endif /* BENGINE_LAYOUT_H */
