/* litehtml mirror builder: traverses the Lexbor DOM and builds a litehtml
 * element tree with a bidirectional mapping.
 *
 *   neko_renderer::lh_to_node  (element* -> Lexbor node*)
 *   neko_renderer::node_to_lh  (Lexbor node* -> first litehtml element*)
 *
 * Note: Lexbor node->user is reserved for the QuickJS wrapper identity cache
 * (apps/browser/js/bindings_core.c) and must not be overwritten here.
 *
 * Text nodes are split into word/space elements by the container's
 * split_text(); every piece maps back to the same Lexbor text node.
 */
#include "renderer_internal.h"
#include "neko_container.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <variant>

#include <litehtml/el_text.h>
#include <litehtml/el_space.h>

namespace {

const char *kExtraUaCss =
    "\niframe { border: 1px solid #b9b9b9; background-color: #f2f2f2; }\n"
    "picture, source { display: inline; }\n";

struct build_ctx {
    neko_renderer *r;
    litehtml::document::ptr lh;
    neko_container *cont;
    std::unordered_map<lxb_dom_node_t *, std::string> img_overrides;
    int depth = 0;
};

std::string node_text_clone(lxb_dom_node_t *node)
{
    size_t len = 0;
    const lxb_char_t *txt = lxb_dom_node_text_content(node, &len);
    if(!txt) return "";
    return std::string((const char *)txt, len);
}

std::string element_tag_name(lxb_dom_element_t *el)
{
    size_t len = 0;
    const lxb_char_t *name = lxb_dom_element_qualified_name(el, &len);
    if(!name) return "";
    return neko::lower_ascii(std::string((const char *)name, len));
}

litehtml::string_map element_attrs(lxb_dom_element_t *el, const std::unordered_map<lxb_dom_node_t *, std::string> &overrides,
                                   lxb_dom_node_t *node)
{
    litehtml::string_map attrs;
    for(lxb_dom_attr_t *a = lxb_dom_element_first_attribute(el); a; a = lxb_dom_element_next_attribute(a))
    {
        size_t nl = 0, vl = 0;
        const lxb_char_t *name = lxb_dom_attr_qualified_name(a, &nl);
        const lxb_char_t *val = lxb_dom_attr_value(a, &vl);
        if(!name) continue;
        std::string n, v;
        for(size_t i = 0; i < nl; i++)
        {
            unsigned char c = name[i];
            if(c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
            n += (char)c;
        }
        if(val) v.assign((const char *)val, vl);
        attrs[n] = v;
    }
    auto it = overrides.find(node);
    if(it != overrides.end()) attrs["src"] = it->second;
    return attrs;
}

/* ---------------- srcset / sizes / picture selection ---------------- */

struct src_cand {
    std::string url;
    float density = 1.0f;
    int width = 0;
};

std::vector<src_cand> parse_srcset(const std::string &s)
{
    std::vector<src_cand> out;
    size_t i = 0, n = s.size();
    while(i < n)
    {
        while(i < n && (s[i] == ',' || s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        if(i >= n) break;
        size_t us = i;
        if(s.compare(i, 5, "data:") == 0)
        {
            while(i < n && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r') i++;
        }
        else
        {
            while(i < n && s[i] != ',' && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != '\r') i++;
        }
        if(i == us) { i++; continue; }
        src_cand c;
        c.url = s.substr(us, i - us);
        size_t ds = i;
        while(i < n && s[i] != ',') i++;
        std::string desc = s.substr(ds, i - ds);
        // parse descriptors
        size_t p = 0;
        while(p < desc.size())
        {
            while(p < desc.size() && (desc[p] == ' ' || desc[p] == '\t' || desc[p] == '\n' || desc[p] == '\r')) p++;
            size_t ts = p;
            while(p < desc.size() && desc[p] != ' ' && desc[p] != '\t' && desc[p] != '\n' && desc[p] != '\r') p++;
            if(p == ts) break;
            std::string tok = desc.substr(ts, p - ts);
            char last = tok.back();
            if(last == 'x' || last == 'X')
                c.density = (float)atof(tok.c_str());
            else if(last == 'w' || last == 'W')
                c.width = atoi(tok.c_str());
        }
        out.push_back(c);
    }
    return out;
}

bool media_minimal_match(const std::string &media, int vw, int vh)
{
    std::string m = neko::lower_ascii(media);
    if(m.empty() || m == "all" || m == "screen") return true;
    if(neko::trim_ascii(m) == "print" || neko::trim_ascii(m) == "speech") return false;
    // simple "(min-width: Npx)" / "(max-width: Npx)" / "(min-height: Npx)" / "(max-height: Npx)"
    size_t pos = 0;
    bool ok = true;
    bool saw_any = false;
    while((pos = m.find('(', pos)) != std::string::npos)
    {
        size_t close = m.find(')', pos);
        if(close == std::string::npos) break;
        std::string cond = m.substr(pos + 1, close - pos - 1);
        pos = close + 1;
        size_t colon = cond.find(':');
        if(colon == std::string::npos) { ok = false; break; }
        std::string name = neko::trim_ascii(cond.substr(0, colon));
        std::string val = neko::trim_ascii(cond.substr(colon + 1));
        float px = 0;
        if(val.size() > 2 && val.compare(val.size() - 2, 2, "px") == 0) px = (float)atof(val.c_str());
        else if(val.size() > 3 && val.compare(val.size() - 3, 3, "rem") == 0) px = (float)atof(val.c_str()) * 16.0f;
        else if(val.size() > 2 && val.compare(val.size() - 2, 2, "em") == 0) px = (float)atof(val.c_str()) * 16.0f;
        else if(val.size() > 2 && val.compare(val.size() - 2, 2, "vw") == 0) px = (float)atof(val.c_str()) * (float)vw / 100.0f;
        else if(val.size() > 2 && val.compare(val.size() - 2, 2, "vh") == 0) px = (float)atof(val.c_str()) * (float)vh / 100.0f;
        else px = (float)atof(val.c_str());
        if(neko::trim_ascii(name) == "min-width") ok = ok && (float)vw >= px;
        else if(neko::trim_ascii(name) == "max-width") ok = ok && (float)vw <= px;
        else if(neko::trim_ascii(name) == "min-height") ok = ok && (float)vh >= px;
        else if(neko::trim_ascii(name) == "max-height") ok = ok && (float)vh <= px;
        else { ok = false; break; }
        saw_any = true;
    }
    if(m.find(" and ") != std::string::npos && !saw_any) return false;
    return ok;
}

float sizes_slot_width(const std::string &sizes, int vw, int vh)
{
    if(sizes.empty()) return (float)vw;
    // split top-level commas
    std::vector<std::string> parts;
    size_t start = 0;
    for(size_t i = 0; i <= sizes.size(); i++)
    {
        if(i == sizes.size() || sizes[i] == ',')
        {
            parts.push_back(neko::trim_ascii(sizes.substr(start, i - start)));
            start = i + 1;
        }
    }
    for(auto it = parts.rbegin(); it != parts.rend(); ++it)
    {
        const std::string &p = *it;
        if(p.empty()) continue;
        // find last whitespace token
        size_t sp = p.find_last_of(" \t");
        std::string media = sp == std::string::npos ? "" : p.substr(0, sp);
        std::string len = sp == std::string::npos ? p : p.substr(sp + 1);
        if(!media.empty() && !media_minimal_match(media, vw, vh)) continue;
        char *endp = nullptr;
        float v = strtof(len.c_str(), &endp);
        if(endp == len.c_str()) continue;
        if(len.size() >= 2 && len.compare(len.size() - 2, 2, "vw") == 0) return v * (float)vw / 100.0f;
        if(len.size() >= 2 && len.compare(len.size() - 2, 2, "vh") == 0) return v * (float)vh / 100.0f;
        if(len.size() >= 3 && len.compare(len.size() - 3, 3, "rem") == 0) return v * 16.0f;
        if(len.size() >= 2 && len.compare(len.size() - 2, 2, "em") == 0) return v * 16.0f;
        return v;
    }
    return (float)vw;
}

std::string choose_from_srcset(const std::string &srcset, const std::string &sizes, int vw, int vh, float dpr)
{
    auto cands = parse_srcset(srcset);
    if(cands.empty()) return "";
    bool has_width = false;
    for(auto &c : cands) if(c.width > 0) has_width = true;
    const src_cand *best = nullptr;
    float best_score = 1e30f;
    if(has_width)
    {
        float slot = sizes_slot_width(sizes, vw, vh);
        if(slot < 1) slot = 1;
        for(auto &c : cands)
        {
            if(c.width <= 0) continue;
            float eff = (float)c.width / slot;
            if(eff + 1e-4f >= dpr && eff < best_score) { best_score = eff; best = &c; }
        }
        if(!best)
        {
            int maxw = -1;
            for(auto &c : cands) if(c.width > maxw) { maxw = c.width; best = &c; }
        }
    }
    else
    {
        for(auto &c : cands)
        {
            if(c.density + 1e-4f >= dpr && c.density < best_score) { best_score = c.density; best = &c; }
        }
        if(!best)
        {
            float maxd = -1;
            for(auto &c : cands) if(c.density > maxd) { maxd = c.density; best = &c; }
        }
    }
    return best ? best->url : "";
}

bool picture_type_supported(const std::string &type)
{
    std::string t = neko::lower_ascii(neko::trim_ascii(type));
    if(t.empty()) return true;
    size_t semi = t.find(';');
    if(semi != std::string::npos) t = neko::trim_ascii(t.substr(0, semi));
    return t == "image/webp" || t == "image/jpeg" || t == "image/jpg" || t == "image/png" ||
           t == "image/gif" || t == "image/svg+xml" || t == "image/bmp" || t == "image/x-icon";
}

void collect_picture_overrides(build_ctx &ctx)
{
    neko_renderer *r = ctx.r;
    int vw = neko_layout_width(r);
    int vh = neko_layout_height(r);
    float dpr = r->device_scale * r->zoom;
    if(dpr <= 0) dpr = 1.0f;

    // walk all elements iteratively
    std::vector<lxb_dom_node_t *> stack;
    if(r->doc && neko_doc_dom(r->doc) && neko_doc_dom(r->doc)->element)
        stack.push_back(&neko_doc_dom(r->doc)->element->node);
    while(!stack.empty())
    {
        lxb_dom_node_t *n = stack.back(); stack.pop_back();
        if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            lxb_dom_element_t *el = lxb_dom_interface_element(n);
            if(n->ns == LXB_NS_HTML)
            {
                std::string tag = element_tag_name(el);
                if(tag == "picture")
                {
                    // find first img child and the sources before it
                    lxb_dom_node_t *img = nullptr;
                    std::vector<lxb_dom_element_t *> sources;
                    for(lxb_dom_node_t *c = n->first_child; c; c = c->next)
                    {
                        if(c->type != LXB_DOM_NODE_TYPE_ELEMENT) continue;
                        lxb_dom_element_t *ce = lxb_dom_interface_element(c);
                        std::string ct = element_tag_name(ce);
                        if(ct == "source") sources.push_back(ce);
                        else if(ct == "img") { img = c; break; }
                    }
                    if(img && !ctx.img_overrides.count(img))
                    {
                        for(auto *src_el : sources)
                        {
                            auto attr = [&](const char *name, size_t nl) -> std::string {
                                size_t len = 0;
                                const lxb_char_t *v = lxb_dom_element_get_attribute(src_el, (const lxb_char_t *)name, nl, &len);
                                return v ? std::string((const char *)v, len) : std::string();
                            };
                            std::string type = attr("type", 4);
                            std::string media = attr("media", 5);
                            std::string srcset = attr("srcset", 6);
                            std::string src = attr("src", 3);
                            if(!picture_type_supported(type)) continue;
                            if(!media_minimal_match(media, vw, vh)) continue;
                            std::string chosen = choose_from_srcset(srcset, "", vw, vh, dpr);
                            if(chosen.empty()) chosen = src;
                            if(!chosen.empty()) { ctx.img_overrides[img] = neko::resolve_url(r->base_url, chosen); break; }
                        }
                        // fall through: img's own srcset still applies below
                    }
                }
                else if(tag == "img")
                {
                    auto attr = [&](const char *name, size_t nl) -> std::string {
                        size_t len = 0;
                        const lxb_char_t *v = lxb_dom_element_get_attribute(el, (const lxb_char_t *)name, nl, &len);
                        return v ? std::string((const char *)v, len) : std::string();
                    };
                    std::string srcset = attr("srcset", 6);
                    if(!srcset.empty() && !ctx.img_overrides.count(n))
                    {
                        std::string sizes = attr("sizes", 5);
                        std::string chosen = choose_from_srcset(srcset, sizes, vw, vh, dpr);
                        if(!chosen.empty()) ctx.img_overrides[n] = neko::resolve_url(r->base_url, chosen);
                    }
                    else if(!ctx.img_overrides.count(n))
                    {
                        std::string src = neko::trim_ascii(attr("src", 3));
                        bool is_placeholder = src.empty();
                        if(!is_placeholder && src.size() < 256)
                        {
                            std::string lsrc = neko::lower_ascii(src);
                            if(lsrc.compare(0, 15, "data:image/gif;") == 0 ||
                               lsrc.compare(0, 19, "data:image/svg+xml,") == 0 ||
                               lsrc.compare(0, 26, "data:image/svg+xml;base64,") == 0 ||
                               lsrc == "about:blank")
                            {
                                is_placeholder = true;
                            }
                        }
                        if(is_placeholder)
                        {
                            static const char *kLazyAttrs[] = {
                                "data-actualsrc", "data-original", "data-src",
                                "data-lazy-src", "data-lazyload"
                            };
                            for(const char *la : kLazyAttrs)
                            {
                                std::string cand = neko::trim_ascii(attr(la, std::strlen(la)));
                                if(!cand.empty() && cand.compare(0, 5, "data:") != 0)
                                {
                                    src = cand;
                                    break;
                                }
                            }
                        }
                        if(!src.empty()) ctx.img_overrides[n] = neko::resolve_url(r->base_url, src);
                    }
                }
            }
            for(lxb_dom_node_t *c = n->last_child; c; c = c->prev) stack.push_back(c);
        }
    }
}

/* ---------------- tree building ---------------- */

void map_primary(build_ctx &ctx, lxb_dom_node_t *node, const litehtml::element::ptr &el)
{
    ctx.r->lh_to_node[el.get()] = node;
    ctx.r->mirror_elements.push_back(el.get());
    if(!ctx.r->node_to_lh.count(node))
    {
        ctx.r->node_to_lh[node] = el.get();
    }
}

void map_secondary(build_ctx &ctx, lxb_dom_node_t *node, const litehtml::element::ptr &el)
{
    ctx.r->lh_to_node[el.get()] = node;
    ctx.r->mirror_elements.push_back(el.get());
    (void)node;
}

void append_text_children(build_ctx &ctx, const litehtml::element::ptr &parent, lxb_dom_node_t *node, bool raw)
{
    if(raw)
    {
        std::string txt = node_text_clone(node);
        if(txt.empty()) return;
        auto el = std::make_shared<litehtml::el_text>(txt.c_str(), ctx.lh);
        if(parent->appendChild(el))
        {
            map_primary(ctx, node, el);
        }
        return;
    }
    std::string txt = node_text_clone(node);
    if(txt.empty()) return;
    std::vector<litehtml::element::ptr> pieces;
    ctx.cont->split_text(txt.c_str(),
                         [&](const char *word) {
                             pieces.push_back(std::make_shared<litehtml::el_text>(word, ctx.lh));
                         },
                         [&](const char *space) {
                             pieces.push_back(std::make_shared<litehtml::el_space>(space, ctx.lh));
                         });
    bool first = true;
    for(auto &piece : pieces)
    {
        if(!parent->appendChild(piece)) continue;
        if(first) map_primary(ctx, node, piece);
        else map_secondary(ctx, node, piece);
        first = false;
    }
}

litehtml::element::ptr build_element(build_ctx &ctx, lxb_dom_node_t *node);

litehtml::element::ptr build_element_inner(build_ctx &ctx, lxb_dom_node_t *node)
{
    if(!node || node->type != LXB_DOM_NODE_TYPE_ELEMENT) return nullptr;
    if(ctx.depth > 512) return nullptr;
    lxb_dom_element_t *el = lxb_dom_interface_element(node);
    std::string tag;

    if(node->ns == LXB_NS_SVG || node->ns == LXB_NS_MATH)
    {
        tag = element_tag_name(el);
        if(node->ns != LXB_NS_SVG || tag != "svg") return nullptr;
    }
    else
    {
        tag = element_tag_name(el);
        if(tag.empty()) return nullptr;
    }

    if(tag == "template" || tag == "source" || tag == "track") return nullptr;
    if(tag == "noscript" && ctx.r->script_enabled) return nullptr;

    litehtml::string_map attrs = element_attrs(el, ctx.img_overrides, node);
    litehtml::element::ptr lh_el = ctx.lh->create_element(tag.c_str(), attrs);
    if(!lh_el) return nullptr;
    map_primary(ctx, node, lh_el);

    if(tag == "svg")
    {
        size_t len = 0;
        char *markup = neko_doc_outer_html(node, &len);
        if(markup)
        {
            lh_el->set_svg_source(std::string(markup, len));
            free(markup);
        }
        return lh_el;
    }

    ctx.depth++;
    bool raw_text_parent = (tag == "script" || tag == "style" || tag == "textarea" || tag == "title");
    if(tag == "script" || tag == "style")
    {
        std::string all;
        for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
        {
            if(c->type == LXB_DOM_NODE_TYPE_TEXT || c->type == LXB_DOM_NODE_TYPE_CDATA_SECTION)
                all += node_text_clone(c);
        }
        if(!all.empty())
        {
            auto t = std::make_shared<litehtml::el_text>(all.c_str(), ctx.lh);
            lh_el->appendChild(t);
            // map the first text node to this element
            for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
            {
                if(c->type == LXB_DOM_NODE_TYPE_TEXT || c->type == LXB_DOM_NODE_TYPE_CDATA_SECTION)
                {
                    ctx.r->lh_to_node[t.get()] = c;
                    if(!ctx.r->node_to_lh.count(c)) { ctx.r->node_to_lh[c] = t.get(); }
                    break;
                }
            }
        }
        ctx.depth--;
        return lh_el;
    }

    for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
    {
        if(c->type == LXB_DOM_NODE_TYPE_TEXT || c->type == LXB_DOM_NODE_TYPE_CDATA_SECTION)
        {
            append_text_children(ctx, lh_el, c, raw_text_parent);
        }
        else if(c->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            auto child = build_element(ctx, c);
            if(child) lh_el->appendChild(child);
        }
    }
    ctx.depth--;
    return lh_el;
}

litehtml::element::ptr build_element(build_ctx &ctx, lxb_dom_node_t *node)
{
    return build_element_inner(ctx, node);
}

void find_base_href(neko_renderer *r)
{
    r->base_url = neko::strip_fragment(r->url);
    lxb_dom_document_t *dom = neko_doc_dom(r->doc);
    if(!dom || !dom->element) return;
    std::vector<lxb_dom_node_t *> stack;
    stack.push_back(&dom->element->node);
    while(!stack.empty())
    {
        lxb_dom_node_t *n = stack.back(); stack.pop_back();
        if(n->type == LXB_DOM_NODE_TYPE_ELEMENT)
        {
            lxb_dom_element_t *el = lxb_dom_interface_element(n);
            if(n->ns == LXB_NS_HTML && element_tag_name(el) == "base")
            {
                size_t len = 0;
                const lxb_char_t *href = lxb_dom_element_get_attribute(el, (const lxb_char_t *)"href", 4, &len);
                if(href && len > 0)
                {
                    std::string h((const char *)href, len);
                    if(!h.empty()) { r->base_url = neko::resolve_url(neko::strip_fragment(r->url), h); return; }
                }
            }
            for(lxb_dom_node_t *c = n->last_child; c; c = c->prev) stack.push_back(c);
        }
    }
}

} // namespace

void neko_lh_destroy(neko_renderer *r)
{
    if(!r) return;
    r->lh_doc.reset();
    r->lh_to_node.clear();
    r->node_to_lh.clear();
    r->mirror_elements.clear();
    for(neko_svg *svg : r->svgs) neko_svg_destroy(svg);
    r->svgs.clear();
    neko_dl_reset(&r->dl);
    r->form_values.clear();
    r->form_checked.clear();
    r->needs_rebuild = true;
    r->needs_paint = true;
    r->has_document = false;
}

bool neko_lh_build(neko_renderer *r)
{
    if(!r) return false;
    lxb_dom_node_t *prev_focus_node = nullptr;
    bool had_focus_text = false;
    litehtml::text_control_data saved_td;
    if(r->lh_doc)
    {
        auto prev_el = r->lh_doc->get_focused_element();
        if(prev_el)
        {
            auto it = r->lh_to_node.find(prev_el.get());
            if(it != r->lh_to_node.end() && it->second)
            {
                prev_focus_node = it->second;
                litehtml::control_data cd = prev_el->get_control_data();
                if(std::holds_alternative<litehtml::text_control_data>(cd))
                {
                    saved_td = std::get<litehtml::text_control_data>(cd);
                    had_focus_text = true;
                }
            }
        }
    }
    neko_lh_destroy(r);
    if(!r->doc) { r->needs_rebuild = false; return false; }
    lxb_dom_document_t *dom = neko_doc_dom(r->doc);
    if(!dom || !dom->element) { r->last_error = "no document element"; r->needs_rebuild = false; return false; }

    r->container->reset_frame_state();
    neko_dl_reset(&r->dl);

    find_base_href(r);

    build_ctx ctx;
    ctx.r = r;
    ctx.cont = r->container;
    ctx.lh = std::make_shared<litehtml::document>(static_cast<litehtml::document_container *>(r->container));

    litehtml::document_mode mode = litehtml::no_quirks_mode;
    if(dom->compat_mode == LXB_DOM_DOCUMENT_CMODE_QUIRKS) mode = litehtml::quirks_mode;
    else if(dom->compat_mode == LXB_DOM_DOCUMENT_CMODE_LIMITED_QUIRKS) mode = litehtml::limited_quirks_mode;
    ctx.lh->set_document_mode(mode);

    collect_picture_overrides(ctx);

    litehtml::element::ptr root = build_element(ctx, &dom->element->node);
    if(!root)
    {
        r->last_error = "failed to build litehtml root";
        r->lh_doc.reset();
        r->needs_rebuild = false;
        return false;
    }

    std::string master = litehtml::master_css;
    master += kExtraUaCss;
    ctx.lh->finalize_from_external_root(root, master, std::string());

    r->lh_doc = ctx.lh;
    r->needs_rebuild = false;
    r->needs_layout = true;
    r->needs_paint = true;
    r->has_document = true;
    r->build_count++;

    // Preserve focus and text-editing caret across in-place DOM rebuilds
    // (e.g. JS mutating attributes/dropdowns while the user is typing).
    if(prev_focus_node)
    {
        auto fit = r->node_to_lh.find(prev_focus_node);
        if(fit != r->node_to_lh.end() && fit->second)
        {
            litehtml::element::ptr sp = fit->second->shared_from_this();
            auto noop_redraw = [](const litehtml::position &) {};
            if(r->lh_doc->set_focus(sp, false, noop_redraw) && had_focus_text)
            {
                litehtml::control_data cur_cd = sp->get_control_data();
                if(std::holds_alternative<litehtml::text_control_data>(cur_cd))
                {
                    auto cur_td = std::get<litehtml::text_control_data>(cur_cd);
                    if(cur_td.text == saved_td.text)
                    {
                        cur_td.caret = std::min(saved_td.caret, cur_td.text.size());
                        cur_td.selection_start = std::min(saved_td.selection_start, cur_td.text.size());
                        cur_td.selection_end = std::min(saved_td.selection_end, cur_td.text.size());
                        litehtml::control_data nd = cur_td;
                        r->lh_doc->update_focused(nd, noop_redraw);
                    }
                }
            }
        }
    }

    // Title: Lexbor DOM is the source of truth.
    char title[512];
    size_t tl = neko_doc_title(r->doc, title, sizeof(title));
    (void)tl;
    neko_renderer_set_title_internal(r, title);

    if(r->doc && neko_doc_meta_refresh_url(r->doc)[0])
    {
        r->has_meta_refresh = true;
        r->meta_refresh_url = neko::resolve_url(r->base_url, neko_doc_meta_refresh_url(r->doc));
        r->meta_refresh_delay = neko_doc_meta_refresh_delay(r->doc);
    }
    return true;
}
