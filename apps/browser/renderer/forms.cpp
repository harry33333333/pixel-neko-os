/* Form state bridge: litehtml controls keep editing state; every change is
 * mirrored into the Lexbor DOM (the single source of truth) so JS and the
 * next mirror rebuild observe it. Submission builds URL-encoded or
 * multipart/form-data payloads (no file uploads) and hands them to the
 * browser through the navigation callback. */
#include "renderer_internal.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::string tag_name(lxb_dom_node_t *node)
{
    if(!node || node->type != LXB_DOM_NODE_TYPE_ELEMENT) return "";
    size_t len = 0;
    const lxb_char_t *name = lxb_dom_element_qualified_name(lxb_dom_interface_element(node), &len);
    if(!name) return "";
    return neko::lower_ascii(std::string((const char *)name, len));
}

void set_attr(lxb_dom_element_t *el, const char *name, const std::string &value)
{
    lxb_dom_element_set_attribute(el, (const lxb_char_t *)name, strlen(name),
                                  (const lxb_char_t *)value.data(), value.size());
}

void remove_attr(lxb_dom_element_t *el, const char *name)
{
    lxb_dom_element_remove_attribute(el, (const lxb_char_t *)name, strlen(name));
}

void set_textarea_value(lxb_dom_node_t *node, const std::string &text)
{
    lxb_dom_node_text_content_set(node, (const lxb_char_t *)text.data(), text.size());
}

void collect_options(lxb_dom_node_t *node, std::vector<lxb_dom_element_t *> &opts)
{
    if(!node) return;
    for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
    {
        if(c->type != LXB_DOM_NODE_TYPE_ELEMENT) continue;
        std::string tag = tag_name(c);
        if(tag == "option") opts.push_back(lxb_dom_interface_element(c));
        else if(tag == "optgroup") collect_options(c, opts);
    }
}

std::string option_text(lxb_dom_element_t *opt)
{
    size_t len = 0;
    const lxb_char_t *t = lxb_dom_node_text_content(&opt->node, &len);
    if(!t) return "";
    return neko::trim_ascii(std::string((const char *)t, len));
}

void sync_select(neko_renderer *r, lxb_dom_node_t *node, const litehtml::select_control_data &data)
{
    std::vector<lxb_dom_element_t *> opts;
    collect_options(node, opts);
    std::vector<bool> selected(opts.size(), false);
    int flat = -1;
    for(const auto &g : data.groups)
    {
        for(const auto &o : g.options)
        {
            flat++;
            if(o.index == flat && o.selected)
            {
                // find the option whose value/label matches; prefer value match
                int match = -1;
                for(size_t i = 0; i < opts.size(); i++)
                {
                    size_t vl = 0;
                    const lxb_char_t *v = lxb_dom_element_get_attribute(opts[i], (const lxb_char_t *)"value", 5, &vl);
                    std::string val = v ? std::string((const char *)v, vl) : option_text(opts[i]);
                    if(val == o.value) { match = (int)i; break; }
                }
                if(match >= 0) selected[(size_t)match] = true;
            }
        }
    }
    bool any = false;
    for(bool b : selected) if(b) any = true;
    // if no option matched but the payload has a selected entry, select by flat index
    if(!any)
    {
        flat = -1;
        for(const auto &g : data.groups)
        {
            for(const auto &o : g.options)
            {
                flat++;
                if(o.selected && o.index >= 0 && (size_t)o.index < opts.size()) selected[(size_t)o.index] = true;
            }
        }
    }
    for(size_t i = 0; i < opts.size(); i++)
    {
        if(selected[i]) set_attr(opts[i], "selected", "");
        else remove_attr(opts[i], "selected");
    }
    (void)r;
}

} // namespace

