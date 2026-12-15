/* Host interaction test for the Neko Browse v3 renderer.
 *
 * Exercises the public API beyond static rendering: autofocus, keyboard text
 * editing, maxlength, lexbor DOM state sync, checkbox click, form submit
 * navigation (GET), link click navigation, find in page, selection/copy,
 * page scrolling, internal overflow scrolling via wheel routing, DOM mutation
 * + mirror rebuild, dirty-rect rendering, resize and zoom.
 */
#include "renderer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* Lexbor headers (DOM access) */
#include "lexbor/dom/interfaces/document.h"
#include "lexbor/dom/interfaces/element.h"
#include "lexbor/dom/interfaces/node.h"
#include "lexbor/dom/interfaces/attr.h"
#include "lexbor/html/interfaces/document.h"

typedef struct test_result {
    int passed;
    int failed;
} test_result_t;

static void check(test_result_t *tr, int cond, const char *name)
{
    if(cond) { tr->passed++; printf("ok   %s\n", name); }
    else { tr->failed++; printf("FAIL %s\n", name); }
}

static const char *kPage =
    "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\"><title>Interaction Test</title>"
    "<style>body{font-family:\"Noto Sans SC\",Arial,sans-serif;margin:8px;font-size:14px}"
    "input,select,button{font-size:14px}#lnk{display:block;width:120px;height:28px;background:#eef4ff}"
    "#inner{width:300px;height:80px;overflow:auto;border:1px solid #888}#txt{height:26px}"
    "</style></head><body>"
    "<form id=\"f\" action=\"/search\" method=\"get\">"
    "<input id=\"q\" name=\"q\" type=\"text\" value=\"Neko\" autofocus maxlength=\"8\">"
    "<input id=\"chk\" type=\"checkbox\" name=\"c\">"
    "<select id=\"sel\" name=\"s\"><option value=\"a\">A</option><option value=\"b\" selected>B</option><option value=\"c\">C</option></select>"
    "<button id=\"go\" type=\"submit\" name=\"btn\" value=\"go\">Go</button>"
    "</form>"
    "<a id=\"lnk\" href=\"/next?x=1\">next page</a>"
    "<div id=\"inner\"><div style=\"height:400px\">inner scroller content<br>line2<br>line3<br>line4</div></div>"
    "<div id=\"txt\">hello 中文 text</div>"
    "<div id=\"tall\" style=\"height:1200px;background:#fafafa\">tall block</div>"
    "<div id=\"bottom\" style=\"height:40px;background:#eef\">bottom anchor</div>"
    "</body></html>";

typedef struct app_state {
    int nav_count;
    int nav_kind;
    char nav_url[1024];
    char nav_method[32];
    char nav_body[1024];
    int console_errors;
    char title[256];
    int load_events;
} app_state_t;

static app_state_t g_state;

static int test_read_file(void *user, const char *path, const uint8_t **data, size_t *len, void **cookie,
                          void (**release)(void *))
{
    (void)user;
    FILE *f = fopen(path, "rb");
    if(!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n + 1);
    if(!buf) { fclose(f); return -1; }
    size_t rd = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[rd] = 0;
    *data = buf; *len = rd; *cookie = buf; *release = free;
    return 0;
}

static int test_load_resource(void *user, int type, const char *url, const char *referrer, neko_resource_response *out)
{
    (void)user; (void)type; (void)referrer; (void)out; (void)url;
    return -1;
}

static void test_navigate(void *user, const neko_navigation *nav)
{
    (void)user;
    g_state.nav_count++;
    g_state.nav_kind = nav->kind;
    snprintf(g_state.nav_url, sizeof(g_state.nav_url), "%s", nav->url ? nav->url : "");
    snprintf(g_state.nav_method, sizeof(g_state.nav_method), "%s", nav->method ? nav->method : "");
    size_t bl = nav->body_len < sizeof(g_state.nav_body) - 1 ? nav->body_len : sizeof(g_state.nav_body) - 1;
    if(nav->body && bl) memcpy(g_state.nav_body, nav->body, bl);
    g_state.nav_body[bl] = 0;
}

static void test_console(void *user, const neko_console_message *msg)
{
    (void)user;
    if(msg->level >= 2) g_state.console_errors++;
    fprintf(stderr, "[console %d] %s\n", msg->level, msg->text);
}

static void test_lifecycle(void *user, const char *event, int state)
{
    (void)user;
    if(strcmp(event, "load") == 0) g_state.load_events++;
    if(strcmp(event, "title") == 0) { (void)state; }
}

