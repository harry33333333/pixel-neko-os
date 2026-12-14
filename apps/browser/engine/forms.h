/* Form control state, text editing and form submission. */
#ifndef BENGINE_FORMS_H
#define BENGINE_FORMS_H

#include "dom.h"
#include "../browser_engine.h"

#define BFORM_KEY_HANDLED 1
#define BFORM_KEY_CHANGED 2
#define BFORM_KEY_SUBMIT  4

#define BFORM_CLICK_CHANGED 1
#define BFORM_CLICK_SUBMIT  2

typedef struct bform_state {
    bnode_t* node;
    char* value;          /* current value (select: selected option value) */
    int checked;          /* checkbox / radio */
    int selected;         /* select: selected option index (-1 none) */
    int caret;            /* byte offset into value */
    int anchor;           /* selection anchor byte offset */
    int focused;
    struct bform_state* next;
} bform_state_t;

/* ---- lifetime ---- */
void bforms_doc_free(bdoc_t* doc);
void bforms_node_removed(bnode_t* node);

/* ---- control queries ---- */
int  bform_control_type(const bnode_t* node);     /* BENGINE_CTRL_* or NONE */
int  bform_is_control(const bnode_t* node);
int  bform_is_text_control(const bnode_t* node);
int  bform_is_disabled(const bnode_t* node);
bform_state_t* bform_ensure_state(bdoc_t* doc, bnode_t* node);
bform_state_t* bform_peek_state(const bnode_t* node);

/* ---- values ---- */
const char* bform_get_value(bnode_t* node);
int  bform_set_value(bnode_t* node, const char* value);
int  bform_get_checked(bnode_t* node);
void bform_set_checked(bdoc_t* doc, bnode_t* node, int checked);
int  bform_control_checked(const bnode_t* node);
int  bform_control_focused(const bnode_t* node);

/* ---- focus ---- */
int  bform_focus(bdoc_t* doc, bnode_t* node);
void bform_blur(bdoc_t* doc);
bnode_t* bform_focused(bdoc_t* doc);
bnode_t* bform_pending_submitter(bdoc_t* doc);

/* ---- keyboard / mouse ---- */
int  bform_key(bdoc_t* doc, int key, const char* utf8_text, int ctrl, int shift);
/* x_content / y_content are relative to the control's content box; inner_w is
 * the content box width (used for caret placement in scrolled text fields). */
int  bform_click(bdoc_t* doc, bnode_t* node, float x_content, float y_content,
                 float inner_w, bnode_t** submitter_out);

/* ---- form helpers ---- */
bnode_t* bform_owner_form(bnode_t* node);
bnode_t* bform_default_submitter(bdoc_t* doc, bnode_t* form);
int  bform_reset(bdoc_t* doc, bnode_t* form);
int  bform_submit(bdoc_t* doc, bnode_t* form, bnode_t* submitter, bengine_submit_t* out);
int  bform_select_count(const bnode_t* select);
bnode_t* bform_select_option(const bnode_t* select, int idx);
char* bform_option_value(bnode_t* option); /* caller frees */
void bform_url_encode(char* dst, size_t cap, const char* src); /* convenience, returns via dst */

/* ---- painting helpers used by paint.c ---- */
int  bform_label(bnode_t* node, char* buf, size_t cap);  /* button/select display label */
const char* bform_placeholder(const bnode_t* node);      /* placeholder attr or "" */
int  bform_maxlength(const bnode_t* node);               /* -1 when unset */
/* Horizontal scroll (px) for single-line text controls so the caret stays
 * visible; optionally returns the caret x position before scrolling. */
float bform_text_scroll_x(bnode_t* node, float inner_w, float* caret_x_out);
int  bform_password(const bnode_t* node);
bnode_t* bform_option_at_index(bnode_t* select, int idx);

#endif /* BENGINE_FORMS_H */
