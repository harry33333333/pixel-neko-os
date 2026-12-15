/* Hit testing helpers: litehtml element under a point -> Lexbor node / link /
 * form / image metadata. */
#include "hit_test.h"

#include <litehtml/render_item.h>

#include <cstring>
#include <string>

namespace {

std::string tag_of(const litehtml::element *el)
{
    if(!el) return "";
    const char *t = el->get_tagName();
    return t ? neko::lower_ascii(std::string(t)) : std::string();
}

bool is_editable_tag(const std::string &tag, const litehtml::element *el)
{
    if(tag == "textarea") return true;
    if(tag == "input")
    {
        const char *type = el->get_attr("type");
        if(!type) return true;
        std::string t = neko::lower_ascii(type);
        return t == "text" || t == "search" || t == "password" || t == "email" || t == "url" ||
               t == "tel" || t == "number" || t.empty();
    }
    return false;
}

bool has_contenteditable(const litehtml::element *el)
{
    for(auto cur = el; cur; cur = cur->parent().get())
    {
        const char *ce = cur->get_attr("contenteditable");
        if(ce)
        {
            std::string v = neko::lower_ascii(ce);
            return v.empty() || v == "true" || v == "plaintext-only";
        }
    }
    return false;
}

} // namespace

lxb_dom_node_t *neko_lh_node_for_element(neko_renderer *r, const litehtml::element *el)
{
    if(!r || !el) return nullptr;
    auto it = r->lh_to_node.find(el);
    if(it != r->lh_to_node.end()) return it->second;
    return nullptr;
}

litehtml::element *neko_lh_element_for_node(neko_renderer *r, lxb_dom_node_t *node)
{
    if(!r || !node) return nullptr;
    auto it = r->node_to_lh.find(node);
    if(it != r->node_to_lh.end()) return it->second;
    if(node->type == LXB_DOM_NODE_TYPE_TEXT && node->parent)
    {
        it = r->node_to_lh.find(node->parent);
        if(it != r->node_to_lh.end()) return it->second;
    }
    return nullptr;
}

litehtml::element::ptr neko_lh_element_at(neko_renderer *r, int client_x, int client_y)
{
    if(!r || !r->lh_doc || !r->lh_doc->root_render()) return nullptr;
    litehtml::pixel_t dx = litehtml::pixel_t((float)(client_x + r->scroll_x));
    litehtml::pixel_t dy = litehtml::pixel_t((float)(client_y + r->scroll_y));
    litehtml::pixel_t cx = litehtml::pixel_t((float)client_x);
    litehtml::pixel_t cy = litehtml::pixel_t((float)client_y);
    return r->lh_doc->root_render()->get_element_by_point(dx, dy, cx, cy, dx, dy, nullptr);
}

void neko_hit_fill(neko_renderer *r, litehtml::element *over, neko_hit_result *out)
{
    if(!out) return;
    memset(out, 0, sizeof(*out));
    out->cursor = r ? r->cursor : 0;
    if(!r || !r->lh_doc) return;

    // If the over element is a text piece, use its Lexbor node directly.
    lxb_dom_node_t *node = neko_lh_node_for_element(r, over);
    litehtml::element::ptr over_ptr;
    // find shared_ptr for over from the node map if possible
    if(node)
    {
        auto it = r->node_to_lh.find(node);
        if(it != r->node_to_lh.end() && it->second == over)
        {
            // keep raw pointer only; parent chain below uses over
        }
    }
    out->node = node;
    if(over && over->is_text()) out->is_text = 1;

    // Walk up the litehtml element tree for context.
    for(litehtml::element *cur = over; cur; cur = cur->parent().get())
    {
        std::string tag = tag_of(cur);
        if(!out->link_node && tag == "a")
        {
            const char *href = cur->get_attr("href");
            if(href && *href)
            {
                lxb_dom_node_t *ln = neko_lh_node_for_element(r, cur);
                if(ln)
                {
                    out->link_node = ln;
                    std::string abs = neko::resolve_url(r->base_url, href);
                    snprintf(out->link_url, sizeof(out->link_url), "%s", abs.c_str());
                }
            }
        }
        if(!out->form_node && (tag == "input" || tag == "textarea" || tag == "select" || tag == "button" ||
                               tag == "form" || tag == "option"))
        {
            lxb_dom_node_t *fn = neko_lh_node_for_element(r, cur);
            if(fn)
            {
                out->form_node = fn;
                if(is_editable_tag(tag, cur) || has_contenteditable(cur)) out->editable = 1;
            }
        }
        if(out->image_url[0] == 0 && tag == "img")
        {
            const char *src = cur->get_attr("src");
            if(src && *src)
            {
                std::string abs = neko::resolve_url(r->base_url, src);
                snprintf(out->image_url, sizeof(out->image_url), "%s", abs.c_str());
            }
        }
        if(tag == "input" && out->form_node && !out->editable)
        {
            if(is_editable_tag(tag, cur)) out->editable = 1;
        }
    }
    if(over && !out->is_text)
    {
        // litehtml wraps text in el_text children, so over is usually the text piece itself.
    }
    if(!out->editable && out->form_node)
    {
        // form control check for contenteditable ancestors on the node side
        for(lxb_dom_node_t *n = node; n && n->type == LXB_DOM_NODE_TYPE_ELEMENT; n = n->parent)
        {
            size_t len = 0;
            const lxb_char_t *ce = lxb_dom_element_get_attribute(lxb_dom_interface_element(n),
                                                                 (const lxb_char_t *)"contenteditable", 15, &len);
            if(ce)
            {
                std::string v = neko::lower_ascii(std::string((const char *)ce, len));
                if(v.empty() || v == "true" || v == "plaintext-only") out->editable = 1;
                break;
            }
        }
    }
    if(!out->form_node && (has_contenteditable(over))) out->editable = 1;
    out->cursor = r->cursor;
}
