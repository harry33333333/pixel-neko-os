/* HTML DOM for the Neko Browse v2 rendering engine.
 *
 * A small, tolerant HTML parser builds a document tree of elements and text
 * nodes.  The parser understands void elements, raw-text elements
 * (script/style), RCDATA (title/textarea), comments, doctypes, the common
 * named/numeric entities and UTF-8.  It always creates html/head/body so CSS
 * and layout can rely on the usual document structure. */
#ifndef BENGINE_DOM_H
#define BENGINE_DOM_H

#include <stddef.h>
#include <stdint.h>

#define BDOM_URL_MAX 512
#define BDOM_MAX_DEPTH 96

struct bstyle;
struct bengine_doc;

typedef enum {
    BNODE_DOCUMENT = 0,
    BNODE_ELEMENT  = 1,
    BNODE_TEXT     = 2
} bnode_type_t;

typedef struct bnode {
    uint8_t  type;              /* bnode_type_t */
    uint8_t  reserved;
    uint16_t reserved2;
    struct bnode* parent;
    struct bnode* first_child;
    struct bnode* last_child;
    struct bnode* prev;         /* previous sibling */
    struct bnode* next;         /* next sibling */
    char* tag;                  /* element: lowercase tag name; else NULL */
    char* text;                 /* text node: UTF-8 content; else NULL */
    char** attr_names;          /* element attributes (names lowercase) */
    char** attr_values;
    int attr_count;
    int attr_cap;
    struct bstyle* style;       /* computed style (owned by style engine) */
    void* form;                 /* bform_state_t* for form controls */
    int box_index;              /* layout box index or -1 after layout */
    struct bengine_doc* doc;
} bnode_t;

typedef struct bengine_doc {
    bnode_t* root;              /* document node (BNODE_DOCUMENT) */
    bnode_t* html;
    bnode_t* head;
    bnode_t* body;
    char* title;                /* document title, never NULL */
    char base_url[BDOM_URL_MAX];
    void* css;                  /* bcss_ctx_t* (style engine) */
    void* images;               /* bimg_ctx_t* (image cache) */
    void* forms;                /* bforms_ctx_t* (forms model) */
    void* layout;               /* blayout_t* (latest layout result) */
    int viewport_w;
    int viewport_h;
    int content_height;
    int layout_valid;
    uint32_t mutation;          /* bumped on DOM mutations */
} bdoc_t;

/* ---- lifetime ---- */
bdoc_t* bdom_doc_new(const char* base_url);
void    bdom_doc_free(bdoc_t* doc);          /* frees tree + doc itself, not css/images/forms/layout */
void    bdom_clear_children(bnode_t* node);  /* detaches and frees all children */

/* ---- parsing ---- */
int  bdom_parse_html(bdoc_t* doc, const char* html, size_t len);
int  bdom_parse_fragment(bnode_t* parent, const char* html, size_t len);
void bdom_refresh_title(bdoc_t* doc);

/* ---- construction / mutation ---- */
bnode_t* bdom_create_element(bdoc_t* doc, const char* tag);
bnode_t* bdom_create_text(bdoc_t* doc, const char* text);
void bdom_append_child(bnode_t* parent, bnode_t* child);
void bdom_insert_before(bnode_t* parent, bnode_t* child, bnode_t* ref);
void bdom_remove_child(bnode_t* parent, bnode_t* child);
void bdom_node_free(bnode_t* node);          /* frees detached subtree */
void bdom_set_text_direct(bnode_t* text_node, const char* text);

/* ---- attributes ---- */
const char* bdom_get_attr(const bnode_t* node, const char* name);
void        bdom_set_attr(bnode_t* node, const char* name, const char* value);
int         bdom_remove_attr(bnode_t* node, const char* name);
int         bdom_has_attr(const bnode_t* node, const char* name);
int         bdom_has_class(const bnode_t* node, const char* cls);
void        bdom_add_class(bnode_t* node, const char* cls);
void        bdom_remove_class(bnode_t* node, const char* cls);
int         bdom_toggle_class(bnode_t* node, const char* cls, int force); /* force: -1 toggle */
const char* bdom_id(const bnode_t* node);

/* ---- content / serialization (caller frees with bdom_free_string) ---- */
char* bdom_inner_html(const bnode_t* node);
char* bdom_text_content(const bnode_t* node);
char* bdom_outer_html(const bnode_t* node);
void  bdom_set_inner_html(bnode_t* node, const char* html);
void  bdom_set_text_content(bnode_t* node, const char* text);
void  bdom_free_string(char* s);
/* Copy up to cap-1 bytes of concatenated descendant text into buf. */
size_t bdom_text_into(const bnode_t* node, char* buf, size_t cap);
/* Find the first element child with the given tag, or NULL. */
bnode_t* bdom_find_child(const bnode_t* parent, const char* tag);
/* Next/previous element sibling (skipping text nodes). */
bnode_t* bdom_next_element(const bnode_t* node);
bnode_t* bdom_prev_element(const bnode_t* node);
/* Document order traversal helpers: next node in tree (element or text). */
bnode_t* bdom_next_node(const bnode_t* node, const bnode_t* root);

/* ---- queries (tag/class/id; CSS selector queries live in style.h) ---- */
bnode_t* bdom_get_element_by_id(const bnode_t* root, const char* id);
bnode_t* bdom_get_first_by_tag(const bnode_t* root, const char* tag);
int      bdom_get_by_tag(const bnode_t* root, const char* tag, bnode_t** out, int max);
int      bdom_get_by_class(const bnode_t* root, const char* cls, bnode_t** out, int max);

/* ---- URL resolution ---- */
/* Resolve ref against base into out (cap bytes, NUL terminated).
 * Returns 0 on success, -1 if the result does not fit. */
int bdom_resolve_url(const char* base, const char* ref, char* out, size_t cap);
/* True if URL starts with a scheme such as http:, https:, data:, javascript:. */
int bdom_url_scheme(const char* url, char* scheme_out, size_t cap);

/* ---- helpers ---- */
char* bdom_strdup(const char* s);
char* bdom_strndup(const char* s, size_t n);
int   bdom_strcasecmp(const char* a, const char* b);
int   bdom_strncasecmp(const char* a, const char* b, size_t n);
int   bdom_ascii_space(int c);

#endif /* BENGINE_DOM_H */