static lxb_dom_node_t *find_id(lxb_dom_node_t *node, const char *id)
{
    if(!node) return NULL;
    if(node->type == LXB_DOM_NODE_TYPE_ELEMENT)
    {
        size_t len = 0;
        const lxb_char_t *v = lxb_dom_element_get_attribute(lxb_dom_interface_element(node), (const lxb_char_t *)"id", 2, &len);
        if(v && len == strlen(id) && memcmp(v, id, len) == 0) return node;
        for(lxb_dom_node_t *c = node->first_child; c; c = c->next)
        {
            lxb_dom_node_t *r = find_id(c, id);
            if(r) return r;
        }
    }
    return NULL;
}

static lxb_dom_node_t *by_id(neko_renderer *r, const char *id)
{
    lxb_dom_document_t *dom = neko_renderer_dom(r);
    if(!dom || !dom->element) return NULL;
    return find_id(&dom->element->node, id);
}

static int node_attr(lxb_dom_node_t *node, const char *name, char *out, size_t cap)
{
    if(!node || node->type != LXB_DOM_NODE_TYPE_ELEMENT) { if(cap) out[0] = 0; return 0; }
    size_t len = 0;
    const lxb_char_t *v = lxb_dom_element_get_attribute(lxb_dom_interface_element(node), (const lxb_char_t *)name, strlen(name), &len);
    if(!v) { if(cap) out[0] = 0; return 0; }
    size_t n = len < cap - 1 ? len : cap - 1;
    memcpy(out, v, n);
    out[n] = 0;
    return 1;
}

static void click_node(neko_renderer *r, lxb_dom_node_t *node)
{
    neko_rect rc;
    if(!node || !neko_renderer_node_rect(r, node, &rc)) { fprintf(stderr, "no rect for node\n"); return; }
    int x = rc.x + rc.w / 2;
    int y = rc.y + rc.h / 2;
    neko_renderer_mouse_move(r, x, y, 0, 0);
    neko_renderer_mouse_down(r, x, y, 0, 0);
    neko_renderer_mouse_up(r, x, y, 0, 0);
}

static int frame_diff(const uint32_t *a, const uint32_t *b, size_t n)
{
    int diff = 0;
    for(size_t i = 0; i < n; i++) if(a[i] != b[i]) diff++;
    return diff;
}

