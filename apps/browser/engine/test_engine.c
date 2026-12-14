/* Host-side smoke tests for the Neko Browse v2 engine.
 * Not part of the app build; compile with a host C compiler:
 *   gcc -std=gnu11 -O1 -g -Wall -Wextra -Iapps/browser -Iapps/browser/third_party/stb \
 *       apps/browser/engine/test_engine.c apps/browser/engine/*.c -o test_engine
 * (exclude test_engine.c itself from the engine glob if your shell expands it).
 */
#include "../browser_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint32_t pixel(const uint32_t* buf, int stride, int x, int y) { return buf[(size_t)y * (size_t)stride + x] & 0xFFFFFFu; }

static void make_bmp_2x2(unsigned char* b) {
    memset(b, 0, 70);
    b[0] = 'B'; b[1] = 'M';
    b[2] = 70; b[6] = 0; b[10] = 54;
    b[14] = 40;
    b[18] = 2; b[22] = 2;
    b[26] = 1; b[28] = 24;
    b[34] = 16;
    /* rows bottom-up, BGR = 0,0,255 (red), padded to 8 bytes per row */
    for (int r = 0; r < 2; ++r) {
        unsigned char* row = b + 54 + r * 8;
        row[0] = 0; row[1] = 0; row[2] = 255;
        row[3] = 0; row[4] = 0; row[5] = 255;
    }
}

