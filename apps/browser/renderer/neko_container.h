/* litehtml::document_container implementation for Neko Browse v3.
 * Every paint callback records a display-list command; all resource access
 * goes through the renderer's callbacks. */
#ifndef NEKO_CONTAINER_H
#define NEKO_CONTAINER_H

#include "renderer_internal.h"

class neko_container : public litehtml::document_container
{
  public:
    neko_renderer *r = nullptr;
    neko_container(neko_renderer *renderer) : r(renderer) {}

    litehtml::uint_ptr create_font(const litehtml::font_description &descr, const litehtml::document *doc,
                                   litehtml::font_metrics *fm) override;
    void delete_font(litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_width(const char *text, litehtml::uint_ptr hFont) override;
    void draw_text(litehtml::uint_ptr hdc, const char *text, const litehtml::draw_text_opt &opt) override;
    void draw_text_shadow(litehtml::uint_ptr hdc, const char *text, const litehtml::text_shadow_paint &shadow,
                          const litehtml::draw_text_opt &opt) override;
    litehtml::pixel_t pt_to_px(float pt) const override;
    litehtml::pixel_t get_default_font_size() const override;
    const char *get_default_font_name() const override;
    void draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker &marker,
                          const litehtml::clipping *clip) override;
    litehtml::uint_ptr load_image(const std::string &src, const std::string &baseurl, bool redraw_on_ready) override;
    void get_image_size(litehtml::uint_ptr image_id, litehtml::size &sz) override;
    void draw_image(litehtml::uint_ptr hdc, const litehtml::background_layer &layer, litehtml::uint_ptr image_id,
                    const litehtml::clipping *clip) override;
    void draw_solid_fill(litehtml::uint_ptr hdc, const litehtml::background_layer &layer,
                         const litehtml::web_color &color, const litehtml::clipping *clip) override;
    void draw_linear_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer,
                              const litehtml::background_layer::linear_gradient &gradient,
                              const litehtml::clipping *clip) override;
    void draw_radial_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer,
                              const litehtml::background_layer::radial_gradient &gradient,
                              const litehtml::clipping *clip) override;
    void draw_conic_gradient(litehtml::uint_ptr hdc, const litehtml::background_layer &layer,
                             const litehtml::background_layer::conic_gradient &gradient,
                             const litehtml::clipping *clip) override;
    void draw_borders(litehtml::uint_ptr hdc, const litehtml::borders &borders, const litehtml::position &draw_pos,
                      bool root, const litehtml::clipping *clip) override;
    void draw_box_shadow(litehtml::uint_ptr hdc, const litehtml::position &box,
                         const litehtml::border_radiuses &radius, const litehtml::shadow_paint &shadow,
                         const litehtml::clipping *clip) override;
    void push_opacity(litehtml::uint_ptr hdc, float opacity) override;
    void pop_opacity(litehtml::uint_ptr hdc) override;
    void push_transform(litehtml::uint_ptr hdc, const litehtml::transform_matrix &matrix) override;
    void pop_transform(litehtml::uint_ptr hdc) override;
    void draw_combobox_marker(litehtml::uint_ptr hdc, const litehtml::position &pos,
                              const litehtml::web_color &color, const litehtml::clipping *clip) override;
    void draw_checkbox_marker(litehtml::uint_ptr hdc, const litehtml::position &pos,
                              const litehtml::web_color &color, const litehtml::clipping *clip) override;

    void set_caption(const char *caption) override;
    void set_base_url(const char *base_url) override;
    void link(const std::shared_ptr<litehtml::document> &doc, const litehtml::element::ptr &el) override;
    void on_anchor_click(const char *url, const litehtml::element::ptr &el) override;
    void on_mouse_event(const litehtml::element::ptr &el, litehtml::mouse_event event) override;
    void set_cursor(const char *cursor) override;
    void transform_text(std::string &text, litehtml::text_transform tt) override;
    void import_css(std::string &text, const std::string &url, std::string &baseurl) override;
    void filter_stylesheet(std::string &css, const std::string &baseurl) override;
    void get_viewport(litehtml::position &viewport) const override;
    litehtml::element::ptr create_element(const char *tag_name, const litehtml::string_map &attributes,
                                          const std::shared_ptr<litehtml::document> &doc) override;
    void get_media_features(litehtml::media_features &media) const override;
    void get_language(std::string &language, std::string &culture) const override;
    void split_text(const char *text, const std::function<void(const char *)> &on_word,
                    const std::function<void(const char *)> &on_space) override;

    litehtml::uint_ptr svg_load(const char *svg_code) override;
    litehtml::size svg_size(litehtml::uint_ptr svg_id) override;
    void svg_draw(litehtml::uint_ptr hdc, litehtml::uint_ptr svg_id, const litehtml::position &pos,
                  const litehtml::web_color &current_color, const litehtml::svg_paint &fill,
                  const litehtml::clipping *clip) override;

    void on_focus_change(const litehtml::element::ptr &el, const char *element_id, litehtml::control_type type,
                         const litehtml::control_data &data) override;
    void on_change(const litehtml::element::ptr &el, const char *element_id, const litehtml::control_data &data) override;
    void on_submit(const litehtml::form_data &data) override;
    bool show_select_popup(const litehtml::element::ptr &el, const char *element_id,
                           const litehtml::select_control_data &data) override;
    void on_selection_start() override;
    void on_selection_change() override;
    void on_selection_end() override;

    /* Helpers used by the builder. */
    void reset_frame_state();
    int record_clip(const litehtml::clipping *clip);
    void extract_font_faces(std::string &css, const std::string &baseurl);

  private:
    int frame_depth = 0;
};

/* Custom replaced element: <iframe> placeholder (P0: empty box sized by
 * width/height attributes or CSS, default 300x150). */
class neko_iframe_element : public litehtml::html_tag
{
  public:
    explicit neko_iframe_element(const litehtml::document::ptr &doc) : litehtml::html_tag(doc)
    {
        m_css->set_display(litehtml::display_inline_block);
    }
    bool is_replaced() const override { return true; }
    void parse_attributes() override;
    void get_content_size(litehtml::size &sz, litehtml::pixel_t max_width) override;
    std::string dump_get_name() override { return "iframe"; }
};

neko_container *neko_container_create(neko_renderer *r);
void neko_container_destroy(neko_container *c);

#endif