std::string neko_forms_urlencode(const std::string &s)
{
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for(unsigned char c : s)
    {
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            out += (char)c;
        else if(c == ' ') out += '+';
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

void neko_forms_apply_control_state(neko_renderer *r, lxb_dom_node_t *node, const litehtml::control_data &data)
{
    if(!r || !node || node->type != LXB_DOM_NODE_TYPE_ELEMENT) return;
    lxb_dom_element_t *el = lxb_dom_interface_element(node);
    std::string tag = tag_name(node);
    if(std::holds_alternative<bool>(data))
    {
        bool checked = std::get<bool>(data);
        r->form_checked[node] = checked;
        if(checked) set_attr(el, "checked", "");
        else remove_attr(el, "checked");
    }
    else if(std::holds_alternative<litehtml::text_control_data>(data))
    {
        const auto &td = std::get<litehtml::text_control_data>(data);
        r->form_values[node] = td.text;
        if(tag == "textarea") set_textarea_value(node, td.text);
        else set_attr(el, "value", td.text);
    }
    else if(std::holds_alternative<litehtml::select_control_data>(data))
    {
        sync_select(r, node, std::get<litehtml::select_control_data>(data));
    }
}

void neko_forms_on_change(neko_renderer *r, litehtml::element *el, const litehtml::control_data &data)
{
    if(!r || !el) return;
    auto it = r->lh_to_node.find(el);
    if(it == r->lh_to_node.end() || !it->second) return;
    lxb_dom_node_t *node = it->second;
    if(r->doc) neko_doc_suppress_hooks(r->doc, 1);
    neko_forms_apply_control_state(r, node, data);
    if(r->doc) neko_doc_suppress_hooks(r->doc, 0);
    r->needs_paint = true;
}

void neko_forms_on_submit(neko_renderer *r, const litehtml::form_data &data)
{
    if(!r) return;
    std::string action = data.action.empty() ? neko::strip_fragment(r->url) : neko::resolve_url(r->base_url, data.action);
    std::string method = neko::lower_ascii(data.method.empty() ? "get" : data.method);
    std::string enctype = neko::lower_ascii(data.enctype.empty() ? "application/x-www-form-urlencoded" : data.enctype);
    std::string target = data.target;
    if(method != "post")
    {
        std::string query;
        for(const auto &f : data.fields)
        {
            if(query.size()) query += "&";
            query += neko_forms_urlencode(f.name) + "=" + neko_forms_urlencode(f.value);
        }
        std::string base = neko::strip_fragment(action);
        size_t q = base.find('?');
        if(q != std::string::npos) query = base.substr(q + 1) + (query.empty() ? "" : "&" + query), base = base.substr(0, q);
        std::string url = base + (query.empty() ? "" : "?" + query);
        r->submit_url = url;
        r->submit_method = "get";
        r->submit_enctype = "application/x-www-form-urlencoded";
        r->submit_target = target;
        r->submit_body.clear();
        neko_renderer_request_navigation(r, 2, url, "get", "", target, "", false);
        return;
    }
    std::string body, content_type;
    if(enctype.find("multipart/form-data") != std::string::npos)
    {
        char boundary[64];
        unsigned long rnd = (unsigned long)(uintptr_t)&r * 2654435761UL ^ (unsigned long)data.fields.size();
        snprintf(boundary, sizeof(boundary), "----NekoFormBoundary%08lx%08lx", rnd & 0xFFFFFFFFUL, (rnd >> 7) & 0xFFFFFFFFUL);
        for(const auto &f : data.fields)
        {
            body += "--"; body += boundary; body += "\r\n";
            body += "Content-Disposition: form-data; name=\"" + f.name + "\"\r\n\r\n";
            body += f.value;
            body += "\r\n";
        }
        body += "--"; body += boundary; body += "--\r\n";
        content_type = std::string("multipart/form-data; boundary=") + boundary;
    }
    else
    {
        for(const auto &f : data.fields)
        {
            if(!body.empty()) body += "&";
            body += neko_forms_urlencode(f.name) + "=" + neko_forms_urlencode(f.value);
        }
        content_type = "application/x-www-form-urlencoded";
    }
    r->submit_url = action;
    r->submit_method = "post";
    r->submit_enctype = content_type;
    r->submit_target = target;
    r->submit_body = body;
    neko_renderer_request_navigation(r, 2, action, "post", content_type, target, body, false);
}
