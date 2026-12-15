/* Host tests for the DOM / HTML / Document bindings, events, Web APIs,
 * Mutation/Intersection/Resize observers and the script loader. */
#include "neko_test_util.h"
#include "neko_js.h"

static lxb_dom_node_t *find_by_id(lxb_dom_node_t *root, const char *id)
{
    lxb_dom_node_t *n = root;
    while (n) {
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            const lxb_char_t *v = lxb_dom_element_get_attribute(lxb_dom_interface_element(n),
                                                                 (const lxb_char_t *)"id", 2, NULL);
            if (v && strcmp((const char *)v, id) == 0)
                return n;
        }
        if (n->first_child) {
            n = n->first_child;
            continue;
        }
        while (n && !n->next) {
            if (n == root) return NULL;
            n = n->parent;
        }
        if (n && n == root) return NULL;
        if (n) n = n->next;
    }
    return NULL;
}

static const char *DOM_HTML =
    "<!DOCTYPE html><html><head><title>Demo Page</title></head><body>"
    "<div id=\"app\" class=\"a b\" data-user-name=\"neko\" style=\"color: blue\">"
      "<span id=\"s\">hi</span>"
      "<a id=\"lnk\" href=\"/x?q=1#frag\">link</a>"
      "<button id=\"btn\" type=\"button\">go</button>"
      "<input id=\"inp\" name=\"q\" value=\"abc\" type=\"text\">"
      "<input id=\"chk\" type=\"checkbox\">"
      "<template id=\"tpl\"><p id=\"tp\">tpl</p></template>"
    "</div>"
    "<ul id=\"list\"><li>1</li><li>2</li></ul>"
    "<form id=\"f\"><select id=\"sel\"><option value=\"1\">One</option>"
      "<option value=\"2\" selected>Two</option></select>"
      "<textarea id=\"ta\">txt</textarea></form>"
    "<div id=\"box\"></div>"
    "</body></html>";

static neko_js_t *make_realm(test_host_t *h, neko_js_host_t *host, neko_js_config_t *cfg,
                             lxb_html_document_t **out_doc, const char *url)
{
    test_host_init(h, host, cfg);
    *out_doc = test_parse_html(DOM_HTML);
    neko_js_t *js = neko_js_create(*out_doc, url ? url : "https://example.com/demo/page.html", host, cfg);
    h->js = js;
    return js;
}

