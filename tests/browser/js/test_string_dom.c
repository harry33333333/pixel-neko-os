/* Host regression tests for:
 *   - QuickJS string ropes/slices/atoms: slicing large concatenated strings at
 *     large offsets, nested slices, slices used as property keys (atoms),
 *     RegExp patterns/sources and JSON/replace/split with rope and slice
 *     operands.  A JS_STRING_KIND_SLICE whose parent reference is lost faults
 *     inside JS_ToCStringLen2 while scanning the string bytes (the browser
 *     #PF with CR2=0x1f5b observed while a page script ran after navigation).
 *   - DOM tree mutation semantics: replacing/clearing children (textContent,
 *     innerHTML, DocumentFragment.replaceChildren) and Node.normalize() must
 *     detach nodes instead of destroying them, so JS references obtained
 *     before the mutation stay usable (jQuery's buildFragment moves
 *     childNodes out of a container and then clears it).
 */
#include "neko_test_util.h"
#include "neko_js.h"

static const char *STR_DOM_HTML =
    "<!DOCTYPE html><html><head><title>strings</title></head><body>"
    "<div id=\"host\"><span>seed</span></div>"
    "<div id=\"n\"></div>"
    "<div id=\"jq\"></div>"
    "</body></html>";

static void test_string_ropes_and_slices(neko_js_t *js)
{
    /* Large string built by concatenation (rope) and sliced at the offset
     * 7987 that the device crash reported as CR2-0x28 (slice->start). */
    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(7987,8100);"
        "return sl.length+':'+sl.charCodeAt(0)+':'+sl.charCodeAt(10);})()",
        "113:104:55", "slice large rope at offset 7987");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(7987,8100);var sl2=sl.substring(3,60);"
        "return sl2.length+':'+sl2.charCodeAt(0)+':'+sl2.charCodeAt(20);})()",
        "57:48:48", "nested slice re-parenting");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var a=big.slice(100,5000),b=a.slice(2000,4000),c=b.slice(500);"
        "return a.length+':'+b.length+':'+c.length+':'+c.charCodeAt(0);})()",
        "4900:2000:1500:97", "slice of slice of slice");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(0,9000);var r=sl.replace('0123','XY'.repeat(600));"
        "return r.length+':'+r.indexOf('XYXY');})()",
        "10196:10", "replace with rope replacement on slice");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(7000,20000);"
        "var parts=sl.split('89');return parts.length+':'+parts[0].length;})()",
        "651:18", "split on a slice");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(7987,8200);"
        "var re=new RegExp(sl.substring(4,30));"
        "return (re.test(sl.substring(4,30))?1:0)+':'+re.source.length;})()",
        "1:26", "RegExp from a slice pattern");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(100,3000);"
        "var m=sl.match(/[a-j]{5}[0-9]{4}/);"
        "var j=JSON.stringify({s:sl,t:sl.substring(5,10)});"
        "return (m?m[0].length:0)+':'+j.length;})()",
        "9:2920", "regexp match + JSON.stringify with slices");

    /* Slice used as a property key (goes through __JS_NewAtom). */
    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var k1=big.substring(100,200),k2=big.substring(105,205);"
        "var o={};o[k1]=1;o[k2]=2;o[k1]=3;"
        "return o[k1]+':'+o[k2]+':'+Object.keys(o).length+':'+k1.length;})()",
        "3:2:2:100", "slice strings used as property keys (atom)");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var k=big.substring(100,2000);"
        "var o={};o[k]=5;delete o[k];"
        "var s=Symbol(big.substring(300,2300));"
        "return (k in o?1:0)+':'+(o[k]===undefined?1:0)+':'+s.description.length;})()",
        "0:1:2000", "large atom delete + symbol description slice");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(500,1500);"
        "var cat=sl+'!'+big.substring(2000,2020);"
        "var back=cat.substring(400,900);"
        "return back.length+':'+back.charCodeAt(0);})()",
        "500:97", "rope built from slice then linearized and sliced");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(8000,12000);"
        "return sl.substring(0,0).length+':'+String(sl.slice(-50,-10)).length+':'+sl.substring(0,10).charCodeAt(0);})()",
        "0:40:97", "empty and negative slice bounds");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(100,4000);"
        "return sl.toUpperCase().length+':'+sl.normalize().length+':'+sl.concat('x').length+':'+sl.padEnd(4000,'y').length;})()",
        "3900:3900:3901:4000", "slice string APIs");

    test_string(js,
        "(function(){var big='';for(var i=0;i<1500;i++)big+='abcdefghij0123456789';"
        "var sl=big.substring(100,2000);"
        "var a=encodeURIComponent(sl).length;"
        "var b=new TextEncoder().encode(sl).length;"
        "return a+':'+b;})()",
        "1900:1900", "slice through encoding APIs");
}