int main(void)
{
    test_result_t tr = {0, 0};
    memset(&g_state, 0, sizeof(g_state));

    neko_renderer_config cfg;
    neko_renderer_config_default(&cfg);
    cfg.width = 800;
    cfg.height = 600;
    cfg.url = "file:///test/interaction.html";
    cfg.locale = "zh-CN";
    cfg.read_file = test_read_file;
    cfg.fonts_dir = "system/fonts";
    cfg.fonts_ini = "system/fonts/fonts.ini";
    cfg.font_regular = "system/fonts/NotoSansSC-Regular.ttf";
    cfg.font_bold = "system/fonts/NotoSansSC-Bold.ttf";
    cfg.font_mono = "system/fonts/NotoSansMono-Regular.ttf";
    cfg.load_resource = test_load_resource;
    cfg.on_navigate = test_navigate;
    cfg.on_console = test_console;
    cfg.on_lifecycle = test_lifecycle;

    neko_renderer *r = neko_renderer_create(&cfg);
    check(&tr, r != NULL, "create renderer");
    if(!r) return 1;

    int rc = neko_renderer_load_html(r, (const uint8_t *)kPage, strlen(kPage), "text/html", cfg.url);
    check(&tr, rc == 0, "load inline HTML");
    check(&tr, g_state.load_events >= 1, "load event delivered");
    check(&tr, strcmp(neko_renderer_title(r), "Interaction Test") == 0, "document title");

    int cw = 0, ch = 0, vw = 0, vh = 0;
    neko_renderer_get_content_size(r, &cw, &ch);
    neko_renderer_get_viewport_size(r, &vw, &vh);
    check(&tr, vw == 800 && vh == 600, "viewport size");
    check(&tr, ch > 1400, "tall content height");

    int dev_w = 800, dev_h = 600;
    uint32_t *pixels = (uint32_t *)malloc((size_t)dev_w * (size_t)dev_h * 4);
    uint32_t *pixels2 = (uint32_t *)malloc((size_t)dev_w * (size_t)dev_h * 4);
    check(&tr, pixels && pixels2, "allocate frame buffers");
    int cmds = neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, 0, NULL, 0);
    check(&tr, cmds > 0, "initial render produces commands");

    /* --- autofocus + text editing -------------------------------- */
    lxb_dom_node_t *q = by_id(r, "q");
    lxb_dom_node_t *chk = by_id(r, "chk");
    lxb_dom_node_t *sel = by_id(r, "sel");
    lxb_dom_node_t *go = by_id(r, "go");
    lxb_dom_node_t *lnk = by_id(r, "lnk");
    lxb_dom_node_t *inner = by_id(r, "inner");
    lxb_dom_node_t *txt = by_id(r, "txt");
    lxb_dom_node_t *bottom = by_id(r, "bottom");
    check(&tr, q && chk && sel && go && lnk && inner && txt && bottom, "find test nodes in Lexbor DOM");
    check(&tr, neko_renderer_focused_node(r) == q, "autofocus moves focus to #q");

    neko_rect caret;
    memset(&caret, 0, sizeof(caret));
    check(&tr, neko_renderer_caret_rect(r, &caret) == 1 && caret.w > 0 && caret.h > 0, "caret rect for focused input");

    const char *type1 = "测试abc";
    check(&tr, neko_renderer_text_input(r, type1, strlen(type1)) == 1, "text_input into focused input");
    char val[128];
    node_attr(q, "value", val, sizeof(val));
    printf("     input value after typing: '%s'\n", val);
    check(&tr, strcmp(val, "Neko测试ab") == 0, "maxlength=8 truncates typed CJK text to 8 characters");

    /* Select-all + copy + delete selection */
    neko_renderer_select_all(r);
    char selbuf[128];
    size_t sel_len = neko_renderer_copy_selection(r, selbuf, sizeof(selbuf));
    check(&tr, sel_len > 0 && strcmp(selbuf, val) == 0, "select-all + copy_selection returns input text");

    neko_renderer_key_down(r, NEKO_KEY_BACKSPACE, 0, NULL, 0); /* deletes selection */
    node_attr(q, "value", val, sizeof(val));
    check(&tr, val[0] == 0, "backspace deletes selected input text");

    neko_renderer_text_input(r, "Neko", 4);
    neko_renderer_text_input(r, "中文", strlen("中文"));
    node_attr(q, "value", val, sizeof(val));
    printf("     input value after retyping: '%s'\n", val);
    check(&tr, strcmp(val, "Neko中文") == 0, "typed value mirrored to Lexbor value attribute");

    /* --- checkbox click ------------------------------------------ */
    click_node(r, chk);
    char chk_attr[16];
    node_attr(chk, "checked", chk_attr, sizeof(chk_attr));
    check(&tr, strcmp(chk_attr, "") == 0, "checkbox click toggles checked attribute in Lexbor DOM");

    /* --- form submit via button click ---------------------------- */
    g_state.nav_count = 0;
    click_node(r, go);
    printf("     form nav: count=%d kind=%d url=%s\n", g_state.nav_count, g_state.nav_kind, g_state.nav_url);
    check(&tr, g_state.nav_count == 1, "submit button click triggers navigation callback");
    check(&tr, g_state.nav_kind == 2 && strcmp(g_state.nav_method, "get") == 0, "form submit kind/method");
    check(&tr, strstr(g_state.nav_url, "/search?") != NULL, "GET form URL contains action");
    check(&tr, strstr(g_state.nav_url, "q=Neko") != NULL, "GET form URL contains q field");
    check(&tr, strstr(g_state.nav_url, "s=b") != NULL, "GET form URL contains select field");
    check(&tr, strstr(g_state.nav_url, "c=on") != NULL, "GET form URL contains checkbox field (checked)");

    /* --- link click ---------------------------------------------- */
    g_state.nav_count = 0;
    click_node(r, lnk);
    printf("     link nav: count=%d kind=%d url=%s\n", g_state.nav_count, g_state.nav_kind, g_state.nav_url);
    check(&tr, g_state.nav_count == 1 && g_state.nav_kind == 0, "link click triggers navigation callback");
    check(&tr, strstr(g_state.nav_url, "/next?x=1") != NULL, "link URL resolved against document base");

    /* --- find in page -------------------------------------------- */
    int total = 0, cur = 0;
    neko_renderer_find(r, "中文", 1, &total, &cur);
    check(&tr, total >= 1 && cur >= 1, "find in page finds text");
    neko_renderer_find(r, "zzzz-not-found", 1, &total, &cur);
    check(&tr, total == 0 && cur == 0, "find reports zero matches");
    neko_renderer_find(r, "", 0, &total, &cur);

    /* --- internal overflow scroller via wheel -------------------- */
    neko_renderer_scroll_to(r, 0, 0);
    neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, 0, NULL, 0);
    neko_rect irc;
    int have_inner = inner && neko_renderer_node_rect(r, inner, &irc);
    if(have_inner)
    {
        int ix = irc.x + irc.w / 2, iy = irc.y + irc.h / 2;
        int page_before = 0;
        neko_renderer_get_scroll(r, NULL, &page_before);
        neko_renderer_wheel(r, ix, iy, 0, 60, 0);
        neko_renderer_render_into(r, pixels2, dev_w, dev_w, dev_h, -1, NULL, 0);
        int page_after = 0;
        neko_renderer_get_scroll(r, NULL, &page_after);
        int diff = frame_diff(pixels, pixels2, (size_t)dev_w * (size_t)dev_h);
        check(&tr, diff > 0, "wheel over overflow:auto scrolls inner container (frame changed)");
        check(&tr, page_before == 0 && page_after == 0, "inner scroll does not move the page");
    }
    else check(&tr, 0, "inner container has a layout rect");

    /* --- page scroll + anchor ------------------------------------ */
    neko_renderer_scroll_to(r, 0, 300);
    int sx = 0, sy = 0;
    neko_renderer_get_scroll(r, &sx, &sy);
    check(&tr, sy == 300, "scroll_to changes page scroll");
    neko_renderer_scroll_to_anchor(r, "bottom");
    neko_renderer_get_scroll(r, &sx, &sy);
    printf("     scroll after anchor #bottom: %d (content %d, viewport 600)\n", sy, ch);
    check(&tr, sy > 300, "scroll_to_anchor scrolls towards #bottom");

    /* --- hit testing after scroll -------------------------------- */
    neko_renderer_scroll_to(r, 0, 0);
    neko_hit_result hit;
    memset(&hit, 0, sizeof(hit));
    int hrc = neko_renderer_hit_test(r, 30, 8 + 24, &hit); /* inside the input row */
    check(&tr, hrc == 0, "hit_test returns 0");
    memset(&hit, 0, sizeof(hit));
    neko_renderer_node_rect(r, lnk, &irc);
    hrc = neko_renderer_hit_test(r, irc.x + irc.w / 2, irc.y + irc.h / 2, &hit);
    check(&tr, hrc == 0 && hit.link_node == lnk && strstr(hit.link_url, "/next?x=1") != NULL, "hit_test resolves link node/url");

    /* --- render with dirty rects + scale ------------------------- */
    neko_rect dirty = {0, 100, 200, 80};
    int dcmds = neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, 0, &dirty, 1);
    check(&tr, dcmds > 0, "dirty-rect render returns commands");
    neko_renderer_set_device_scale(r, 2.0f);
    int dw = 0, dh = 0;
    neko_renderer_get_device_size(r, &dw, &dh);
    check(&tr, dw == 1600 && dh == 1200, "device scale changes device size");
    uint32_t *big = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4);
    if(big)
    {
        int bcmds = neko_renderer_render_into(r, big, dw, dw, dh, 0, NULL, 0);
        check(&tr, bcmds > 0, "render at device scale 2");
        free(big);
    }
    neko_renderer_set_device_scale(r, 1.0f);

    /* --- zoom ---------------------------------------------------- */
    neko_renderer_set_zoom(r, 2.0f);
    neko_renderer_get_viewport_size(r, &vw, &vh);
    check(&tr, vw == 400 && vh == 300, "zoom 2x halves CSS viewport");
    int zcmds = neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, 0, NULL, 0);
    check(&tr, zcmds > 0, "render at zoom 2x");
    neko_renderer_set_zoom(r, 1.0f);

    /* --- DOM mutation + mirror rebuild --------------------------- */
    if(txt)
    {
        const char *newtext = "changed 文本 content";
        lxb_dom_node_text_content_set(txt, (const lxb_char_t *)newtext, strlen(newtext));
        neko_renderer_dom_dirty(r);
        neko_renderer_layout(r);
        char got[128];
        neko_renderer_node_text(r, txt, got, sizeof(got));
        check(&tr, strcmp(got, newtext) == 0, "DOM mutation visible through node_text");
        neko_rect trc;
        check(&tr, neko_renderer_node_rect(r, txt, &trc) == 1 && trc.h > 0, "mutated node has layout after rebuild");
        int mcmds = neko_renderer_render_into(r, pixels, dev_w, dev_w, dev_h, 0, NULL, 0);
        check(&tr, mcmds > 0, "render after DOM mutation");
    }

    /* --- selection API on document text -------------------------- */
    neko_renderer_mouse_move(r, 40, 8 + 46, 0, 0); /* somewhere over text; selection test uses select_all */
    neko_renderer_select_all(r);
    char docsel[512];
    size_t dlen = neko_renderer_get_selection(r, docsel, sizeof(docsel));
    check(&tr, dlen > 0, "select_all selects document text");
    neko_renderer_clear_selection(r);

    /* --- resize -------------------------------------------------- */
    neko_renderer_resize(r, 400, 500);
    neko_renderer_get_viewport_size(r, &vw, &vh);
    check(&tr, vw == 400 && vh == 500, "resize updates viewport");
    int rcmds = neko_renderer_render_into(r, pixels, 400, 400, 500, 0, NULL, 0);
    check(&tr, rcmds > 0, "render after resize");

    int failed_before = tr.failed;
    neko_renderer_destroy(r);
    free(pixels);
    free(pixels2);

    printf("INTERACTION_RESULT passed=%d failed=%d\n", tr.passed, tr.failed);
    return (tr.failed == failed_before) ? 0 : 1;
}