static void test_dom_tree(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    setvbuf(stdout, NULL, _IONBF, 0);
    js = make_realm(&h, &host, &cfg, &doc, NULL);
    CHECK(js != NULL, "create DOM realm");

    test_string(js, "document.title", "Demo Page", "initial title");
    test_string(js, "document.getElementById('app').id", "app", "getElementById");
    test_string(js, "document.querySelector('#app > span#s').textContent", "hi", "querySelector");
    test_string(js, "document.querySelectorAll('#app *').length", "6", "querySelectorAll length");
    test_bool(js, "document.getElementById('s').matches('div span')", 1, "matches");
    test_bool(js, "document.getElementById('s').closest('#app') === document.getElementById('app')", 1, "closest");
    test_string(js, "document.getElementById('app').localName", "div", "localName");
    test_bool(js, "document.getElementById('app') instanceof HTMLDivElement", 1, "instanceof HTMLDivElement");
    test_bool(js, "document.getElementById('app') instanceof Element && document.getElementById('app') instanceof Node && document.getElementById('app') instanceof EventTarget", 1, "instanceof chain");
    test_string(js, "document.getElementById('app').nodeName", "DIV", "nodeName");
    test_string(js, "String(document.getElementById('app').nodeType)", "1", "nodeType");
    test_bool(js, "document.getElementById('app').parentNode === document.body", 1, "parentNode");
    test_bool(js, "document.getElementById('app').firstElementChild === document.getElementById('s')", 1, "firstElementChild");
    test_string(js, "String(document.getElementById('app').children.length)", "6", "children length");
    test_string(js, "document.getElementById('app').childNodes.length", "6", "childNodes length");

    /* tree mutation */
    test_eval_ok(js, "(() => { const d = document.createElement('div'); d.id = 'new'; d.textContent = 'new text'; document.body.appendChild(d); })()", "appendChild");
    test_string(js, "document.getElementById('new').textContent", "new text", "created node text");
    test_bool(js, "document.getElementById('new').parentNode === document.body", 1, "created parentNode");
    test_eval_ok(js, "document.getElementById('new').remove();", "remove");
    test_bool(js, "document.getElementById('new') === null", 1, "removed element gone");
    test_string(js, "(() => { const d = document.createElement('div'); d.innerHTML = '<b id=\"b\">bold</b><i>i</i>'; return d.querySelector('#b').textContent + '/' + d.children.length; })()", "bold/2", "innerHTML parse");
    test_string(js, "(() => { const d = document.getElementById('s'); d.outerHTML = '<em id=\"s2\">em</em>'; return document.getElementById('s2').textContent; })()", "em", "outerHTML replace");
    test_string(js, "(() => { const d = document.getElementById('s2'); d.insertAdjacentHTML('afterend', '<u id=\"u\">u</u>'); return document.getElementById('u').textContent; })()", "u", "insertAdjacentHTML");
    test_string(js, "(() => { const d = document.createElement('div'); d.innerHTML = '<p>a</p>'; const c = d.cloneNode(true); return c.innerHTML; })()", "<p>a</p>", "cloneNode deep + innerHTML");
    test_bool(js, "(() => { const d = document.createElement('div'); d.appendChild(document.createTextNode('x')); const c = d.cloneNode(true); return c !== d && c.firstChild !== d.firstChild && c.firstChild.data === 'x'; })()", 1, "cloneNode copies children");
    test_bool(js, "(() => { const d = document.getElementById('app'); return d.contains(document.getElementById('s2')) && d.contains(d) && !d.contains(document.body); })()", 1, "contains");
    test_bool(js, "(() => { const d = document.getElementById('s2'); const p = document.getElementById('app'); return d.isSameNode(p.firstElementChild) && d !== p; })()", 1, "isSameNode");
    test_bool(js, "new DocumentFragment().nodeType === 11", 1, "DocumentFragment");
    test_string(js, "(() => { const f = document.createDocumentFragment(); const b = document.createElement('b'); b.textContent='q'; f.appendChild(b); return f.children.length + ':' + f.querySelector('b').textContent; })()", "1:q", "fragment query");

    /* attributes */
    test_string(js, "document.getElementById('app').getAttribute('data-user-name')", "neko", "getAttribute");
    test_eval_ok(js, "document.getElementById('app').setAttribute('data-x', '1')", "setAttribute");
    test_string(js, "document.getElementById('app').getAttribute('data-x')", "1", "set/getAttribute");
    test_bool(js, "document.getElementById('app').hasAttribute('data-x') && document.getElementById('app').hasAttribute('class')", 1, "hasAttribute");
    test_eval_ok(js, "document.getElementById('app').removeAttribute('data-x')", "removeAttribute");
    test_bool(js, "document.getElementById('app').hasAttribute('data-x') === false", 1, "removed attribute");
    test_string(js, "(() => { const e = document.createElement('div'); return e.toggleAttribute('hidden') + ':' + e.hasAttribute('hidden') + ':' + e.toggleAttribute('hidden') + ':' + e.hasAttribute('hidden'); })()", "true:true:false:false", "toggleAttribute");
    test_string(js, "document.getElementById('app').attributes.length", "4", "attributes NamedNodeMap length");
    test_string(js, "document.getElementById('app').attributes.getNamedItem('class').value", "a b", "NamedNodeMap getNamedItem");
    test_string(js, "document.getElementById('app').getAttributeNames().sort().join(',')", "class,data-user-name,id,style", "getAttributeNames");
    test_bool(js, "(() => { const d = document.createElement('div'); const a = document.createAttribute('q'); a.value='v'; const r = d.setAttributeNode(a); return r === null && d.getAttribute('q') === 'v'; })()", 1, "createAttribute/setAttributeNode");
    test_bool(js, "(() => { const e = document.createElement('div'); e.id='z'; const a = e.getAttributeNode('id'); return a && a.ownerElement === e && a.value === 'z'; })()", 1, "getAttributeNode");
    test_bool(js, "(() => { const e = document.createElement('div'); return e.id === '' && e.className === ''; })()", 1, "default id/className empty");

    /* classList */
    test_eval_ok(js, "(() => { const d = document.createElement('div'); d.className='a b'; d.classList.add('c'); d.classList.remove('a'); d.classList.toggle('b'); d.classList.toggle('d'); })()", "classList ops");
    test_string(js, "(() => { const d = document.getElementById('app'); d.className += ' c'; return d.classList.contains('c'); })()", "true", "classList contains");
    test_bool(js, "(() => { const d = document.createElement('div'); d.className='x y'; d.classList.replace('x','z'); return d.className === 'z y' && d.classList.length === 2 && d.classList.item(0) === 'z'; })()", 1, "classList replace/item/length");
    test_bool(js, "(() => { const d = document.createElement('div'); d.classList.add('a','b'); d.classList.remove('a'); return d.classList.value === 'b' && d.className === 'b'; })()", 1, "classList multi/value");
    test_bool(js, "(() => { const d = document.createElement('div'); try { d.classList.add(''); return false; } catch (e) { return e.name === 'SyntaxError'; } })()", 1, "classList.add empty throws SyntaxError");

    /* dataset */
    test_string(js, "document.getElementById('app').dataset.userName", "neko", "dataset camelCase get");
    test_eval_ok(js, "document.getElementById('app').dataset.fooBar = '7'", "dataset set");
    test_string(js, "document.getElementById('app').getAttribute('data-foo-bar')", "7", "dataset reflected attr");
    test_bool(js, "'fooBar' in document.getElementById('app').dataset && Object.keys(document.getElementById('app').dataset).indexOf('userName') >= 0", 1, "dataset in/keys");
    test_eval_ok(js, "delete document.getElementById('app').dataset.fooBar", "dataset delete");
    test_bool(js, "document.getElementById('app').hasAttribute('data-foo-bar') === false", 1, "dataset delete attr");

    /* style */
    test_string(js, "document.getElementById('app').style.color", "blue", "style.color from attribute");
    test_eval_ok(js, "document.getElementById('app').style.backgroundColor = 'red'; document.getElementById('app').style.setProperty('margin-top', '5px');", "style set");
    test_string(js, "document.getElementById('app').style.backgroundColor", "red", "style camelCase");
    test_string(js, "document.getElementById('app').style.getPropertyValue('margin-top')", "5px", "style getPropertyValue");
    test_string(js, "document.getElementById('app').getAttribute('style')", "color: blue; background-color: red; margin-top: 5px;", "style serialization");
    test_eval_ok(js, "document.getElementById('app').style.removeProperty('color')", "style removeProperty");
    test_bool(js, "document.getElementById('app').style.cssText.indexOf('color: blue') < 0", 1, "style removeProperty reflected");
    test_string(js, "document.getElementById('app').style.length", "2", "style length");
    test_string(js, "document.getElementById('app').style.item(0)", "background-color", "style item");
    test_string(js, "getComputedStyle(document.getElementById('box')).display", "block", "getComputedStyle host fallback");
    test_string(js, "getComputedStyle(document.getElementById('app')).display", "block", "getComputedStyle other");

    /* template */
    test_string(js, "document.getElementById('tpl').content.querySelector('#tp').textContent", "tpl", "template.content");
    test_string(js, "String(document.getElementById('tpl').content.childNodes.length)", "1", "template content child count");

    /* CharacterData */
    test_string(js, "(() => { const t = document.createTextNode('hello'); t.appendData(' world'); return t.data + ':' + t.length + ':' + t.substringData(0,5); })()", "hello world:11:hello", "text data methods");
    test_string(js, "(() => { const t = document.createTextNode('abcdef'); const t2 = t.splitText(3); return t.data + '/' + t2.data; })()", "abc/def", "splitText");
    test_string(js, "(() => { const c = document.createComment('note'); return c.data + ':' + c.nodeType; })()", "note:8", "Comment");
    test_string(js, "(() => { const t = document.createTextNode('abc'); t.deleteData(1,1); t.insertData(1,'X'); t.replaceData(1,1,'Y'); return t.data; })()", "aYc", "delete/insert/replaceData");

    /* lists */
    test_string(js, "document.getElementById('list').children.length", "2", "ul children");
    test_eval_ok(js, "(() => { const li = document.createElement('li'); li.textContent='3'; document.getElementById('list').appendChild(li); })()", "append live list");
    test_string(js, "document.getElementById('list').children.length", "3", "live children length");
    test_string(js, "document.getElementById('list').querySelectorAll('li').length", "3", "querySelectorAll after append");
    test_string(js, "document.getElementById('list').getElementsByTagName('li').length", "3", "getElementsByTagName");
    test_bool(js, "(() => { const ul=document.getElementById('list'); const c=ul.children; ul.appendChild(document.createElement('li')); return c.length === 4; })()", 1, "live HTMLCollection");
    test_string(js, "document.getElementById('list').children[0].textContent", "1", "children index");
    test_string(js, "[...document.getElementById('list').children].map(e => e.textContent).join('')", "123", "HTMLCollection iterator (base.js shim)");

    /* forms */
    test_string(js, "document.getElementById('inp').value", "abc", "input value attr");
    test_eval_ok(js, "document.getElementById('inp').value = 'xyz'", "input value set");
    test_string(js, "document.getElementById('inp').getAttribute('value')", "xyz", "input value reflected");
    test_bool(js, "(() => { const c = document.getElementById('chk'); const before = c.checked; c.checked = true; return !before && c.checked && c.hasAttribute('checked'); })()", 1, "checkbox checked");
    test_string(js, "document.getElementById('ta').value", "txt", "textarea value");
    test_string(js, "document.getElementById('sel').value", "2", "select value selected option");
    test_string(js, "document.getElementById('sel').selectedIndex", "1", "select selectedIndex");
    test_string(js, "document.getElementById('sel').options.length", "2", "select options");
    test_string(js, "document.getElementById('sel').options[0].text", "One", "option text");
    test_bool(js, "(() => { const b = document.getElementById('btn'); b.click(); return true; })()", 1, "button click no listener");
    test_string(js, "document.getElementById('lnk').href", "https://example.com/x?q=1#frag", "anchor href resolved");
    test_string(js, "document.getElementById('lnk').search", "?q=1", "anchor search");
    test_string(js, "document.getElementById('lnk').hash", "#frag", "anchor hash");
    test_string(js, "document.getElementById('f').tagName", "FORM", "form tagName");

    /* geometry via host layout (box rendered by test host) */
    h.box_rendered = 1;
    h.box_x = 10; h.box_y = 20; h.box_w = 200; h.box_h = 100;
    test_string(js, "document.getElementById('box').offsetWidth", "200", "offsetWidth via layout host");
    test_string(js, "document.getElementById('box').offsetHeight", "100", "offsetHeight via layout host");
    test_string(js, "document.getElementById('box').clientWidth", "200", "clientWidth via layout host");
    test_bool(js, "(() => { const r = document.getElementById('box').getBoundingClientRect(); return r.left === 10 && r.top === 20 && r.width === 200 && r.height === 100; })()", 1, "getBoundingClientRect");
    test_string(js, "String(document.getElementById('box').getClientRects().length)", "1", "getClientRects");
    test_eval_ok(js, "document.getElementById('box').scrollIntoView(); document.getElementById('box').scrollTo(0, 30);", "scroll calls");
    CHECK(h.scroll_calls >= 1, "scroll host callback invoked");

    /* document API */
    test_string(js, "document.compatMode", "CSS1Compat", "compatMode");
    test_string(js, "document.characterSet", "UTF-8", "characterSet");
    test_string(js, "document.contentType", "text/html", "contentType");
    test_bool(js, "document.defaultView === window", 1, "defaultView");
    test_string(js, "document.readyState", "complete", "readyState");
    test_string(js, "String(document.head && document.body && document.documentElement ? 1 : 0)", "1", "head/body/documentElement");
    test_string(js, "document.getElementsByClassName('b').length", "1", "getElementsByClassName");
    test_string(js, "document.getElementsByName('q').length", "1", "getElementsByName");
    test_string(js, "document.getElementsByTagName('li').length", "4", "getElementsByTagName");
    test_bool(js, "document.activeElement === document.body", 1, "activeElement default body");
    test_bool(js, "(() => { const e = document.createEvent('Event'); e.initEvent('foo', true, true); return e.type === 'foo' && e.bubbles === true; })()", 1, "createEvent");
    test_string(js, "typeof document.createEvent('MouseEvent')", "object", "createEvent MouseEvent");

    /* importNode/adoptNode */
    test_string(js, "(() => { const e = document.createElement('i'); e.textContent='imp'; const c = document.importNode(e, true); const d = new DocumentFragment(); d.appendChild(document.createElement('div')); return c.textContent + ':' + (c !== e); })()", "imp:true", "importNode");
    test_eval_ok(js, "(() => { const e = document.createElement('b'); e.textContent='ad'; document.body.appendChild(document.adoptNode(e)); })()", "adoptNode");

    /* cookie + UA */
    test_eval_ok(js, "document.cookie = 'a=1; path=/'; document.cookie = 'b=2';", "document.cookie set");
    test_bool(js, "document.cookie.indexOf('a=1') >= 0 && document.cookie.indexOf('b=2') >= 0", 1, "document.cookie read");
    test_string(js, "navigator.userAgent.slice(0,7)", "Mozilla", "navigator.userAgent");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_events(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    lxb_dom_node_t *btn, *app, *s;
    js = make_realm(&h, &host, &cfg, &doc, NULL);
    btn = find_by_id(lxb_dom_interface_node(doc), "btn");
    app = find_by_id(lxb_dom_interface_node(doc), "app");
    s = find_by_id(lxb_dom_interface_node(doc), "s");
    CHECK(btn && app && s, "found nodes");

    test_string(js, "(() => { const e = new Event('x', {bubbles:true, cancelable:true}); return e.type + ':' + e.bubbles + ':' + e.cancelable; })()", "x:true:true", "Event init");
    test_string(js, "(() => { const e = new CustomEvent('c', {detail:{a:5}}); return e.detail.a; })()", "5", "CustomEvent detail");
    test_string(js, "(() => { const e = new MouseEvent('m', {clientX:4, clientY:7, button:1}); return e.clientX + ',' + e.clientY + ',' + e.button; })()", "4,7,1", "MouseEvent init");
    test_string(js, "(() => { const e = new KeyboardEvent('k', {key:'a', code:'KeyA', ctrlKey:true}); return e.key + ':' + e.code + ':' + e.ctrlKey + ':' + e.getModifierState('Control'); })()", "a:KeyA:true:true", "KeyboardEvent init");
    test_string(js, "(() => { const e = new FocusEvent('f', {relatedTarget:document.body}); return e.relatedTarget === document.body; })()", "true", "FocusEvent relatedTarget");
    test_string(js, "(() => { const e = new InputEvent('i', {data:'x', inputType:'insertText'}); return e.data + ':' + e.inputType; })()", "x:insertText", "InputEvent");
    test_string(js, "(() => { const e = new UIEvent('u', {detail:3, view:window}); return e.detail + ':' + (e.view === window); })()", "3:true", "UIEvent");

    /* listener ordering, once, remove */
    test_eval_ok(js, "globalThis.__log = []; const t = document.getElementById('btn');"
                     "t.addEventListener('click', () => __log.push('a'));"
                     "t.addEventListener('click', () => __log.push('once'), {once:true});"
                     "t.addEventListener('click', () => __log.push('b'));"
                     "const rem = () => __log.push('removed'); t.addEventListener('click', rem); t.removeEventListener('click', rem);", "listener registration");
    test_eval_ok(js, "document.getElementById('btn').dispatchEvent(new Event('click'))", "dispatch click 1");
    test_eval_ok(js, "document.getElementById('btn').dispatchEvent(new Event('click'))", "dispatch click 2");
    test_string(js, "__log.join(',')", "a,once,b,a,b", "listener order + once + remove");

    /* bubbling / stopPropagation / preventDefault */
    test_eval_ok(js, "globalThis.__bub = [];"
                     "document.getElementById('btn').addEventListener('bub1', e => { __bub.push('target'); e.stopPropagation(); });"
                     "document.getElementById('app').addEventListener('bub1', e => { __bub.push('app'); });"
                     "document.getElementById('btn').dispatchEvent(new Event('bub1', {bubbles:true}));", "bubbling/stop");
    test_string(js, "__bub.join(',')", "target", "stopPropagation stops bubbling");
    test_eval_ok(js, "document.getElementById('app').addEventListener('bub2', e => { __bub.push('app2'); });"
                     "document.getElementById('btn').dispatchEvent(new Event('bub2', {bubbles:true}));", "bubbling 2");
    test_string(js, "__bub.join(',')", "target,app2", "bubbling reaches ancestor");
    test_eval_ok(js, "document.getElementById('btn').addEventListener('bub3', e => { e.stopImmediatePropagation(); });"
                     "document.getElementById('btn').addEventListener('bub3', e => { __bub.push('after-stop'); });"
                     "document.getElementById('btn').dispatchEvent(new Event('bub3'));", "stopImmediatePropagation");
    test_bool(js, "__bub.indexOf('after-stop') < 0", 1, "stopImmediatePropagation skips same target");
    test_string(js, "(() => { let r = document.getElementById('btn').dispatchEvent(new Event('c', {cancelable:true})); return String(r); })()", "true", "dispatchEvent returns true when not canceled");
    test_string(js, "(() => { const b = document.getElementById('btn'); b.addEventListener('c2', e => e.preventDefault(), {once:true}); const r = b.dispatchEvent(new Event('c2', {cancelable:true})); return r + ':' + String(window.__dummy); })()", "false:undefined", "preventDefault makes dispatchEvent false");
    test_string(js, "(() => { const e = new Event('p', {cancelable:true}); e.preventDefault(); return e.defaultPrevented; })()", "true", "preventDefault flag");
    test_bool(js, "(() => { const e = new Event('x'); let r=false; try { document.getElementById('btn').dispatchEvent({}); } catch (err) { r = err instanceof TypeError; } return r; })()", 1, "dispatchEvent non-event throws");

    /* capture order: window capture, parent capture, target, parent bubble */
    test_eval_ok(js, "globalThis.__cap = [];"
                     "window.addEventListener('capture-test', () => __cap.push('wc'), true);"
                     "document.getElementById('app').addEventListener('capture-test', () => __cap.push('pc'), true);"
                     "document.getElementById('btn').addEventListener('capture-test', () => __cap.push('t'));"
                     "document.getElementById('app').addEventListener('capture-test', () => __cap.push('pb'));"
                     "document.getElementById('btn').dispatchEvent(new Event('capture-test', {bubbles:true}));", "capture order setup");
    test_string(js, "__cap.join(',')", "wc,pc,t,pb", "capture/target/bubble order");

    /* handleEvent object */
    test_eval_ok(js, "globalThis.__he = 0; const obj = { handleEvent(e) { __he = e.type; } }; document.getElementById('btn').addEventListener('he', obj); document.getElementById('btn').dispatchEvent(new Event('he'));", "handleEvent object");
    test_string(js, "__he", "he", "handleEvent called");

    /* onclick property + return false cancels */
    test_eval_ok(js, "globalThis.__prop = 0; globalThis.__cancel = null; document.getElementById('btn').onclick = function(e) { __prop++; __cancel = 'set'; return false; };", "onclick property");
    test_string(js, "(() => { const r = document.getElementById('btn').dispatchEvent(new Event('click', {cancelable:true})); return __prop + ':' + r + ':' + (typeof document.getElementById('btn').onclick); })()", "1:false:function", "onclick invoked and return false cancels");

    /* listener AbortSignal */
    test_eval_ok(js, "(() => { let n = 0; const c = new AbortController(); const t = document.getElementById('btn'); t.addEventListener('abort-test', () => n++, {signal:c.signal}); t.dispatchEvent(new Event('abort-test')); c.abort(); t.dispatchEvent(new Event('abort-test')); globalThis.__abort_n = n; })()", "AbortSignal listener removal");
    test_string(js, "__abort_n", "1", "signal removes listener");

    /* composedPath */
    test_string(js, "(() => { let p = null; const t = document.getElementById('btn'); const f = e => { p = e.composedPath(); }; t.addEventListener('cp', f); t.dispatchEvent(new Event('cp', {bubbles:true})); t.removeEventListener('cp', f); return p.length; })()", "6", "composedPath length window..target");
    test_string(js, "(() => { let p = null; const t = document.getElementById('btn'); const f = e => { p = e.composedPath(); }; t.addEventListener('cp2', f); t.dispatchEvent(new Event('cp2', {bubbles:true})); t.removeEventListener('cp2', f); return p[0] === t; })()", "true", "composedPath[0] is target");
    test_string(js, "(() => { let p = null; const t = document.getElementById('btn'); const f = e => { p = e.composedPath(); }; t.addEventListener('cp3', f); t.dispatchEvent(new Event('cp3', {bubbles:true})); t.removeEventListener('cp3', f); return p.indexOf(window) >= 0; })()", "true", "composedPath ends with window");

    /* C -> JS dispatch */
    test_eval_ok(js, "globalThis.__fromc = 0; document.getElementById('btn').addEventListener('host-click', e => { __fromc++; });", "C dispatch listener");
    neko_js_dispatch_event(js, btn, "host-click", 1, 1);
    test_string(js, "__fromc", "1", "neko_js_dispatch_event invokes JS listener");
    test_eval_ok(js, "window.addEventListener('load', () => { globalThis.__load = 1; });", "window listener");
    neko_js_dispatch_window_event(js, "load");
    test_string(js, "typeof globalThis.__load", "number", "window load dispatched");

    /* C window event */
    test_eval_ok(js, "globalThis.__winevt = 0; window.addEventListener('resize', () => __winevt++);", "window resize listener");
    neko_js_dispatch_window_event(js, "resize");
    test_string(js, "__winevt", "1", "neko_js_dispatch_window_event");

    /* mouse/input event handlers invoked */
    test_bool(js, "(() => { let n = 0; const b = document.getElementById('btn'); b.addEventListener('mousedown', e => { if (e.button === 0) n++; }); b.dispatchEvent(new MouseEvent('mousedown', {button:0})); return n === 1; })()", 1, "MouseEvent listener");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_document_web(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    int i;
    js = make_realm(&h, &host, &cfg, &doc, "https://example.com/demo/page.html");

    test_string(js, "location.href", "https://example.com/demo/page.html", "location.href");
    test_string(js, "location.protocol", "https:", "location.protocol");
    test_string(js, "location.hostname", "example.com", "location.hostname");
    test_string(js, "location.pathname", "/demo/page.html", "location.pathname");
    test_string(js, "location.origin", "https://example.com", "location.origin");
    test_string(js, "document.URL", "https://example.com/demo/page.html", "document.URL");
    test_string(js, "document.referrer", "", "document.referrer default");
    test_eval_ok(js, "location.hash = '#sec'", "location.hash set");
    CHECK(h.nav_count >= 1, "location change invokes host.navigate");
    CHECK(strstr(h.last_url, "#sec") != NULL, "navigate url carries hash");
    test_string(js, "location.pathname", "/demo/page.html", "location after hash change");

    /* history */
    test_string(js, "history.length", "1", "history initial length");
    test_eval_ok(js, "history.pushState({a:1}, '', '/one?x=1');", "pushState 1");
    test_string(js, "location.pathname + location.search", "/one?x=1", "pushState updates location");
    test_string(js, "JSON.stringify(history.state)", "{\"a\":1}", "history.state after push");
    test_string(js, "history.length", "2", "history length after push");
    test_eval_ok(js, "history.replaceState({a:2}, '', '/two');", "replaceState");
    test_string(js, "location.pathname", "/two", "replaceState updates location");
    test_string(js, "JSON.stringify(history.state)", "{\"a\":2}", "replaceState state");
    test_string(js, "history.length", "2", "replaceState keeps length");
    test_eval_ok(js, "globalThis.__pop = null; window.addEventListener('popstate', e => { globalThis.__pop = JSON.stringify(e.state) + '|' + location.pathname; }); history.back();", "history.back");
    neko_js_tick(js, 0);
    test_string(js, "__pop", "null|/demo/page.html", "popstate restores previous entry");
    test_eval_ok(js, "history.forward();", "history.forward");
    neko_js_tick(js, 0);
    test_string(js, "__pop", "{\"a\":2}|/two", "forward restores forwarded entry");
    test_eval_ok(js, "history.go(-1);", "history.go");
    neko_js_tick(js, 0);
    test_string(js, "location.pathname", "/demo/page.html", "go(-2) to initial entry");
    test_bool(js, "(() => { let threw = false; try { history.pushState({}, '', 'https://evil.test/x'); } catch (e) { threw = true; } return threw; })()", 1, "cross-origin pushState throws");

    /* storage (host callbacks active) */
    test_eval_ok(js, "localStorage.clear(); localStorage.setItem('k1', 'v1'); localStorage.setItem('k2', 'v2');", "localStorage set");
    test_string(js, "localStorage.getItem('k1')", "v1", "localStorage get");
    test_string(js, "localStorage.length", "2", "localStorage length");
    test_bool(js, "localStorage.key(0) === 'k1' || localStorage.key(0) === 'k2'", 1, "localStorage key");
    test_string(js, "(() => { localStorage.k3 = 'v3'; return localStorage.getItem('k3') + ':' + localStorage['k3']; })()", "v3:v3", "storage property access");
    test_eval_ok(js, "delete localStorage.k3;", "storage delete");
    test_bool(js, "localStorage.getItem('k3') === null", 1, "storage delete via delete");
    test_bool(js, "(() => { localStorage.removeItem('k1'); return localStorage.getItem('k1') === null && localStorage.length === 1; })()", 1, "removeItem");
    test_bool(js, "(() => { const ks = Object.keys(localStorage); return ks.length === 1 && ks[0] === 'k2'; })()", 1, "storage enumeration (ownKeys)");
    test_string(js, "(() => { sessionStorage.setItem('s','1'); return sessionStorage.getItem('s') + ':' + sessionStorage.length; })()", "1:1", "sessionStorage isolated");
    test_string(js, "localStorage.getItem('s')", "null", "sessionStorage not in localStorage");
    CHECK(h.kv_count + h.sess_count >= 1, "storage callbacks reached host");
    test_eval_ok(js, "localStorage.clear(); sessionStorage.clear();", "storage clear");

    /* URL / URLSearchParams */
    test_string(js, "(() => { const u = new URL('https://a.test:8080/p/q?x=1&y=2#h'); return [u.protocol,u.hostname,u.port,u.pathname,u.search,u.hash,u.origin].join('|'); })()", "https:|a.test|8080|/p/q|?x=1&y=2|#h|https://a.test:8080", "URL parts");
    test_string(js, "(() => { const u = new URL('/rel', 'https://b.test/base/x'); return u.href; })()", "https://b.test/rel", "URL relative resolve");
    test_string(js, "(() => { const u = new URL('https://a.test/x'); u.search = 'q=7'; u.hash = 'h'; u.pathname = '/y'; return u.href; })()", "https://a.test/y?q=7#h", "URL setters");
    test_string(js, "(() => { const u = new URL('https://a.test/x?a=1&a=2&b=3'); return u.searchParams.getAll('a').join(',') + ':' + u.searchParams.get('b'); })()", "1,2:3", "URLSearchParams getAll/get");
    test_eval_ok(js, "(() => { const u = new URL('https://a.test/x?a=1'); u.searchParams.set('a','9'); u.searchParams.append('b','2'); u.searchParams.delete('c'); })()", "URLSearchParams mutate");
    test_string(js, "(() => { const u = new URL('https://a.test/x?a=1'); u.searchParams.set('a','9'); u.searchParams.append('b','2'); return u.href; })()", "https://a.test/x?a=9&b=2", "URLSearchParams syncs to URL");
    test_string(js, "(() => { const p = new URLSearchParams('x=1&y=2'); return p.get('y') + ':' + p.has('x') + ':' + p.size; })()", "2:true:2", "URLSearchParams standalone");
    test_string(js, "(() => { const p = new URLSearchParams({a:'1', b:'2'}); return p.toString(); })()", "a=1&b=2", "URLSearchParams object init");
    test_string(js, "(() => { const p = new URLSearchParams('a=2&b=1'); p.sort(); return p.toString(); })()", "a=2&b=1", "URLSearchParams sort");
    test_string(js, "[...new URLSearchParams('a=1&b=2')].map(e => e.join('=')).join(',')", "a=1,b=2", "URLSearchParams iterator (shim)");
    test_string(js, "(() => { let s=''; new URLSearchParams('a=1&b=2').forEach((v,k) => { s += k+v; }); return s; })()", "a1b2", "URLSearchParams forEach");
    test_string(js, "new URLSearchParams('q=%E4%B8%AD+x').get('q')", "\xe4\xb8\xad x", "URLSearchParams percent decode");
    test_bool(js, "(() => { try { new URL('not a url'); return false; } catch (e) { return e instanceof TypeError; } })()", 1, "invalid URL throws TypeError");

    /* encoding */
    test_string(js, "(() => { const e = new TextEncoder(); const b = e.encode('h\\u00e9'); return b.length + ':' + e.encoding; })()", "3:utf-8", "TextEncoder encode");
    test_string(js, "new TextDecoder().decode(new Uint8Array([104,105]))", "hi", "TextDecoder decode");
    test_string(js, "new TextDecoder('gbk').decode(new Uint8Array([0xd6,0xd0,0xce,0xc4]))", "\xe4\xb8\xad\xe6\x96\x87", "TextDecoder gbk");
    test_bool(js, "(() => { try { new TextDecoder('utf-8', {fatal:true}).decode(new Uint8Array([0xff])); return false; } catch (e) { return e instanceof TypeError; } })()", 1, "TextDecoder fatal");
    test_string(js, "(() => { const b = new Uint8Array(8); const r = new TextEncoder().encodeInto('abcd', b); return r.read + ':' + r.written; })()", "4:4", "TextEncoder encodeInto");
    test_bool(js, "new TextDecoder('utf-8') instanceof TextDecoder", 1, "TextDecoder instanceof");
    test_string(js, "(() => { try { new TextDecoder('bogus'); return 'no'; } catch (e) { return e.name; } })()", "RangeError", "TextDecoder unknown encoding");

    /* atob/btoa/base64 */
    test_string(js, "btoa('hello')", "aGVsbG8=", "btoa");
    test_string(js, "atob('aGVsbG8=')", "hello", "atob");
    test_bool(js, "(() => { try { btoa('\\u4e2d'); return false; } catch (e) { return true; } })()", 1, "btoa non-latin1 throws");

    /* crypto */
    test_string(js, "(() => { const a = new Uint8Array(16); crypto.getRandomValues(a); return a.length + ':' + (a.some(x => x !== 0) ? 'nz' : 'zero'); })()", "16:nz", "crypto.getRandomValues");
    test_bool(js, "/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i.test(crypto.randomUUID())", 1, "crypto.randomUUID v4 format");
    CHECK(h.random_counter >= 16, "random_bytes host callback used");

    /* performance */
    test_eval_ok(js, "performance.mark('m1'); performance.mark('m2'); performance.measure('meas', 'm1', 'm2');", "performance marks");
    test_bool(js, "performance.getEntriesByName('m1').length === 1 && performance.getEntriesByName('meas').length === 1 && performance.getEntriesByType('mark').length >= 2", 1, "performance entries");
    test_bool(js, "typeof performance.now() === 'number' && typeof performance.timeOrigin === 'number'", 1, "performance.now/timeOrigin");
    test_eval_ok(js, "performance.clearMarks(); performance.clearMeasures();", "performance clear");

    /* matchMedia */
    test_bool(js, "matchMedia('(min-width: 800px)').matches === true", 1, "matchMedia min-width matches");
    test_bool(js, "matchMedia('(min-width: 2000px)').matches === false", 1, "matchMedia min-width false");
    test_bool(js, "matchMedia('(max-width: 1024px)').matches === true", 1, "matchMedia max-width matches");
    test_bool(js, "matchMedia('(min-width: 800px)').media === '(min-width: 800px)'", 1, "matchMedia media text");

    /* shims */
    test_string(js, "(() => { try { structuredClone({}); return 'no'; } catch (e) { return e.name; } })()", "no", "structuredClone object ok");
    test_string(js, "(() => { const c = structuredClone(new Map([[1,2]])); return c.get(1); })()", "2", "structuredClone Map");
    test_string(js, "new Intl.NumberFormat('en-US', {maximumFractionDigits: 2}).format(1234.5)", "1,234.5", "Intl NumberFormat options");
    test_string(js, "Intl.getCanonicalLocales('zh-cn')[0]", "zh-CN", "Intl.getCanonicalLocales");

    /* document direction/designMode */
    test_eval_ok(js, "document.dir = 'rtl';", "document.dir set");
    test_string(js, "document.documentElement.dir", "rtl", "document.dir reflected");
    test_string(js, "document.readyState", "complete", "readyState complete");
    test_eval_ok(js, "document.designMode = 'on';", "designMode");
    test_string(js, "document.designMode", "on", "designMode");

    (void)i;
    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static void test_observers(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    js = make_realm(&h, &host, &cfg, &doc, NULL);
    h.box_rendered = 1;
    h.box_x = 0; h.box_y = 0; h.box_w = 200; h.box_h = 100;

    test_eval_ok(js, "globalThis.__mut = 0; globalThis.__mut_types = [];"
                     "const mo = new MutationObserver(recs => { __mut += recs.length; "
                     "for (const r of recs) __mut_types.push(r.type); });"
                     "mo.observe(document.body, {childList:true, subtree:true, attributes:true, attributeOldValue:true});"
                     "globalThis.__mo = mo;", "MutationObserver observe");
    test_eval_ok(js, "(() => { const d = document.createElement('div'); d.id='mut'; d.setAttribute('data-a','1'); document.body.appendChild(d); d.setAttribute('data-a','2'); })()", "mutations");
    neko_js_tick(js, 0);
    test_bool(js, "__mut >= 2 && __mut_types.indexOf('childList') >= 0 && __mut_types.indexOf('attributes') >= 0", 1, "MutationObserver records childList+attributes");
    test_string(js, "(() => { globalThis.__mo.disconnect(); document.body.appendChild(document.createElement('i')); neko_tick_placeholder = 0; return 'd'; })()", "d", "MutationObserver disconnect");
    {
        int before = 0;
        char *out = NULL;
        test_eval_ok(js, "globalThis.__mut_before = __mut;", "record before");
        neko_js_tick(js, 0);
        test_string(js, "__mut === __mut_before", "true", "no records after disconnect");
        (void)before; (void)out;
    }

    /* IntersectionObserver + ResizeObserver on #box (host layout 200x100) */
    test_eval_ok(js, "globalThis.__io = []; const io = new IntersectionObserver(entries => { for (const e of entries) __io.push(e.isIntersecting + ':' + (e.intersectionRatio > 0) + ':' + (e.target === document.getElementById('box'))); }); io.observe(document.getElementById('box')); globalThis.__ioObj = io;", "IntersectionObserver observe");
    test_eval_ok(js, "globalThis.__ro = []; const ro = new ResizeObserver(entries => { for (const e of entries) __ro.push(e.contentRect.width + 'x' + e.contentRect.height); }); ro.observe(document.getElementById('box')); globalThis.__roObj = ro;", "ResizeObserver observe");
    neko_js_begin_frame(js, 1000);
    test_bool(js, "__io.length >= 1 && __io[0] === 'true:true:true'", 1, "IntersectionObserver entry");
    test_string(js, "__ro[0]", "200x100", "ResizeObserver contentRect");
    test_bool(js, "(() => { const io = new IntersectionObserver(() => {}); io.observe(document.getElementById('box')); io.unobserve(document.getElementById('box')); io.disconnect(); return io.root === null && io.thresholds.length === 1; })()", 1, "IntersectionObserver attrs/unobserve");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

static const char *SCRIPT_HTML =
    "<!DOCTYPE html><html><head>"
    "<script id=\"inline1\">window.__inline = 1; window.__order = (window.__order||[]).concat('inline');</script>"
    "<script id=\"ext\" src=\"ext.js\"></script>"
    "<script id=\"json\" type=\"application/json\">{\"x\":1}</script>"
    "</head><body onload=\"window.__bodyload = 1;\">"
    "<script id=\"module\" type=\"module\">import { fromExt } from './moddep.js'; window.__module = fromExt + 1;</script>"
    "<script id=\"order2\">window.__order = (window.__order||[]).concat('late');</script>"
    "</body></html>";

static void test_scripts(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;
    int n;
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html(SCRIPT_HTML);
    test_host_add_file(&h, "https://example.com/ext.js", "window.__ext = 2; window.__order = (window.__order||[]).concat('ext');", 200);
    test_host_add_file(&h, "https://example.com/moddep.js", "export const fromExt = 9;", 200);
    js = neko_js_create(doc, "https://example.com/scripts.html", &host, &cfg);
    h.js = js;
    n = neko_js_run_document_scripts(js);
    if (n < 0)
        printf("  run_document_scripts error: %s\n", neko_js_last_error(js));
    CHECK(n >= 3, "run_document_scripts executed classic+module scripts");
    test_string(js, "window.__inline", "1", "inline script ran");
    test_string(js, "window.__ext", "2", "external script fetched+ran");
    test_string(js, "window.__order.join(',')", "inline,ext,late", "script execution order");
    test_string(js, "window.__module", "10", "module script with static import ran");
    test_bool(js, "document.body.getAttribute('onload') === 'window.__bodyload = 1;'", 1, "inline body onload attribute present");
    test_string(js, "document.getElementById('json').textContent", "{\"x\":1}", "non-JS script text untouched");

    /* re-running document scripts is idempotent (executed registry) */
    n = neko_js_run_document_scripts(js);
    test_bool(js, "window.__order.length === 3", 1, "scripts not executed twice");
    CHECK(n >= 0, "second run returns non-negative");

    /* execute a dynamically inserted script */
    test_eval_ok(js, "(() => { const s = document.createElement('script'); s.textContent = 'window.__dynScript = 5;'; document.body.appendChild(s); return typeof neko_js_execute_script_element; })()", "dynamic script element");
    {
        lxb_dom_node_t *snode = find_by_id(lxb_dom_interface_node(doc), "dyn-script-not-found");
        (void)snode;
    }
    test_eval_ok(js, "(() => { const s = document.createElement('script'); s.id='dyn'; s.src='dyn.js'; document.body.appendChild(s); })()", "append external script element");
    test_host_add_file(&h, "https://example.com/dyn.js", "window.__dynExt = 7;", 200);
    {
        lxb_dom_node_t *dyn = find_by_id(lxb_dom_interface_node(doc), "dyn");
        CHECK(dyn != NULL, "dynamic script node present");
        CHECK(neko_js_execute_script_element(js, dyn) == 0, "execute_script_element external");
    }
    test_string(js, "window.__dynExt", "7", "external dynamic script executed");

    /* document.write during a script */
    test_eval_ok(js, "(() => { const s = document.createElement('script'); s.id='writer'; const t = document.createTextNode(\"document.write('<b id=\\\"written\\\">W</b>');\"); s.appendChild(t); document.body.appendChild(s); })()", "writer script created");
    {
        lxb_dom_node_t *wr = find_by_id(lxb_dom_interface_node(doc), "writer");
        CHECK(wr && neko_js_execute_script_element(js, wr) == 0, "document.write script executes");
    }
    test_string(js, "document.getElementById('written') && document.getElementById('written').textContent", "W", "document.write inserted element");

    /* scripts disabled: create the element while scripts are still enabled,
     * then execution must be refused and the code must not run. */
    test_eval_ok(js, "(() => { const s = document.createElement('script'); s.id='off'; s.textContent = 'window.__off = 1;'; document.body.appendChild(s); })()", "off script");
    neko_js_set_scripts_enabled(js, 0);
    {
        lxb_dom_node_t *off = find_by_id(lxb_dom_interface_node(doc), "off");
        CHECK(neko_js_execute_script_element(js, off) == 0, "disabled script reports no execution");
    }
    neko_js_set_scripts_enabled(js, 1);
    test_string(js, "typeof window.__off", "undefined", "disabled script not executed");

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_dom_tree();
    test_events();
    test_document_web();
    test_observers();
    test_scripts();
    return test_summary("test_dom");
}
