/* Internal C++ state shared by renderer.cpp, lh_builder.cpp, neko_container.cpp,
 * hit_test.cpp and forms.cpp. Not part of the public API. */
#ifndef NEKO_RENDERER_INTERNAL_H
#define NEKO_RENDERER_INTERNAL_H

#include <cmath>
#include <string>
#include <vector>
#include <unordered_map>

#include "renderer.h"
#include "doc.h"
#include "font_service.h"
#include "image_cache.h"
#include "display_list.h"
#include "svg.h"
#include "url_util.h"

#include <litehtml.h>
#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/element.h>

struct neko_container;

/* One litehtml document mirror of the Lexbor DOM. */
struct neko_renderer {
    neko_renderer_config cfg;

    std::string url;
    std::string base_url;
    std::string locale = "zh-CN";
    std::string title;
    std::string encoding;
    std::string last_error;
    std::string prefers_color_scheme = "light";
    std::string default_font = "Noto Sans SC";

    int width = 980;
    int height = 660;
    float device_scale = 1.0f;
    float zoom = 1.0f;
    int scroll_x = 0;
    int scroll_y = 0;
    int content_w = 0;
    int content_h = 0;

    int script_enabled = 1;
    int images_enabled = 1;

    bool needs_rebuild = true; /* mirror must be rebuilt from the DOM */
    bool needs_layout = true;  /* litehtml render() needed */
    bool needs_paint = true;   /* display list must be re-recorded */
    bool needs_fixed_update = false; /* fixed elements moved after scroll */
    bool needs_viewport_update = false; /* viewport/media changed: recompute vh/vw/@media */
    bool has_document = false;
    bool loading = false;
    bool document_loaded = false;
    bool autofocus_done = false;
    int ready_state = 0;
    int remote_font_fetches = 0;

    /* Phase C document layer */
    neko_doc *doc = nullptr;
    neko_doc_cbs doc_cbs;

    /* services */
    neko_font_service *fonts = nullptr;
    neko_image_cache *images = nullptr;
    std::vector<neko_svg *> svgs; /* inline <svg> objects owned by the mirror */

    neko_dl dl;

    /* litehtml mirror */
    neko_container *container = nullptr;
    litehtml::document::ptr lh_doc;
    std::unordered_map<const litehtml::element *, lxb_dom_node_t *> lh_to_node;
    std::unordered_map<lxb_dom_node_t *, litehtml::element *> node_to_lh;
    std::vector<litehtml::element *> mirror_elements;

    /* form state mirrored to Lexbor nodes */
    std::unordered_map<lxb_dom_node_t *, std::string> form_values;
    std::unordered_map<lxb_dom_node_t *, bool> form_checked;

    /* interaction state */
    int cursor = 0;       /* BCURSOR_* */
    int mods = 0;
    int buttons = 0;
    int mouse_x = 0;
    int mouse_y = 0;
    bool mouse_in = false;
    uint64_t last_click_ms = 0;
    int last_click_x = -10000, last_click_y = -10000;

    /* find in page */
    std::string find_query;
    int find_total = 0;
    int find_current = 0;

    /* pending navigation / meta refresh */
    bool has_meta_refresh = false;
    std::string meta_refresh_url;
    int meta_refresh_delay = 0;

    /* form submission scratch (valid only during callback) */
    std::string submit_url, submit_method, submit_enctype, submit_target, submit_body;

    /* backing store (device pixels, opaque ARGB32) */
    std::vector<uint32_t> backing;
    int backing_w = 0;
    int backing_h = 0;

    /* history-less reload support: keep raw document bytes? no - shell reloads */

    int layout_generation = 0;
    int build_count = 0;

    /* owned copies of config strings */
    std::string owned_url, owned_locale, owned_ua, owned_scheme, owned_fonts_dir, owned_fonts_ini;
    std::string owned_font_regular, owned_font_bold, owned_font_mono, owned_font_mono_bold, owned_default_font;

    /* find in page matches (one entry per occurrence; node may repeat) */
    std::vector<lxb_dom_node_t *> find_nodes;
    int click_count = 0;
};

static inline int neko_layout_width(const neko_renderer *r)
{
    float z = r->zoom > 0.05f ? r->zoom : 1.0f;
    int w = (int)std::lround((double)r->width / (double)z);
    return w < 1 ? 1 : w;
}
static inline int neko_layout_height(const neko_renderer *r)
{
    float z = r->zoom > 0.05f ? r->zoom : 1.0f;
    int h = (int)std::lround((double)r->height / (double)z);
    return h < 1 ? 1 : h;
}

/* renderer.cpp helpers used by the container / builder */
void neko_renderer_emit_console(neko_renderer *r, int level, const char *text, const char *source, int line);
void neko_renderer_request_navigation(neko_renderer *r, int kind, const std::string &url,
                                      const std::string &method, const std::string &enctype,
                                      const std::string &target, const std::string &body, bool new_window);
void neko_renderer_mark_dom_dirty(neko_renderer *r);
void neko_renderer_set_title_internal(neko_renderer *r, const std::string &title);
void neko_renderer_set_cursor_internal(neko_renderer *r, int cursor);
std::string neko_renderer_resolve(neko_renderer *r, const std::string &url);
bool neko_renderer_load_css_text(neko_renderer *r, const std::string &url, std::string &out, std::string &final_url);
bool neko_renderer_load_binary(neko_renderer *r, int type, const std::string &url, std::string &out,
                               std::string &final_url, std::string &mime);
neko_image *neko_renderer_load_image(neko_renderer *r, const std::string &url);
void neko_renderer_scan_document(neko_renderer *r);

/* lh_builder.cpp */
bool neko_lh_build(neko_renderer *r);
void neko_lh_destroy(neko_renderer *r);

/* forms.cpp */
void neko_forms_on_change(neko_renderer *r, litehtml::element *el, const litehtml::control_data &data);
void neko_forms_on_submit(neko_renderer *r, const litehtml::form_data &data);
std::string neko_forms_urlencode(const std::string &s);
void neko_forms_apply_control_state(neko_renderer *r, lxb_dom_node_t *node, const litehtml::control_data &data);

#endif