static void test_dom_child_lifetime(neko_js_t *js)
{
    /* jQuery buildFragment pattern: collect childNodes, clear the container
     * with textContent = "", then move the saved nodes elsewhere. */
    test_string(js,
        "(function(){var host=document.getElementById('host');"
        "host.innerHTML='<span id=\"c1\">one</span><em id=\"c2\">two</em>';"
        "var saved=[];for(var i=0;i<host.childNodes.length;i++)saved.push(host.childNodes[i]);"
        "host.textContent='';"
        "var a=saved[0],b=saved[1];"
        "var r1=String(a.tagName)+':'+String(b.tagName)+':'+String(a.parentNode===null);"
        "host.appendChild(a);"
        "var r2=String(host.firstChild===a)+':'+String(a.textContent)+':'+String(a.ownerDocument===document);"
        "return r1+'|'+r2;})()",
        "SPAN:EM:true|true:one:true", "textContent clears without destroying saved children");

    test_string(js,
        "(function(){var host=document.getElementById('host');"
        "host.innerHTML='<b id=\"k\">x</b><i id=\"j\">y</i>';"
        "var first=host.firstChild,second=host.lastChild;"
        "host.innerHTML='<u id=\"u\">z</u>';"
        "var out1=String(first.tagName)+':'+String(second.tagName)+':'+String(first.parentNode===null)+':'+String(first.textContent);"
        "host.appendChild(second);"
        "return out1+'|'+String(host.lastChild===second)+':'+String(host.childNodes.length);})()",
        "B:I:true:x|true:2", "innerHTML replaces children by detaching them");

    test_string(js,
        "(function(){var host=document.getElementById('host');"
        "host.innerHTML='<p>a</p>';var old=host.firstChild;"
        "host.innerHTML='';"
        "return String(old.tagName)+':'+String(old.parentNode===null)+':'+String(old.ownerDocument===document);})()",
        "P:true:true", "innerHTML='' detaches children");

    test_string(js,
        "(function(){var f=document.createDocumentFragment();"
        "var a=document.createElement('span');a.textContent='x';f.appendChild(a);"
        "var b=document.createElement('i');b.textContent='y';"
        "f.replaceChildren(b);"
        "return String(a.parentNode===null)+':'+String(a.textContent)+':'+String(f.firstChild===b);})()",
        "true:x:true", "DocumentFragment.replaceChildren detaches old children");

    test_string(js,
        "(function(){var host=document.getElementById('n');"
        "host.innerHTML='aa<span>s</span>';"
        "var t1=host.firstChild;"
        "var t2=document.createTextNode('bb');host.appendChild(t2);"
        "var t3=document.createTextNode('cc');host.appendChild(t3);"
        "var empty=document.createTextNode('');"
        "host.appendChild(empty);"
        "host.normalize();"
        "return String(t1.parentNode===host)+':'+String(t1.textContent)+':'+String(t2.parentNode===host)+':'+String(t2.textContent)+':'+String(t3.parentNode===null)+':'+String(t3.textContent)+':'+String(empty.parentNode===null);})()",
        "true:aa:true:bbcc:true:cc:true", "Node.normalize detaches merged/empty text nodes");

    /* A cleared container must still be re-usable afterwards. */
    test_string(js,
        "(function(){var host=document.getElementById('jq');"
        "var d=document.createElement('div');"
        "d.innerHTML='<b>1</b><i>2</i>';"
        "var kids=[];for(var i=0;i<d.childNodes.length;i++)kids.push(d.childNodes[i]);"
        "d.textContent='';"
        "for(var i=0;i<kids.length;i++)host.appendChild(kids[i]);"
        "return String(host.firstChild===kids[0])+':'+String(host.childNodes.length)+':'+String(kids[1].textContent);})()",
        "true:2:2", "buildFragment sequence keeps nodes usable");
}

static void test_url_search_params_leading_qmark(neko_js_t *js)
{
    /* Regression test for Baidu navigation crash (#PF CR2=0x1f59):
     * new URLSearchParams("?a=1") used to advance the JS_ToCString pointer
     * past '?' before passing it to JS_FreeCString, decrementing a misaligned
     * address inside the JSString header (corrupting ref_count and len on an
     * interned atom and triggering a double-free during neko_js_destroy/GC). */
    test_string(js,
        "(function(){"
        "var s='?a=1';"
        "var o={}; o[s]=42;"
        "var p=new URLSearchParams(s);"
        "var p2=new URLSearchParams('?foo=bar&baz=9');"
        "var o2={}; o2['?foo=bar&baz=9']=7;"
        "return s.length+':'+s+':'+p.get('a')+':'+p2.get('foo')+':'+p2.get('baz')+':'+o[s]+':'+o2['?foo=bar&baz=9'];"
        "})()",
        "4:?a=1:1:bar:9:42:7", "URLSearchParams leading '?' preserves JSString/atom header");

    /* Concatenating onto a single-ref string that is also an interned atom
     * must not mutate the atom in place. */
    test_string(js,
        "(function(){"
        "var o={}; o['atom_key_xyz']=99;"
        "var k=Object.keys(o)[0];"
        "var c=k+'_suffix';"
        "return k+':'+c+':'+o['atom_key_xyz'];"
        "})()",
        "atom_key_xyz:atom_key_xyz_suffix:99", "concat on atom string does not mutate atom in place");
}

int main(void)
{
    test_host_t h;
    neko_js_host_t host;
    neko_js_config_t cfg;
    lxb_html_document_t *doc;
    neko_js_t *js;

    setvbuf(stdout, NULL, _IONBF, 0);
    test_host_init(&h, &host, &cfg);
    doc = test_parse_html(STR_DOM_HTML);
    js = neko_js_create(doc, "https://www.baidu.com/", &host, &cfg);
    h.js = js;
    CHECK(js != NULL, "create realm");

    test_string_ropes_and_slices(js);
    test_dom_child_lifetime(js);
    test_url_search_params_leading_qmark(js);

    neko_js_destroy(js);
    lxb_html_document_destroy(doc);
    return test_summary("test_string_dom");
}
