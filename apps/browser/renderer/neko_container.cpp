/* neko_container.cpp: litehtml document_container implementation.
 *
 * Painting callbacks only record display-list commands. Text uses the font
 * service (stb_truetype), images use the image cache (stb_image/libwebp/
 * plutosvg), vector fills/borders/gradients are replayed with plutovg.
 */
#include "neko_container.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <litehtml/el_text.h>
#include <litehtml/el_space.h>
#include "linebreak.h"

namespace {

neko_color to_color(const litehtml::web_color &c)
{
    neko_color out = { c.red, c.green, c.blue, c.alpha };
    return out;
}

uint32_t to_rgba_word(const litehtml::web_color &c)
{
    return ((uint32_t)c.alpha << 24) | ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | c.blue;
}

void fill_radius_arrays(const litehtml::border_radiuses &rad, neko_clip_rect &out)
{
    out.rx[0] = rad.top_left_x.value();
    out.ry[0] = rad.top_left_y.value();
    out.rx[1] = rad.top_right_x.value();
    out.ry[1] = rad.top_right_y.value();
    out.rx[2] = rad.bottom_right_x.value();
    out.ry[2] = rad.bottom_right_y.value();
    out.rx[3] = rad.bottom_left_x.value();
    out.ry[3] = rad.bottom_left_y.value();
    out.rounded = (out.rx[0] > 0 || out.ry[0] > 0 || out.rx[1] > 0 || out.ry[1] > 0 ||
                   out.rx[2] > 0 || out.ry[2] > 0 || out.rx[3] > 0 || out.ry[3] > 0) ? 1 : 0;
}

neko_clip_rect make_box(const litehtml::position &pos)
{
    neko_clip_rect r;
    memset(&r, 0, sizeof(r));
    r.x = pos.x.value(); r.y = pos.y.value(); r.w = pos.width.value(); r.h = pos.height.value();
    r.rounded = 0;
    return r;
}

int repeat_to_flags(int rep)
{
    switch(rep)
    {
    case litehtml::background_repeat_repeat: return NEKO_REPEAT_XY;
    case litehtml::background_repeat_repeat_x: return NEKO_REPEAT_X;
    case litehtml::background_repeat_repeat_y: return NEKO_REPEAT_Y;
    case litehtml::background_repeat_no_repeat: return NEKO_REPEAT_NONE;
    default: return NEKO_REPEAT_NONE;
    }
}

std::string trim_copy(const std::string &s)
{
    size_t a = 0, b = s.size();
    while(a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r' || s[a] == '\f')) a++;
    while(b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r' || s[b - 1] == '\f')) b--;
    return s.substr(a, b - a);
}

std::string lower_copy(std::string s)
{
    for(char &c : s) if(c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

bool ci_starts(const std::string &s, size_t pos, const char *lit)
{
    size_t n = strlen(lit);
    if(pos + n > s.size()) return false;
    for(size_t i = 0; i < n; i++)
        if(lower_copy(std::string(1, s[pos + i]))[0] != lower_copy(std::string(1, lit[i]))[0]) return false;
    return true;
}

size_t ci_find(const std::string &hay, size_t start, const char *needle)
{
    size_t n = strlen(needle);
    if(n == 0) return start;
    for(size_t i = start; i + n <= hay.size(); i++)
    {
        bool ok = true;
        for(size_t k = 0; k < n; k++)
        {
            char a = hay[i + k], b = needle[k];
            if(a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if(b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if(a != b) { ok = false; break; }
        }
        if(ok) return i;
    }
    return std::string::npos;
}

int hexval(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool base64_decode(const std::string &in, std::string &out)
{
    static const int8_t T[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63, 52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14, 15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40, 41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1, -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    int val = 0, valb = -8;
    out.clear();
    for(unsigned char c : in)
    {
        if(c == '=') break;
        int d = T[c];
        if(d == -1) continue;
        val = (val << 6) + d;
        valb += 6;
        if(valb >= 0) { out += (char)((val >> valb) & 0xFF); valb -= 8; }
    }
    return !out.empty();
}

std::string percent_decode(const std::string &in)
{
    std::string out;
    for(size_t i = 0; i < in.size(); i++)
    {
        if(in[i] == '%' && i + 2 < in.size() && hexval(in[i + 1]) >= 0 && hexval(in[i + 2]) >= 0)
        {
            out += (char)((hexval(in[i + 1]) << 4) | hexval(in[i + 2]));
            i += 2;
        }
        else out += in[i];
    }
    return out;
}

bool decode_data_uri(const std::string &url, std::string &out)
{
    if(url.compare(0, 5, "data:") != 0) return false;
    size_t comma = url.find(',');
    if(comma == std::string::npos) return false;
    std::string meta = url.substr(5, comma - 5);
    std::string payload = url.substr(comma + 1);
    bool is_b64 = lower_copy(meta).find(";base64") != std::string::npos;
    if(is_b64) return base64_decode(payload, out);
    out = percent_decode(payload);
    return !out.empty();
}

void parse_font_weight(const std::string &v, int &weight)
{
    std::string s = lower_copy(trim_copy(v));
    if(s.find("bold") != std::string::npos) { weight = 700; return; }
    if(s.find("normal") != std::string::npos) { weight = 400; return; }
    char *endp = nullptr;
    long n = strtol(s.c_str(), &endp, 10);
    if(endp != s.c_str() && n >= 1 && n <= 1000) weight = (int)n;
}

} // namespace

/* ------------------------------------------------------------------ */
/* Fonts                                                               */
/* ------------------------------------------------------------------ */

litehtml::uint_ptr neko_container::create_font(const litehtml::font_description &descr, const litehtml::document *,
                                               litehtml::font_metrics *fm)
{
    int italic = descr.style != litehtml::font_style_normal ? 1 : 0;
    neko_font *font = neko_font_create(r->fonts, descr.family.c_str(), descr.size.value(), descr.weight, italic);
    if(!font) return 0;
    neko_font_set_decoration(font, descr.decoration_line, to_rgba_word(descr.decoration_color),
                             descr.decoration_color.is_current_color ? 1 : 0,
                             descr.decoration_thickness.is_predefined() ? 0.0f : descr.decoration_thickness.val());
    if(fm)
    {
        float asc = 0, desc = 0, h = 0, xh = 0, chw = 0, lg = 0;
        neko_font_get_metrics(font, &asc, &desc, &h, &xh, &chw, &lg);
        fm->font_size = descr.size;
        fm->height = litehtml::pixel_t(h);
        fm->ascent = litehtml::pixel_t(asc);
        fm->descent = litehtml::pixel_t(desc);
        fm->x_height = litehtml::pixel_t(xh);
        fm->ch_width = litehtml::pixel_t(chw);
        fm->line_height = litehtml::pixel_t(h);
        fm->draw_spaces = true;
        fm->sub_shift = litehtml::pixel_t(descr.size.value() * 0.2f);
        fm->super_shift = litehtml::pixel_t(descr.size.value() * 0.4f);
    }
    return (litehtml::uint_ptr)(uintptr_t)font;
}

void neko_container::delete_font(litehtml::uint_ptr hFont)
{
    neko_fonts_delete_font(r->fonts, (neko_font *)(uintptr_t)hFont);
}

litehtml::pixel_t neko_container::text_width(const char *text, litehtml::uint_ptr hFont)
{
    if(!text || !hFont) return litehtml::pixel_t(0);
    return litehtml::pixel_t(neko_font_width((neko_font *)(uintptr_t)hFont, text, strlen(text)));
}

void neko_container::draw_text(litehtml::uint_ptr, const char *text, const litehtml::draw_text_opt &opt)
{
    if(!text || !*text || !opt.font) return;
    neko_font *font = (neko_font *)(uintptr_t)opt.font;
    size_t len = strlen(text);
    neko_color color = to_color(opt.color);
    int clip = record_clip(opt.clip);
    float x = opt.pos.x.value();
    float baseline = opt.pos.bottom().value();
    neko_dl_record_text(&r->dl, clip, font, x, baseline, text, len, color);

    int dline = 0, dcurrent = 1;
    uint32_t drgba = 0;
    float dthick = 0;
    neko_font_get_decoration(font, &dline, &drgba, &dcurrent, &dthick);
    if(dline)
    {
        float width = neko_font_width(font, text, len);
        float asc = 0, desc = 0, height = 0, xh = 0, chw = 0, lg = 0;
        neko_font_get_metrics(font, &asc, &desc, &height, &xh, &chw, &lg);
        float thick = dthick > 0.5f ? dthick : std::max(1.0f, asc * 0.07f);
        neko_color dc = color;
        if(!dcurrent) { dc.r = (drgba >> 16) & 0xFF; dc.g = (drgba >> 8) & 0xFF; dc.b = drgba & 0xFF; dc.a = (drgba >> 24) & 0xFF; }
        if(dline & 1) // underline
        {
            float y = baseline + std::max(1.0f, asc * 0.08f);
            neko_dl_record_fill(&r->dl, clip, x, y, width, thick, dc, nullptr);
        }
        if(dline & 2) // overline
        {
            float y = baseline - asc;
            neko_dl_record_fill(&r->dl, clip, x, y, width, thick, dc, nullptr);
        }
        if(dline & 4) // line-through
        {
            float y = baseline - asc * 0.38f;
            neko_dl_record_fill(&r->dl, clip, x, y, width, thick, dc, nullptr);
        }
    }
}

void neko_container::draw_text_shadow(litehtml::uint_ptr, const char *text, const litehtml::text_shadow_paint &shadow,
                                      const litehtml::draw_text_opt &opt)
{
    if(!text || !*text || !opt.font) return;
    int clip = record_clip(opt.clip);
    neko_dl_record_text(&r->dl, clip, (neko_font *)(uintptr_t)opt.font, opt.pos.x.value() + shadow.x.value(),
                        opt.pos.bottom().value() + shadow.y.value(), text, strlen(text), to_color(shadow.color));
}

litehtml::pixel_t neko_container::pt_to_px(float pt) const
{
    return litehtml::pixel_t(pt * 4.0f / 3.0f);
}

litehtml::pixel_t neko_container::get_default_font_size() const
{
    return litehtml::pixel_t(16);
}

const char *neko_container::get_default_font_name() const
{
    return r->default_font.c_str();
}

int neko_container::record_clip(const litehtml::clipping *clip)
{
    if(!clip) return -1;
    neko_clip_chain chain;
    memset(&chain, 0, sizeof(chain));
    clip->apply([&](const litehtml::clipping &c) {
        if(chain.count >= NEKO_CLIP_MAX) return;
        neko_clip_rect &d = chain.rects[chain.count++];
        d.x = c.pos().x.value(); d.y = c.pos().y.value();
        d.w = c.pos().width.value(); d.h = c.pos().height.value();
        fill_radius_arrays(c.radius(), d);
    });
    if(chain.count == 0) return -1;
    return neko_dl_add_clip(&r->dl, &chain);
}

/* ------------------------------------------------------------------ */
/* Images                                                              */
/* ------------------------------------------------------------------ */

litehtml::uint_ptr neko_container::load_image(const std::string &src, const std::string &baseurl, bool)
{
    if(!r->images_enabled) return 0;
    std::string base = baseurl.empty() ? r->base_url : neko::resolve_url(r->base_url, baseurl);
    std::string url = neko::resolve_url(base, src);
    if(url.empty() || url.compare(0, 5, "data:") != 0 && url.find("://") == std::string::npos && url[0] != '/')
    {
        // plain relative path without base: resolve against document URL
        url = neko::resolve_url(r->base_url, src);
    }
    neko_image *img = neko_image_cache_get(r->images, url.c_str(), r->url.c_str());
    if(!img || !neko_image_is_ok(img)) return 0;
    return (litehtml::uint_ptr)(uintptr_t)img;
}

void neko_container::get_image_size(litehtml::uint_ptr image_id, litehtml::size &sz)
{
    sz = litehtml::size(0, 0);
    if(!image_id) return;
    neko_image *img = (neko_image *)(uintptr_t)image_id;
    if(img && neko_image_is_ok(img))
    {
        sz.width = litehtml::pixel_t(neko_image_width(img));
        sz.height = litehtml::pixel_t(neko_image_height(img));
    }
}

void neko_container::draw_image(litehtml::uint_ptr, const litehtml::background_layer &layer,
                                litehtml::uint_ptr image_id, const litehtml::clipping *clip)
{
    if(!image_id) return;
    int ci = record_clip(clip);
    neko_clip_rect border = make_box(layer.border_box);
    fill_radius_arrays(layer.border_radius, border);
    neko_clip_rect clipbox = make_box(layer.clip_box);
    neko_dl_record_image(&r->dl, ci, (const void *)(uintptr_t)image_id, &clipbox,
                         layer.origin_box.x.value(), layer.origin_box.y.value(),
                         layer.origin_box.width.value(), layer.origin_box.height.value(),
                         &border, repeat_to_flags(layer.repeat));
}

/* ------------------------------------------------------------------ */
/* Backgrounds / borders / effects                                     */
/* ------------------------------------------------------------------ */

void neko_container::draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer &layer,
                                     const litehtml::web_color &color, const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_clip_rect box = make_box(layer.border_box);
    fill_radius_arrays(layer.border_radius, box);
    neko_dl_record_fill(&r->dl, ci, box.x, box.y, box.w, box.h, to_color(color), &box);
}

void neko_container::draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer &layer,
                                          const litehtml::background_layer::linear_gradient &gradient,
                                          const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_clip_rect box = make_box(layer.border_box);
    fill_radius_arrays(layer.border_radius, box);
    std::vector<neko_grad_stop> stops;
    for(const auto &cp : gradient.color_points)
    {
        neko_grad_stop s;
        s.offset = cp.offset;
        s.color = to_color(cp.color);
        stops.push_back(s);
    }
    if(stops.empty()) return;
    neko_dl_record_gradient(&r->dl, ci, NEKO_GRAD_LINEAR, &box, gradient.start.x, gradient.start.y,
                            gradient.end.x, gradient.end.y, 0, stops.data(), (int)stops.size());
}

void neko_container::draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer &layer,
                                          const litehtml::background_layer::radial_gradient &gradient,
                                          const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_clip_rect box = make_box(layer.border_box);
    fill_radius_arrays(layer.border_radius, box);
    std::vector<neko_grad_stop> stops;
    for(const auto &cp : gradient.color_points)
    {
        neko_grad_stop s;
        s.offset = cp.offset;
        s.color = to_color(cp.color);
        stops.push_back(s);
    }
    if(stops.empty()) return;
    float rad = std::max(gradient.radius.x, gradient.radius.y);
    neko_dl_record_gradient(&r->dl, ci, NEKO_GRAD_RADIAL, &box, gradient.position.x, gradient.position.y,
                            gradient.position.x, gradient.position.y, rad, stops.data(), (int)stops.size());
}

void neko_container::draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer &layer,
                                         const litehtml::background_layer::conic_gradient &gradient,
                                         const litehtml::clipping *clip)
{
    /* Conic gradients are approximated by a radial gradient from the center
     * (plutovg 1.3 has no conic paint). Documented limitation. */
    int ci = record_clip(clip);
    neko_clip_rect box = make_box(layer.border_box);
    fill_radius_arrays(layer.border_radius, box);
    std::vector<neko_grad_stop> stops;
    for(const auto &cp : gradient.color_points)
    {
        neko_grad_stop s;
        s.offset = cp.offset;
        s.color = to_color(cp.color);
        stops.push_back(s);
    }
    if(stops.empty()) return;
    neko_dl_record_gradient(&r->dl, ci, NEKO_GRAD_RADIAL, &box, gradient.position.x, gradient.position.y,
                            gradient.position.x, gradient.position.y, gradient.radius, stops.data(), (int)stops.size());
}

void neko_container::draw_borders(litehtml::uint_ptr, const litehtml::borders &borders, const litehtml::position &draw_pos,
                                  bool, const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    const litehtml::border *bs[4] = { &borders.top, &borders.right, &borders.bottom, &borders.left };
    float widths[4];
    int styles[4];
    neko_color colors[4];
    for(int i = 0; i < 4; i++)
    {
        widths[i] = bs[i]->width.value();
        styles[i] = (int)bs[i]->style;
        colors[i] = to_color(bs[i]->color);
    }
    float radii[4] = {
        borders.radius.top_left_x.value(), borders.radius.top_right_x.value(),
        borders.radius.bottom_right_x.value(), borders.radius.bottom_left_x.value()
    };
    neko_dl_record_borders(&r->dl, ci, draw_pos.x.value(), draw_pos.y.value(), draw_pos.width.value(),
                           draw_pos.height.value(), widths, styles, colors, radii);
}

void neko_container::draw_box_shadow(litehtml::uint_ptr, const litehtml::position &box,
                                     const litehtml::border_radiuses &radius, const litehtml::shadow_paint &shadow,
                                     const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_clip_rect b = make_box(box);
    fill_radius_arrays(radius, b);
    neko_dl_record_shadow(&r->dl, ci, &b, shadow.x.value(), shadow.y.value(), shadow.blur.value(),
                          shadow.spread.value(), to_color(shadow.color), shadow.inset ? 1 : 0);
}

void neko_container::push_opacity(litehtml::uint_ptr, float opacity)
{
    neko_dl_record_push_opacity(&r->dl, -1, opacity);
}

void neko_container::pop_opacity(litehtml::uint_ptr)
{
    neko_dl_record_pop_opacity(&r->dl, -1);
}

void neko_container::push_transform(litehtml::uint_ptr, const litehtml::transform_matrix &m)
{
    float arr[6] = { (float)m.xx, (float)m.yx, (float)m.xy, (float)m.yy, (float)m.x0, (float)m.y0 };
    neko_dl_record_push_transform(&r->dl, -1, arr);
}

void neko_container::pop_transform(litehtml::uint_ptr)
{
    neko_dl_record_pop_transform(&r->dl, -1);
}

void neko_container::draw_combobox_marker(litehtml::uint_ptr, const litehtml::position &pos,
                                          const litehtml::web_color &color, const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_COMBO, pos.x.value(), pos.y.value(), pos.width.value(),
                          pos.height.value(), to_color(color), nullptr, nullptr, 0, nullptr, 0, 0, 0, 0);
}

void neko_container::draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position &pos,
                                          const litehtml::web_color &color, const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_CHECK, pos.x.value(), pos.y.value(), pos.width.value(),
                          pos.height.value(), to_color(color), nullptr, nullptr, 0, nullptr, 0, 0, 0, 0);
}

void neko_container::draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker &marker, const litehtml::clipping *clip)
{
    int ci = record_clip(clip);
    if(marker.image_id)
    {
        float w = marker.pos.width.value(), h = marker.pos.height.value();
        neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_IMAGE, marker.pos.x.value(), marker.pos.y.value(), w, h,
                              to_color(marker.color), nullptr, nullptr, 0,
                              (const void *)(uintptr_t)*marker.image_id, marker.pos.x.value(), marker.pos.y.value(), w, h);
        return;
    }
    switch(marker.marker_type)
    {
    case litehtml::list_style_type_circle:
        neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_CIRCLE, marker.pos.x.value(), marker.pos.y.value(),
                              marker.pos.width.value(), marker.pos.height.value(), to_color(marker.color),
                              nullptr, nullptr, 0, nullptr, 0, 0, 0, 0);
        return;
    case litehtml::list_style_type_square:
        neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_SQUARE, marker.pos.x.value(), marker.pos.y.value(),
                              marker.pos.width.value(), marker.pos.height.value(), to_color(marker.color),
                              nullptr, nullptr, 0, nullptr, 0, 0, 0, 0);
        return;
    case litehtml::list_style_type_decimal:
    case litehtml::list_style_type_decimal_leading_zero:
    case litehtml::list_style_type_lower_alpha:
    case litehtml::list_style_type_lower_latin:
    case litehtml::list_style_type_upper_alpha:
    case litehtml::list_style_type_upper_latin:
    case litehtml::list_style_type_lower_roman:
    case litehtml::list_style_type_upper_roman:
    {
        int idx = marker.index;
        char buf[64];
        if(marker.marker_type == litehtml::list_style_type_decimal ||
           marker.marker_type == litehtml::list_style_type_decimal_leading_zero)
        {
            if(marker.marker_type == litehtml::list_style_type_decimal_leading_zero)
                snprintf(buf, sizeof(buf), "%02d.", idx);
            else
                snprintf(buf, sizeof(buf), "%d.", idx);
        }
        else if(marker.marker_type == litehtml::list_style_type_lower_roman ||
                marker.marker_type == litehtml::list_style_type_upper_roman)
        {
            static const int vals[] = { 1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1 };
            static const char *syms[] = { "m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i" };
            std::string out;
            int n = idx;
            if(n < 1) n = 1;
            for(int k = 0; k < 13 && n > 0; k++)
                while(n >= vals[k]) { out += syms[k]; n -= vals[k]; }
            if(marker.marker_type == litehtml::list_style_type_upper_roman)
                for(char &ch : out) if(ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            snprintf(buf, sizeof(buf), "%s.", out.c_str());
        }
        else
        {
            char ch = (char)((idx > 0 ? (idx - 1) % 26 : 0) + 'a');
            if(marker.marker_type == litehtml::list_style_type_upper_alpha ||
               marker.marker_type == litehtml::list_style_type_upper_latin)
                ch = (char)(ch - 32);
            snprintf(buf, sizeof(buf), "%c.", ch);
        }
        neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_TEXT, marker.pos.x.value(), marker.pos.y.value(),
                              marker.pos.width.value(), marker.pos.height.value(), to_color(marker.color),
                              (neko_font *)(uintptr_t)marker.font, buf, strlen(buf), nullptr, 0, 0, 0, 0);
        return;
    }
    default:
        neko_dl_record_marker(&r->dl, ci, NEKO_MARKER_DISC, marker.pos.x.value(), marker.pos.y.value(),
                              marker.pos.width.value(), marker.pos.height.value(), to_color(marker.color),
                              nullptr, nullptr, 0, nullptr, 0, 0, 0, 0);
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Navigation / CSS / media                                            */
/* ------------------------------------------------------------------ */

