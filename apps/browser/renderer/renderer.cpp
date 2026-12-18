/* Neko Browse v3 renderer public API implementation. */
#include "renderer_internal.h"
#include "neko_container.h"
#include "hit_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <new>

#include <litehtml/render_item.h>
#include <litehtml/el_input.h>
#include <litehtml/el_textarea.h>
#include <litehtml/el_select.h>
#include <litehtml/element.h>

namespace {

int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

litehtml::mouse_modifiers to_lh_mods(int mods)
{
    litehtml::mouse_modifiers m = litehtml::mouse_modifier_none;
    if(mods & 1) m = m | litehtml::mouse_modifier_ctrl;
    if(mods & 2) m = m | litehtml::mouse_modifier_shift;
    return m;
}

void redraw_cb(neko_renderer *r, const litehtml::position &)
{
    r->needs_paint = true;
}

std::function<void(const litehtml::position &)> redraw_fn(neko_renderer *r)
{
    return [r](const litehtml::position &) { r->needs_paint = true; };
}

bool ci_equal(const std::string &a, const std::string &b)
{
    if(a.size() != b.size()) return false;
    for(size_t i = 0; i < a.size(); i++)
    {
        char x = a[i], y = b[i];
        if(x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if(y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if(x != y) return false;
    }
    return true;
}

/* ---------------- data: URI decoding for resource loading ---------------- */

int b64_value(char c)
{
    if(c >= 'A' && c <= 'Z') return c - 'A';
    if(c >= 'a' && c <= 'z') return c - 'a' + 26;
    if(c >= '0' && c <= '9') return c - '0' + 52;
    if(c == '+') return 62;
    if(c == '/') return 63;
    return -1;
}

bool decode_data_uri(const std::string &url, std::string &out, std::string &mime)
{
    if(url.compare(0, 5, "data:") != 0) return false;
    size_t comma = url.find(',');
    if(comma == std::string::npos) return false;
    std::string meta = url.substr(5, comma - 5);
    std::string payload = url.substr(comma + 1);
    bool is_b64 = false;
    {
        std::string lower = neko::lower_ascii(meta);
        size_t pos = lower.find(";base64");
        if(pos != std::string::npos) { is_b64 = true; meta = meta.substr(0, pos); }
    }
    mime = meta.empty() ? "text/plain" : meta;
    out.clear();
    if(is_b64)
    {
        int val = 0, valb = -8;
        for(char c : payload)
        {
            int d = b64_value(c);
            if(d < 0) continue;
            val = (val << 6) + d;
            valb += 6;
            if(valb >= 0) { out += (char)((val >> valb) & 0xFF); valb -= 8; }
        }
    }
    else
    {
        auto hexv = [](char c) -> int {
            if(c >= '0' && c <= '9') return c - '0';
            if(c >= 'a' && c <= 'f') return c - 'a' + 10;
            if(c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for(size_t i = 0; i < payload.size(); i++)
        {
            if(payload[i] == '%' && i + 2 < payload.size() && hexv(payload[i + 1]) >= 0 && hexv(payload[i + 2]) >= 0)
            {
                out += (char)((hexv(payload[i + 1]) << 4) | hexv(payload[i + 2]));
                i += 2;
            }
            else out += payload[i];
        }
    }
    return true;
}

size_t next_cp(const std::string &s, size_t pos)
{
    if(pos >= s.size()) return pos;
    unsigned char c = (unsigned char)s[pos];
    size_t n = 1;
    if(c >= 0xF0) n = 4;
    else if(c >= 0xE0) n = 3;
    else if(c >= 0xC0) n = 2;
    if(pos + n > s.size()) n = 1;
    return pos + n;
}

size_t prev_cp(const std::string &s, size_t pos)
{
    if(pos == 0) return 0;
    pos--;
    while(pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

bool is_editable_control(litehtml::control_type type)
{
    switch(type)
    {
    case litehtml::control_type::text:
    case litehtml::control_type::number:
    case litehtml::control_type::password:
    case litehtml::control_type::search:
    case litehtml::control_type::textarea:
        return true;
    default:
        return false;
    }
}

std::string tag_name_of(lxb_dom_node_t *n)
{
    if(!n || n->type != LXB_DOM_NODE_TYPE_ELEMENT) return "";
    size_t len = 0;
    const lxb_char_t *name = lxb_dom_element_qualified_name(lxb_dom_interface_element(n), &len);
    if(!name) return "";
    return neko::lower_ascii(std::string((const char *)name, len));
}

/* Search the DOM text nodes for a case-insensitive query (ASCII fold). */
void collect_find_text(lxb_dom_node_t *node, std::vector<lxb_dom_node_t *> &texts)
{
    if(!node) return;
    if(node->type == LXB_DOM_NODE_TYPE_ELEMENT)
    {
        std::string tag = tag_name_of(node);
        if(tag == "script" || tag == "style" || tag == "noscript" || tag == "template" || tag == "title" ||
           tag == "head" || tag == "iframe")
            return;
        for(lxb_dom_node_t *c = node->first_child; c; c = c->next) collect_find_text(c, texts);
    }
    else if(node->type == LXB_DOM_NODE_TYPE_TEXT)
    {
        texts.push_back(node);
    }
}

} // namespace

/* ------------------------------------------------------------------ */
/* Config / lifecycle                                                  */
/* ------------------------------------------------------------------ */

void neko_renderer_config_default(neko_renderer_config *cfg)
{
    if(!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->width = 980;
    cfg->height = 660;
    cfg->device_scale = 1.0f;
    cfg->scripting_enabled = 1;
    cfg->images_enabled = 1;
    cfg->locale = "zh-CN";
    cfg->prefers_color_scheme = "light";
    cfg->default_font_family = "Noto Sans SC";
    cfg->fonts_dir = "system/fonts";
    cfg->fonts_ini = "system/fonts/fonts.ini";
}

static void doc_on_ready_state(void *user, int state)
{
    neko_renderer *r = (neko_renderer *)user;
    r->ready_state = state;
    if(r->cfg.on_lifecycle) r->cfg.on_lifecycle(r->cfg.cb_user, "readystatechange", state);
}
static void doc_on_dcl(void *user)
{
    neko_renderer *r = (neko_renderer *)user;
    if(r->cfg.on_lifecycle) r->cfg.on_lifecycle(r->cfg.cb_user, "DOMContentLoaded", 1);
}
static void doc_on_load(void *user)
{
    neko_renderer *r = (neko_renderer *)user;
    if(r->cfg.on_lifecycle) r->cfg.on_lifecycle(r->cfg.cb_user, "load", 2);
}
static void doc_on_title(void *user, const char *title)
{
    neko_renderer *r = (neko_renderer *)user;
    neko_renderer_set_title_internal(r, title ? title : "");
}
static void doc_on_mutated(void *user, lxb_dom_node_t *node, int kind)
{
    neko_renderer *r = (neko_renderer *)user;
    if(!r) return;
    if(kind == NEKO_DOM_INSERT || kind == NEKO_DOM_REMOVE || kind == NEKO_DOM_DESTROY || kind == NEKO_DOM_SET_VALUE)
        neko_renderer_mark_dom_dirty(r);
    (void)node;
}
static void doc_on_console(void *user, int level, const char *message)
{
    neko_renderer *r = (neko_renderer *)user;
    neko_renderer_emit_console(r, level, message ? message : "", r ? r->url.c_str() : "", 0);
}

neko_renderer *neko_renderer_create(const neko_renderer_config *cfg_in)
{
    neko_renderer_config cfg;
    if(cfg_in) cfg = *cfg_in;
    else neko_renderer_config_default(&cfg);
    if(cfg.width <= 0) cfg.width = 980;
    if(cfg.height <= 0) cfg.height = 660;
    if(cfg.device_scale <= 0) cfg.device_scale = 1.0f;
    if(!cfg.locale) cfg.locale = "zh-CN";
    if(!cfg.prefers_color_scheme) cfg.prefers_color_scheme = "light";

    neko_renderer *r = new (std::nothrow) neko_renderer();
    if(!r) return nullptr;

    // Deep-copy strings and repoint config fields to owned storage.
    r->owned_url = cfg.url ? cfg.url : "about:blank";
    r->owned_locale = cfg.locale ? cfg.locale : "zh-CN";
    r->owned_ua = cfg.user_agent ? cfg.user_agent : "";
    r->owned_scheme = cfg.prefers_color_scheme ? cfg.prefers_color_scheme : "light";
    r->owned_fonts_dir = cfg.fonts_dir ? cfg.fonts_dir : "";
    r->owned_fonts_ini = cfg.fonts_ini ? cfg.fonts_ini : "";
    r->owned_font_regular = cfg.font_regular ? cfg.font_regular : "";
    r->owned_font_bold = cfg.font_bold ? cfg.font_bold : "";
    r->owned_font_mono = cfg.font_mono ? cfg.font_mono : "";
    r->owned_font_mono_bold = cfg.font_mono_bold ? cfg.font_mono_bold : "";
    r->owned_default_font = (cfg.default_font_family && *cfg.default_font_family) ? cfg.default_font_family : "Noto Sans SC";
    cfg.url = r->owned_url.c_str();
    cfg.locale = r->owned_locale.c_str();
    cfg.user_agent = r->owned_ua.c_str();
    cfg.prefers_color_scheme = r->owned_scheme.c_str();
    cfg.fonts_dir = r->owned_fonts_dir.c_str();
    cfg.fonts_ini = r->owned_fonts_ini.c_str();
    cfg.font_regular = r->owned_font_regular.c_str();
    cfg.font_bold = r->owned_font_bold.c_str();
    cfg.font_mono = r->owned_font_mono.c_str();
    cfg.font_mono_bold = r->owned_font_mono_bold.c_str();
    cfg.default_font_family = r->owned_default_font.c_str();
    r->cfg = cfg;

    r->url = r->owned_url;
    r->base_url = neko::strip_fragment(r->url);
    r->locale = r->owned_locale;
    r->prefers_color_scheme = neko::lower_ascii(r->owned_scheme);
    r->default_font = r->owned_default_font;
    r->width = cfg.width;
    r->height = cfg.height;
    r->device_scale = cfg.device_scale;
    r->script_enabled = cfg.scripting_enabled ? 1 : 0;
    r->images_enabled = cfg.images_enabled ? 1 : 0;
    r->zoom = 1.0f;
    neko_dl_init(&r->dl);

    r->fonts = neko_fonts_create(cfg.read_file, cfg.file_user);
    if(r->fonts)
    {
        neko_fonts_set_default_family(r->fonts, r->default_font.c_str());
        bool ini_ok = false;
        if(cfg.read_file && cfg.fonts_ini && cfg.fonts_ini[0])
            ini_ok = (neko_fonts_load_ini(r->fonts, cfg.fonts_ini, cfg.fonts_dir) == 0);
        // fallback paths when the INI was not readable (still harmless if INI loaded)
        if(!ini_ok)
        {
            const char *reg = cfg.font_regular && cfg.font_regular[0] ? cfg.font_regular : nullptr;
            const char *bold = cfg.font_bold && cfg.font_bold[0] ? cfg.font_bold : nullptr;
            const char *mono = cfg.font_mono && cfg.font_mono[0] ? cfg.font_mono : nullptr;
            const char *monob = cfg.font_mono_bold && cfg.font_mono_bold[0] ? cfg.font_mono_bold : nullptr;
            if(reg) neko_fonts_add_system_fallback(r->fonts, reg, bold, mono, monob);
        }
    }
    r->images = neko_image_cache_create(cfg.load_resource, cfg.resource_user);
    r->container = neko_container_create(r);

    memset(&r->doc_cbs, 0, sizeof(r->doc_cbs));
    r->doc_cbs.user = r;
    r->doc_cbs.on_ready_state = doc_on_ready_state;
    r->doc_cbs.on_dom_content_loaded = doc_on_dcl;
    r->doc_cbs.on_load = doc_on_load;
    r->doc_cbs.on_title = doc_on_title;
    r->doc_cbs.on_mutated = doc_on_mutated;
    r->doc_cbs.on_console = doc_on_console;
    r->doc = neko_doc_create(&r->doc_cbs);
    if(r->doc) neko_doc_set_scripting(r->doc, r->script_enabled);
    return r;
}

void neko_renderer_destroy(neko_renderer *r)
{
    if(!r) return;
    neko_lh_destroy(r);
    if(r->doc) neko_doc_destroy(r->doc);
    if(r->container) neko_container_destroy(r->container);
    if(r->images) neko_image_cache_destroy(r->images);
    if(r->fonts) neko_fonts_destroy(r->fonts);
    neko_dl_free(&r->dl);
    delete r;
}

static void reset_document_state(neko_renderer *r)
{
    neko_lh_destroy(r);
    r->title.clear();
    r->scroll_x = r->scroll_y = 0;
    r->content_w = r->content_h = 0;
    r->has_meta_refresh = false;
    r->meta_refresh_url.clear();
    r->meta_refresh_delay = 0;
    r->find_query.clear();
    r->find_nodes.clear();
    r->find_total = r->find_current = 0;
    r->needs_rebuild = true;
    r->needs_layout = true;
    r->needs_paint = true;
    r->needs_fixed_update = false;
    r->autofocus_done = false;
    r->remote_font_fetches = 0;
    r->last_error.clear();
    if(r->images) neko_image_cache_clear(r->images);
    if(r->dl.cmd_cap > 4096 || r->dl.text_cap > 256u * 1024u || r->dl.clip_cap > 1024)
    {
        neko_dl_free(&r->dl);
        neko_dl_init(&r->dl);
    }
    else if(r->dl.cmds)
    {
        neko_dl_reset(&r->dl);
    }
    if(r->fonts) neko_fonts_clear_document_faces(r->fonts);
}

int neko_renderer_load_begin(neko_renderer *r, const char *content_type, const char *url)
{
    if(!r || !r->doc) return -1;
    if(url && *url)
    {
        r->url = neko::resolve_url(r->url, url);
        r->base_url = neko::strip_fragment(r->url);
    }
    reset_document_state(r);
    r->loading = true;
    r->document_loaded = false;
    r->ready_state = 0;
    neko_doc_set_cbs(r->doc, &r->doc_cbs);
    neko_doc_set_scripting(r->doc, r->script_enabled);
    std::string fallback;
    if(r->locale.size() >= 2 && neko::lower_ascii(r->locale.substr(0, 2)) == "zh") fallback = "gb18030";
    int rc = neko_doc_begin(r->doc, content_type ? content_type : "", fallback.c_str());
    if(rc != 0)
    {
        r->last_error = neko_doc_error(r->doc);
        r->loading = false;
        return -1;
    }
    return 0;
}

int neko_renderer_load_feed(neko_renderer *r, const uint8_t *data, size_t len)
{
    if(!r || !r->doc) return -1;
    if(neko_doc_feed(r->doc, data, len) != 0)
    {
        r->last_error = neko_doc_error(r->doc);
        return -1;
    }
    return 0;
}

static int finish_load(neko_renderer *r);
static int ensure_layout(neko_renderer *r);

int neko_renderer_load_end(neko_renderer *r)
{
    if(!r || !r->doc) return -1;
    if(neko_doc_end(r->doc) != 0)
    {
        r->last_error = neko_doc_error(r->doc);
        r->loading = false;
        return -1;
    }
    return finish_load(r);
}

static int finish_load(neko_renderer *r)
{
    r->encoding = neko_doc_encoding(r->doc);
    r->document_loaded = true;
    r->loading = false;
    // Build the litehtml mirror (loads CSS/images/fonts synchronously).
    if(!neko_lh_build(r))
    {
        if(r->last_error.empty()) r->last_error = "mirror build failed";
    }
    // First layout + display list so subresources are known before `load`.
    ensure_layout(r);
    // litehtml has no autofocus handling: focus the first element carrying the
    // autofocus attribute after the first layout (so it has a render box).
    if(r->lh_doc && !r->autofocus_done)
    {
        r->autofocus_done = true;
        lxb_dom_document_t *dom2 = neko_renderer_dom(r);
        if(dom2 && dom2->element)
        {
            std::vector<lxb_dom_node_t *> stack;
            stack.push_back(&dom2->element->node);
            lxb_dom_node_t *auto_node = nullptr;
            while(!stack.empty() && !auto_node)
            {
                lxb_dom_node_t *n = stack.back(); stack.pop_back();
                if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
                {
                    lxb_dom_element_t *el = lxb_dom_interface_element(n);
                    if(lxb_dom_element_has_attribute(el, (const lxb_char_t *)"autofocus", 9))
                    {
                        std::string tag = tag_name_of(n);
                        if(tag == "input" || tag == "textarea" || tag == "select" || tag == "button")
                        {
                            auto_node = n;
                            break;
                        }
                    }
                    for(lxb_dom_node_t *c = n->last_child; c; c = c->prev) stack.push_back(c);
                }
            }
            if(auto_node)
            {
                litehtml::element *lh_el = neko_lh_element_for_node(r, auto_node);
                if(lh_el)
                {
                    litehtml::element::ptr sp = lh_el->shared_from_this();
                    bool ok = r->lh_doc->set_focus(sp, false, redraw_fn(r));
                    if(ok) r->needs_paint = true;
                }
            }
        }
    }
    // Title fallback from the DOM.
    char title[512];
    neko_doc_title(r->doc, title, sizeof(title));
    if(title[0] || r->title.empty()) neko_renderer_set_title_internal(r, title);
    neko_doc_mark_complete(r->doc);
    r->needs_paint = true;
    return 0;
}

int neko_renderer_load_html(neko_renderer *r, const uint8_t *html, size_t len, const char *content_type, const char *url)
{
    if(neko_renderer_load_begin(r, content_type, url) != 0) return -1;
    if(len > 0 && neko_renderer_load_feed(r, html, len) != 0) return -1;
    return neko_renderer_load_end(r);
}

void neko_renderer_set_scripting(neko_renderer *r, int enabled)
{
    if(!r) return;
    r->script_enabled = enabled ? 1 : 0;
    if(r->doc) neko_doc_set_scripting(r->doc, r->script_enabled);
}

void neko_renderer_set_images_enabled(neko_renderer *r, int enabled)
{
    if(!r) return;
    int v = enabled ? 1 : 0;
    if(r->images_enabled != v)
    {
        r->images_enabled = v;
        if(r->images) neko_image_cache_clear(r->images);
        r->needs_rebuild = true;
        r->needs_layout = true;
        r->needs_paint = true;
    }
}

const char *neko_renderer_last_error(neko_renderer *r) { return r ? r->last_error.c_str() : "no renderer"; }
char *neko_renderer_last_error_dup(neko_renderer *r)
{
    const char *e = r ? r->last_error.c_str() : "no renderer";
    size_t n = strlen(e) + 1;
    char *p = (char *)malloc(n);
    if(p) memcpy(p, e, n);
    return p;
}

/* ------------------------------------------------------------------ */
/* Viewport / layout                                                   */
/* ------------------------------------------------------------------ */

int neko_renderer_resize(neko_renderer *r, int width, int height)
{
    if(!r) return -1;
    if(width < 1) width = 1;
    if(height < 1) height = 1;
    if(r->width == width && r->height == height) return 0;
    r->width = width; r->height = height;
    r->needs_viewport_update = true;
    r->needs_layout = true;
    r->needs_paint = true;
    return 0;
}

void neko_renderer_set_device_scale(neko_renderer *r, float scale)
{
    if(!r || scale <= 0) return;
    if(r->device_scale == scale) return;
    r->device_scale = scale;
    r->needs_viewport_update = true;
    r->needs_layout = true;
    r->needs_paint = true;
}

void neko_renderer_set_zoom(neko_renderer *r, float zoom)
{
    if(!r) return;
    if(zoom < 0.25f) zoom = 0.25f;
    if(zoom > 5.0f) zoom = 5.0f;
    if(r->zoom == zoom) return;
    r->zoom = zoom;
    r->needs_viewport_update = true;
    r->needs_layout = true;
    r->needs_paint = true;
}

int neko_renderer_needs_layout(const neko_renderer *r)
{
    if(!r) return 0;
    return r->needs_rebuild || r->needs_viewport_update || r->needs_layout || r->needs_paint || r->needs_fixed_update;
}

static void record_find_overlays(neko_renderer *r)
{
    if(r->find_query.empty() || r->find_nodes.empty()) return;
    neko_color hi = { 255, 225, 60, 110 };
    neko_color cur = { 255, 140, 0, 150 };
    for(size_t i = 0; i < r->find_nodes.size(); i++)
    {
        litehtml::element *el = neko_lh_element_for_node(r, r->find_nodes[i]);
        if(!el) continue;
        litehtml::position pos = el->get_placement();
        if(pos.width.value() <= 0 || pos.height.value() <= 0) continue;
        bool is_cur = ((int)i + 1 == r->find_current);
        neko_dl_record_fill(&r->dl, -1, pos.x.value() - (float)r->scroll_x, pos.y.value() - (float)r->scroll_y,
                            pos.width.value(), pos.height.value(),
                            is_cur ? cur : hi, nullptr);
    }
}

static int ensure_layout(neko_renderer *r)
{
    if(!r || !r->doc) return -1;
    if(r->needs_rebuild || !r->lh_doc)
    {
        if(!neko_lh_build(r)) return -1;
        r->needs_viewport_update = false;
    }
    if(!r->lh_doc) return -1;
    int lw = neko_layout_width(r);
    int lh = neko_layout_height(r);
    if(r->needs_viewport_update)
    {
        r->lh_doc->viewport_changed();
        r->needs_viewport_update = false;
        r->needs_layout = true;
    }
    if(r->needs_layout)
    {
        r->lh_doc->render(litehtml::pixel_t(lw));
        r->content_w = (int)r->lh_doc->width();
        r->content_h = (int)r->lh_doc->height();
        if(r->content_w < lw) r->content_w = lw;
        if(r->content_h < lh) r->content_h = lh;
        int max_x = std::max(0, r->content_w - lw);
        int max_y = std::max(0, r->content_h - lh);
        int nx = clamp_int(r->scroll_x, 0, max_x);
        int ny = clamp_int(r->scroll_y, 0, max_y);
        if(nx != r->scroll_x || ny != r->scroll_y)
        {
            r->scroll_x = nx; r->scroll_y = ny;
        }
        r->needs_layout = false;
        r->needs_fixed_update = false;
        r->needs_paint = true;
        r->layout_generation++;
    }
    else if(r->needs_fixed_update)
    {
        r->needs_fixed_update = false;
        r->needs_paint = true;
    }
    if(r->needs_paint)
    {
        neko_dl_reset(&r->dl);
        /* The page scroll is passed to draw() as a negative offset, which
         * shifts all normal-flow boxes into viewport coordinates. Fixed
         * elements ignore the x/y offsets and are painted directly in
         * viewport coordinates too, so both the clip box and the recorded
         * display list are in viewport space (no replay scroll). */
        litehtml::position clip(litehtml::pixel_t(0), litehtml::pixel_t(0),
                                litehtml::pixel_t(lw), litehtml::pixel_t(lh));
        r->lh_doc->draw((litehtml::uint_ptr)(uintptr_t)r->container, litehtml::pixel_t(-r->scroll_x),
                        litehtml::pixel_t(-r->scroll_y), &clip);
        record_find_overlays(r);
        r->needs_paint = false;
    }
    return 0;
}

int neko_renderer_layout(neko_renderer *r)
{
    if(!r) return -1;
    if(!r->document_loaded) return -1;
    return ensure_layout(r);
}

int neko_renderer_render_into(neko_renderer *r, uint32_t *pixels, int stride, int width, int height, int scroll_y,
                              const neko_rect *dirty, int dirty_count)
{
    if(!r || !pixels || width <= 0 || height <= 0 || stride < width) return -1;
    if(scroll_y >= 0)
    {
        int max_y = std::max(0, r->content_h - neko_layout_height(r));
        int ny = clamp_int(scroll_y, 0, max_y);
        if(ny != r->scroll_y)
        {
            r->scroll_y = ny;
            r->needs_paint = true;
        }
    }
    if(ensure_layout(r) != 0) return 0;
    float scale = r->device_scale * (r->zoom > 0 ? r->zoom : 1.0f);
    if(scale <= 0.01f) scale = 1.0f;

    auto clear_rect = [&](int x, int y, int w, int h) {
        if(w <= 0 || h <= 0) return;
        for(int yy = y; yy < y + h; yy++)
        {
            uint32_t *row = pixels + (size_t)yy * (size_t)stride + (size_t)x;
            for(int xx = 0; xx < w; xx++) row[xx] = 0xFFFFFFFFu;
        }
    };
    auto mask_alpha = [&](int x, int y, int w, int h) {
        for(int yy = y; yy < y + h; yy++)
        {
            uint32_t *row = pixels + (size_t)yy * (size_t)stride + (size_t)x;
            for(int xx = 0; xx < w; xx++) row[xx] &= 0x00FFFFFFu;
        }
    };

    neko_dl_target t;
    memset(&t, 0, sizeof(t));
    t.pixels = pixels;
    t.width = width; t.height = height; t.stride = stride;
    t.device_scale = scale;
    t.scroll_x = 0; t.scroll_y = 0;
    t.fonts = r->fonts;

    int total = 0;
    if(dirty && dirty_count > 0)
    {
        for(int i = 0; i < dirty_count; i++)
        {
            int x = clamp_int(dirty[i].x, 0, width);
            int y = clamp_int(dirty[i].y, 0, height);
            int x2 = clamp_int(dirty[i].x + dirty[i].w, 0, width);
            int y2 = clamp_int(dirty[i].y + dirty[i].h, 0, height);
            int w = x2 - x, h = y2 - y;
            if(w <= 0 || h <= 0) continue;
            clear_rect(x, y, w, h);
            t.has_clip = 1; t.clip_x = x; t.clip_y = y; t.clip_w = w; t.clip_h = h;
            total += neko_dl_replay(&r->dl, &t);
            mask_alpha(x, y, w, h);
        }
    }
    else
    {
        clear_rect(0, 0, width, height);
        t.has_clip = 0;
        total = neko_dl_replay(&r->dl, &t);
        mask_alpha(0, 0, width, height);
    }
    return total;
}

/* ------------------------------------------------------------------ */
/* Scrolling                                                           */
/* ------------------------------------------------------------------ */

int neko_renderer_scroll_to(neko_renderer *r, int x, int y)
{
    if(!r) return -1;
    int lw = neko_layout_width(r), lh = neko_layout_height(r);
    int max_x = std::max(0, r->content_w - lw);
    int max_y = std::max(0, r->content_h - lh);
    int nx = clamp_int(x, 0, max_x);
    int ny = clamp_int(y, 0, max_y);
    if(nx == r->scroll_x && ny == r->scroll_y) return 0;
    r->scroll_x = nx; r->scroll_y = ny;
    if(r->lh_doc) { r->needs_paint = true; }
    return 1;
}

int neko_renderer_scroll_by(neko_renderer *r, int dx, int dy)
{
    if(!r) return 0;
    return neko_renderer_scroll_to(r, r->scroll_x + dx, r->scroll_y + dy);
}

int neko_renderer_get_scroll(const neko_renderer *r, int *x, int *y)
{
    if(!r) return 0;
    if(x) *x = r->scroll_x;
    if(y) *y = r->scroll_y;
    return 1;
}
int neko_renderer_get_content_size(const neko_renderer *r, int *w, int *h)
{
    if(!r) return 0;
    if(w) *w = r->content_w;
    if(h) *h = r->content_h;
    return 1;
}
int neko_renderer_get_viewport_size(const neko_renderer *r, int *w, int *h)
{
    if(!r) return 0;
    if(w) *w = neko_layout_width(r);
    if(h) *h = neko_layout_height(r);
    return 1;
}
int neko_renderer_get_device_size(const neko_renderer *r, int *w, int *h)
{
    if(!r) return 0;
    if(w) *w = std::max(1, (int)std::lround((double)r->width * (double)r->device_scale));
    if(h) *h = std::max(1, (int)std::lround((double)r->height * (double)r->device_scale));
    return 0;
}
float neko_renderer_get_device_scale(const neko_renderer *r) { return r ? r->device_scale : 1.0f; }
float neko_renderer_get_zoom(const neko_renderer *r) { return r ? r->zoom : 1.0f; }

int neko_renderer_scroll_to_anchor(neko_renderer *r, const char *fragment)
{
    if(!r || !fragment || !*fragment || !r->doc) return 0;
    lxb_dom_document_t *dom = neko_doc_dom(r->doc);
    if(!dom || !dom->element) return 0;
    std::vector<lxb_dom_node_t *> stack;
    stack.push_back(&dom->element->node);
    while(!stack.empty())
    {
        lxb_dom_node_t *n = stack.back(); stack.pop_back();
        if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            lxb_dom_element_t *el = lxb_dom_interface_element(n);
            size_t len = 0;
            const lxb_char_t *id = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"id", 2, &len);
            bool match = false;
            if(id && len == strlen(fragment) && memcmp(id, fragment, len) == 0) match = true;
            if(!match)
            {
                const lxb_char_t *name = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"name", 4, &len);
                if(name && len == strlen(fragment) && memcmp(name, fragment, len) == 0) match = true;
            }
            if(match)
            {
                if(ensure_layout(r) != 0) return 0;
                neko_renderer_scroll_into_view_node(r, n);
                return 1;
            }
            for(lxb_dom_node_t *c = n->last_child; c; c = c->prev) stack.push_back(c);
        }
    }
    if(strcmp(fragment, "top") == 0) return neko_renderer_scroll_to(r, 0, 0) >= 0;
    return 0;
}

void neko_renderer_scroll_into_view_node(neko_renderer *r, lxb_dom_node_t *node)
{
    if(!r || !node) return;
    if(ensure_layout(r) != 0) return;
    litehtml::element *el = neko_lh_element_for_node(r, node);
    if(!el) return;
    litehtml::position p = el->get_placement();
    int lh = neko_layout_height(r);
    int top = (int)p.y.value();
    int bottom = (int)p.bottom().value();
    int target = r->scroll_y;
    if(top < r->scroll_y) target = top - 4;
    else if(bottom > r->scroll_y + lh) target = bottom - lh + 4;
    neko_renderer_scroll_to(r, r->scroll_x, target);
}

int neko_renderer_take_meta_refresh(neko_renderer *r, char *url, size_t cap, int *delay_seconds)
{
    if(!r || !r->has_meta_refresh) return 0;
    if(url && cap) snprintf(url, cap, "%s", r->meta_refresh_url.c_str());
    if(delay_seconds) *delay_seconds = r->meta_refresh_delay;
    r->has_meta_refresh = false;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Callback helpers                                                    */
/* ------------------------------------------------------------------ */

void neko_renderer_emit_console(neko_renderer *r, int level, const char *text, const char *source, int line)
{
    if(!r || !r->cfg.on_console) return;
    neko_console_message msg;
    msg.level = level; msg.text = text ? text : ""; msg.source = source ? source : ""; msg.line = line;
    r->cfg.on_console(r->cfg.cb_user, &msg);
}

void neko_renderer_request_navigation(neko_renderer *r, int kind, const std::string &url, const std::string &method,
                                      const std::string &enctype, const std::string &target, const std::string &body,
                                      bool new_window)
{
    if(!r) return;
    if(!r->cfg.on_navigate)
    {
        neko_renderer_emit_console(r, 2, "navigation requested but no handler is installed", r->url.c_str(), 0);
        return;
    }
    neko_navigation nav;
    memset(&nav, 0, sizeof(nav));
    nav.kind = kind;
    nav.url = url.c_str();
    nav.method = method.empty() ? "get" : method.c_str();
    nav.enctype = enctype.c_str();
    nav.target = target.c_str();
    nav.body = body.c_str();
    nav.body_len = body.size();
    nav.new_window = new_window ? 1 : 0;
    r->cfg.on_navigate(r->cfg.nav_user, &nav);
}

void neko_renderer_mark_dom_dirty(neko_renderer *r)
{
    if(!r) return;
    if(!r->document_loaded) return; // initial parse mutations are ignored
    r->needs_rebuild = true;
    r->needs_layout = true;
    r->needs_paint = true;
}

void neko_renderer_set_title_internal(neko_renderer *r, const std::string &title)
{
    if(!r) return;
    if(r->title == title) return;
    r->title = title;
    if(r->cfg.on_lifecycle) r->cfg.on_lifecycle(r->cfg.cb_user, "title", 0);
}

void neko_renderer_set_cursor_internal(neko_renderer *r, int cursor)
{
    if(!r) return;
    if(r->cursor == cursor) return;
    r->cursor = cursor;
    if(r->cfg.on_lifecycle) r->cfg.on_lifecycle(r->cfg.cb_user, "cursor", cursor);
}

std::string neko_renderer_resolve(neko_renderer *r, const std::string &url)
{
    if(!r) return url;
    return neko::resolve_url(r->base_url.empty() ? r->url : r->base_url, url);
}

bool neko_renderer_load_binary(neko_renderer *r, int type, const std::string &url, std::string &out,
                               std::string &final_url, std::string &mime)
{
    out.clear();
    final_url = url;
    mime.clear();
    if(!r) return false;
    if(url.compare(0, 5, "data:") == 0)
    {
        if(!decode_data_uri(url, out, mime)) return false;
        final_url = url;
        return true;
    }
    if(!r->cfg.load_resource)
    {
        // Local fonts are read through read_file when no resource loader is set.
        if(type == NEKO_RES_FONT && r->cfg.read_file)
        {
            const uint8_t *data = nullptr; size_t len = 0; void *cookie = nullptr;
            void (*release)(void *) = nullptr;
            if(r->cfg.read_file(r->cfg.file_user, url.c_str(), &data, &len, &cookie, &release) != 0 || !data || !len)
            {
                if(release) release(cookie);
                return false;
            }
            out.assign((const char *)data, len);
            if(release) release(cookie);
            return true;
        }
        return false;
    }
    neko_resource_response resp;
    memset(&resp, 0, sizeof(resp));
    if(r->cfg.load_resource(r->cfg.resource_user, type, url.c_str(), r->url.c_str(), &resp) != 0 || !resp.data || resp.len == 0)
    {
        if(resp.release) resp.release(&resp);
        return false;
    }
    out.assign((const char *)resp.data, resp.len);
    final_url = resp.final_url[0] ? resp.final_url : url;
    mime = resp.mime;
    if(resp.release) resp.release(&resp);
    return true;
}

bool neko_renderer_load_css_text(neko_renderer *r, const std::string &url, std::string &out, std::string &final_url)
{
    std::string mime;
    if(!neko_renderer_load_binary(r, NEKO_RES_STYLESHEET, url, out, final_url, mime)) return false;
    // Strip a UTF-8 BOM and NULs from CSS text.
    if(out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return true;
}

neko_image *neko_renderer_load_image(neko_renderer *r, const std::string &url)
{
    if(!r || !r->images) return nullptr;
    return neko_image_cache_get(r->images, url.c_str(), r->url.c_str());
}

void neko_renderer_scan_document(neko_renderer *r)
{
    if(!r || !r->doc) return;
    char title[512];
    neko_doc_title(r->doc, title, sizeof(title));
    neko_renderer_set_title_internal(r, title);
}

/* ------------------------------------------------------------------ */
/* Hit testing / events                                                */
/* ------------------------------------------------------------------ */

static void client_to_lh(neko_renderer *r, int x, int y, int *cx, int *cy, int *dx, int *dy)
{
    float z = r->zoom > 0 ? r->zoom : 1.0f;
    int lx = (int)std::lround((double)x / (double)z);
    int ly = (int)std::lround((double)y / (double)z);
    if(cx) *cx = lx;
    if(cy) *cy = ly;
    if(dx) *dx = lx + r->scroll_x;
    if(dy) *dy = ly + r->scroll_y;
}

int neko_renderer_hit_test(neko_renderer *r, int x, int y, neko_hit_result *out)
{
    if(!r || !out) return -1;
    if(ensure_layout(r) != 0) { memset(out, 0, sizeof(*out)); return -1; }
    int cx, cy;
    client_to_lh(r, x, y, &cx, &cy, nullptr, nullptr);
    litehtml::element::ptr over = neko_lh_element_at(r, cx, cy);
    neko_hit_fill(r, over.get(), out);
    out->cursor = r->cursor;
    return 0;
}

void neko_renderer_mouse_move(neko_renderer *r, int x, int y, int buttons, int mods)
{
    if(!r) return;
    r->buttons = buttons;
    r->mods = mods;
    r->mouse_x = x; r->mouse_y = y; r->mouse_in = true;
    if(ensure_layout(r) != 0) return;
    int cx, cy, dx, dy;
    client_to_lh(r, x, y, &cx, &cy, &dx, &dy);
    bool changed = r->lh_doc->on_mouse_over(litehtml::pixel_t(dx), litehtml::pixel_t(dy), litehtml::pixel_t(cx),
                                            litehtml::pixel_t(cy), to_lh_mods(mods), redraw_fn(r));
    if(changed) r->needs_paint = true;
}

void neko_renderer_mouse_down(neko_renderer *r, int x, int y, int button, int mods)
{
    if(!r) return;
    r->mods = mods;
    r->mouse_x = x; r->mouse_y = y;
    if(ensure_layout(r) != 0) return;
    int cx, cy, dx, dy;
    client_to_lh(r, x, y, &cx, &cy, &dx, &dy);
    if(button == 0)
    {
        bool dbl = (abs(x - r->last_click_x) <= 4 && abs(y - r->last_click_y) <= 4 && r->click_count > 0);
        r->lh_doc->on_lbutton_down(litehtml::pixel_t(dx), litehtml::pixel_t(dy), litehtml::pixel_t(cx),
                                   litehtml::pixel_t(cy), to_lh_mods(mods), redraw_fn(r));
        if(dbl)
            r->lh_doc->on_lbutton_double_click(litehtml::pixel_t(dx), litehtml::pixel_t(dy), litehtml::pixel_t(cx),
                                               litehtml::pixel_t(cy), to_lh_mods(mods), redraw_fn(r));
        r->last_click_x = x; r->last_click_y = y;
        r->click_count++;
        r->needs_paint = true;
    }
    else if(button == 1)
    {
        litehtml::element::ptr over = neko_lh_element_at(r, cx, cy);
        neko_hit_result hit;
        neko_hit_fill(r, over.get(), &hit);
        if(hit.link_url[0]) neko_renderer_request_navigation(r, 0, hit.link_url, "get", "", "", "", true);
    }
}

void neko_renderer_mouse_up(neko_renderer *r, int x, int y, int button, int mods)
{
    if(!r) return;
    r->mods = mods;
    r->mouse_x = x; r->mouse_y = y;
    if(ensure_layout(r) != 0) return;
    int cx, cy, dx, dy;
    client_to_lh(r, x, y, &cx, &cy, &dx, &dy);
    if(button == 0)
    {
        r->lh_doc->on_lbutton_up(litehtml::pixel_t(dx), litehtml::pixel_t(dy), litehtml::pixel_t(cx),
                                 litehtml::pixel_t(cy), to_lh_mods(mods), redraw_fn(r));
        r->needs_paint = true;
    }
}

void neko_renderer_mouse_leave(neko_renderer *r)
{
    if(!r) return;
    r->mouse_in = false;
    if(!r->lh_doc) return;
    if(r->lh_doc->on_mouse_leave(redraw_fn(r))) r->needs_paint = true;
    neko_renderer_set_cursor_internal(r, 0);
}

void neko_renderer_wheel(neko_renderer *r, int x, int y, int dx, int dy, int mods)
{
    if(!r) return;
    r->mods = mods;
    if(ensure_layout(r) != 0) return;
    int cx, cy, dxx, dyy;
    client_to_lh(r, x, y, &cx, &cy, &dxx, &dyy);
    std::vector<litehtml::scroll_values> svs = r->lh_doc->on_scroll(
        litehtml::pixel_t(dx), litehtml::pixel_t(dy), litehtml::pixel_t(dxx), litehtml::pixel_t(dyy),
        litehtml::pixel_t(cx), litehtml::pixel_t(cy));
    if(!svs.empty())
    {
        r->needs_paint = true;
        return;
    }
    // No inner scroll container consumed the wheel: scroll the page.
    if(dy != 0 || dx != 0)
    {
        neko_renderer_scroll_by(r, dx, dy);
    }
}

/* ---------------- keyboard / editing ---------------- */

static void apply_text_data(neko_renderer *r, const litehtml::element::ptr &el, litehtml::text_control_data &td)
{
    litehtml::control_data cd = td;
    r->lh_doc->update_focused(cd, redraw_fn(r));
    lxb_dom_node_t *node = neko_lh_node_for_element(r, el.get());
    if(node)
    {
        if(r->doc) neko_doc_suppress_hooks(r->doc, 1);
        neko_forms_apply_control_state(r, node, cd);
        if(r->doc) neko_doc_suppress_hooks(r->doc, 0);
    }
    r->needs_paint = true;
}

static int maxlength_of(const litehtml::element *el)
{
    if(!el) return -1;
    const char *m = el->get_attr("maxlength");
    if(!m || !*m) return -1;
    int v = atoi(m);
    return v >= 0 ? v : -1;
}

static int utf8_count_chars(const char *s, size_t len)
{
    int n = 0;
    for(size_t i = 0; i < len; i++)
        if(((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

static bool insert_text_at_caret(litehtml::text_control_data &td, const char *utf8, size_t len, int max_chars)
{
    if(!utf8 || len == 0) return false;
    size_t a = std::min(td.selection_start, td.text.size());
    size_t b = std::min(td.selection_end, td.text.size());
    if(a > b) std::swap(a, b);
    if(td.caret < a || td.caret > b)
    {
        a = b = std::min(td.caret, td.text.size());
    }
    if(max_chars >= 0)
    {
        // Count characters outside the replaced selection.
        int present = utf8_count_chars(td.text.data(), a) + utf8_count_chars(td.text.data() + b, td.text.size() - b);
        int allowed = max_chars - present;
        if(allowed <= 0) return false;
        int add = utf8_count_chars(utf8, len);
        if(add > allowed)
        {
            // Truncate the inserted text to `allowed` UTF-8 characters.
            int seen = 0;
            size_t cut = 0;
            while(cut < len && seen < allowed)
            {
                cut++;
                while(cut < len && ((unsigned char)utf8[cut] & 0xC0) == 0x80) cut++;
                seen++;
            }
            len = cut;
        }
    }
    if(b > a) td.text.erase(a, b - a);
    td.text.insert(a, utf8, len);
    td.caret = a + len;
    td.selection_start = td.selection_end = td.caret;
    return true;
}

static bool delete_selection_or_char(litehtml::text_control_data &td, bool back)
{
    size_t a = std::min(td.selection_start, td.text.size());
    size_t b = std::min(td.selection_end, td.text.size());
    if(a > b) std::swap(a, b);
    if(b > a)
    {
        td.text.erase(a, b - a);
        td.caret = td.selection_start = td.selection_end = a;
        return true;
    }
    if(back)
    {
        if(a == 0) return false;
        size_t prev = prev_cp(td.text, a);
        td.text.erase(prev, a - prev);
        td.caret = td.selection_start = td.selection_end = prev;
        return true;
    }
    if(a >= td.text.size()) return false;
    size_t next = next_cp(td.text, a);
    td.text.erase(a, next - a);
    td.caret = td.selection_start = td.selection_end = a;
    return true;
}

static void scroll_page_keys(neko_renderer *r, int key)
{
    int lh = neko_layout_height(r);
    int lw = neko_layout_width(r);
    switch(key)
    {
    case NEKO_KEY_DOWN: neko_renderer_scroll_by(r, 0, 40); break;
    case NEKO_KEY_UP: neko_renderer_scroll_by(r, 0, -40); break;
    case NEKO_KEY_LEFT: neko_renderer_scroll_by(r, -40, 0); break;
    case NEKO_KEY_RIGHT: neko_renderer_scroll_by(r, 40, 0); break;
    case NEKO_KEY_PGDN: neko_renderer_scroll_by(r, 0, lh - 40 > 40 ? lh - 40 : lh); break;
    case NEKO_KEY_PGUP: neko_renderer_scroll_by(r, 0, -(lh - 40 > 40 ? lh - 40 : lh)); break;
    case NEKO_KEY_HOME: neko_renderer_scroll_to(r, r->scroll_x, 0); break;
    case NEKO_KEY_END: neko_renderer_scroll_to(r, r->scroll_x, std::max(0, r->content_h - lh)); break;
    case ' ': neko_renderer_scroll_by(r, 0, lh - 40 > 40 ? lh - 40 : lh); break;
    default: break;
    }
    (void)lw;
}

int neko_renderer_key_down(neko_renderer *r, int key, int mods, const char *utf8, size_t utf8_len)
{
    if(!r) return 0;
    if(ensure_layout(r) != 0) return 0;
    int ctrl = (mods & 1) != 0;
    int shift = (mods & 2) != 0;
    litehtml::element::ptr focused = r->lh_doc->get_focused_element();
    litehtml::control_type type = focused ? focused->get_control_type() : litehtml::control_type::none;

    // Tab cycles focus regardless of the focused control.
    if(key == NEKO_KEY_TAB)
    {
        auto pos = shift ? r->lh_doc->focus_prev(redraw_fn(r)) : r->lh_doc->focus_next(redraw_fn(r));
        if(pos)
        {
            int lh = neko_layout_height(r);
            int y = (int)pos->y.value();
            if(y < r->scroll_y || y + pos->height.value() > r->scroll_y + lh)
                neko_renderer_scroll_to(r, r->scroll_x, y - lh / 4);
        }
        r->needs_paint = true;
        return 1;
    }
    if(key == NEKO_KEY_ESCAPE)
    {
        if(focused) { r->lh_doc->set_focus(nullptr, false, redraw_fn(r)); r->needs_paint = true; }
        else r->lh_doc->clear_selection(redraw_fn(r));
        return 1;
    }
    if(key == ' ' && !focused) { scroll_page_keys(r, key); return 1; }

    if(!focused)
    {
        switch(key)
        {
        case NEKO_KEY_DOWN: case NEKO_KEY_UP: case NEKO_KEY_LEFT: case NEKO_KEY_RIGHT:
        case NEKO_KEY_PGDN: case NEKO_KEY_PGUP: case NEKO_KEY_HOME: case NEKO_KEY_END:
            scroll_page_keys(r, key);
            return 1;
        default:
            break;
        }
        return 0;
    }

    if(is_editable_control(type))
    {
        litehtml::control_data cd = focused->get_control_data();
        if(!std::holds_alternative<litehtml::text_control_data>(cd)) return 0;
        litehtml::text_control_data td = std::get<litehtml::text_control_data>(cd);
        size_t textlen = td.text.size();
        size_t sel_a = std::min(td.selection_start, textlen), sel_b = std::min(td.selection_end, textlen);
        if(sel_a > sel_b) std::swap(sel_a, sel_b);

        // Commit pending text (BKEY_UTF8 or printable key).
        const char *ins = nullptr; size_t ins_len = 0;
        char ascii_tmp[2] = { 0, 0 };
        int alt = (mods & 4) != 0;
        if(utf8 && utf8_len) { ins = utf8; ins_len = utf8_len; }
        else if(key >= 32 && key < 127 && !ctrl && !alt) { ascii_tmp[0] = (char)key; ins = ascii_tmp; ins_len = 1; }

        if(ctrl && (key == 'a' || key == 'A'))
        {
            td.selection_start = 0; td.selection_end = textlen; td.caret = textlen;
            apply_text_data(r, focused, td); return 1;
        }
        if(ctrl && (key == 'c' || key == 'C' || key == 'x' || key == 'X' || key == 'v' || key == 'V'))
        {
            return 1; // clipboard handled by the shell via copy/paste APIs
        }
        if(key == NEKO_KEY_BACKSPACE)
        {
            if(delete_selection_or_char(td, true)) apply_text_data(r, focused, td);
            return 1;
        }
        if(key == NEKO_KEY_DELETE)
        {
            if(delete_selection_or_char(td, false)) apply_text_data(r, focused, td);
            return 1;
        }
        if(key == NEKO_KEY_LEFT || key == NEKO_KEY_RIGHT || key == NEKO_KEY_HOME || key == NEKO_KEY_END)
        {
            size_t caret = std::min(td.caret, textlen);
            bool extend = shift;
            if(!extend) { td.selection_start = td.selection_end = caret; }
            if(key == NEKO_KEY_LEFT)
            {
                if(!extend && sel_b > sel_a) caret = sel_a;
                else caret = prev_cp(td.text, caret);
            }
            else if(key == NEKO_KEY_RIGHT)
            {
                if(!extend && sel_b > sel_a) caret = sel_b;
                else caret = next_cp(td.text, caret);
            }
            else if(key == NEKO_KEY_HOME) caret = 0;
            else if(key == NEKO_KEY_END) caret = textlen;
            if(extend)
            {
                // keep the original anchor (selection_start is anchor unless collapsed)
                if(td.selection_start == td.selection_end && !td.text.empty())
                {
                    // anchor at the previous caret position
                    td.selection_start = std::min(sel_a, sel_b);
                    td.selection_end = std::min(sel_a, sel_b);
                }
                if(td.selection_start <= td.selection_end) td.selection_end = caret;
                else td.selection_start = caret;
            }
            else td.selection_start = td.selection_end = caret;
            td.caret = caret;
            apply_text_data(r, focused, td);
            return 1;
        }
        if(key == NEKO_KEY_UP || key == NEKO_KEY_DOWN)
        {
            // For single-line inputs Up/Down behave like Home/End; textareas are approximated the same way.
            size_t caret = (key == NEKO_KEY_UP) ? 0 : textlen;
            td.caret = td.selection_start = td.selection_end = caret;
            apply_text_data(r, focused, td);
            return 1;
        }
        if(key == NEKO_KEY_ENTER)
        {
            if(type == litehtml::control_type::textarea)
            {
                insert_text_at_caret(td, "\n", 1, maxlength_of(focused.get()));
                apply_text_data(r, focused, td);
            }
            else
            {
                r->lh_doc->submit_focused_form(redraw_fn(r));
            }
            return 1;
        }
        if(ins)
        {
            if(insert_text_at_caret(td, ins, ins_len, maxlength_of(focused.get()))) apply_text_data(r, focused, td);
            return 1;
        }
        if(key == ' ')
        {
            if(insert_text_at_caret(td, " ", 1, maxlength_of(focused.get()))) apply_text_data(r, focused, td);
            return 1;
        }
        return 0;
    }

    if(type == litehtml::control_type::checkbox || type == litehtml::control_type::radio)
    {
        if(key == ' ' || key == NEKO_KEY_ENTER)
        {
            litehtml::control_data cd = focused->get_control_data();
            if(std::holds_alternative<bool>(cd))
            {
                bool checked = !std::get<bool>(cd);
                litehtml::control_data nd = checked;
                r->lh_doc->update_focused(nd, redraw_fn(r));
                lxb_dom_node_t *node = neko_lh_node_for_element(r, focused.get());
                if(node)
                {
                    if(r->doc) neko_doc_suppress_hooks(r->doc, 1);
                    neko_forms_apply_control_state(r, node, nd);
                    if(r->doc) neko_doc_suppress_hooks(r->doc, 0);
                }
                r->needs_paint = true;
            }
            return 1;
        }
        return 0;
    }
    if(type == litehtml::control_type::select)
    {
        if(key == NEKO_KEY_DOWN || key == NEKO_KEY_UP || key == NEKO_KEY_ENTER || key == ' ')
        {
            litehtml::control_data cd = focused->get_control_data();
            if(std::holds_alternative<litehtml::select_control_data>(cd))
            {
                auto &sel = std::get<litehtml::select_control_data>(cd);
                struct entry { int gi, oi, flat; bool disabled, selected; };
                std::vector<entry> entries;
                int flat = -1;
                for(size_t gi = 0; gi < sel.groups.size(); gi++)
                {
                    for(size_t oi = 0; oi < sel.groups[gi].options.size(); oi++)
                    {
                        flat++;
                        const auto &o = sel.groups[gi].options[oi];
                        entries.push_back({ (int)gi, (int)oi, flat, o.disabled || sel.groups[gi].disabled, o.selected });
                    }
                }
                if(!entries.empty())
                {
                    int cur = -1;
                    for(size_t i = 0; i < entries.size(); i++) if(entries[i].selected) { cur = (int)i; break; }
                    int dir = (key == NEKO_KEY_UP) ? -1 : 1;
                    int next = cur < 0 ? 0 : cur;
                    for(int step = 0; step < (int)entries.size(); step++)
                    {
                        next = (next + dir + (int)entries.size()) % (int)entries.size();
                        if(!entries[(size_t)next].disabled) break;
                    }
                    if(key == ' ' && cur >= 0 && !sel.multiple) { /* Enter/Space also cycles */ }
                    for(auto &e : entries) e.selected = false;
                    entries[(size_t)next].selected = true;
                    for(size_t gi = 0; gi < sel.groups.size(); gi++)
                        for(size_t oi = 0; oi < sel.groups[gi].options.size(); oi++)
                            sel.groups[gi].options[oi].selected = false;
                    sel.groups[(size_t)entries[(size_t)next].gi].options[(size_t)entries[(size_t)next].oi].selected = true;
                    litehtml::control_data nd = sel;
                    r->lh_doc->update_focused(nd, redraw_fn(r));
                    lxb_dom_node_t *node = neko_lh_node_for_element(r, focused.get());
                    if(node)
                    {
                        if(r->doc) neko_doc_suppress_hooks(r->doc, 1);
                        neko_forms_apply_control_state(r, node, nd);
                        if(r->doc) neko_doc_suppress_hooks(r->doc, 0);
                    }
                    r->needs_paint = true;
                }
            }
            return 1;
        }
        return 0;
    }
    if((type == litehtml::control_type::submit || type == litehtml::control_type::image ||
        type == litehtml::control_type::button) && (key == NEKO_KEY_ENTER || key == ' '))
    {
        r->lh_doc->submit_focused_form(redraw_fn(r));
        return 1;
    }
    switch(key)
    {
    case NEKO_KEY_DOWN: case NEKO_KEY_UP: case NEKO_KEY_LEFT: case NEKO_KEY_RIGHT:
    case NEKO_KEY_PGDN: case NEKO_KEY_PGUP: case NEKO_KEY_HOME: case NEKO_KEY_END:
    case ' ':
        scroll_page_keys(r, key);
        return 1;
    default:
        return 0;
    }
}

void neko_renderer_key_up(neko_renderer *r, int key, int mods)
{
    (void)r; (void)key; (void)mods;
}

int neko_renderer_text_input(neko_renderer *r, const char *utf8, size_t utf8_len)
{
    if(!r || !utf8 || !utf8_len) return 0;
    if(ensure_layout(r) != 0) return 0;
    litehtml::element::ptr focused = r->lh_doc->get_focused_element();
    if(!focused) return 0;
    litehtml::control_type type = focused->get_control_type();
    if(!is_editable_control(type)) return 0;
    litehtml::control_data cd = focused->get_control_data();
    if(!std::holds_alternative<litehtml::text_control_data>(cd)) return 0;
    litehtml::text_control_data td = std::get<litehtml::text_control_data>(cd);
    if(insert_text_at_caret(td, utf8, utf8_len, maxlength_of(focused.get()))) apply_text_data(r, focused, td);
    return 1;
}

int neko_renderer_caret_rect(neko_renderer *r, neko_rect *out)
{
    if(!r || !out) return 0;
    if(ensure_layout(r) != 0) return 0;
    litehtml::element::ptr focused = r->lh_doc->get_focused_element();
    if(!focused) return 0;
    litehtml::control_data cd = focused->get_control_data();
    if(!std::holds_alternative<litehtml::text_control_data>(cd)) return 0;
    const auto &td = std::get<litehtml::text_control_data>(cd);
    litehtml::position p = focused->get_placement();
    litehtml::uint_ptr fh = focused->css().get_font();
    float asc = 0, desc = 0, height = 0, xh = 0, chw = 0, lg = 0;
    float prefix = 0;
    if(fh)
    {
        neko_font *font = (neko_font *)(uintptr_t)fh;
        neko_font_get_metrics(font, &asc, &desc, &height, &xh, &chw, &lg);
        size_t caret = std::min(td.caret, td.text.size());
        prefix = neko_font_width(font, td.text.c_str(), caret);
    }
    if(height <= 0) height = 16;
    int lines = 0;
    size_t caret = std::min(td.caret, td.text.size());
    for(size_t i = 0; i < caret; i++) if(td.text[i] == '\n') lines++;
    float z = r->zoom > 0 ? r->zoom : 1.0f;
    float x = ((p.x.value() + 2.0f + prefix) - (float)r->scroll_x) * z;
    float y = ((p.y.value() + 2.0f + lines * height) - (float)r->scroll_y) * z;
    out->x = (int)lroundf(x);
    out->y = (int)lroundf(y);
    out->w = (int)std::max(1.0f, z);
    out->h = (int)lroundf(height * z);
    return 1;
}

int neko_renderer_focus_step(neko_renderer *r, int forward)
{
    if(!r || ensure_layout(r) != 0) return 0;
    auto pos = forward ? r->lh_doc->focus_next(redraw_fn(r)) : r->lh_doc->focus_prev(redraw_fn(r));
    if(pos)
    {
        int lh = neko_layout_height(r);
        int y = (int)pos->y.value();
        if(y < r->scroll_y || y + pos->height.value() > r->scroll_y + lh)
            neko_renderer_scroll_to(r, r->scroll_x, y - lh / 4);
    }
    r->needs_paint = true;
    return pos ? 1 : 0;
}

int neko_renderer_focus_node(neko_renderer *r, lxb_dom_node_t *node)
{
    if(!r || !node || ensure_layout(r) != 0) return 0;
    litehtml::element *el = neko_lh_element_for_node(r, node);
    if(!el) return 0;
    litehtml::element::ptr sp = el->shared_from_this();
    bool ok = r->lh_doc->set_focus(sp, true, redraw_fn(r));
    r->needs_paint = true;
    return ok ? 1 : 0;
}

lxb_dom_node_t *neko_renderer_focused_node(neko_renderer *r)
{
    if(!r || !r->lh_doc) return nullptr;
    auto f = r->lh_doc->get_focused_element();
    return f ? neko_lh_node_for_element(r, f.get()) : nullptr;
}

lxb_dom_node_t *neko_renderer_hover_node(neko_renderer *r)
{
    if(!r || !r->lh_doc) return nullptr;
    auto o = r->lh_doc->get_over_element();
    return o ? neko_lh_node_for_element(r, o.get()) : nullptr;
}

int neko_renderer_cursor(const neko_renderer *r) { return r ? r->cursor : 0; }

int neko_renderer_select_all(neko_renderer *r)
{
    if(!r || ensure_layout(r) != 0) return 0;
    litehtml::element::ptr focused = r->lh_doc->get_focused_element();
    if(focused && is_editable_control(focused->get_control_type()))
    {
        litehtml::control_data cd = focused->get_control_data();
        if(std::holds_alternative<litehtml::text_control_data>(cd))
        {
            litehtml::text_control_data td = std::get<litehtml::text_control_data>(cd);
            td.selection_start = 0; td.selection_end = td.text.size(); td.caret = td.text.size();
            apply_text_data(r, focused, td);
            return 1;
        }
    }
    bool ok = r->lh_doc->select_all_text(redraw_fn(r));
    r->needs_paint = true;
    return ok ? 1 : 0;
}

void neko_renderer_clear_selection(neko_renderer *r)
{
    if(!r || ensure_layout(r) != 0) return;
    r->lh_doc->clear_selection(redraw_fn(r));
    r->needs_paint = true;
}

static std::string focused_selected_text(neko_renderer *r)
{
    if(!r || !r->lh_doc) return "";
    litehtml::element::ptr focused = r->lh_doc->get_focused_element();
    if(focused && is_editable_control(focused->get_control_type()))
    {
        litehtml::control_data cd = focused->get_control_data();
        if(std::holds_alternative<litehtml::text_control_data>(cd))
        {
            const auto &td = std::get<litehtml::text_control_data>(cd);
            size_t a = std::min(td.selection_start, td.text.size());
            size_t b = std::min(td.selection_end, td.text.size());
            if(a > b) std::swap(a, b);
            if(b > a) return td.text.substr(a, b - a);
        }
    }
    return r->lh_doc->get_selection();
}

static size_t copy_out(const std::string &s, char *buf, size_t cap)
{
    if(buf && cap)
    {
        size_t n = std::min(s.size(), cap - 1);
        memcpy(buf, s.data(), n);
        buf[n] = 0;
    }
    return s.size();
}

size_t neko_renderer_get_selection(neko_renderer *r, char *buf, size_t cap)
{
    if(!r) { if(buf && cap) buf[0] = 0; return 0; }
    if(ensure_layout(r) != 0) { if(buf && cap) buf[0] = 0; return 0; }
    return copy_out(focused_selected_text(r), buf, cap);
}

size_t neko_renderer_copy_selection(neko_renderer *r, char *buf, size_t cap)
{
    return neko_renderer_get_selection(r, buf, cap);
}

/* ---------------- find in page ---------------- */

int neko_renderer_find(neko_renderer *r, const char *query, int direction, int *out_total, int *out_current)
{
    if(!r) return 0;
    if(ensure_layout(r) != 0) return 0;
    std::string q = query ? query : "";
    if(q.empty())
    {
        r->find_query.clear();
        r->find_nodes.clear();
        r->find_total = r->find_current = 0;
        r->needs_paint = true;
        if(out_total) *out_total = 0;
        if(out_current) *out_current = 0;
        return 0;
    }
    std::string lq = neko::lower_ascii(q);
    bool new_query = (r->find_query != q);
    if(new_query)
    {
        r->find_query = q;
        r->find_nodes.clear();
        r->find_current = 0;
        lxb_dom_document_t *dom = neko_doc_dom(r->doc);
        std::vector<lxb_dom_node_t *> texts;
        if(dom && dom->element) collect_find_text(&dom->element->node, texts);
        for(lxb_dom_node_t *tn : texts)
        {
            size_t len = 0;
            const lxb_char_t *txt = lxb_dom_node_text_content(tn, &len);
            if(!txt || !len) continue;
            std::string s = neko::lower_ascii(std::string((const char *)txt, len));
            size_t pos = 0;
            while((pos = s.find(lq, pos)) != std::string::npos)
            {
                r->find_nodes.push_back(tn);
                pos += lq.size() > 0 ? lq.size() : 1;
            }
        }
        r->find_total = (int)r->find_nodes.size();
        r->find_current = 0;
    }
    if(r->find_total > 0)
    {
        int dir = direction < 0 ? -1 : 1;
        if(new_query)
            r->find_current = dir > 0 ? 1 : r->find_total;
        else
        {
            r->find_current += dir;
            if(r->find_current < 1) r->find_current = r->find_total;
            if(r->find_current > r->find_total) r->find_current = 1;
        }
        // scroll the active match into view
        if(r->find_current >= 1 && r->find_current <= (int)r->find_nodes.size())
        {
            litehtml::element *el = neko_lh_element_for_node(r, r->find_nodes[(size_t)r->find_current - 1]);
            if(el)
            {
                litehtml::position p = el->get_placement();
                int lh = neko_layout_height(r);
                int y = (int)p.y.value();
                if(y < r->scroll_y || y + p.height.value() > r->scroll_y + lh)
                    neko_renderer_scroll_to(r, r->scroll_x, std::max(0, y - lh / 3));
            }
        }
    }
    else
    {
        r->find_current = 0;
    }
    r->needs_paint = true;
    if(out_total) *out_total = r->find_total;
    if(out_current) *out_current = r->find_current;
    return r->find_total;
}

/* ------------------------------------------------------------------ */
/* DOM bridge                                                          */
/* ------------------------------------------------------------------ */

lxb_dom_document_t *neko_renderer_dom(neko_renderer *r)
{
    return (r && r->doc) ? neko_doc_dom(r->doc) : nullptr;
}

lxb_dom_node_t *neko_renderer_document_node(neko_renderer *r)
{
    lxb_dom_document_t *d = neko_renderer_dom(r);
    return d ? &d->node : nullptr;
}

struct lxb_html_document *neko_renderer_html_document(neko_renderer *r)
{
    return (r && r->doc) ? (struct lxb_html_document *)neko_doc_html(r->doc) : nullptr;
}

void neko_renderer_dom_dirty(neko_renderer *r) { neko_renderer_mark_dom_dirty(r); }
void neko_renderer_invalidate(neko_renderer *r) { neko_renderer_mark_dom_dirty(r); }

const char *neko_renderer_title(neko_renderer *r) { return r ? r->title.c_str() : ""; }
const char *neko_renderer_url(neko_renderer *r) { return r ? r->url.c_str() : ""; }
const char *neko_renderer_base_url(neko_renderer *r) { return r ? r->base_url.c_str() : ""; }
const char *neko_renderer_encoding(neko_renderer *r) { return r ? r->encoding.c_str() : ""; }
int neko_renderer_ready_state(neko_renderer *r) { return r ? r->ready_state : 0; }

int neko_renderer_node_rect(neko_renderer *r, lxb_dom_node_t *node, neko_rect *out)
{
    if(!r || !node || !out) return 0;
    if(ensure_layout(r) != 0) return 0;
    litehtml::element *el = neko_lh_element_for_node(r, node);
    if(!el) return 0;
    litehtml::position p = el->get_placement();
    float z = r->zoom > 0 ? r->zoom : 1.0f;
    out->x = (int)lroundf((p.x.value() - (float)r->scroll_x) * z);
    out->y = (int)lroundf((p.y.value() - (float)r->scroll_y) * z);
    out->w = (int)lroundf(p.width.value() * z);
    out->h = (int)lroundf(p.height.value() * z);
    return 1;
}

size_t neko_renderer_node_text(neko_renderer *r, lxb_dom_node_t *node, char *buf, size_t cap)
{
    (void)r;
    if(buf && cap) buf[0] = 0;
    if(!node) return 0;
    size_t len = 0;
    const lxb_char_t *t = lxb_dom_node_text_content(node, &len);
    if(!t) return 0;
    if(buf && cap)
    {
        size_t n = std::min(len, cap - 1);
        memcpy(buf, t, n);
        buf[n] = 0;
    }
    return len;
}

size_t neko_renderer_node_path(neko_renderer *r, lxb_dom_node_t *node, char *buf, size_t cap)
{
    (void)r;
    if(buf && cap) buf[0] = 0;
    if(!node) return 0;
    std::vector<std::string> parts;
    for(lxb_dom_node_t *n = node; n && parts.size() < 8; n = n->parent)
    {
        if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            std::string seg = tag_name_of(n);
            lxb_dom_element_t *el = lxb_dom_interface_element(n);
            size_t len = 0;
            const lxb_char_t *id = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"id", 2, &len);
            if(id && len) seg += "#" + std::string((const char *)id, len);
            const lxb_char_t *cls = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"class", 5, &len);
            if(cls && len)
            {
                std::string c((const char *)cls, len);
                size_t sp = c.find(' ');
                if(sp != std::string::npos) c = c.substr(0, sp);
                if(!c.empty()) seg += "." + c;
            }
            parts.push_back(seg);
        }
        else if(n->type == LXB_DOM_NODE_TYPE_TEXT)
        {
            parts.push_back("#text");
        }
    }
    std::string path;
    for(auto it = parts.rbegin(); it != parts.rend(); ++it)
    {
        if(!path.empty()) path += " > ";
        path += *it;
    }
    return copy_out(path, buf, cap);
}

void neko_renderer_report_console(neko_renderer *r, int level, const char *text, const char *source, int line)
{
    neko_renderer_emit_console(r, level, text, source, line);
}

int neko_renderer_add_font_face(neko_renderer *r, const char *family, int weight, const uint8_t *data, size_t len)
{
    if(!r || !r->fonts || !family || !data || !len) return -1;
    int rc = neko_fonts_add_face(r->fonts, family, weight > 0 ? weight : 400, 0, data, len, nullptr);
    if(rc == 0)
    {
        r->needs_rebuild = true;
        r->needs_layout = true;
        r->needs_paint = true;
    }
    return rc;
}