static void test_basic(void) {
    const char* html =
        "<!doctype html><html><head><title>Hello &amp; 世界</title>"
        "<style>"
        "body{margin:0;font-size:16px;font-family:sans-serif}"
        ".nav{display:flex;height:40px;background:#102030}"
        ".nav a{color:#ffffff;line-height:40px;padding:0 10px;text-decoration:none}"
        "#red{background:#ff0000;width:50%;height:20px}"
        "#green{background:#00ff00;width:50%;height:20px}"
        "table{border-collapse:collapse;margin:0}"
        "td{padding:0;width:200px;height:24px}"
        ".fixed{position:fixed;top:0;left:0;width:10px;height:10px;background:#0000ff}"
        "</style>"
        "<link rel='stylesheet' href='/css/site.css'>"
        "</head><body>"
        "<div class='fixed' style='z-index:9'></div>"
        "<div class=nav><a href='/one'>One</a><a href='http://example.com/two'>Two</a></div>"
        "<div id=box style='background-color:#00ff00;width:100px;height:30px'>Box</div>"
        "<p id=para>Hello <b>world</b> 中文测试 mixed English words wrapping across lines with a long sentence.</p>"
        "<form id=f action='/search' method=get>"
        "<input id=q name=q value='a b'>"
        "<input id=cb type=checkbox name=ok checked>"
        "<select id=sel name=s><option value=1>One</option><option value=2 selected>Two</option></select>"
        "<textarea id=ta name=t>line1\nline2</textarea>"
        "<input id=go type=submit name=go value=Go>"
        "</form>"
        "<table><tr><td style='background:#0000ff'>A</td><td style='background:#ffff00'>B</td></tr>"
        "<tr><td style='background:#ff00ff'>C</td><td style='background:#00ffff'>D</td></tr></table>"
        "<img id=imgsrc src='pic.png' width=40 height=30 style='display:block'>"
        "<img id=imgalt src='missing.png' alt='ALT TEXT'>"
        "<div style='height:900px'></div>"
        "</body></html>";
    bengine_doc_t* doc = bengine_parse(html, strlen(html), "http://example.com/dir/page.html");
    CHECK(doc != NULL);
    CHECK(strcmp(bengine_title(doc), "Hello & 世界") == 0);
    CHECK(strcmp(bengine_base_url(doc), "http://example.com/dir/page.html") == 0);

    b_url_t urls[16];
    int n = bengine_collect_stylesheets(doc, urls, 16);
    CHECK(n == 1);
    if (n == 1) CHECK(strcmp(urls[0].url, "http://example.com/css/site.css") == 0);
    CHECK(bengine_add_stylesheet(doc, ".added{background:#123456}", "http://example.com/css/site.css") == 0);

    n = bengine_collect_images(doc, urls, 16);
    int saw_pic = 0, saw_alt = 0;
    for (int i = 0; i < n; ++i) {
        if (strcmp(urls[i].url, "http://example.com/dir/pic.png") == 0) saw_pic = 1;
        if (strcmp(urls[i].url, "http://example.com/dir/missing.png") == 0) saw_alt = 1;
    }
    CHECK(saw_pic && saw_alt);
    unsigned char bmp[70];
    make_bmp_2x2(bmp);
    CHECK(bengine_set_image(doc, "http://example.com/dir/pic.png", bmp, sizeof(bmp)) == 1);
    /* data URI (1x1 red PNG) */
    const char* png1x1 = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAFgwJ/lK3fWQAAAABJRU5ErkJggg==";
    CHECK(bengine_set_image(doc, png1x1, NULL, 0) == 1);

    bnode_t* root = bengine_document_node(doc);
    CHECK(root != NULL);
    bnode_t* form = bengine_get_element_by_id(root, "f");
    bnode_t* q = bengine_get_element_by_id(root, "q");
    bnode_t* cb = bengine_get_element_by_id(root, "cb");
    bnode_t* sel = bengine_get_element_by_id(root, "sel");
    bnode_t* ta = bengine_get_element_by_id(root, "ta");
    bnode_t* go = bengine_get_element_by_id(root, "go");
    CHECK(form && q && cb && sel && ta && go);
    CHECK(q && strcmp(bengine_get_value(q), "a b") == 0);
    CHECK(cb && bengine_get_checked(cb) == 1);
    CHECK(sel && strcmp(bengine_get_value(sel), "2") == 0);
    CHECK(ta && strcmp(bengine_get_value(ta), "line1\nline2") == 0);
    CHECK(bengine_query_selector(root, ".nav a") != NULL);
    bnode_t* links[8];
    CHECK(bengine_query_selector_all(root, "a", links, 8) == 2);
    CHECK(bengine_query_selector(root, "#box") != NULL);

    int h = bengine_layout(doc, 800, 600);
    CHECK(h > 600);
    CHECK(bengine_content_height(doc) == h);

    uint32_t* fb = (uint32_t*)calloc((size_t)800 * 600, sizeof(uint32_t));
    bengine_render(doc, fb, 800, 800, 600, 0);
    /* nav bar at top with #102030 */
    CHECK(pixel(fb, 800, 20, 5) == 0x102030u);
    CHECK(pixel(fb, 800, 400, 5) == 0x102030u);
    /* fixed blue 10x10 at top-left overrides nav */
    CHECK(pixel(fb, 800, 3, 3) == 0x0000ffu);
    /* box green 100x30 below nav: box y=40..70 */
    CHECK(pixel(fb, 800, 50, 55) == 0x00ff00u);
    /* flex-like row with two 50% divs appended? Test a separate doc below. */
    /* table cells: find blue cell by scanning y in [0,600) */
    int found_blue = 0, found_yellow = 0, found_magenta = 0, found_cyan = 0, found_red = 0;
    for (int y = 0; y < 600; ++y) {
        for (int x = 0; x < 800; ++x) {
            uint32_t p = pixel(fb, 800, x, y);
            if (p == 0x0000ffu && x > 20) found_blue = 1;
            if (p == 0xffff00u) found_yellow = 1;
            if (p == 0xff00ffu) found_magenta = 1;
            if (p == 0x00ffffu) found_cyan = 1;
            if (p == 0xff0000u) found_red = 1;
        }
    }
    CHECK(found_blue && found_yellow && found_magenta && found_cyan);
    /* image BMP red 40x30 somewhere; fixed blue also blue. red 0xff0000 from image */
    CHECK(found_red);
    /* text present: look for non-background dark pixel inside p region (below y=70) */
    int dark = 0;
    for (int y = 75; y < 200 && !dark; ++y)
        for (int x = 0; x < 780; ++x) {
            uint32_t p = pixel(fb, 800, x, y);
            if (p == 0x000000u || (p & 0xff000000u) == 0 && p < 0x404040u) { dark = 1; break; }
        }
    CHECK(dark);

    /* fixed box stays with scroll */
    bengine_render(doc, fb, 800, 800, 600, 200);
    CHECK(pixel(fb, 800, 3, 3) == 0x0000ffu);
    CHECK(pixel(fb, 800, 20, 5) != 0x102030u); /* nav bar scrolled away */

    /* hit test: scan for link, checkbox, submit button */
    bhit_result_t hit;
    int link_found = 0, cb_found = 0, go_found = 0;
    for (int y = 0; y < 400; ++y) {
        for (int x = 0; x < 800; ++x) {
            if (!bengine_hit_test(doc, x, y, 0, &hit)) continue;
            if (hit.link && strstr(hit.href, "/one")) link_found = 1;
            if (hit.control == cb) cb_found = 1;
            if (hit.control == go) go_found = 1;
        }
    }
    CHECK(link_found && cb_found && go_found);

    /* mouse click on link */
    {
        int clicked = 0;
        for (int y = 0; y < 200 && !clicked; ++y) {
            for (int x = 0; x < 800; ++x) {
                if (bengine_hit_test(doc, x, y, 0, &hit) && hit.link && strstr(hit.href, "/one")) {
                    bhit_result_t out;
                    int flags = bengine_mouse_down(doc, x, y, 0, &out);
                    CHECK(flags & BENGINE_MOUSE_LINK);
                    CHECK(out.link && strstr(out.href, "/one"));
                    clicked = 1;
                    break;
                }
            }
        }
        CHECK(clicked);
    }
    /* mouse toggle checkbox */
    {
        for (int y = 0; y < 500 && !cb_found; ++y) { for (int x = 0; x < 800; ++x) { (void)x; } }
        for (int y = 0; y < 500; ++y) {
            int done = 0;
            for (int x = 0; x < 800; ++x) {
                if (bengine_hit_test(doc, x, y, 0, &hit) && hit.control == cb) {
                    bhit_result_t out;
                    int flags = bengine_mouse_down(doc, x, y, 0, &out);
                    CHECK(flags & BENGINE_MOUSE_CHANGED);
                    CHECK(out.changed == 1);
                    CHECK(bengine_get_checked(cb) == 0);
                    done = 1;
                    break;
                }
            }
            if (done) { cb_found = 2; break; }
        }
        CHECK(cb_found == 2);
    }
    /* mouse click submit button -> submit flag + form submit */
    {
        int done = 0;
        for (int y = 0; y < 600 && !done; ++y) {
            for (int x = 0; x < 800; ++x) {
                if (bengine_hit_test(doc, x, y, 0, &hit) && hit.control == go) {
                    bhit_result_t out;
                    int flags = bengine_mouse_down(doc, x, y, 0, &out);
                    CHECK(flags & BENGINE_MOUSE_SUBMIT);
                    CHECK(out.submit == 1 && out.form == form);
                    done = 1;
                    break;
                }
            }
        }
        CHECK(done);
    }
    /* form submission (GET) */
    bengine_submit_t sub;
    CHECK(bengine_set_value(q, "hello world") == 1);
    CHECK(bengine_form_submit(doc, form, go, &sub) == 0);
    CHECK(strcmp(sub.method, "GET") == 0);
    CHECK(strcmp(sub.action, "http://example.com/search") == 0);
    CHECK(strncmp(sub.url, "http://example.com/search?", 26) == 0);
    CHECK(sub.data && strstr(sub.data, "q=hello+world") != NULL);
    CHECK(sub.data && strstr(sub.data, "s=2") != NULL);
    CHECK(sub.data && strstr(sub.data, "t=line1%0D%0Aline2") != NULL);
    CHECK(sub.data && strstr(sub.data, "go=Go") != NULL);
    /* checkbox was unchecked so it should not be submitted */
    CHECK(sub.data && strstr(sub.data, "ok=on") == NULL);
    if (sub.data) printf("GET url: %s\n", sub.url);
    bengine_submit_free(&sub);
    /* default submitter */
    CHECK(bengine_default_submitter(doc, form) == go);
    CHECK(bengine_owner_form(q) == form);
    /* POST */
    bengine_set_attr(form, "method", "post");
    CHECK(bengine_form_submit(doc, form, NULL, &sub) == 0);
    CHECK(strcmp(sub.method, "POST") == 0);
    CHECK(strcmp(sub.url, "http://example.com/search") == 0);
    CHECK(strstr(sub.data, "go=Go") == NULL);
    bengine_submit_free(&sub);
    bengine_set_attr(form, "method", "get");
    /* keyboard editing */
    CHECK(bengine_focus_node(doc, q) == 1);
    CHECK(bengine_focused_node(doc) == q);
    CHECK(bengine_key_input(doc, BENGINE_KEY_END, NULL, 0, 0) & BENGINE_INPUT_HANDLED);
    CHECK(bengine_key_input(doc, BENGINE_KEY_CHAR, "!", 0, 0) & BENGINE_INPUT_CHANGED);
    CHECK(strcmp(bengine_get_value(q), "hello world!") == 0);
    CHECK(bengine_key_input(doc, BENGINE_KEY_BACKSPACE, NULL, 0, 0) & BENGINE_INPUT_CHANGED);
    CHECK(strcmp(bengine_get_value(q), "hello world") == 0);
    CHECK(bengine_key_input(doc, BENGINE_KEY_HOME, NULL, 0, 0));
    CHECK(bengine_key_input(doc, BENGINE_KEY_CHAR, "X", 0, 0));
    CHECK(strcmp(bengine_get_value(q), "Xhello world") == 0);
    {
        int flags = bengine_key_input(doc, BENGINE_KEY_ENTER, NULL, 0, 0);
        CHECK(flags & BENGINE_INPUT_SUBMIT);
        CHECK(bengine_pending_submitter(doc) == go);
    }
    /* DOM mutation */
    {
        bnode_t* box = bengine_get_element_by_id(root, "box");
        CHECK(box != NULL);
        char* txt = bengine_get_text_content(box);
        CHECK(txt && strcmp(txt, "Box") == 0);
        bengine_free_string(txt);
        char* ih = bengine_get_inner_html(box);
        CHECK(ih && strcmp(ih, "Box") == 0);
        bengine_free_string(ih);
        bengine_set_inner_html(box, "<span id='inner'>Hi <b>there</b></span>");
        CHECK(bengine_get_element_by_id(root, "inner") != NULL);
        bengine_remove_node(bengine_get_element_by_id(root, "inner"));
        CHECK(bengine_get_element_by_id(root, "inner") == NULL);
        bengine_set_text_content(box, "plain");
        txt = bengine_get_text_content(box);
        CHECK(txt && strcmp(txt, "plain") == 0);
        bengine_free_string(txt);
        bnode_t* n = bengine_create_element(doc, "div");
        bengine_set_attr(n, "id", "made");
        bengine_set_style_property(n, "background-color", "#abcdef");
        bengine_append_child(box, n);
        CHECK(bengine_get_element_by_id(root, "made") == n);
        char* v = bengine_get_style_property(n, "background-color");
        CHECK(v && strcmp(v, "#abcdef") == 0);
        bengine_free_string(v);
        bengine_add_class(n, "a b");
        CHECK(bengine_has_class(n, "b"));
        bengine_remove_class(n, "a");
        CHECK(!bengine_has_class(n, "a") && bengine_has_class(n, "b"));
        CHECK(bengine_layout(doc, 800, 600) > 0);
    }
    free(fb);
    bengine_free(doc);
}