void neko_container::set_caption(const char *caption)
{
    neko_renderer_set_title_internal(r, caption ? caption : "");
}

void neko_container::set_base_url(const char *base_url)
{
    if(base_url && *base_url)
        r->base_url = neko::resolve_url(neko::strip_fragment(r->url), base_url);
    else
        r->base_url = neko::strip_fragment(r->url);
}

void neko_container::link(const std::shared_ptr<litehtml::document> &, const litehtml::element::ptr &el)
{
    if(!el) return;
    const char *rel = el->get_attr("rel");
    const char *href = el->get_attr("href");
    if(!rel || !href || !*href) return;
    std::string rs = lower_copy(rel);
    if(rs.find("stylesheet") != std::string::npos) return; // handled by litehtml
    if(rs.find("icon") != std::string::npos || rs.find("preload") != std::string::npos)
    {
        if(r->images_enabled && (rs.find("icon") != std::string::npos))
        {
            std::string url = neko::resolve_url(r->base_url, href);
            if(url.find("://") != std::string::npos || url.compare(0, 5, "data:") == 0 || url[0] == '/')
                neko_image_cache_get(r->images, url.c_str(), r->url.c_str());
        }
    }
}

void neko_container::on_anchor_click(const char *url, const litehtml::element::ptr &)
{
    if(!url || !*url) return;
    std::string u(url);
    if(u[0] == '#')
    {
        neko_renderer_scroll_to_anchor(r, u.c_str() + 1);
        return;
    }
    std::string lower = lower_copy(u);
    if(lower.compare(0, 11, "javascript:") == 0)
    {
        neko_renderer_emit_console(r, 0, "javascript: link ignored (no JS bridge attached)", r->url.c_str(), 0);
        return;
    }
    std::string abs = neko::resolve_url(r->base_url, u);
    neko_renderer_request_navigation(r, 0, abs, "get", "", "", "", false);
}