static void test_flex_table_bg(void) {
    const char* html =
        "<!doctype html><html><head><style>"
        "body{margin:0}"
        ".row{display:flex;height:50px;gap:10px;background:#000000}"
        ".a{flex:1;background:#ff0000}"
        ".b{flex:2;background:#00ff00}"
        ".col{display:flex;flex-direction:column;width:100px;height:100px;background:#0000ff}"
        ".col div{height:20px;background:#ffff00}"
        "table{border-collapse:collapse;margin:0}"
        "td{padding:0;height:20px}"
        ".t1{width:100px;background:#ff00ff}"
        ".t2{width:100px;background:#00ffff}"
        "</style></head><body>"
        "<div class=row><div class=a></div><div class=b></div></div>"
        "<div class=col><div></div><div></div></div>"
        "<table><tr><td class=t1>A</td><td class=t2>B</td></tr>"
        "<tr><td class=t1 style='background:#ff00ff'>C</td><td class=t2 style='background:#00ffff'>D</td></tr></table>"
        "<div style='display:flex;justify-content:center;height:30px;background:#111111'><div style='width:100px;background:#222222'></div></div>"
        "</body></html>";
    bengine_doc_t* doc = bengine_parse(html, strlen(html), "http://x/");
    int h = bengine_layout(doc, 400, 300);
    CHECK(h >= 100);
    uint32_t* fb = (uint32_t*)calloc((size_t)400 * 300, sizeof(uint32_t));
    bengine_render(doc, fb, 400, 400, 300, 0);
    /* row: content width 400, gap 10, free = 390, flex 1:2 -> a=130, b=260 */
    CHECK(pixel(fb, 400, 10, 10) == 0xff0000u);
    CHECK(pixel(fb, 400, 129, 10) == 0xff0000u);
    CHECK(pixel(fb, 400, 131, 10) == 0x000000u);
    CHECK(pixel(fb, 400, 140, 10) == 0x00ff00u);
    CHECK(pixel(fb, 400, 398, 10) == 0x00ff00u);
    CHECK(pixel(fb, 400, 399, 10) == 0x00ff00u);
    /* column: y=50..150, width 100, blue bg, two yellow 20px items, blue below */
    CHECK(pixel(fb, 400, 5, 55) == 0xffff00u);
    CHECK(pixel(fb, 400, 5, 75) == 0xffff00u);
    CHECK(pixel(fb, 400, 5, 130) == 0x0000ffu);
    /* table at y=150: cell heights 20; columns 100 each */
    int ytab = 150;
    CHECK(pixel(fb, 400, 50, ytab + 5) == 0xff00ffu);
    CHECK(pixel(fb, 400, 150, ytab + 5) == 0x00ffffu);
    CHECK(pixel(fb, 400, 50, ytab + 25) == 0xff00ffu);
    /* centered flex row: y=190..220, width 100 centered at x=150..250 with color #222222 */
    CHECK(pixel(fb, 400, 10, 200) == 0x111111u);
    CHECK(pixel(fb, 400, 200, 200) == 0x222222u);
    CHECK(pixel(fb, 400, 300, 200) == 0x111111u);
    free(fb);
    bengine_free(doc);
}