void neko_container::on_mouse_event(const litehtml::element::ptr &, litehtml::mouse_event) {}

void neko_container::set_cursor(const char *cursor)
{
    std::string c = cursor ? lower_copy(trim_copy(cursor)) : "";
    int value = 0;
    if(c == "pointer" || c == "hand") value = 1;
    else if(c == "text" || c == "vertical-text") value = 2;
    else if(c == "wait" || c == "progress") value = 3;
    else if(c == "move" || c == "all-scroll" || c == "grab" || c == "grabbing") value = 4;
    else if(c == "not-allowed" || c == "no-drop" || c == "crosshair") value = 5;
    else value = 0;
    neko_renderer_set_cursor_internal(r, value);
}

void neko_container::transform_text(std::string &text, litehtml::text_transform tt)
{
    switch(tt)
    {
    case litehtml::text_transform_capitalize:
    {
        bool start = true;
        for(char &ch : text)
        {
            unsigned char c = (unsigned char)ch;
            if(c == ' ' || c == '\t' || c == '\n' || c == '\r') { start = true; continue; }
            if(start && c >= 'a' && c <= 'z') ch = (char)(c - 32);
            start = false;
        }
        break;
    }
    case litehtml::text_transform_uppercase:
        for(char &ch : text) if(ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        break;
    case litehtml::text_transform_lowercase:
        for(char &ch : text) if(ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        break;
    default:
        break;
    }
}

void neko_container::import_css(std::string &text, const std::string &url, std::string &baseurl)
{
    std::string abs = neko::resolve_url(r->base_url, url);
    std::string css, final_url;
    text.clear();
    baseurl = abs;
    if(!neko_renderer_load_css_text(r, abs, css, final_url)) return;
    r->container->extract_font_faces(css, final_url);
    text = css;
    baseurl = final_url;
}

void neko_container::get_viewport(litehtml::position &viewport) const
{
    viewport.x = litehtml::pixel_t(r->scroll_x);
    viewport.y = litehtml::pixel_t(r->scroll_y);
    viewport.width = litehtml::pixel_t(neko_layout_width(r));
    viewport.height = litehtml::pixel_t(neko_layout_height(r));
}

litehtml::element::ptr neko_container::create_element(const char *tag_name, const litehtml::string_map &,
                                                      const std::shared_ptr<litehtml::document> &doc)
{
    if(tag_name && strcmp(tag_name, "iframe") == 0)
        return std::make_shared<neko_iframe_element>(doc);
    return nullptr;
}

void neko_container::get_media_features(litehtml::media_features &media) const
{
    media.type = litehtml::media_type_screen;
    media.width = litehtml::pixel_t(neko_layout_width(r));
    media.height = litehtml::pixel_t(neko_layout_height(r));
    media.device_width = media.width;
    media.device_height = media.height;
    media.color = 8;
    media.color_index = 0;
    media.monochrome = 0;
    media.resolution = (int)(96.0f * (r->device_scale > 0 ? r->device_scale : 1.0f) * (r->zoom > 0 ? r->zoom : 1.0f));
    media.hover = litehtml::media_hover_hover;
    media.any_hover = litehtml::media_hover_hover;
    media.pointer = litehtml::media_pointer_fine;
    media.any_pointer = litehtml::media_pointer_fine;
}

void neko_container::get_language(std::string &language, std::string &culture) const
{
    std::string loc = r->locale.empty() ? "zh-CN" : r->locale;
    size_t dash = loc.find('-');
    if(dash == std::string::npos) dash = loc.find('_');
    if(dash == std::string::npos) { language = loc; culture = ""; }
    else { language = loc.substr(0, dash); culture = loc.substr(dash + 1); }
}

void neko_container::split_text(const char *text, const std::function<void(const char *)> &on_word,
                                const std::function<void(const char *)> &on_space)
{
    if(!text || !*text) return;
    size_t len = strlen(text);
    std::vector<char> brks(len + 1, LINEBREAK_NOBREAK);
    set_linebreaks_utf8((const utf8_t *)text, len, r->locale.c_str(), brks.data());
    std::string word;
    size_t i = 0;
    while(i < len)
    {
        unsigned char c = (unsigned char)text[i];
        size_t clen = 1;
        if(c >= 0xF0) clen = 4;
        else if(c >= 0xE0) clen = 3;
        else if(c >= 0xC0) clen = 2;
        if(i + clen > len) clen = 1;
        bool is_space = (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == 0x0B);
        if(is_space)
        {
            if(!word.empty()) { on_word(word.c_str()); word.clear(); }
            std::string sp(text + i, clen);
            on_space(sp.c_str());
            i += clen;
            continue;
        }
        word.append(text + i, clen);
        size_t last = i + clen - 1;
        bool can_break = last < len && (brks[last] == LINEBREAK_ALLOWBREAK || brks[last] == LINEBREAK_MUSTBREAK);
        if(can_break)
        {
            on_word(word.c_str());
            word.clear();
        }
        i += clen;
    }
    if(!word.empty()) on_word(word.c_str());
}

/* ------------------------------------------------------------------ */
/* Inline SVG                                                          */
/* ------------------------------------------------------------------ */

litehtml::uint_ptr neko_container::svg_load(const char *svg_code)
{
    if(!svg_code || !*svg_code) return 0;
    neko_svg *svg = neko_svg_load(svg_code, strlen(svg_code), 0, 0);
    if(!svg) return 0;
    r->svgs.push_back(svg);
    return (litehtml::uint_ptr)(uintptr_t)svg;
}

litehtml::size neko_container::svg_size(litehtml::uint_ptr svg_id)
{
    litehtml::size sz(0, 0);
    if(!svg_id) return sz;
    float w = 0, h = 0;
    if(neko_svg_size((neko_svg *)(uintptr_t)svg_id, &w, &h) == 0)
    {
        sz.width = litehtml::pixel_t(w);
        sz.height = litehtml::pixel_t(h);
    }
    return sz;
}

void neko_container::svg_draw(litehtml::uint_ptr, litehtml::uint_ptr svg_id, const litehtml::position &pos,
                              const litehtml::web_color &current_color, const litehtml::svg_paint &fill,
                              const litehtml::clipping *clip)
{
    if(!svg_id) return;
    int ci = record_clip(clip);
    int has_fill = 0;
    neko_color fill_color = { 0, 0, 0, 255 };
    if(fill.type == litehtml::svg_paint::paint_color)
    {
        litehtml::web_color c = fill.color;
        if(c.is_current_color) c = current_color;
        fill_color = to_color(c);
        has_fill = 1;
    }
    neko_dl_record_svg(&r->dl, ci, (const void *)(uintptr_t)svg_id, pos.x.value(), pos.y.value(),
                       pos.width.value(), pos.height.value(), to_color(current_color), has_fill, fill_color);
}

/* ------------------------------------------------------------------ */
/* Form integration                                                    */
/* ------------------------------------------------------------------ */

void neko_container::on_focus_change(const litehtml::element::ptr &el, const char *, litehtml::control_type,
                                     const litehtml::control_data &)
{
    (void)el;
    r->needs_paint = true;
}

void neko_container::on_change(const litehtml::element::ptr &el, const char *, const litehtml::control_data &data)
{
    if(el) neko_forms_on_change(r, el.get(), data);
    r->needs_paint = true;
}

void neko_container::on_submit(const litehtml::form_data &data)
{
    neko_forms_on_submit(r, data);
}

bool neko_container::show_select_popup(const litehtml::element::ptr &, const char *, const litehtml::select_control_data &)
{
    /* P1: the shell draws no popup overlay; select controls are changed with
     * keyboard/mouse activation cyclically (see renderer.cpp key handling). */
    return false;
}

void neko_container::on_selection_start() {}
void neko_container::on_selection_change() {}
void neko_container::on_selection_end() {}

/* ------------------------------------------------------------------ */
/* @font-face extraction                                               */
/* ------------------------------------------------------------------ */

void neko_container::extract_font_faces(std::string &css, const std::string &baseurl_in)
{
    size_t pos = 0;
    std::string baseurl = baseurl_in.empty() ? r->base_url : baseurl_in;
    std::string cleaned;
    bool stripped_any = false;
    std::unordered_map<std::string, int> family_range_count;
    static const int kMaxRemoteFontsPerDoc = 6;
    static const int kMaxRangeSubsetsPerFamily = 2;

    for(int guard = 0; guard < 512; guard++)
    {
        size_t at = ci_find(css, pos, "@font-face");
        if(at == std::string::npos) break;
        size_t brace = css.find('{', at);
        if(brace == std::string::npos) break;
        // find matching closing brace (nested braces are unusual but handle them)
        int depth = 0;
        size_t end = std::string::npos;
        bool in_str = false;
        char quote = 0;
        for(size_t i = brace; i < css.size(); i++)
        {
            char ch = css[i];
            if(in_str)
            {
                if(ch == '\\') { i++; continue; }
                if(ch == quote) in_str = false;
                continue;
            }
            if(ch == '"' || ch == '\'') { in_str = true; quote = ch; continue; }
            if(ch == '{') depth++;
            else if(ch == '}')
            {
                depth--;
                if(depth == 0) { end = i; break; }
            }
        }
        if(end == std::string::npos) break;
        if(!stripped_any)
        {
            cleaned.reserve(css.size());
            stripped_any = true;
        }
        if(at > pos) cleaned.append(css, pos, at - pos);
        std::string block = css.substr(brace + 1, end - brace - 1);

        // parse descriptors
        std::string family, src, weight_s, style_s, unicode_range;
        bool in_paren = false; char q = 0; size_t start = 0;
        for(size_t i = 0; i <= block.size(); i++)
        {
            char ch = i < block.size() ? block[i] : ';';
            if(q) { if(ch == q && (i == 0 || block[i - 1] != '\\')) q = 0; continue; }
            if(ch == '"' || ch == '\'') { q = ch; continue; }
            if(ch == '(') in_paren = true;
            else if(ch == ')') in_paren = false;
            if(ch == ';' && !in_paren)
            {
                std::string decl = block.substr(start, i - start);
                start = i + 1;
                size_t colon = decl.find(':');
                if(colon == std::string::npos) continue;
                std::string name = lower_copy(trim_copy(decl.substr(0, colon)));
                std::string val = trim_copy(decl.substr(colon + 1));
                if(name == "font-family") family = val;
                else if(name == "src") src = val;
                else if(name == "font-weight") weight_s = val;
                else if(name == "font-style") style_s = val;
                else if(name == "unicode-range") unicode_range = val;
            }
        }
        // strip quotes from family (first entry only)
        family = trim_copy(family);
        size_t comma = family.find(',');
        if(comma != std::string::npos) family = trim_copy(family.substr(0, comma));
        if(family.size() >= 2 && (family.front() == '"' || family.front() == '\'') && family.back() == family.front())
            family = family.substr(1, family.size() - 2);

        if(!family.empty() && !src.empty())
        {
            int weight = 400;
            if(!weight_s.empty()) parse_font_weight(weight_s, weight);
            int italic = (lower_copy(style_s).find("italic") != std::string::npos ||
                          lower_copy(style_s).find("oblique") != std::string::npos) ? 1 : 0;
            // collect url() candidates, preferring supported formats (woff2/ttf/otf)
            // and skipping unsupported formats (eot/woff1/svg) to avoid wasted fetches.
            struct font_cand { std::string url; int prio; };
            std::vector<font_cand> cands;
            size_t sp = 0;
            while(true)
            {
                size_t u = ci_find(src, sp, "url(");
                if(u == std::string::npos) break;
                size_t close = src.find(')', u + 4);
                if(close == std::string::npos) break;
                std::string inside = trim_copy(src.substr(u + 4, close - u - 4));
                if(inside.size() >= 2 && (inside.front() == '"' || inside.front() == '\'') && inside.back() == inside.front())
                    inside = inside.substr(1, inside.size() - 2);
                // strip #fragment
                size_t hash = inside.find('#');
                if(hash != std::string::npos) inside = inside.substr(0, hash);

                // Inspect optional format(...) immediately following url(...) before ','
                size_t next_comma = src.find(',', close + 1);
                std::string tail = lower_copy(src.substr(close + 1,
                    next_comma == std::string::npos ? std::string::npos : next_comma - (close + 1)));
                std::string lurl = lower_copy(inside);
                size_t qpos = lurl.find('?');
                std::string path_only = (qpos == std::string::npos) ? lurl : lurl.substr(0, qpos);

                int prio = 2; // unknown / extensionless fallback
                bool skip = false;
                if(tail.find("embedded-opentype") != std::string::npos ||
                   tail.find("format(\"svg") != std::string::npos ||
                   tail.find("format('svg") != std::string::npos ||
                   tail.find("format(svg") != std::string::npos)
                {
                    skip = true;
                }
                else if(tail.find("woff2") != std::string::npos)
                {
                    prio = 0;
                }
                else if(tail.find("truetype") != std::string::npos ||
                        tail.find("opentype") != std::string::npos)
                {
                    prio = 1;
                }
                else if(tail.find("woff") != std::string::npos)
                {
                    // WOFF1 is unsupported by stb_truetype
                    skip = true;
                }
                else if(lurl.compare(0, 5, "data:") == 0)
                {
                    if(lurl.find("woff2") != std::string::npos) prio = 0;
                    else if(lurl.find("ttf") != std::string::npos || lurl.find("otf") != std::string::npos ||
                            lurl.find("truetype") != std::string::npos || lurl.find("opentype") != std::string::npos)
                        prio = 1;
                    else if(lurl.find("font-woff") != std::string::npos || lurl.find("font/woff") != std::string::npos)
                        skip = true;
                }
                else
                {
                    auto ends_with = [&](const char *ext) {
                        size_t el = strlen(ext);
                        return path_only.size() >= el &&
                               path_only.compare(path_only.size() - el, el, ext) == 0;
                    };
                    if(ends_with(".woff2")) prio = 0;
                    else if(ends_with(".ttf") || ends_with(".otf") || ends_with(".ttc")) prio = 1;
                    else if(ends_with(".eot") || ends_with(".woff") || ends_with(".svg")) skip = true;
                }
                if(!inside.empty() && !skip) cands.push_back({ inside, prio });
                sp = close + 1;
            }
            std::stable_sort(cands.begin(), cands.end(),
                             [](const font_cand &a, const font_cand &b) { return a.prio < b.prio; });
            std::string fam_key = lower_copy(family);
            bool has_range = !unicode_range.empty();
            for(const auto &cand : cands)
            {
                const std::string &raw_url = cand.url;
                std::string data;
                bool ok = false;
                if(raw_url.compare(0, 5, "data:") == 0)
                {
                    ok = decode_data_uri(raw_url, data);
                }
                else
                {
                    /* Cap remote @font-face downloads so multi-subset CJK webfont
                     * packs (e.g. 100+ HarmonyOS unicode-range subsets on Bilibili)
                     * do not stall initial layout before first paint. */
                    if(r->remote_font_fetches >= kMaxRemoteFontsPerDoc) break;
                    if(has_range && family_range_count[fam_key] >= kMaxRangeSubsetsPerFamily) break;
                    r->remote_font_fetches++;
                    if(has_range) family_range_count[fam_key]++;
                    std::string abs = neko::resolve_url(baseurl, raw_url);
                    std::string final_url, mime;
                    ok = neko_renderer_load_binary(r, NEKO_RES_FONT, abs, data, final_url, mime);
                }
                if(ok && !data.empty())
                {
                    if(neko_fonts_add_face(r->fonts, family.c_str(), weight, italic,
                                           (const uint8_t *)data.data(), data.size(),
                                           unicode_range.empty() ? nullptr : unicode_range.c_str()) == 0)
                        break;
                }
            }
        }
        pos = end + 1;
    }
    if(stripped_any)
    {
        if(pos < css.size()) cleaned.append(css, pos, css.size() - pos);
        css.swap(cleaned);
    }
}

void neko_container::filter_stylesheet(std::string &css, const std::string &baseurl)
{
    extract_font_faces(css, baseurl);
    /* @media (prefers-color-scheme: ...) is not understood by litehtml 0.10;
     * a minimal preprocessing pass unwraps the matching scheme block and drops
     * the other one. Nested at-rules inside these blocks are kept verbatim. */
    const std::string want = r->prefers_color_scheme == "dark" ? "dark" : "light";
    const std::string other = want == "dark" ? "light" : "dark";
    for(int guard = 0; guard < 64; guard++)
    {
        size_t at = ci_find(css, 0, "@media");
        size_t found = std::string::npos;
        while(at != std::string::npos)
        {
            size_t brace = css.find('{', at);
            if(brace == std::string::npos) break;
            std::string prelude = lower_copy(css.substr(at, brace - at));
            if(prelude.find("prefers-color-scheme") != std::string::npos)
            {
                if(prelude.find(other) != std::string::npos) { found = at; break; }
            }
            at = ci_find(css, at + 6, "@media");
        }
        if(found == std::string::npos) break;
        size_t brace = css.find('{', found);
        int depth = 0;
        size_t end = std::string::npos;
        bool in_str = false; char q = 0;
        for(size_t i = brace; i < css.size(); i++)
        {
            char ch = css[i];
            if(in_str) { if(ch == '\\') { i++; continue; } if(ch == q) in_str = false; continue; }
            if(ch == '"' || ch == '\'') { in_str = true; q = ch; continue; }
            if(ch == '{') depth++;
            else if(ch == '}') { depth--; if(depth == 0) { end = i; break; } }
        }
        if(end == std::string::npos) break;
        css.erase(found, end - found + 1);
    }
}

/* ------------------------------------------------------------------ */
/* iframe placeholder element                                          */
/* ------------------------------------------------------------------ */

void neko_iframe_element::parse_attributes()
{
    litehtml::html_tag::parse_attributes();
    const char *w = get_attr("width");
    if(w) map_to_dimension_property(litehtml::_width_, w);
    const char *h = get_attr("height");
    if(h) map_to_dimension_property(litehtml::_height_, h);
}

void neko_iframe_element::get_content_size(litehtml::size &sz, litehtml::pixel_t)
{
    int w = 300, h = 150;
    const char *ws = get_attr("width");
    const char *hs = get_attr("height");
    if(ws) { int v = atoi(ws); if(v > 0) w = v; }
    if(hs) { int v = atoi(hs); if(v > 0) h = v; }
    sz.width = litehtml::pixel_t(w);
    sz.height = litehtml::pixel_t(h);
}

/* ------------------------------------------------------------------ */
/* Helper methods / C factories                                        */
/* ------------------------------------------------------------------ */

void neko_container::reset_frame_state()
{
    frame_depth = 0;
}

neko_container *neko_container_create(neko_renderer *r)
{
    return new neko_container(r);
}

void neko_container_destroy(neko_container *c)
{
    delete c;
}