static void test_forms_extra(void) {
    const char* html =
        "<!doctype html><html><body style='margin:0'>"
        "<form id=f action='https://example.org/post' method=post>"
        "<input id=t name=t value=''><input id=r1 type=radio name=r value=1 checked>"
        "<input id=r2 type=radio name=r value=2>"
        "<button id=b name=b value=yes>Send</button>"
        "<input id=h type=hidden name=h value=hidden>"
        "<input id=d name=d value=no disabled>"
        "</form></body></html>";
    bengine_doc_t* doc = bengine_parse(html, strlen(html), "https://example.org/page");
    bengine_layout(doc, 500, 300);
    bnode_t* root = bengine_document_node(doc);
    bnode_t* form = bengine_get_element_by_id(root, "f");
    bnode_t* t = bengine_get_element_by_id(root, "t");
    bnode_t* r1 = bengine_get_element_by_id(root, "r1");
    bnode_t* r2 = bengine_get_element_by_id(root, "r2");
    bnode_t* b = bengine_get_element_by_id(root, "b");
    CHECK(b && bengine_default_submitter(doc, form) == b);
    CHECK(bengine_focus_node(doc, t));
    CHECK(bengine_key_input(doc, BENGINE_KEY_CHAR, "abc", 0, 0));
    bengine_set_checked(r2, 1);
    CHECK(bengine_get_checked(r2) == 1 && bengine_get_checked(r1) == 0);
    bengine_submit_t sub;
    CHECK(bengine_form_submit(doc, form, b, &sub) == 0);
    CHECK(strcmp(sub.method, "POST") == 0);
    CHECK(strcmp(sub.url, "https://example.org/post") == 0);
    printf("POST body: %s\n", sub.data ? sub.data : "(null)");
    CHECK(strstr(sub.data, "t=abc") != NULL);
    CHECK(strstr(sub.data, "r=2") != NULL);
    CHECK(strstr(sub.data, "b=yes") != NULL);
    CHECK(strstr(sub.data, "h=hidden") != NULL);
    CHECK(strstr(sub.data, "d=no") == NULL);
    bengine_submit_free(&sub);
    bengine_free(doc);
}

int main(void) {
    test_basic();
    test_flex_table_bg();
    test_forms_extra();
    if (failures) { printf("%d FAILURES\n", failures); return 1; }
    printf("PASS: engine smoke tests\n");
    return 0;
}
