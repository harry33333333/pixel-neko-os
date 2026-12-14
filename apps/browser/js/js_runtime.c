/* Compact JavaScript subset interpreter for Neko Browse v2 (fallback runtime).
 * Not a complete ECMAScript implementation - see browser_js.h for scope. */
#include "js_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ================================================================== */
/* arena, errors, execution limits                                     */
/* ================================================================== */

void* js_alloc(bjs_runtime_t* rt, size_t size) {
    if (!rt) return NULL;
    size += sizeof(jmem_t);
    if (size > rt->mem_limit || rt->mem_used + size > rt->mem_limit) {
        if (!rt->has_exception) {
            rt->has_exception = 1;
            snprintf(rt->error, sizeof(rt->error), "out of memory");
        }
        return NULL;
    }
    jmem_t* m = (jmem_t*)calloc(1, size);
    if (!m) {
        if (!rt->has_exception) {
            rt->has_exception = 1;
            snprintf(rt->error, sizeof(rt->error), "out of memory");
        }
        return NULL;
    }
    m->size = size;
    m->next = rt->allocs;
    rt->allocs = m;
    rt->mem_used += size;
    return (void*)(m + 1);
}

void js_throw(bjs_runtime_t* rt, const char* message) {
    if (!rt || rt->has_exception) return;
    rt->has_exception = 1;
    snprintf(rt->error, sizeof(rt->error), "%s", message ? message : "error");
}

void js_throwf(bjs_runtime_t* rt, const char* fmt, ...) {
    if (!rt || rt->has_exception) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(rt->error, sizeof(rt->error), fmt, ap);
    va_end(ap);
    rt->has_exception = 1;
}

void js_step(bjs_runtime_t* rt) {
    if (!rt || rt->has_exception) return;
    rt->steps++;
    if ((rt->steps & 0xFF) != 0) return;
    if (rt->steps > 6000000L) { js_throw(rt, "timeout"); return; }
    if (rt->host.now_ms) {
        uint32_t now = rt->host.now_ms(rt->host.user);
        if ((uint32_t)(now - rt->eval_start) > BJS_TIME_LIMIT_MS) js_throw(rt, "timeout");
    }
}

/* ================================================================== */
/* values                                                              */
/* ================================================================== */

static jstr_t g_empty_jstr = { 0, { 0 } };

jval_t js_undef(void) { jval_t v; v.tag = JV_UNDEFINED; v.u.num = 0; return v; }
jval_t js_null(void) { jval_t v; v.tag = JV_NULL; v.u.num = 0; return v; }
jval_t js_bool(int b) { jval_t v; v.tag = JV_BOOL; v.u.b = b ? 1 : 0; return v; }
jval_t js_num(double d) { jval_t v; v.tag = JV_NUMBER; v.u.num = d; return v; }

static jstr_t* js_mkstr(bjs_runtime_t* rt, const char* s, size_t n) {
    if (!rt) return &g_empty_jstr;
    if (!s) { s = ""; n = 0; }
    if (n > 8u * 1024u * 1024u) { js_throw(rt, "string too long"); return &g_empty_jstr; }
    jstr_t* st = (jstr_t*)js_alloc(rt, sizeof(jstr_t) + n + 1);
    if (!st) return &g_empty_jstr;
    st->len = n;
    if (n) memcpy(st->data, s, n);
    st->data[n] = 0;
    return st;
}

jval_t js_str_len(bjs_runtime_t* rt, const char* s, size_t n) {
    jval_t v;
    v.tag = JV_STRING;
    v.u.str = js_mkstr(rt, s, n);
    return v;
}

jval_t js_str(bjs_runtime_t* rt, const char* s) {
    return js_str_len(rt, s ? s : "", s ? strlen(s) : 0);
}

jval_t js_obj(bjs_runtime_t* rt, const char* class_name) {
    jval_t v;
    v.tag = JV_OBJECT;
    v.u.obj = (jobj_t*)js_alloc(rt, sizeof(jobj_t));
    if (!v.u.obj) { v.tag = JV_UNDEFINED; v.u.num = 0; return v; }
    v.u.obj->class_name = class_name ? class_name : "Object";
    return v;
}

jval_t js_host_obj(bjs_runtime_t* rt, int host_kind, const char* class_name) {
    jval_t v = js_obj(rt, class_name);
    if (v.tag == JV_OBJECT) {
        v.u.obj->is_host = 1;
        v.u.obj->host_kind = (int8_t)host_kind;
    }
    return v;
}

jval_t js_array(bjs_runtime_t* rt) {
    jval_t v = js_obj(rt, "Array");
    if (v.tag == JV_OBJECT) {
        v.u.obj->is_array = 1;
        v.u.obj->length = 0;
    }
    return v;
}

jval_t js_native(bjs_runtime_t* rt, jnative_fn fn, const char* name) {
    jval_t v;
    v.tag = JV_FUNCTION;
    v.u.fn = (jfunc_t*)js_alloc(rt, sizeof(jfunc_t));
    if (!v.u.fn) { v.tag = JV_UNDEFINED; v.u.num = 0; return v; }
    v.u.fn->is_native = 1;
    v.u.fn->native = fn;
    v.u.fn->name = name ? name : "";
    return v;
}

void js_define_global(bjs_runtime_t* rt, const char* name, jval_t val) {
    js_set_global_val(rt, name, val);
}

int js_get_global(bjs_runtime_t* rt, const char* name, jval_t* out) {
    if (!rt || !name) return 0;
    for (jvar_t* v = rt->global ? rt->global->vars : NULL; v; v = v->next) {
        if (strcmp(v->name, name) == 0) { if (out) *out = v->val; return 1; }
    }
    return 0;
}

void js_set_global_val(bjs_runtime_t* rt, const char* name, jval_t val) {
    if (!rt || !name) return;
    if (!rt->global) rt->global = (jscope_t*)js_alloc(rt, sizeof(jscope_t));
    if (!rt->global) return;
    for (jvar_t* v = rt->global->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) { v->val = val; return; }
    }
    jvar_t* nv = (jvar_t*)js_alloc(rt, sizeof(jvar_t));
    if (!nv) return;
    size_t n = strlen(name);
    char* nm = (char*)js_alloc(rt, n + 1);
    if (!nm) return;
    memcpy(nm, name, n + 1);
    nv->name = nm;
    nv->val = val;
    nv->next = rt->global->vars;
    rt->global->vars = nv;
}

int js_truthy(jval_t v) {
    switch (v.tag) {
        case JV_UNDEFINED: case JV_NULL: return 0;
        case JV_BOOL: return v.u.b != 0;
        case JV_NUMBER: return v.u.num != 0.0 && v.u.num == v.u.num;
        case JV_STRING: return v.u.str && v.u.str->len > 0;
        default: return 1;
    }
}

int js_is_callable(jval_t v) { return v.tag == JV_FUNCTION && v.u.fn != NULL; }

static int js_str_to_num(const char* s, double* out) {
    if (!s) { *out = 0; return 0; }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') ++s;
    if (!*s) { *out = 0; return 0; }
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); ++s; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        double v = 0; int digits = 0;
        while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')) {
            int d = (*s >= '0' && *s <= '9') ? *s - '0' : ((*s >= 'a' && *s <= 'f') ? *s - 'a' + 10 : *s - 'A' + 10);
            v = v * 16 + d; s++; digits++;
        }
        while (*s == ' ') ++s;
        if (!digits || *s) { *out = 0.0 / 0.0; return 1; }
        *out = neg ? -v : v;
        return 1;
    }
    double v = 0; int digits = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; digits++; }
    if (*s == '.') {
        s++;
        double f = 0.1;
        while (*s >= '0' && *s <= '9') { v += (*s - '0') * f; f *= 0.1; s++; digits++; }
    }
    if (digits && (*s == 'e' || *s == 'E')) {
        const char* es = s;
        s++;
        int eneg = 0;
        if (*s == '+' || *s == '-') { eneg = (*s == '-'); s++; }
        int exp = 0, ed = 0;
        while (*s >= '0' && *s <= '9') { if (exp < 10000) exp = exp * 10 + (*s - '0'); s++; ed++; }
        if (!ed) s = es;
        else {
            while (exp-- > 0) { if (eneg) v /= 10.0; else v *= 10.0; }
        }
    }
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') ++s;
    if (!digits || *s) { *out = 0.0 / 0.0; return 1; }
    *out = neg ? -v : v;
    return 1;
}

double js_tonum(bjs_runtime_t* rt, jval_t v) {
    (void)rt;
    switch (v.tag) {
        case JV_UNDEFINED: return 0.0 / 0.0;
        case JV_NULL: return 0.0;
        case JV_BOOL: return v.u.b ? 1.0 : 0.0;
        case JV_NUMBER: return v.u.num;
        case JV_STRING: { double d; js_str_to_num(v.u.str ? v.u.str->data : "", &d); return d; }
        default: return 0.0 / 0.0;
    }
}

static void js_num_to_buf(double d, char* buf, size_t cap) {
    if (d != d) { snprintf(buf, cap, "NaN"); return; }
    if (d == 0) { snprintf(buf, cap, "0"); return; }
    if (d > 1e15 || d < -1e15) { snprintf(buf, cap, "%.15g", d); return; }
    long long iv = (long long)d;
    if ((double)iv == d) { snprintf(buf, cap, "%lld", iv); return; }
    snprintf(buf, cap, "%.12g", d);
}

static void js_join_into(bjs_runtime_t* rt, jobj_t* arr, const char* sep, char** out, size_t* out_len, size_t* out_cap);

jstr_t* js_tostr(bjs_runtime_t* rt, jval_t v) {
    char buf[64];
    switch (v.tag) {
        case JV_UNDEFINED: return js_mkstr(rt, "undefined", 9);
        case JV_NULL: return js_mkstr(rt, "null", 4);
        case JV_BOOL: return js_mkstr(rt, v.u.b ? "true" : "false", v.u.b ? 4 : 5);
        case JV_NUMBER: js_num_to_buf(v.u.num, buf, sizeof(buf)); return js_mkstr(rt, buf, strlen(buf));
        case JV_STRING: return v.u.str ? v.u.str : &g_empty_jstr;
        case JV_FUNCTION: {
            const char* nm = (v.u.fn && v.u.fn->name && v.u.fn->name[0]) ? v.u.fn->name : "";
            int n = snprintf(buf, sizeof(buf), "function %s() { [code] }", nm);
            return js_mkstr(rt, buf, n > 0 ? (size_t)n : 0);
        }
        case JV_OBJECT: {
            if (v.u.obj && v.u.obj->is_array) {
                char* out = NULL; size_t len = 0, cap = 0;
                js_join_into(rt, v.u.obj, ",", &out, &len, &cap);
                jstr_t* res = js_mkstr(rt, out ? out : "", len);
                free(out);
                return res;
            }
            return js_mkstr(rt, "[object Object]", 15);
        }
        default: return &g_empty_jstr;
    }
}

/* ================================================================== */
/* objects and properties                                              */
/* ================================================================== */

static jprop_t* obj_find_prop(jobj_t* obj, const char* key) {
    if (!obj || !key) return NULL;
    for (jprop_t* p = obj->props; p; p = p->next) {
        if (strcmp(p->key, key) == 0) return p;
    }
    return NULL;
}

void js_define_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t val) {
    if (!rt || !obj || !key) return;
    jprop_t* p = obj_find_prop(obj, key);
    if (!p) {
        p = (jprop_t*)js_alloc(rt, sizeof(jprop_t));
        if (!p) return;
        size_t n = strlen(key);
        char* k = (char*)js_alloc(rt, n + 1);
        if (!k) return;
        memcpy(k, key, n + 1);
        p->key = k;
        p->next = obj->props;
        obj->props = p;
    }
    p->val = val;
    if (obj->is_array) {
        /* keep array length in sync when defining numeric keys */
        if (strcmp(key, "length") != 0) {
            char* end = NULL;
            long idx = strtol(key, &end, 10);
            if (end && *end == 0 && idx >= 0 && idx < 1000000) {
                if (idx + 1 > obj->length) obj->length = (int)(idx + 1);
            }
        }
    }
}

static void obj_delete_prop(jobj_t* obj, const char* key) {
    jprop_t* prev = NULL;
    for (jprop_t* p = obj->props; p; prev = p, p = p->next) {
        if (strcmp(p->key, key) == 0) {
            if (prev) prev->next = p->next;
            else obj->props = p->next;
            return;
        }
    }
}

static int js_index_of_key(const char* key, int* out) {
    if (!key || !key[0]) return 0;
    if (key[0] == '0' && key[1] != 0) return 0;
    long v = 0;
    for (const char* p = key; *p; ++p) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (*p - '0');
        if (v > 1000000) return 0;
    }
    *out = (int)v;
    return 1;
}

/* built-in methods (defined below) */
static int js_builtin_method(bjs_runtime_t* rt, jval_t obj, const char* key, jval_t* out, int* handled);
static jval_t js_get_prop_obj(bjs_runtime_t* rt, jval_t obj, const char* key);

jval_t js_get_prop_vals(bjs_runtime_t* rt, jval_t obj, const char* key) {
    if (!rt || !key) return js_undef();
    if (obj.tag == JV_STRING) {
        int dummy = 0; jval_t out;
        if (js_builtin_method(rt, obj, key, &out, &dummy)) return out;
        return js_undef();
    }
    if (obj.tag == JV_OBJECT) return js_get_prop_obj(rt, obj, key);
    if (obj.tag == JV_UNDEFINED || obj.tag == JV_NULL) return js_undef();
    jval_t out; int h = 0;
    if (js_builtin_method(rt, obj, key, &out, &h) && h) return out;
    return js_undef();
}

static jval_t js_get_prop_obj(bjs_runtime_t* rt, jval_t obj, const char* key) {
    jobj_t* o = obj.u.obj;
    if (!o) return js_undef();
    jprop_t* p = obj_find_prop(o, key);
    if (p) return p->val;
    if (o->is_array) {
        if (strcmp(key, "length") == 0) return js_num((double)o->length);
        int idx;
        if (js_index_of_key(key, &idx)) {
            if (idx < o->length) {
                jprop_t* ep = obj_find_prop(o, key);
                return ep ? ep->val : js_undef();
            }
            return js_undef();
        }
    }
    if (o->is_host) {
        jval_t out;
        if (js_dom_get_prop(rt, o, key, &out)) return out;
    }
    jval_t out; int handled = 0;
    if (js_builtin_method(rt, obj, key, &out, &handled) && handled) return out;
    return js_undef();
}

int js_set_prop_vals(bjs_runtime_t* rt, jval_t obj, const char* key, jval_t val) {
    if (!rt || !key) return 0;
    if (obj.tag != JV_OBJECT || !obj.u.obj) return 0;
    jobj_t* o = obj.u.obj;
    if (o->is_host) {
        if (js_dom_set_prop(rt, o, key, val)) return 1;
    }
    if (o->is_array && strcmp(key, "length") == 0) {
        double n = js_tonum(rt, val);
        if (n < 0) n = 0;
        o->length = (int)n;
        return 1;
    }
    js_define_prop(rt, o, key, val);
    return 1;
}

/* ================================================================== */
/* lexer                                                               */
/* ================================================================== */

enum {
    TK_EOF = 0, TK_NUM, TK_STR, TK_IDENT,
    TK_VAR, TK_LET, TK_CONST, TK_FUNCTION, TK_RETURN, TK_IF, TK_ELSE, TK_FOR, TK_WHILE,
    TK_DO, TK_BREAK, TK_CONTINUE, TK_TRUE, TK_FALSE, TK_NULL, TK_UNDEFINED, TK_NEW,
    TK_TYPEOF, TK_THIS,
    TK_LPAREN, TK_RPAREN, TK_LBRACE, TK_RBRACE, TK_LBRACKET, TK_RBRACKET,
    TK_SEMI, TK_COMMA, TK_DOT, TK_COLON, TK_QUESTION,
    TK_ASSIGN, TK_EQ, TK_SEQ, TK_NE, TK_SNE, TK_LT, TK_LE, TK_GT, TK_GE,
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT, TK_NOT, TK_AND, TK_OR,
    TK_INC, TK_DEC, TK_ADD_ASSIGN, TK_SUB_ASSIGN, TK_MUL_ASSIGN, TK_DIV_ASSIGN, TK_MOD_ASSIGN
};

typedef struct jparser {
    bjs_runtime_t* rt;
    const char* src;
    size_t len, pos;
    int line;
    int tok;
    double num;
    jstr_t* str;
    int err;
} jparser_t;

static int lex_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$'; }
static int lex_digit(int c) { return c >= '0' && c <= '9'; }
static int lex_alnum(int c) { return lex_alpha(c) || lex_digit(c); }

static void perr(jparser_t* p, const char* msg) {
    if (p->err) return;
    p->err = 1;
    js_throwf(p->rt, "SyntaxError: %s (line %d)", msg, p->line);
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void p_next(jparser_t* p) {
    if (p->err) { p->tok = TK_EOF; return; }
    const char* s = p->src;
    size_t i = p->pos, n = p->len;
    for (;;) {
        while (i < n) {
            char c = s[i];
            if (c == '\n') { p->line++; i++; }
            else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') i++;
            else break;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '/') {
            i += 2;
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) { if (s[i] == '\n') p->line++; i++; }
            if (i + 1 < n) i += 2; else i = n;
            continue;
        }
        break;
    }
    if (i >= n) { p->pos = i; p->tok = TK_EOF; return; }
    char c = s[i];
    if (lex_alpha((unsigned char)c)) {
        size_t st = i;
        i++;
        while (i < n && lex_alnum((unsigned char)s[i])) i++;
        size_t ln = i - st;
        p->str = js_mkstr(p->rt, s + st, ln);
        if (p->rt->has_exception) { p->err = 1; p->tok = TK_EOF; return; }
        p->pos = i;
        const char* t = p->str->data;
        if (ln == 3 && !strcmp(t, "var")) p->tok = TK_VAR;
        else if (ln == 3 && !strcmp(t, "let")) p->tok = TK_LET;
        else if (ln == 5 && !strcmp(t, "const")) p->tok = TK_CONST;
        else if (ln == 8 && !strcmp(t, "function")) p->tok = TK_FUNCTION;
        else if (ln == 6 && !strcmp(t, "return")) p->tok = TK_RETURN;
        else if (ln == 2 && !strcmp(t, "if")) p->tok = TK_IF;
        else if (ln == 4 && !strcmp(t, "else")) p->tok = TK_ELSE;
        else if (ln == 3 && !strcmp(t, "for")) p->tok = TK_FOR;
        else if (ln == 5 && !strcmp(t, "while")) p->tok = TK_WHILE;
        else if (ln == 2 && !strcmp(t, "do")) p->tok = TK_DO;
        else if (ln == 5 && !strcmp(t, "break")) p->tok = TK_BREAK;
        else if (ln == 8 && !strcmp(t, "continue")) p->tok = TK_CONTINUE;
        else if (ln == 4 && !strcmp(t, "true")) p->tok = TK_TRUE;
        else if (ln == 5 && !strcmp(t, "false")) p->tok = TK_FALSE;
        else if (ln == 4 && !strcmp(t, "null")) p->tok = TK_NULL;
        else if (ln == 9 && !strcmp(t, "undefined")) p->tok = TK_UNDEFINED;
        else if (ln == 3 && !strcmp(t, "new")) p->tok = TK_NEW;
        else if (ln == 6 && !strcmp(t, "typeof")) p->tok = TK_TYPEOF;
        else if (ln == 4 && !strcmp(t, "this")) p->tok = TK_THIS;
        else p->tok = TK_IDENT;
        return;
    }
    if (lex_digit((unsigned char)c) || (c == '.' && i + 1 < n && lex_digit((unsigned char)s[i + 1]))) {
        double v = 0;
        int digits = 0;
        while (i < n && lex_digit((unsigned char)s[i])) { v = v * 10 + (s[i] - '0'); i++; digits++; }
        if (i < n && s[i] == '.') {
            i++;
            double f = 0.1;
            while (i < n && lex_digit((unsigned char)s[i])) { v += (s[i] - '0') * f; f *= 0.1; i++; digits++; }
        }
        if (digits && i < n && (s[i] == 'e' || s[i] == 'E')) {
            size_t save = i;
            i++;
            int neg = 0;
            if (i < n && (s[i] == '+' || s[i] == '-')) { neg = (s[i] == '-'); i++; }
            int exp = 0, ed = 0;
            while (i < n && lex_digit((unsigned char)s[i])) { if (exp < 1000) exp = exp * 10 + (s[i] - '0'); i++; ed++; }
            if (!ed) i = save;
            else while (exp-- > 0) { if (neg) v /= 10.0; else v *= 10.0; }
        }
        p->pos = i;
        p->num = v;
        p->tok = TK_NUM;
        return;
    }
    if (c == '"' || c == '\'' || c == '`') {
        char quote = c;
        i++;
        size_t maxlen = n - i + 2;
        char* buf = (char*)js_alloc(p->rt, maxlen);
        if (!buf) { p->err = 1; p->tok = TK_EOF; return; }
        size_t bl = 0;
        while (i < n && s[i] != quote) {
            char ch = s[i++];
            if (ch == '\\' && i < n) {
                char e = s[i++];
                switch (e) {
                    case 'n': buf[bl++] = '\n'; break;
                    case 'r': buf[bl++] = '\r'; break;
                    case 't': buf[bl++] = '\t'; break;
                    case 'b': buf[bl++] = '\b'; break;
                    case 'f': buf[bl++] = '\f'; break;
                    case '0': buf[bl++] = 0; break;
                    case 'x': {
                        if (i + 1 < n) {
                            int h1 = hexval((unsigned char)s[i]), h2 = hexval((unsigned char)s[i + 1]);
                            if (h1 >= 0 && h2 >= 0) { buf[bl++] = (char)((h1 << 4) | h2); i += 2; break; }
                        }
                        buf[bl++] = 'x';
                        break;
                    }
                    case 'u': {
                        if (i + 3 < n) {
                            int h1 = hexval((unsigned char)s[i]), h2 = hexval((unsigned char)s[i + 1]);
                            int h3 = hexval((unsigned char)s[i + 2]), h4 = hexval((unsigned char)s[i + 3]);
                            if (h1 >= 0 && h2 >= 0 && h3 >= 0 && h4 >= 0) {
                                uint32_t cp = (uint32_t)((h1 << 12) | (h2 << 8) | (h3 << 4) | h4);
                                i += 4;
                                if (cp < 0x80) buf[bl++] = (char)cp;
                                else if (cp < 0x800) {
                                    buf[bl++] = (char)(0xC0 | (cp >> 6));
                                    buf[bl++] = (char)(0x80 | (cp & 0x3F));
                                } else {
                                    buf[bl++] = (char)(0xE0 | (cp >> 12));
                                    buf[bl++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                    buf[bl++] = (char)(0x80 | (cp & 0x3F));
                                }
                                break;
                            }
                        }
                        buf[bl++] = 'u';
                        break;
                    }
                    default: buf[bl++] = e; break;
                }
            } else {
                if (ch == '\n') p->line++;
                buf[bl++] = ch;
            }
        }
        if (i < n) i++;
        p->pos = i;
        p->str = js_mkstr(p->rt, buf, bl);
        p->tok = p->rt->has_exception ? TK_EOF : TK_STR;
        if (p->rt->has_exception) p->err = 1;
        return;
    }
    /* operators */
    char c2 = (i + 1 < n) ? s[i + 1] : 0;
    char c3 = (i + 2 < n) ? s[i + 2] : 0;
    int tok = 0; size_t adv = 1;
    switch (c) {
        case '(': tok = TK_LPAREN; break;
        case ')': tok = TK_RPAREN; break;
        case '{': tok = TK_LBRACE; break;
        case '}': tok = TK_RBRACE; break;
        case '[': tok = TK_LBRACKET; break;
        case ']': tok = TK_RBRACKET; break;
        case ';': tok = TK_SEMI; break;
        case ',': tok = TK_COMMA; break;
        case ':': tok = TK_COLON; break;
        case '?': tok = TK_QUESTION; break;
        case '.':
            if (c2 == '.') { p->err = 1; js_throwf(p->rt, "SyntaxError: unexpected token (line %d)", p->line); return; }
            tok = TK_DOT; break;
        case '=':
            if (c2 == '=' && c3 == '=') { tok = TK_SEQ; adv = 3; }
            else if (c2 == '=') { tok = TK_EQ; adv = 2; }
            else { tok = TK_ASSIGN; }
            break;
        case '!':
            if (c2 == '=' && c3 == '=') { tok = TK_SNE; adv = 3; }
            else if (c2 == '=') { tok = TK_NE; adv = 2; }
            else { tok = TK_NOT; }
            break;
        case '<':
            if (c2 == '=') { tok = TK_LE; adv = 2; }
            else tok = TK_LT;
            break;
        case '>':
            if (c2 == '=') { tok = TK_GE; adv = 2; }
            else tok = TK_GT;
            break;
        case '+':
            if (c2 == '+') { tok = TK_INC; adv = 2; }
            else if (c2 == '=') { tok = TK_ADD_ASSIGN; adv = 2; }
            else tok = TK_PLUS;
            break;
        case '-':
            if (c2 == '-') { tok = TK_DEC; adv = 2; }
            else if (c2 == '=') { tok = TK_SUB_ASSIGN; adv = 2; }
            else tok = TK_MINUS;
            break;
        case '*':
            if (c2 == '=') { tok = TK_MUL_ASSIGN; adv = 2; }
            else tok = TK_STAR;
            break;
        case '/':
            if (c2 == '=') { tok = TK_DIV_ASSIGN; adv = 2; }
            else tok = TK_SLASH;
            break;
        case '%':
            if (c2 == '=') { tok = TK_MOD_ASSIGN; adv = 2; }
            else tok = TK_PERCENT;
            break;
        case '&':
            if (c2 == '&') { tok = TK_AND; adv = 2; }
            else { perr(p, "unexpected '&'"); return; }
            break;
        case '|':
            if (c2 == '|') { tok = TK_OR; adv = 2; }
            else { perr(p, "unexpected '|'"); return; }
            break;
        default:
            js_throwf(p->rt, "SyntaxError: unexpected character '%c' (line %d)", c, p->line);
            p->err = 1;
            return;
    }
    p->pos = i + adv;
    p->tok = tok;
}

/* ================================================================== */
/* parser                                                              */
/* ================================================================== */

static jast_t* pnode(jparser_t* p, int kind) {
    jast_t* n = (jast_t*)js_alloc(p->rt, sizeof(jast_t));
    if (!n) { p->err = 1; return NULL; }
    n->kind = (uint8_t)kind;
    return n;
}

static int p_accept(jparser_t* p, int tok) {
    if (p->tok == tok) { p_next(p); return 1; }
    return 0;
}

static int p_expect(jparser_t* p, int tok) {
    if (p->tok == tok) { p_next(p); return 1; }
    perr(p, "unexpected token");
    return 0;
}

static jast_t* parse_expression(jparser_t* p);
static jast_t* parse_assignment(jparser_t* p);
static jast_t* parse_statement(jparser_t* p);

static jast_t* parse_block(jparser_t* p) {
    jast_t* blk = pnode(p, J_BLOCK);
    if (!blk) return NULL;
    jast_t** tail = &blk->list;
    if (!p_expect(p, TK_LBRACE)) return blk;
    while (!p->err && p->tok != TK_RBRACE && p->tok != TK_EOF) {
        jast_t* st = parse_statement(p);
        if (!st) break;
        *tail = st;
        tail = &st->next;
    }
    p_expect(p, TK_RBRACE);
    return blk;
}

static jast_t* parse_function(jparser_t* p, int is_decl) {
    /* current token is TK_FUNCTION */
    p_next(p);
    jast_t* fn = pnode(p, J_FUNC);
    if (!fn) return NULL;
    if (p->tok == TK_IDENT) {
        fn->str = p->str;
        p_next(p);
    } else if (is_decl) {
        perr(p, "function name expected");
        return fn;
    }
    if (!p_expect(p, TK_LPAREN)) return fn;
    jast_t** ptail = &fn->list;
    while (!p->err && p->tok != TK_RPAREN && p->tok != TK_EOF) {
        if (p->tok != TK_IDENT) { perr(p, "parameter name expected"); return fn; }
        jast_t* prm = pnode(p, J_IDENT);
        if (!prm) return fn;
        prm->str = p->str;
        *ptail = prm;
        ptail = &prm->next;
        fn->nparams++;
        p_next(p);
        if (p->tok == TK_COMMA) p_next(p);
        else break;
    }
    if (!p_expect(p, TK_RPAREN)) return fn;
    if (p->tok != TK_LBRACE) { perr(p, "function body expected"); return fn; }
    fn->a = parse_block(p);
    return fn;
}

static jast_t* parse_primary(jparser_t* p) {
    jast_t* n = NULL;
    switch (p->tok) {
        case TK_NUM:
            n = pnode(p, J_NUM); if (!n) return NULL;
            n->num = p->num; p_next(p); return n;
        case TK_STR:
            n = pnode(p, J_STR); if (!n) return NULL;
            n->str = p->str; p_next(p); return n;
        case TK_TRUE: case TK_FALSE:
            n = pnode(p, J_BOOL); if (!n) return NULL;
            n->num = (p->tok == TK_TRUE) ? 1 : 0; p_next(p); return n;
        case TK_NULL:
            n = pnode(p, J_NULL); if (!n) return NULL; p_next(p); return n;
        case TK_UNDEFINED:
            n = pnode(p, J_UNDEF); if (!n) return NULL; p_next(p); return n;
        case TK_THIS:
            n = pnode(p, J_THIS); if (!n) return NULL; p_next(p); return n;
        case TK_IDENT:
            n = pnode(p, J_IDENT); if (!n) return NULL;
            n->str = p->str; p_next(p); return n;
        case TK_FUNCTION:
            return parse_function(p, 0);
        case TK_LPAREN:
            p_next(p);
            n = parse_expression(p);
            p_expect(p, TK_RPAREN);
            return n;
        case TK_LBRACKET: {
            p_next(p);
            n = pnode(p, J_ARRAY); if (!n) return NULL;
            jast_t** tail = &n->list;
            while (!p->err && p->tok != TK_RBRACKET && p->tok != TK_EOF) {
                jast_t* el = parse_assignment(p);
                if (!el) break;
                *tail = el; tail = &el->next;
                if (p->tok == TK_COMMA) p_next(p);
                else break;
            }
            p_expect(p, TK_RBRACKET);
            return n;
        }
        case TK_LBRACE: {
            p_next(p);
            n = pnode(p, J_OBJECT); if (!n) return NULL;
            jast_t** tail = &n->list;
            while (!p->err && p->tok != TK_RBRACE && p->tok != TK_EOF) {
                jstr_t* key = NULL;
                if (p->tok == TK_IDENT || p->tok == TK_STR) { key = p->str; p_next(p); }
                else if (p->tok == TK_NUM) {
                    char buf[48]; js_num_to_buf(p->num, buf, sizeof(buf));
                    key = js_mkstr(p->rt, buf, strlen(buf));
                    p_next(p);
                } else if (p->tok == TK_TRUE || p->tok == TK_FALSE || p->tok == TK_NULL || p->tok == TK_UNDEFINED) {
                    key = p->str; p_next(p);
                } else { perr(p, "object key expected"); return n; }
                jast_t* val = NULL;
                if (p_accept(p, TK_COLON)) val = parse_assignment(p);
                else if (p->tok == TK_LPAREN) {
                    /* method shorthand: key(params) { body } */
                    jast_t* fn = pnode(p, J_FUNC);
                    if (!fn) return n;
                    fn->str = key;
                    p_next(p);
                    jast_t** pt = &fn->list;
                    while (!p->err && p->tok != TK_RPAREN && p->tok != TK_EOF) {
                        if (p->tok != TK_IDENT) { perr(p, "parameter name expected"); break; }
                        jast_t* prm = pnode(p, J_IDENT); if (!prm) break;
                        prm->str = p->str; fn->nparams++;
                        *pt = prm; pt = &prm->next; p_next(p);
                        if (!p_accept(p, TK_COMMA)) break;
                    }
                    p_expect(p, TK_RPAREN);
                    if (p->tok == TK_LBRACE) fn->a = parse_block(p);
                    val = fn;
                } else { perr(p, "':' expected"); return n; }
                jast_t* prop = pnode(p, J_PROP);
                if (!prop) return n;
                prop->str = key;
                prop->a = val;
                *tail = prop; tail = &prop->next;
                if (p->tok == TK_COMMA) p_next(p);
                else break;
            }
            p_expect(p, TK_RBRACE);
            return n;
        }
        default:
            perr(p, "unexpected token in expression");
            return NULL;
    }
}

static jast_t* parse_member_calls(jparser_t* p) {
    jast_t* node = parse_primary(p);
    while (!p->err && node) {
        if (p->tok == TK_DOT) {
            p_next(p);
            if (p->tok != TK_IDENT) { perr(p, "property name expected"); return node; }
            jast_t* m = pnode(p, J_MEMBER);
            if (!m) return node;
            m->a = node;
            m->str = p->str;
            m->flags = 0;
            node = m;
            p_next(p);
        } else if (p->tok == TK_LBRACKET) {
            p_next(p);
            jast_t* idx = parse_expression(p);
            p_expect(p, TK_RBRACKET);
            jast_t* m = pnode(p, J_MEMBER);
            if (!m) return node;
            m->a = node;
            m->b = idx;
            m->flags = 1;
            node = m;
        } else if (p->tok == TK_LPAREN) {
            p_next(p);
            jast_t* call = pnode(p, J_CALL);
            if (!call) return node;
            call->a = node;
            jast_t** tail = &call->list;
            while (!p->err && p->tok != TK_RPAREN && p->tok != TK_EOF) {
                jast_t* arg = parse_assignment(p);
                if (!arg) break;
                *tail = arg; tail = &arg->next;
                if (p->tok == TK_COMMA) p_next(p);
                else break;
            }
            p_expect(p, TK_RPAREN);
            node = call;
        } else break;
    }
    return node;
}

static jast_t* parse_unary(jparser_t* p);

static jast_t* parse_postfix(jparser_t* p) {
    jast_t* node = parse_member_calls(p);
    while (!p->err && (p->tok == TK_INC || p->tok == TK_DEC)) {
        jast_t* u = pnode(p, J_UPDATE);
        if (!u) return node;
        u->a = node;
        u->op = (p->tok == TK_INC) ? OP_INC : OP_DEC;
        u->flags = 0;
        node = u;
        p_next(p);
    }
    return node;
}

static jast_t* parse_unary(jparser_t* p) {
    if (p->err) return NULL;
    switch (p->tok) {
        case TK_NOT: case TK_MINUS: case TK_PLUS: case TK_TYPEOF: {
            int tok = p->tok;
            p_next(p);
            jast_t* a = parse_unary(p);
            jast_t* n = pnode(p, J_UNARY);
            if (!n) return a;
            n->a = a;
            n->op = (tok == TK_NOT) ? OP_NOT : (tok == TK_MINUS) ? OP_NEG : (tok == TK_PLUS) ? OP_POS : OP_TYPEOF;
            return n;
        }
        case TK_INC: case TK_DEC: {
            int tok = p->tok;
            p_next(p);
            jast_t* a = parse_unary(p);
            jast_t* n = pnode(p, J_UPDATE);
            if (!n) return a;
            n->a = a;
            n->op = (tok == TK_INC) ? OP_INC : OP_DEC;
            n->flags = 1;
            return n;
        }
        case TK_NEW: {
            p_next(p);
            jast_t* callee = parse_member_calls(p);
            jast_t* n = pnode(p, J_NEW);
            if (!n) return callee;
            n->a = callee;
            /* member_calls already consumed call parentheses as a J_CALL; unwrap */
            if (callee && callee->kind == J_CALL) {
                n->a = callee->a;
                n->list = callee->list;
            }
            return n;
        }
        default:
            return parse_postfix(p);
    }
}

typedef struct { int tok; int op; } binop_t;

static int bin_prec(int tok) {
    switch (tok) {
        case TK_STAR: case TK_SLASH: case TK_PERCENT: return 6;
        case TK_PLUS: case TK_MINUS: return 5;
        case TK_LT: case TK_LE: case TK_GT: case TK_GE: return 4;
        case TK_EQ: case TK_NE: case TK_SEQ: case TK_SNE: return 3;
        case TK_AND: return 2;
        case TK_OR: return 1;
        default: return 0;
    }
}

static int bin_op(int tok) {
    switch (tok) {
        case TK_PLUS: return OP_ADD; case TK_MINUS: return OP_SUB;
        case TK_STAR: return OP_MUL; case TK_SLASH: return OP_DIV; case TK_PERCENT: return OP_MOD;
        case TK_LT: return OP_LT; case TK_LE: return OP_LE; case TK_GT: return OP_GT; case TK_GE: return OP_GE;
        case TK_EQ: return OP_EQ; case TK_NE: return OP_NE; case TK_SEQ: return OP_SEQ; case TK_SNE: return OP_SNE;
        case TK_AND: return OP_AND; case TK_OR: return OP_OR;
        default: return OP_NONE;
    }
}

static jast_t* parse_bin_rhs(jparser_t* p, int min_prec, jast_t* left) {
    while (!p->err) {
        int prec = bin_prec(p->tok);
        if (prec < min_prec) break;
        int tok = p->tok;
        p_next(p);
        jast_t* right = parse_unary(p);
        while (bin_prec(p->tok) > prec) {
            right = parse_bin_rhs(p, bin_prec(p->tok), right);
            if (!right || p->err) break;
        }
        jast_t* bin = pnode(p, J_BINARY);
        if (!bin) return left;
        bin->op = (uint8_t)bin_op(tok);
        bin->a = left;
        bin->b = right;
        left = bin;
    }
    return left;
}

static jast_t* parse_ternary(jparser_t* p) {
    jast_t* cond = parse_bin_rhs(p, 1, parse_unary(p));
    if (!p->err && p->tok == TK_QUESTION) {
        p_next(p);
        jast_t* then_e = parse_assignment(p);
        p_expect(p, TK_COLON);
        jast_t* else_e = parse_assignment(p);
        jast_t* t = pnode(p, J_TERNARY);
        if (!t) return cond;
        t->a = cond; t->b = then_e; t->c = else_e;
        return t;
    }
    return cond;
}

static jast_t* parse_assignment(jparser_t* p) {
    jast_t* left = parse_ternary(p);
    if (!p->err) {
        int op = OP_NONE;
        if (p->tok == TK_ASSIGN) op = OP_ASSIGN;
        else if (p->tok == TK_ADD_ASSIGN) op = OP_ADD_ASSIGN;
        else if (p->tok == TK_SUB_ASSIGN) op = OP_SUB_ASSIGN;
        else if (p->tok == TK_MUL_ASSIGN) op = OP_MUL_ASSIGN;
        else if (p->tok == TK_DIV_ASSIGN) op = OP_DIV_ASSIGN;
        else if (p->tok == TK_MOD_ASSIGN) op = OP_MOD_ASSIGN;
        if (op != OP_NONE) {
            p_next(p);
            jast_t* right = parse_assignment(p);
            jast_t* a = pnode(p, J_ASSIGN);
            if (!a) return left;
            a->op = (uint8_t)op;
            a->a = left;
            a->b = right;
            return a;
        }
    }
    return left;
}

static jast_t* parse_expression(jparser_t* p) {
    jast_t* first = parse_assignment(p);
    if (!p->err && p->tok == TK_COMMA) {
        jast_t* seq = pnode(p, J_SEQ);
        if (!seq) return first;
        jast_t** tail = &seq->list;
        *tail = first; tail = &first->next;
        while (!p->err && p->tok == TK_COMMA) {
            p_next(p);
            jast_t* e = parse_assignment(p);
            if (!e) break;
            *tail = e; tail = &e->next;
        }
        return seq;
    }
    return first;
}

static jast_t* parse_var_decl(jparser_t* p, int flags, int consume_semi) {
    p_next(p); /* var/let/const */
    jast_t* st = pnode(p, J_VAR);
    if (!st) return NULL;
    st->flags = (uint8_t)flags;
    jast_t** tail = &st->list;
    for (;;) {
        if (p->tok != TK_IDENT) { perr(p, "variable name expected"); return st; }
        jast_t* decl = pnode(p, J_IDENT);
        if (!decl) return st;
        decl->str = p->str;
        p_next(p);
        if (p->tok == TK_ASSIGN) {
            p_next(p);
            decl->a = parse_assignment(p);
        }
        *tail = decl; tail = &decl->next;
        if (p->tok == TK_COMMA) { p_next(p); continue; }
        break;
    }
    if (consume_semi) p_accept(p, TK_SEMI);
    return st;
}

static jast_t* parse_statement(jparser_t* p) {
    switch (p->tok) {
        case TK_LBRACE: return parse_block(p);
        case TK_VAR: return parse_var_decl(p, 0, 1);
        case TK_LET: return parse_var_decl(p, 1, 1);
        case TK_CONST: return parse_var_decl(p, 2, 1);
        case TK_FUNCTION: {
            jast_t* fn = parse_function(p, 1);
            jast_t* st = pnode(p, J_FUNC_DECL);
            if (!st) return fn;
            st->a = fn;
            return st;
        }
        case TK_IF: {
            p_next(p);
            jast_t* st = pnode(p, J_IF);
            if (!st) return NULL;
            p_expect(p, TK_LPAREN);
            st->a = parse_expression(p);
            p_expect(p, TK_RPAREN);
            st->b = parse_statement(p);
            if (p->tok == TK_ELSE) { p_next(p); st->c = parse_statement(p); }
            return st;
        }
        case TK_WHILE: {
            p_next(p);
            jast_t* st = pnode(p, J_WHILE);
            if (!st) return NULL;
            p_expect(p, TK_LPAREN);
            st->a = parse_expression(p);
            p_expect(p, TK_RPAREN);
            st->b = parse_statement(p);
            return st;
        }
        case TK_DO: {
            p_next(p);
            jast_t* st = pnode(p, J_DO);
            if (!st) return NULL;
            st->b = parse_statement(p);
            p_expect(p, TK_WHILE);
            p_expect(p, TK_LPAREN);
            st->a = parse_expression(p);
            p_expect(p, TK_RPAREN);
            p_accept(p, TK_SEMI);
            return st;
        }
        case TK_FOR: {
            p_next(p);
            jast_t* st = pnode(p, J_FOR);
            if (!st) return NULL;
            p_expect(p, TK_LPAREN);
            if (p->tok == TK_VAR || p->tok == TK_LET || p->tok == TK_CONST) {
                st->a = parse_var_decl(p, p->tok == TK_LET ? 1 : (p->tok == TK_CONST ? 2 : 0), 0);
            } else if (p->tok != TK_SEMI) {
                jast_t* es = pnode(p, J_EXPR_STMT);
                if (es) { es->a = parse_expression(p); st->a = es; }
            }
            p_expect(p, TK_SEMI);
            if (p->tok != TK_SEMI) st->b = parse_expression(p);
            p_expect(p, TK_SEMI);
            if (p->tok != TK_RPAREN) st->c = parse_expression(p);
            p_expect(p, TK_RPAREN);
            st->d = parse_statement(p);
            return st;
        }
        case TK_RETURN: {
            p_next(p);
            jast_t* st = pnode(p, J_RETURN);
            if (!st) return NULL;
            if (p->tok != TK_SEMI && p->tok != TK_RBRACE && p->tok != TK_EOF) st->a = parse_expression(p);
            p_accept(p, TK_SEMI);
            return st;
        }
        case TK_BREAK: {
            p_next(p);
            p_accept(p, TK_SEMI);
            return pnode(p, J_BREAK);
        }
        case TK_CONTINUE: {
            p_next(p);
            p_accept(p, TK_SEMI);
            return pnode(p, J_CONTINUE);
        }
        case TK_SEMI:
            p_next(p);
            return pnode(p, J_EMPTY);
        case TK_EOF:
            return NULL;
        default: {
            jast_t* st = pnode(p, J_EXPR_STMT);
            if (!st) return NULL;
            st->a = parse_expression(p);
            p_accept(p, TK_SEMI);
            return st;
        }
    }
}

jast_t* js_parse(bjs_runtime_t* rt, const char* code) {
    jparser_t p;
    memset(&p, 0, sizeof(p));
    p.rt = rt;
    p.src = code ? code : "";
    p.len = strlen(p.src);
    p.line = 1;
    p_next(&p);
    jast_t* prog = pnode(&p, J_BLOCK);
    if (!prog) return NULL;
    jast_t** tail = &prog->list;
    while (!p.err && p.tok != TK_EOF) {
        jast_t* st = parse_statement(&p);
        if (!st) break;
        *tail = st;
        tail = &st->next;
        if (p.err) break;
    }
    if (p.err) return NULL;
    return prog;
}

/* ================================================================== */
/* evaluator                                                           */
/* ================================================================== */

typedef struct jcomp {
    uint8_t type; /* 0 normal, 1 return, 2 break, 3 continue */
    jval_t val;
} jcomp_t;

static jval_t ev(bjs_runtime_t* rt, jast_t* n, jscope_t* scope);
static jcomp_t exec_stmt(bjs_runtime_t* rt, jast_t* n, jscope_t* scope);

static jscope_t* scope_new(bjs_runtime_t* rt, jscope_t* parent) {
    jscope_t* s = (jscope_t*)js_alloc(rt, sizeof(jscope_t));
    if (s) s->parent = parent;
    return s;
}

static jvar_t* scope_find_local(jscope_t* s, const char* name) {
    for (jvar_t* v = s ? s->vars : NULL; v; v = v->next) if (strcmp(v->name, name) == 0) return v;
    return NULL;
}

static void scope_declare(bjs_runtime_t* rt, jscope_t* scope, const char* name, jval_t val) {
    if (!rt || !scope || !name) return;
    jvar_t* existing = scope_find_local(scope, name);
    if (existing) { existing->val = val; return; }
    jvar_t* nv = (jvar_t*)js_alloc(rt, sizeof(jvar_t));
    if (!nv) return;
    size_t n = strlen(name);
    char* nm = (char*)js_alloc(rt, n + 1);
    if (!nm) return;
    memcpy(nm, name, n + 1);
    nv->name = nm;
    nv->val = val;
    nv->next = scope->vars;
    scope->vars = nv;
}

static int scope_get(bjs_runtime_t* rt, jscope_t* scope, const char* name, jval_t* out) {
    for (jscope_t* s = scope; s; s = s->parent) {
        jvar_t* v = scope_find_local(s, name);
        if (v) { if (out) *out = v->val; return 1; }
    }
    if (rt && rt->global) {
        jvar_t* v = scope_find_local(rt->global, name);
        if (v) { if (out) *out = v->val; return 1; }
    }
    return 0;
}

static void scope_set(bjs_runtime_t* rt, jscope_t* scope, const char* name, jval_t val) {
    for (jscope_t* s = scope; s; s = s->parent) {
        jvar_t* v = scope_find_local(s, name);
        if (v) { v->val = val; return; }
    }
    js_set_global_val(rt, name, val);
}

static int arg_count(jast_t* list) {
    int c = 0;
    for (jast_t* a = list; a; a = a->next) c++;
    return c;
}

static void eval_args(bjs_runtime_t* rt, jast_t* list, jscope_t* scope, jval_t* argv, int max, int* out_n) {
    int n = 0;
    for (jast_t* a = list; a && n < max; a = a->next) {
        argv[n++] = ev(rt, a, scope);
        if (rt->has_exception) break;
    }
    *out_n = n;
}

static void assign_ident(bjs_runtime_t* rt, jast_t* target, jscope_t* scope, jval_t val) {
    if (!target || target->kind != J_IDENT || !target->str) { js_throw(rt, "TypeError: invalid assignment"); return; }
    scope_set(rt, scope, target->str->data, val);
}

static jval_t eval_member_key(bjs_runtime_t* rt, jast_t* member, jscope_t* scope) {
    if (member->flags & 1) {
        jval_t k = ev(rt, member->b, scope);
        if (rt->has_exception) return js_undef();
        return js_str(rt, js_tostr(rt, k)->data);
    }
    return js_str(rt, member->str ? member->str->data : "");
}

static jval_t ev(bjs_runtime_t* rt, jast_t* n, jscope_t* scope) {
    js_step(rt);
    if (!n || rt->has_exception) return js_undef();
    if (rt->depth > 160) { js_throw(rt, "RangeError: maximum call stack size exceeded"); return js_undef(); }
    rt->depth++;
    jval_t result = js_undef();
    switch (n->kind) {
        case J_NUM: result = js_num(n->num); break;
        case J_STR: result = js_str_len(rt, n->str ? n->str->data : "", n->str ? n->str->len : 0); break;
        case J_BOOL: result = js_bool(n->num != 0); break;
        case J_NULL: result = js_null(); break;
        case J_UNDEF: result = js_undef(); break;
        case J_THIS: result = rt->this_val; break;
        case J_IDENT: {
            if (!scope_get(rt, scope, n->str ? n->str->data : "", &result)) {
                js_throwf(rt, "ReferenceError: %s is not defined", n->str ? n->str->data : "?");
                result = js_undef();
            }
            break;
        }
        case J_ARRAY: {
            result = js_array(rt);
            int i = 0;
            for (jast_t* el = n->list; el && !rt->has_exception; el = el->next, ++i) {
                jval_t v = ev(rt, el, scope);
                char key[24];
                snprintf(key, sizeof(key), "%d", i);
                js_set_prop_vals(rt, result, key, v);
            }
            break;
        }
        case J_OBJECT: {
            result = js_obj(rt, "Object");
            for (jast_t* p = n->list; p && !rt->has_exception; p = p->next) {
                if (p->kind != J_PROP) continue;
                jval_t v = ev(rt, p->a, scope);
                js_define_prop(rt, result.u.obj, p->str ? p->str->data : "", v);
            }
            break;
        }
        case J_FUNC: {
            jval_t fv;
            fv.tag = JV_FUNCTION;
            fv.u.fn = (jfunc_t*)js_alloc(rt, sizeof(jfunc_t));
            if (!fv.u.fn) { result = js_undef(); break; }
            fv.u.fn->body = n->a;
            fv.u.fn->params = n->list;
            fv.u.fn->nparams = n->nparams;
            fv.u.fn->closure = scope;
            fv.u.fn->name = n->str ? n->str->data : "";
            if (n->str) scope_declare(rt, scope, n->str->data, fv);
            result = fv;
            break;
        }
        case J_MEMBER: {
            jval_t obj = ev(rt, n->a, scope);
            if (rt->has_exception) break;
            jval_t keyv = eval_member_key(rt, n, scope);
            if (rt->has_exception) break;
            result = js_get_prop_vals(rt, obj, keyv.u.str ? keyv.u.str->data : "");
            break;
        }
        case J_CALL: {
            jval_t fn, thisv = js_undef();
            jast_t* callee = n->a;
            if (callee && callee->kind == J_MEMBER) {
                jval_t obj = ev(rt, callee->a, scope);
                if (rt->has_exception) break;
                jval_t keyv = eval_member_key(rt, callee, scope);
                if (rt->has_exception) break;
                fn = js_get_prop_vals(rt, obj, keyv.u.str ? keyv.u.str->data : "");
                thisv = obj;
            } else {
                fn = ev(rt, callee, scope);
            }
            if (rt->has_exception) break;
            int argc = arg_count(n->list);
            if (argc > 24) argc = 24;
            jval_t argv[24];
            int got = 0;
            eval_args(rt, n->list, scope, argv, argc, &got);
            if (rt->has_exception) break;
            result = js_call(rt, fn, thisv, got, argv);
            break;
        }
        case J_NEW: {
            jval_t fn = ev(rt, n->a, scope);
            if (rt->has_exception) break;
            int argc = arg_count(n->list);
            if (argc > 24) argc = 24;
            jval_t argv[24];
            int got = 0;
            eval_args(rt, n->list, scope, argv, argc, &got);
            if (rt->has_exception) break;
            jval_t thisobj = js_obj(rt, "Object");
            if (!js_is_callable(fn)) {
                js_throw(rt, "TypeError: not a constructor");
                break;
            }
            jval_t r = js_call(rt, fn, thisobj, got, argv);
            if (r.tag == JV_OBJECT || r.tag == JV_FUNCTION) result = r;
            else result = thisobj;
            break;
        }
        case J_UNARY: {
            if (n->op == OP_TYPEOF) {
                jval_t v;
                if (n->a && n->a->kind == J_IDENT) {
                    if (!scope_get(rt, scope, n->a->str ? n->a->str->data : "", &v)) v = js_undef();
                } else v = ev(rt, n->a, scope);
                const char* t = v.tag == JV_UNDEFINED ? "undefined" : v.tag == JV_NULL ? "object" :
                                v.tag == JV_BOOL ? "boolean" : v.tag == JV_NUMBER ? "number" :
                                v.tag == JV_STRING ? "string" : v.tag == JV_FUNCTION ? "function" : "object";
                result = js_str(rt, t);
                break;
            }
            jval_t v = ev(rt, n->a, scope);
            if (rt->has_exception) break;
            if (n->op == OP_NOT) result = js_bool(!js_truthy(v));
            else if (n->op == OP_NEG) result = js_num(-js_tonum(rt, v));
            else if (n->op == OP_POS) result = js_num(js_tonum(rt, v));
            break;
        }
        case J_BINARY: {
            if (n->op == OP_AND) {
                jval_t l = ev(rt, n->a, scope);
                if (!rt->has_exception && js_truthy(l)) result = ev(rt, n->b, scope);
                else result = l;
                break;
            }
            if (n->op == OP_OR) {
                jval_t l = ev(rt, n->a, scope);
                if (!rt->has_exception && !js_truthy(l)) result = ev(rt, n->b, scope);
                else result = l;
                break;
            }
            jval_t l = ev(rt, n->a, scope);
            if (rt->has_exception) break;
            jval_t r = ev(rt, n->b, scope);
            if (rt->has_exception) break;
            switch (n->op) {
                case OP_ADD:
                    if (l.tag == JV_STRING || r.tag == JV_STRING) {
                        jstr_t* ls = js_tostr(rt, l);
                        jstr_t* rs = js_tostr(rt, r);
                        size_t len = ls->len + rs->len;
                        char* tmp = (char*)js_alloc(rt, len + 1);
                        if (tmp) {
                            memcpy(tmp, ls->data, ls->len);
                            memcpy(tmp + ls->len, rs->data, rs->len);
                            tmp[len] = 0;
                            result = js_str_len(rt, tmp, len);
                        }
                    } else result = js_num(js_tonum(rt, l) + js_tonum(rt, r));
                    break;
                case OP_SUB: result = js_num(js_tonum(rt, l) - js_tonum(rt, r)); break;
                case OP_MUL: result = js_num(js_tonum(rt, l) * js_tonum(rt, r)); break;
                case OP_DIV: result = js_num(js_tonum(rt, l) / js_tonum(rt, r)); break;
                case OP_MOD: {
                    double a = js_tonum(rt, l), b = js_tonum(rt, r);
                    double q = a / b;
                    long long qi = (long long)q;
                    if ((double)qi > q) qi--;
                    result = js_num(a - b * (double)qi);
                    break;
                }
                case OP_EQ: result = js_bool(js_value_equal_loose(l, r)); break;
                case OP_NE: result = js_bool(!js_value_equal_loose(l, r)); break;
                case OP_SEQ: result = js_bool(js_value_equal_strict(l, r)); break;
                case OP_SNE: result = js_bool(!js_value_equal_strict(l, r)); break;
                case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
                    int cmp;
                    if (l.tag == JV_STRING && r.tag == JV_STRING) {
                        int c = strcmp(l.u.str->data, r.u.str->data);
                        cmp = c < 0 ? -1 : c > 0 ? 1 : 0;
                    } else {
                        double a = js_tonum(rt, l), b = js_tonum(rt, r);
                        if (a != a || b != b) { result = js_bool(0); break; }
                        cmp = a < b ? -1 : a > b ? 1 : 0;
                    }
                    int res = (n->op == OP_LT) ? cmp < 0 : (n->op == OP_LE) ? cmp <= 0 : (n->op == OP_GT) ? cmp > 0 : cmp >= 0;
                    result = js_bool(res);
                    break;
                }
                default: break;
            }
            break;
        }
        case J_ASSIGN: {
            jast_t* target = n->a;
            jval_t old = js_undef();
            int have_old = 0;
            if (target && target->kind == J_IDENT) {
                if (n->op != OP_ASSIGN) have_old = scope_get(rt, scope, target->str ? target->str->data : "", &old);
            } else if (target && target->kind == J_MEMBER) {
                if (n->op != OP_ASSIGN) {
                    jval_t obj = ev(rt, target->a, scope);
                    if (rt->has_exception) break;
                    jval_t k = eval_member_key(rt, target, scope);
                    if (rt->has_exception) break;
                    old = js_get_prop_vals(rt, obj, k.u.str ? k.u.str->data : "");
                    have_old = 1;
                }
            } else { js_throw(rt, "ReferenceError: invalid assignment target"); break; }
            jval_t val = ev(rt, n->b, scope);
            if (rt->has_exception) break;
            if (n->op != OP_ASSIGN) {
                int bop = n->op == OP_ADD_ASSIGN ? OP_ADD : n->op == OP_SUB_ASSIGN ? OP_SUB :
                          n->op == OP_MUL_ASSIGN ? OP_MUL : n->op == OP_DIV_ASSIGN ? OP_DIV : OP_MOD;
                jast_t fake;
                memset(&fake, 0, sizeof(fake));
                fake.kind = J_BINARY;
                fake.op = (uint8_t)bop;
                /* perform compound operation directly */
                if (bop == OP_ADD && (old.tag == JV_STRING || val.tag == JV_STRING)) {
                    jstr_t* ls = js_tostr(rt, old);
                    jstr_t* rs = js_tostr(rt, val);
                    size_t len = ls->len + rs->len;
                    char* tmp = (char*)js_alloc(rt, len + 1);
                    if (tmp) {
                        memcpy(tmp, ls->data, ls->len);
                        memcpy(tmp + ls->len, rs->data, rs->len);
                        tmp[len] = 0;
                        val = js_str_len(rt, tmp, len);
                    }
                } else {
                    double a = js_tonum(rt, old), b = js_tonum(rt, val);
                    double r = bop == OP_ADD ? a + b : bop == OP_SUB ? a - b : bop == OP_MUL ? a * b : bop == OP_DIV ? a / b : 0;
                    if (bop == OP_MOD) {
                        double q = a / b; long long qi = (long long)q; if ((double)qi > q) qi--;
                        r = a - b * (double)qi;
                    }
                    val = js_num(r);
                }
                (void)have_old;
            }
            if (target->kind == J_IDENT) assign_ident(rt, target, scope, val);
            else {
                jval_t obj = ev(rt, target->a, scope);
                if (rt->has_exception) break;
                jval_t k = eval_member_key(rt, target, scope);
                if (rt->has_exception) break;
                js_set_prop_vals(rt, obj, k.u.str ? k.u.str->data : "", val);
            }
            result = val;
            break;
        }
        case J_UPDATE: {
            jast_t* target = n->a;
            jval_t old;
            if (target && target->kind == J_IDENT) {
                if (!scope_get(rt, scope, target->str ? target->str->data : "", &old)) {
                    js_throwf(rt, "ReferenceError: %s is not defined", target->str ? target->str->data : "?");
                    break;
                }
                double v = js_tonum(rt, old) + (n->op == OP_INC ? 1 : -1);
                jval_t nv = js_num(v);
                assign_ident(rt, target, scope, nv);
                result = (n->flags & 1) ? nv : js_num(js_tonum(rt, old));
            } else if (target && target->kind == J_MEMBER) {
                jval_t obj = ev(rt, target->a, scope);
                if (rt->has_exception) break;
                jval_t k = eval_member_key(rt, target, scope);
                if (rt->has_exception) break;
                old = js_get_prop_vals(rt, obj, k.u.str ? k.u.str->data : "");
                double v = js_tonum(rt, old) + (n->op == OP_INC ? 1 : -1);
                jval_t nv = js_num(v);
                js_set_prop_vals(rt, obj, k.u.str ? k.u.str->data : "", nv);
                result = (n->flags & 1) ? nv : js_num(js_tonum(rt, old));
            } else { js_throw(rt, "ReferenceError: invalid update target"); }
            break;
        }
        case J_TERNARY: {
            jval_t cond = ev(rt, n->a, scope);
            if (!rt->has_exception) result = ev(rt, js_truthy(cond) ? n->b : n->c, scope);
            break;
        }
        case J_SEQ: {
            for (jast_t* e = n->list; e && !rt->has_exception; e = e->next) result = ev(rt, e, scope);
            break;
        }
        default:
            result = js_undef();
            break;
    }
    rt->depth--;
    return result;
}

static jcomp_t comp_normal(void) { jcomp_t c; c.type = 0; c.val = js_undef(); return c; }
static jcomp_t comp_val(int type, jval_t v) { jcomp_t c; c.type = (uint8_t)type; c.val = v; return c; }

static jcomp_t exec_stmt(bjs_runtime_t* rt, jast_t* n, jscope_t* scope) {
    js_step(rt);
    if (!n || rt->has_exception) return comp_normal();
    if (rt->depth > 160) { js_throw(rt, "RangeError: maximum call stack size exceeded"); return comp_normal(); }
    switch (n->kind) {
        case J_BLOCK: {
            for (jast_t* st = n->list; st; st = st->next) {
                jcomp_t c = exec_stmt(rt, st, scope);
                if (c.type != 0 || rt->has_exception) return c;
            }
            return comp_normal();
        }
        case J_EMPTY: return comp_normal();
        case J_EXPR_STMT:
            ev(rt, n->a, scope);
            return comp_normal();
        case J_VAR: {
            for (jast_t* d = n->list; d; d = d->next) {
                if (d->kind != J_IDENT) continue;
                jval_t v = d->a ? ev(rt, d->a, scope) : js_undef();
                if (rt->has_exception) return comp_normal();
                scope_declare(rt, scope, d->str ? d->str->data : "", v);
            }
            return comp_normal();
        }
        case J_FUNC_DECL: {
            jast_t* fn = n->a;
            if (!fn) return comp_normal();
            jast_t tmp = *fn;
            tmp.kind = J_FUNC;
            tmp.next = NULL;
            jval_t fv = ev(rt, &tmp, scope);
            if (!rt->has_exception && fn->str) scope_declare(rt, scope, fn->str->data, fv);
            return comp_normal();
        }
        case J_IF: {
            jval_t cond = ev(rt, n->a, scope);
            if (rt->has_exception) return comp_normal();
            if (js_truthy(cond)) return exec_stmt(rt, n->b, scope);
            if (n->c) return exec_stmt(rt, n->c, scope);
            return comp_normal();
        }
        case J_WHILE: {
            for (;;) {
                jval_t cond = ev(rt, n->a, scope);
                if (rt->has_exception || !js_truthy(cond)) break;
                jcomp_t c = exec_stmt(rt, n->b, scope);
                if (rt->has_exception) break;
                if (c.type == 1) return c;
                if (c.type == 2) break;
            }
            return comp_normal();
        }
        case J_DO: {
            for (;;) {
                jcomp_t c = exec_stmt(rt, n->b, scope);
                if (rt->has_exception) break;
                if (c.type == 1) return c;
                if (c.type == 2) break;
                jval_t cond = ev(rt, n->a, scope);
                if (rt->has_exception || !js_truthy(cond)) break;
            }
            return comp_normal();
        }
        case J_FOR: {
            if (n->a) {
                jcomp_t c = exec_stmt(rt, n->a, scope);
                (void)c;
                if (rt->has_exception) return comp_normal();
            }
            for (;;) {
                if (n->b) {
                    jval_t cond = ev(rt, n->b, scope);
                    if (rt->has_exception || !js_truthy(cond)) break;
                }
                jcomp_t c = exec_stmt(rt, n->d, scope);
                if (rt->has_exception) break;
                if (c.type == 1) return c;
                if (c.type == 2) break;
                if (n->c) { ev(rt, n->c, scope); if (rt->has_exception) break; }
            }
            return comp_normal();
        }
        case J_RETURN: {
            jval_t v = n->a ? ev(rt, n->a, scope) : js_undef();
            return comp_val(1, v);
        }
        case J_BREAK: return comp_val(2, js_undef());
        case J_CONTINUE: return comp_val(3, js_undef());
        default:
            return comp_normal();
    }
}

jval_t js_call(bjs_runtime_t* rt, jval_t fn, jval_t thisv, int argc, jval_t* argv) {
    if (!rt || !js_is_callable(fn)) { js_throw(rt, "TypeError: value is not a function"); return js_undef(); }
    if (rt->depth > 160) { js_throw(rt, "RangeError: maximum call stack size exceeded"); return js_undef(); }
    rt->depth++;
    jval_t result = js_undef();
    jfunc_t* f = fn.u.fn;
    if (f->is_native) {
        jval_t saved_this = rt->this_val;
        rt->this_val = thisv;
        if (f->native) result = f->native(rt, thisv, argc, argv);
        rt->this_val = saved_this;
    } else {
        jscope_t* sc = scope_new(rt, f->closure);
        if (!sc) { rt->depth--; return js_undef(); }
        int i = 0;
        for (jast_t* prm = f->params; prm && i < argc; prm = prm->next, ++i) {
            scope_declare(rt, sc, prm->str ? prm->str->data : "", argv[i]);
        }
        jval_t saved_this = rt->this_val;
        jval_t saved_global_this = rt->this_val;
        rt->this_val = thisv;
        if (f->body) {
            jcomp_t c = exec_stmt(rt, f->body, sc);
            if (c.type == 1) result = c.val;
        }
        rt->this_val = saved_this;
        (void)saved_global_this;
    }
    rt->depth--;
    return result;
}

jval_t js_exec_program(bjs_runtime_t* rt, jast_t* stmts) {
    if (!rt || !stmts) return js_undef();
    if (!rt->global) rt->global = scope_new(rt, NULL);
    exec_stmt(rt, stmts, rt->global);
    return js_undef();
}

/* ================================================================== */
/* equality                                                            */
/* ================================================================== */

int js_value_equal_strict(jval_t a, jval_t b) {
    if (a.tag != b.tag) return 0;
    switch (a.tag) {
        case JV_UNDEFINED: case JV_NULL: return 1;
        case JV_BOOL: return a.u.b == b.u.b;
        case JV_NUMBER: return a.u.num == b.u.num;
        case JV_STRING: {
            if (!a.u.str || !b.u.str) return a.u.str == b.u.str;
            return a.u.str->len == b.u.str->len && memcmp(a.u.str->data, b.u.str->data, a.u.str->len) == 0;
        }
        default: return a.u.obj == b.u.obj;
    }
}

int js_value_equal_loose(jval_t a, jval_t b) {
    if (a.tag == b.tag) return js_value_equal_strict(a, b);
    if ((a.tag == JV_NULL && b.tag == JV_UNDEFINED) || (a.tag == JV_UNDEFINED && b.tag == JV_NULL)) return 1;
    if (a.tag == JV_NUMBER && b.tag == JV_STRING) { double d; js_str_to_num(b.u.str ? b.u.str->data : "", &d); return a.u.num == d; }
    if (a.tag == JV_STRING && b.tag == JV_NUMBER) { double d; js_str_to_num(a.u.str ? a.u.str->data : "", &d); return b.u.num == d; }
    if (a.tag == JV_BOOL) { jval_t n = js_num(a.u.b ? 1 : 0); return js_value_equal_loose(n, b); }
    if (b.tag == JV_BOOL) { jval_t n = js_num(b.u.b ? 1 : 0); return js_value_equal_loose(a, n); }
    return 0;
}

/* ================================================================== */
/* built-in methods and functions                                      */
/* ================================================================== */

static jval_t mkstr_ret(bjs_runtime_t* rt, const char* s, size_t n) { return js_str_len(rt, s, n); }

static jval_t m_arr_push(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return js_undef();
    jobj_t* a = thisv.u.obj;
    for (int i = 0; i < argc; ++i) {
        char key[24];
        snprintf(key, sizeof(key), "%d", a->length);
        js_set_prop_vals(rt, thisv, key, argv[i]);
    }
    return js_num((double)a->length);
}

static jval_t m_arr_pop(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return js_undef();
    jobj_t* a = thisv.u.obj;
    if (a->length <= 0) return js_undef();
    char key[24];
    snprintf(key, sizeof(key), "%d", a->length - 1);
    jval_t v = js_get_prop_obj(rt, thisv, key);
    a->length--;
    obj_delete_prop(a, key);
    return v;
}

static jval_t m_arr_join(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return js_str(rt, "");
    const char* sep = (argc > 0) ? js_tostr(rt, argv[0])->data : ",";
    char* out = NULL; size_t len = 0, cap = 0;
    js_join_into(rt, thisv.u.obj, sep, &out, &len, &cap);
    jval_t r = mkstr_ret(rt, out ? out : "", len);
    free(out);
    return r;
}

static void js_append_buf(char** buf, size_t* len, size_t* cap, const char* s, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        while (nc < *len + n + 1) nc *= 2;
        char* nb = (char*)realloc(*buf, nc);
        if (!nb) return;
        *buf = nb; *cap = nc;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
}

static void js_join_into(bjs_runtime_t* rt, jobj_t* arr, const char* sep, char** out, size_t* out_len, size_t* out_cap) {
    for (int i = 0; i < arr->length; ++i) {
        if (i > 0) js_append_buf(out, out_len, out_cap, sep, strlen(sep));
        char key[24];
        snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(arr, key);
        jval_t v = p ? p->val : js_undef();
        if (v.tag == JV_UNDEFINED || v.tag == JV_NULL) continue;
        jstr_t* s = js_tostr(rt, v);
        js_append_buf(out, out_len, out_cap, s->data, s->len);
        if (rt->has_exception) break;
    }
}

static jval_t m_arr_indexOf(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt;
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return js_num(-1);
    jobj_t* a = thisv.u.obj;
    jval_t needle = argc > 0 ? argv[0] : js_undef();
    for (int i = 0; i < a->length; ++i) {
        char key[24]; snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(a, key);
        if (p && js_value_equal_strict(p->val, needle)) return js_num((double)i);
    }
    return js_num(-1);
}

static jval_t m_arr_forEach(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array || argc < 1) return js_undef();
    jobj_t* a = thisv.u.obj;
    for (int i = 0; i < a->length && !rt->has_exception; ++i) {
        char key[24]; snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(a, key);
        jval_t args[3];
        args[0] = p ? p->val : js_undef();
        args[1] = js_num((double)i);
        args[2] = thisv;
        js_call(rt, argv[0], js_undef(), 3, args);
    }
    return js_undef();
}

static jval_t m_arr_map(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array || argc < 1) return js_undef();
    jobj_t* a = thisv.u.obj;
    jval_t res = js_array(rt);
    for (int i = 0; i < a->length && !rt->has_exception; ++i) {
        char key[24]; snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(a, key);
        jval_t args[3];
        args[0] = p ? p->val : js_undef();
        args[1] = js_num((double)i);
        args[2] = thisv;
        jval_t r = js_call(rt, argv[0], js_undef(), 3, args);
        char okey[24]; snprintf(okey, sizeof(okey), "%d", i);
        js_set_prop_vals(rt, res, okey, r);
    }
    return res;
}

static jval_t m_arr_filter(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array || argc < 1) return js_undef();
    jobj_t* a = thisv.u.obj;
    jval_t res = js_array(rt);
    int outn = 0;
    for (int i = 0; i < a->length && !rt->has_exception; ++i) {
        char key[24]; snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(a, key);
        jval_t args[3];
        args[0] = p ? p->val : js_undef();
        args[1] = js_num((double)i);
        args[2] = thisv;
        jval_t r = js_call(rt, argv[0], js_undef(), 3, args);
        if (js_truthy(r)) {
            char okey[24]; snprintf(okey, sizeof(okey), "%d", outn++);
            js_set_prop_vals(rt, res, okey, args[0]);
        }
    }
    return res;
}

static jval_t m_arr_slice(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return js_undef();
    jobj_t* a = thisv.u.obj;
    int n = a->length;
    int start = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    int end = argc > 1 ? (int)js_tonum(rt, argv[1]) : n;
    if (start < 0) start += n;
    if (end < 0) end += n;
    if (start < 0) start = 0;
    if (end > n) end = n;
    jval_t res = js_array(rt);
    int outn = 0;
    for (int i = start; i < end; ++i) {
        char key[24]; snprintf(key, sizeof(key), "%d", i);
        jprop_t* p = obj_find_prop(a, key);
        char okey[24]; snprintf(okey, sizeof(okey), "%d", outn++);
        js_set_prop_vals(rt, res, okey, p ? p->val : js_undef());
    }
    return res;
}

static jval_t m_arr_reverse(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    if (thisv.tag != JV_OBJECT || !thisv.u.obj || !thisv.u.obj->is_array) return thisv;
    jobj_t* a = thisv.u.obj;
    for (int i = 0; i < a->length / 2; ++i) {
        char k1[24], k2[24];
        snprintf(k1, sizeof(k1), "%d", i);
        snprintf(k2, sizeof(k2), "%d", a->length - 1 - i);
        jprop_t* p1 = obj_find_prop(a, k1);
        jprop_t* p2 = obj_find_prop(a, k2);
        jval_t v1 = p1 ? p1->val : js_undef();
        jval_t v2 = p2 ? p2->val : js_undef();
        js_set_prop_vals(rt, thisv, k1, v2);
        js_set_prop_vals(rt, thisv, k2, v1);
    }
    return thisv;
}

/* ---- string methods ---- */

static jval_t m_str_charAt(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    int idx = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    if (idx < 0 || (size_t)idx >= s->len) return js_str(rt, "");
    return js_str_len(rt, s->data + idx, 1);
}

static jval_t m_str_charCodeAt(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    int idx = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    if (idx < 0 || (size_t)idx >= s->len) return js_num(0.0 / 0.0);
    return js_num((double)(unsigned char)s->data[idx]);
}

static jval_t m_str_indexOf(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    jstr_t* n = js_tostr(rt, argc > 0 ? argv[0] : js_undef());
    int from = argc > 1 ? (int)js_tonum(rt, argv[1]) : 0;
    if (from < 0) from = 0;
    if (n->len == 0) return js_num((double)(from <= (int)s->len ? from : (int)s->len));
    for (size_t i = (size_t)from; i + n->len <= s->len; ++i) {
        if (memcmp(s->data + i, n->data, n->len) == 0) return js_num((double)i);
    }
    return js_num(-1);
}

static jval_t m_str_substring(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    int a = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    int b = argc > 1 ? (int)js_tonum(rt, argv[1]) : (int)s->len;
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a > (int)s->len) a = (int)s->len;
    if (b > (int)s->len) b = (int)s->len;
    if (a > b) { int t = a; a = b; b = t; }
    return js_str_len(rt, s->data + a, (size_t)(b - a));
}

static jval_t m_str_slice(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    int n = (int)s->len;
    int a = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    int b = argc > 1 ? (int)js_tonum(rt, argv[1]) : n;
    if (a < 0) a += n;
    if (b < 0) b += n;
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (a > b) return js_str(rt, "");
    return js_str_len(rt, s->data + a, (size_t)(b - a));
}

static jval_t m_str_substr(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    int n = (int)s->len;
    int a = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    int l = argc > 1 ? (int)js_tonum(rt, argv[1]) : n - a;
    if (a < 0) a += n;
    if (a < 0) a = 0;
    if (a > n) a = n;
    if (l < 0) l = 0;
    if (a + l > n) l = n - a;
    return js_str_len(rt, s->data + a, (size_t)l);
}

static jval_t m_str_case_impl(bjs_runtime_t* rt, jval_t thisv, int upper) {
    jstr_t* s = js_tostr(rt, thisv);
    char* tmp = (char*)js_alloc(rt, s->len + 1);
    if (!tmp) return js_str(rt, "");
    for (size_t i = 0; i < s->len; ++i) {
        char c = s->data[i];
        if (upper && c >= 'a' && c <= 'z') c = (char)(c - 32);
        else if (!upper && c >= 'A' && c <= 'Z') c = (char)(c + 32);
        tmp[i] = c;
    }
    tmp[s->len] = 0;
    return js_str_len(rt, tmp, s->len);
}
static jval_t m_str_upper(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    return m_str_case_impl(rt, thisv, 1);
}
static jval_t m_str_lower(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    return m_str_case_impl(rt, thisv, 0);
}

static int is_js_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static jval_t m_str_trim(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    jstr_t* s = js_tostr(rt, thisv);
    size_t a = 0, b = s->len;
    while (a < b && is_js_space(s->data[a])) ++a;
    while (b > a && is_js_space(s->data[b - 1])) --b;
    return js_str_len(rt, s->data + a, b - a);
}

static jval_t m_str_split(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    jval_t res = js_array(rt);
    int idx = 0;
    if (argc == 0) {
        js_set_prop_vals(rt, res, "0", js_str_len(rt, s->data, s->len));
        return res;
    }
    jstr_t* sep = js_tostr(rt, argv[0]);
    if (sep->len == 0) {
        for (size_t i = 0; i < s->len; ++i) {
            char key[24]; snprintf(key, sizeof(key), "%d", idx++);
            js_set_prop_vals(rt, res, key, js_str_len(rt, s->data + i, 1));
        }
        return res;
    }
    size_t start = 0, i = 0;
    while (i + sep->len <= s->len) {
        if (memcmp(s->data + i, sep->data, sep->len) == 0) {
            char key[24]; snprintf(key, sizeof(key), "%d", idx++);
            js_set_prop_vals(rt, res, key, js_str_len(rt, s->data + start, i - start));
            i += sep->len;
            start = i;
        } else ++i;
    }
    char key[24]; snprintf(key, sizeof(key), "%d", idx++);
    js_set_prop_vals(rt, res, key, js_str_len(rt, s->data + start, s->len - start));
    return res;
}

static jval_t m_str_replace(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    jstr_t* find = argc > 0 ? js_tostr(rt, argv[0]) : &g_empty_jstr;
    jstr_t* rep = argc > 1 ? js_tostr(rt, argv[1]) : &g_empty_jstr;
    if (find->len == 0) return mkstr_ret(rt, s->data, s->len);
    size_t pos = (size_t)-1;
    for (size_t i = 0; i + find->len <= s->len; ++i) {
        if (memcmp(s->data + i, find->data, find->len) == 0) { pos = i; break; }
    }
    if (pos == (size_t)-1) return mkstr_ret(rt, s->data, s->len);
    size_t nl = s->len - find->len + rep->len;
    char* tmp = (char*)js_alloc(rt, nl + 1);
    if (!tmp) return js_str(rt, "");
    memcpy(tmp, s->data, pos);
    memcpy(tmp + pos, rep->data, rep->len);
    memcpy(tmp + pos + rep->len, s->data + pos + find->len, s->len - pos - find->len);
    tmp[nl] = 0;
    return js_str_len(rt, tmp, nl);
}

static jval_t m_str_starts(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    jstr_t* p = argc > 0 ? js_tostr(rt, argv[0]) : &g_empty_jstr;
    return js_bool(p->len <= s->len && memcmp(s->data, p->data, p->len) == 0);
}
static jval_t m_str_ends(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jstr_t* s = js_tostr(rt, thisv);
    jstr_t* p = argc > 0 ? js_tostr(rt, argv[0]) : &g_empty_jstr;
    return js_bool(p->len <= s->len && memcmp(s->data + s->len - p->len, p->data, p->len) == 0);
}
static jval_t m_str_includes(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    jval_t r = m_str_indexOf(rt, thisv, argc, argv);
    return js_bool(r.u.num >= 0);
}

static jval_t m_str_toString(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    return mkstr_ret(rt, js_tostr(rt, thisv)->data, js_tostr(rt, thisv)->len);
}

static jval_t m_num_toFixed(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    double v = js_tonum(rt, thisv);
    int digits = argc > 0 ? (int)js_tonum(rt, argv[0]) : 0;
    if (digits < 0) digits = 0;
    if (digits > 10) digits = 10;
    char buf[80];
    snprintf(buf, sizeof(buf), "%.*f", digits, v);
    return js_str(rt, buf);
}

static jval_t m_num_toString(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)argc; (void)argv;
    char buf[64];
    js_num_to_buf(js_tonum(rt, thisv), buf, sizeof(buf));
    return js_str(rt, buf);
}

static jval_t m_fn_call(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (!js_is_callable(thisv)) return js_undef();
    jval_t this_arg = argc > 0 ? argv[0] : js_undef();
    return js_call(rt, thisv, this_arg, argc > 0 ? argc - 1 : 0, argc > 0 ? argv + 1 : NULL);
}

static jval_t m_fn_apply(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    if (!js_is_callable(thisv)) return js_undef();
    jval_t this_arg = argc > 0 ? argv[0] : js_undef();
    jval_t arr = argc > 1 ? argv[1] : js_undef();
    jval_t cargs[16];
    int n = 0;
    if (arr.tag == JV_OBJECT && arr.u.obj && arr.u.obj->is_array) {
        for (int i = 0; i < arr.u.obj->length && n < 16; ++i) {
            char key[24]; snprintf(key, sizeof(key), "%d", i);
            cargs[n++] = js_get_prop_obj(rt, arr, key);
        }
    }
    return js_call(rt, thisv, this_arg, n, cargs);
}

typedef struct method_entry { const char* name; jnative_fn fn; } method_entry_t;

static const method_entry_t g_array_methods[] = {
    {"push", m_arr_push}, {"pop", m_arr_pop}, {"join", m_arr_join}, {"indexOf", m_arr_indexOf},
    {"forEach", m_arr_forEach}, {"map", m_arr_map}, {"filter", m_arr_filter}, {"slice", m_arr_slice},
    {"reverse", m_arr_reverse}, {"toString", m_arr_join}, {NULL, NULL}
};
static const method_entry_t g_string_methods[] = {
    {"charAt", m_str_charAt}, {"charCodeAt", m_str_charCodeAt}, {"indexOf", m_str_indexOf},
    {"substring", m_str_substring}, {"slice", m_str_slice}, {"substr", m_str_substr},
    {"toUpperCase", m_str_upper}, {"toLowerCase", m_str_lower}, {"trim", m_str_trim},
    {"split", m_str_split}, {"replace", m_str_replace}, {"startsWith", m_str_starts},
    {"endsWith", m_str_ends}, {"includes", m_str_includes}, {"toString", m_str_toString},
    {NULL, NULL}
};
static const method_entry_t g_number_methods[] = {
    {"toFixed", m_num_toFixed}, {"toString", m_num_toString}, {NULL, NULL}
};
static const method_entry_t g_function_methods[] = {
    {"call", m_fn_call}, {"apply", m_fn_apply}, {NULL, NULL}
};

static int js_builtin_method(bjs_runtime_t* rt, jval_t obj, const char* key, jval_t* out, int* handled) {
    if (!rt || !key) return 0;
    const method_entry_t* tab = NULL;
    if (obj.tag == JV_OBJECT && obj.u.obj) {
        if (obj.u.obj->is_array) {
            if (strcmp(key, "length") == 0) { *out = js_num((double)obj.u.obj->length); *handled = 1; return 1; }
            tab = g_array_methods;
        } else if (obj.u.obj->is_host) {
            return 0;
        } else return 0;
    } else if (obj.tag == JV_STRING) {
        if (strcmp(key, "length") == 0) { *out = js_num((double)(obj.u.str ? obj.u.str->len : 0)); *handled = 1; return 1; }
        tab = g_string_methods;
    } else if (obj.tag == JV_NUMBER) tab = g_number_methods;
    else if (obj.tag == JV_FUNCTION) tab = g_function_methods;
    if (!tab) return 0;
    for (int i = 0; tab[i].name; ++i) {
        if (strcmp(tab[i].name, key) == 0) {
            *out = js_native(rt, tab[i].fn, tab[i].name);
            *handled = 1;
            return 1;
        }
    }
    return 0;
}

/* ---- global functions ---- */

static jval_t f_parseInt(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_num(0.0 / 0.0);
    jstr_t* s = js_tostr(rt, argv[0]);
    int radix = argc > 1 ? (int)js_tonum(rt, argv[1]) : 10;
    const char* p = s->data;
    while (*p && is_js_space(*p)) ++p;
    int neg = 0;
    if (*p == '+' || *p == '-') { neg = (*p == '-'); ++p; }
    if ((radix == 0 || radix == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { radix = 16; p += 2; }
    if (radix == 0) radix = 10;
    if (radix < 2 || radix > 36) return js_num(0.0 / 0.0);
    double v = 0; int digits = 0;
    while (*p) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'z') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z') d = *p - 'A' + 10;
        else break;
        if (d >= radix) break;
        v = v * radix + d; digits++; p++;
    }
    if (!digits) return js_num(0.0 / 0.0);
    return js_num(neg ? -v : v);
}

static jval_t f_parseFloat(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_num(0.0 / 0.0);
    jstr_t* s = js_tostr(rt, argv[0]);
    const char* p = s->data;
    while (*p && is_js_space(*p)) ++p;
    char buf[80];
    size_t n = 0;
    if (*p == '+' || *p == '-') buf[n++] = *p++;
    int digits = 0;
    while (*p >= '0' && *p <= '9' && n < 70) { buf[n++] = *p++; digits++; }
    if (*p == '.' && n < 70) {
        buf[n++] = *p++;
        while (*p >= '0' && *p <= '9' && n < 70) { buf[n++] = *p++; digits++; }
    }
    if (digits && (*p == 'e' || *p == 'E') && n < 70) {
        size_t save = n;
        buf[n++] = *p++;
        if ((*p == '+' || *p == '-') && n < 70) buf[n++] = *p++;
        int ed = 0;
        while (*p >= '0' && *p <= '9' && n < 70) { buf[n++] = *p++; ed++; }
        if (!ed) n = save;
    }
    buf[n] = 0;
    if (!digits) return js_num(0.0 / 0.0);
    double d = 0;
    js_str_to_num(buf, &d);
    return js_num(d);
}

static jval_t f_isNaN(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_bool(1);
    double d = js_tonum(rt, argv[0]);
    return js_bool(d != d);
}

static jval_t f_String(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_str(rt, "");
    jstr_t* s = js_tostr(rt, argv[0]);
    return mkstr_ret(rt, s->data, s->len);
}
static jval_t f_Number(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    return js_num(argc > 0 ? js_tonum(rt, argv[0]) : 0.0);
}
static jval_t f_Boolean(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)rt; (void)thisv;
    return js_bool(argc > 0 && js_truthy(argv[0]));
}

static jval_t f_encodeURIComponent(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_str(rt, "undefined");
    jstr_t* s = js_tostr(rt, argv[0]);
    static const char hex[] = "0123456789ABCDEF";
    char* out = (char*)js_alloc(rt, s->len * 3 + 1);
    if (!out) return js_str(rt, "");
    size_t o = 0;
    for (size_t i = 0; i < s->len; ++i) {
        unsigned char c = (unsigned char)s->data[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' || c == '\'' || c == '(' || c == ')') {
            out[o++] = (char)c;
        } else {
            out[o++] = '%'; out[o++] = hex[c >> 4]; out[o++] = hex[c & 15];
        }
    }
    out[o] = 0;
    return js_str_len(rt, out, o);
}

static jval_t f_decodeURIComponent(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_str(rt, "undefined");
    jstr_t* s = js_tostr(rt, argv[0]);
    char* out = (char*)js_alloc(rt, s->len + 1);
    if (!out) return js_str(rt, "");
    size_t o = 0;
    for (size_t i = 0; i < s->len; ++i) {
        if (s->data[i] == '%' && i + 2 < s->len) {
            int h1 = hexval((unsigned char)s->data[i + 1]), h2 = hexval((unsigned char)s->data[i + 2]);
            if (h1 >= 0 && h2 >= 0) { out[o++] = (char)((h1 << 4) | h2); i += 2; continue; }
        }
        out[o++] = s->data[i];
    }
    out[o] = 0;
    return js_str_len(rt, out, o);
}

static jval_t f_alert(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    char msg[512];
    msg[0] = 0;
    if (argc > 0) {
        jstr_t* s = js_tostr(rt, argv[0]);
        size_t n = s->len < sizeof(msg) - 1 ? s->len : sizeof(msg) - 1;
        memcpy(msg, s->data, n); msg[n] = 0;
    }
    if (rt->host.alert) rt->host.alert(rt->host.user, msg);
    else if (rt->host.log) rt->host.log(rt->host.user, msg);
    return js_undef();
}

static jval_t f_console_log(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    char buf[800];
    size_t len = 0;
    buf[0] = 0;
    for (int i = 0; i < argc && len + 8 < sizeof(buf); ++i) {
        if (i > 0 && len + 2 < sizeof(buf)) { buf[len++] = ' '; buf[len] = 0; }
        jstr_t* s = js_tostr(rt, argv[i]);
        size_t room = sizeof(buf) - 1 - len;
        size_t n = s->len < room ? s->len : room;
        memcpy(buf + len, s->data, n);
        len += n; buf[len] = 0;
    }
    if (rt->host.log) rt->host.log(rt->host.user, buf);
    return js_undef();
}

static uint32_t js_now(bjs_runtime_t* rt) {
    if (rt->host.now_ms) return rt->host.now_ms(rt->host.user);
    return rt->clock_ms;
}

static jval_t js_add_timer(bjs_runtime_t* rt, int argc, jval_t* argv, int is_interval) {
    if (argc < 1 || !js_is_callable(argv[0])) return js_num(0);
    double delay = argc > 1 ? js_tonum(rt, argv[1]) : 0;
    if (!(delay >= 0)) delay = 0;
    if (delay > 3600000.0 * 24) delay = 3600000.0 * 24;
    jstim_t* t = (jstim_t*)js_alloc(rt, sizeof(jstim_t));
    if (!t) return js_num(0);
    t->id = ++rt->next_timer_id;
    t->due = js_now(rt) + (uint32_t)delay;
    t->interval = is_interval ? ((uint32_t)delay < 4u ? 4u : (uint32_t)delay) : 0;
    t->fn = argv[0];
    t->active = 1;
    t->next = rt->timers;
    rt->timers = t;
    return js_num((double)t->id);
}

static jval_t f_setTimeout(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv; return js_add_timer(rt, argc, argv, 0);
}
static jval_t f_setInterval(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv; return js_add_timer(rt, argc, argv, 1);
}
static jval_t f_clearTimer(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_undef();
    int id = (int)js_tonum(rt, argv[0]);
    for (jstim_t* t = rt->timers; t; t = t->next) if (t->id == id) t->active = 0;
    return js_undef();
}

/* ---- Math ---- */

static double js_floor(double d) {
    if (d != d || d > 1e15 || d < -1e15) return d;
    long long i = (long long)d;
    if ((double)i > d) i--;
    return (double)i;
}
static double js_ceil(double d) {
    if (d != d || d > 1e15 || d < -1e15) return d;
    long long i = (long long)d;
    if ((double)i < d) i++;
    return (double)i;
}
static double js_sqrt(double d) {
    if (d < 0) return 0.0 / 0.0;
    if (d == 0) return 0;
    double x = d > 1 ? d : 1;
    for (int i = 0; i < 40; ++i) x = 0.5 * (x + d / x);
    return x;
}
static double js_pow(double a, double b) {
    if (b == js_floor(b) && b >= 0 && b < 1000) {
        double r = 1;
        long long n = (long long)b;
        while (n > 0) { if (n & 1) r *= a; a *= a; n >>= 1; }
        return r;
    }
    if (b == 0.5) return js_sqrt(a);
    return 0.0 / 0.0;
}
static uint32_t g_js_rand_seed = 123456789u;
static double js_rand(void) {
    g_js_rand_seed = g_js_rand_seed * 1103515245u + 12345u;
    return (double)((g_js_rand_seed >> 8) & 0xFFFFFFu) / (double)0x1000000u;
}

static jval_t f_math_floor(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; return js_num(js_floor(argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0)); }
static jval_t f_math_ceil(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; return js_num(js_ceil(argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0)); }
static jval_t f_math_round(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; double d = argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0; return js_num(js_floor(d + 0.5)); }
static jval_t f_math_abs(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; double d = argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0; return js_num(d < 0 ? -d : d); }
static jval_t f_math_sqrt(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; return js_num(js_sqrt(argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0)); }
static jval_t f_math_pow(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)t; double a = argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0; double b = argc > 1 ? js_tonum(rt, argv[1]) : 0.0 / 0.0; return js_num(js_pow(a, b)); }
static jval_t f_math_random(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) { (void)rt; (void)t; (void)argc; (void)argv; return js_num(js_rand()); }
static jval_t f_math_max(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) {
    (void)t;
    if (argc == 0) return js_num(-1.0 / 0.0);
    double m = js_tonum(rt, argv[0]);
    for (int i = 1; i < argc; ++i) { double d = js_tonum(rt, argv[i]); if (d != d || m != m) return js_num(0.0 / 0.0); if (d > m) m = d; }
    return js_num(m);
}
static jval_t f_math_min(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) {
    (void)t;
    if (argc == 0) return js_num(1.0 / 0.0);
    double m = js_tonum(rt, argv[0]);
    for (int i = 1; i < argc; ++i) { double d = js_tonum(rt, argv[i]); if (d != d || m != m) return js_num(0.0 / 0.0); if (d < m) m = d; }
    return js_num(m);
}
static jval_t f_math_trunc(bjs_runtime_t* rt, jval_t t, int argc, jval_t* argv) {
    (void)t;
    double d = argc > 0 ? js_tonum(rt, argv[0]) : 0.0 / 0.0;
    if (d < 0) return js_num(js_ceil(d));
    return js_num(js_floor(d));
}

jval_t js_make_math(bjs_runtime_t* rt) {
    jval_t m = js_obj(rt, "Math");
    if (m.tag != JV_OBJECT) return m;
    struct { const char* name; jnative_fn fn; } methods[] = {
        {"floor", f_math_floor}, {"ceil", f_math_ceil}, {"round", f_math_round},
        {"abs", f_math_abs}, {"sqrt", f_math_sqrt}, {"pow", f_math_pow},
        {"random", f_math_random}, {"max", f_math_max}, {"min", f_math_min},
        {"trunc", f_math_trunc}, {NULL, NULL}
    };
    for (int i = 0; methods[i].name; ++i) js_define_prop(rt, m.u.obj, methods[i].name, js_native(rt, methods[i].fn, methods[i].name));
    js_define_prop(rt, m.u.obj, "PI", js_num(3.14159265358979323846));
    return m;
}

/* ---- JSON ---- */

static void json_escape(bjs_runtime_t* rt, const char* s, size_t n, char** out, size_t* len, size_t* cap) {
    js_append_buf(out, len, cap, "\"", 1);
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        char tmp[8];
        switch (c) {
            case '"': js_append_buf(out, len, cap, "\\\"", 2); break;
            case '\\': js_append_buf(out, len, cap, "\\\\", 2); break;
            case '\n': js_append_buf(out, len, cap, "\\n", 2); break;
            case '\r': js_append_buf(out, len, cap, "\\r", 2); break;
            case '\t': js_append_buf(out, len, cap, "\\t", 2); break;
            default:
                if (c < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", c); js_append_buf(out, len, cap, tmp, strlen(tmp)); }
                else js_append_buf(out, len, cap, (const char*)&c, 1);
                break;
        }
    }
    js_append_buf(out, len, cap, "\"", 1);
    (void)rt;
}

static void json_stringify_into(bjs_runtime_t* rt, jval_t v, char** out, size_t* len, size_t* cap, int depth) {
    if (depth > 64) { js_throw(rt, "RangeError: JSON nesting too deep"); return; }
    char buf[64];
    switch (v.tag) {
        case JV_UNDEFINED: case JV_FUNCTION: js_append_buf(out, len, cap, "null", 4); break;
        case JV_NULL: js_append_buf(out, len, cap, "null", 4); break;
        case JV_BOOL: js_append_buf(out, len, cap, v.u.b ? "true" : "false", v.u.b ? 4 : 5); break;
        case JV_NUMBER: {
            if (v.u.num != v.u.num) { js_append_buf(out, len, cap, "null", 4); break; }
            js_num_to_buf(v.u.num, buf, sizeof(buf));
            js_append_buf(out, len, cap, buf, strlen(buf));
            break;
        }
        case JV_STRING:
            json_escape(rt, v.u.str->data, v.u.str->len, out, len, cap);
            break;
        case JV_OBJECT: {
            jobj_t* o = v.u.obj;
            if (o->is_array) {
                js_append_buf(out, len, cap, "[", 1);
                for (int i = 0; i < o->length; ++i) {
                    if (i > 0) js_append_buf(out, len, cap, ",", 1);
                    char key[24]; snprintf(key, sizeof(key), "%d", i);
                    jprop_t* p = obj_find_prop(o, key);
                    json_stringify_into(rt, p ? p->val : js_null(), out, len, cap, depth + 1);
                }
                js_append_buf(out, len, cap, "]", 1);
            } else {
                js_append_buf(out, len, cap, "{", 1);
                int first = 1;
                for (jprop_t* p = o->props; p; p = p->next) {
                    if (p->val.tag == JV_FUNCTION || p->val.tag == JV_UNDEFINED) continue;
                    if (!first) js_append_buf(out, len, cap, ",", 1);
                    first = 0;
                    json_escape(rt, p->key, strlen(p->key), out, len, cap);
                    js_append_buf(out, len, cap, ":", 1);
                    json_stringify_into(rt, p->val, out, len, cap, depth + 1);
                }
                js_append_buf(out, len, cap, "}", 1);
            }
            break;
        }
        default: js_append_buf(out, len, cap, "null", 4); break;
    }
}

jstr_t* js_json_stringify(bjs_runtime_t* rt, jval_t v) {
    char* out = NULL; size_t len = 0, cap = 0;
    json_stringify_into(rt, v, &out, &len, &cap, 0);
    jstr_t* r = js_mkstr(rt, out ? out : "", len);
    free(out);
    return r;
}

typedef struct json_parser { bjs_runtime_t* rt; const char* s; size_t pos, len; int err; } json_parser_t;

static void jp_ws(json_parser_t* p) {
    while (p->pos < p->len && (p->s[p->pos] == ' ' || p->s[p->pos] == '\t' || p->s[p->pos] == '\n' || p->s[p->pos] == '\r')) p->pos++;
}
static jval_t jp_value(json_parser_t* p, int depth);

static jval_t jp_string(json_parser_t* p) {
    if (p->pos >= p->len || p->s[p->pos] != '"') { p->err = 1; return js_undef(); }
    p->pos++;
    size_t cap = 64, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { p->err = 1; return js_undef(); }
    while (p->pos < p->len) {
        char c = p->s[p->pos++];
        if (c == '"') {
            jval_t r = js_str_len(p->rt, buf, len);
            free(buf);
            return r;
        }
        if (c == '\\' && p->pos < p->len) {
            char e = p->s[p->pos++];
            switch (e) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u': {
                    if (p->pos + 4 <= p->len) {
                        int h1 = hexval((unsigned char)p->s[p->pos]), h2 = hexval((unsigned char)p->s[p->pos + 1]);
                        int h3 = hexval((unsigned char)p->s[p->pos + 2]), h4 = hexval((unsigned char)p->s[p->pos + 3]);
                        if (h1 >= 0 && h2 >= 0 && h3 >= 0 && h4 >= 0) {
                            uint32_t cp = (uint32_t)((h1 << 12) | (h2 << 8) | (h3 << 4) | h4);
                            p->pos += 4;
                            char u[4]; int un = 0;
                            if (cp < 0x80) u[un++] = (char)cp;
                            else if (cp < 0x800) { u[un++] = (char)(0xC0 | (cp >> 6)); u[un++] = (char)(0x80 | (cp & 0x3F)); }
                            else { u[un++] = (char)(0xE0 | (cp >> 12)); u[un++] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[un++] = (char)(0x80 | (cp & 0x3F)); }
                            for (int i = 0; i < un; ++i) {
                                if (len + 2 > cap) { cap *= 2; char* nb = (char*)realloc(buf, cap); if (!nb) { free(buf); p->err = 1; return js_undef(); } buf = nb; }
                                buf[len++] = u[i];
                            }
                            continue;
                        }
                    }
                    c = 'u';
                    break;
                }
                default: c = e; break;
            }
        }
        if (len + 2 > cap) { cap *= 2; char* nb = (char*)realloc(buf, cap); if (!nb) { free(buf); p->err = 1; return js_undef(); } buf = nb; }
        buf[len++] = c;
    }
    free(buf);
    p->err = 1;
    return js_undef();
}

static jval_t jp_value(json_parser_t* p, int depth) {
    if (depth > 64) { p->err = 1; return js_undef(); }
    jp_ws(p);
    if (p->pos >= p->len) { p->err = 1; return js_undef(); }
    char c = p->s[p->pos];
    if (c == '"') return jp_string(p);
    if (c == '{') {
        p->pos++;
        jval_t o = js_obj(p->rt, "Object");
        jp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return o; }
        for (;;) {
            jp_ws(p);
            jval_t k = jp_string(p);
            if (p->err) return o;
            jp_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { p->err = 1; return o; }
            p->pos++;
            jval_t v = jp_value(p, depth + 1);
            if (p->err) return o;
            js_define_prop(p->rt, o.u.obj, k.u.str->data, v);
            jp_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return o; }
            p->err = 1;
            return o;
        }
    }
    if (c == '[') {
        p->pos++;
        jval_t a = js_array(p->rt);
        jp_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return a; }
        int idx = 0;
        for (;;) {
            jval_t v = jp_value(p, depth + 1);
            if (p->err) return a;
            char key[24]; snprintf(key, sizeof(key), "%d", idx++);
            js_set_prop_vals(p->rt, a, key, v);
            jp_ws(p);
            if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
            if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return a; }
            p->err = 1;
            return a;
        }
    }
    if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) { p->pos += 4; return js_bool(1); }
    if (p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) { p->pos += 5; return js_bool(0); }
    if (p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) { p->pos += 4; return js_null(); }
    char buf[64]; size_t n = 0;
    if (p->s[p->pos] == '-') buf[n++] = p->s[p->pos++];
    while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9' && n < 60) buf[n++] = p->s[p->pos++];
    if (p->pos < p->len && p->s[p->pos] == '.') {
        buf[n++] = p->s[p->pos++];
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9' && n < 60) buf[n++] = p->s[p->pos++];
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        buf[n++] = p->s[p->pos++];
        if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) buf[n++] = p->s[p->pos++];
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9' && n < 60) buf[n++] = p->s[p->pos++];
    }
    buf[n] = 0;
    if (n == 0) { p->err = 1; return js_undef(); }
    double d = 0;
    js_str_to_num(buf, &d);
    return js_num(d);
}

jval_t js_json_parse(bjs_runtime_t* rt, const char* text) {
    json_parser_t p;
    memset(&p, 0, sizeof(p));
    p.rt = rt;
    p.s = text ? text : "";
    p.len = strlen(p.s);
    jval_t v = jp_value(&p, 0);
    jp_ws(&p);
    if (p.err || p.pos != p.len) {
        js_throw(rt, "SyntaxError: invalid JSON");
        return js_undef();
    }
    return v;
}

static jval_t f_json_parse(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_undef();
    jstr_t* s = js_tostr(rt, argv[0]);
    return js_json_parse(rt, s->data);
}
static jval_t f_json_stringify(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv) {
    (void)thisv;
    if (argc < 1) return js_undef();
    jstr_t* s = js_json_stringify(rt, argv[0]);
    if (rt->has_exception) return js_undef();
    return mkstr_ret(rt, s->data, s->len);
}

jval_t js_make_json(bjs_runtime_t* rt) {
    jval_t j = js_obj(rt, "JSON");
    if (j.tag != JV_OBJECT) return j;
    js_define_prop(rt, j.u.obj, "parse", js_native(rt, f_json_parse, "parse"));
    js_define_prop(rt, j.u.obj, "stringify", js_native(rt, f_json_stringify, "stringify"));
    return j;
}

/* ================================================================== */
/* public API                                                          */
/* ================================================================== */

static void js_init_globals(bjs_runtime_t* rt) {
    rt->global = scope_new(rt, NULL);
    if (!rt->global) return;
    js_define_global(rt, "undefined", js_undef());
    js_define_global(rt, "NaN", js_num(0.0 / 0.0));
    js_define_global(rt, "Infinity", js_num(1.0 / 0.0));
    js_define_global(rt, "parseInt", js_native(rt, f_parseInt, "parseInt"));
    js_define_global(rt, "parseFloat", js_native(rt, f_parseFloat, "parseFloat"));
    js_define_global(rt, "isNaN", js_native(rt, f_isNaN, "isNaN"));
    js_define_global(rt, "String", js_native(rt, f_String, "String"));
    js_define_global(rt, "Number", js_native(rt, f_Number, "Number"));
    js_define_global(rt, "Boolean", js_native(rt, f_Boolean, "Boolean"));
    js_define_global(rt, "encodeURIComponent", js_native(rt, f_encodeURIComponent, "encodeURIComponent"));
    js_define_global(rt, "decodeURIComponent", js_native(rt, f_decodeURIComponent, "decodeURIComponent"));
    js_define_global(rt, "alert", js_native(rt, f_alert, "alert"));
    js_define_global(rt, "setTimeout", js_native(rt, f_setTimeout, "setTimeout"));
    js_define_global(rt, "setInterval", js_native(rt, f_setInterval, "setInterval"));
    js_define_global(rt, "clearTimeout", js_native(rt, f_clearTimer, "clearTimeout"));
    js_define_global(rt, "clearInterval", js_native(rt, f_clearTimer, "clearInterval"));
    js_define_global(rt, "Math", js_make_math(rt));
    js_define_global(rt, "JSON", js_make_json(rt));
    js_define_global(rt, "console", js_make_console(rt));
    js_define_global(rt, "document", js_make_document(rt));
    js_define_global(rt, "location", js_make_location(rt));
    js_define_global(rt, "localStorage", js_make_storage(rt));
    js_define_global(rt, "window", js_make_window(rt));
    js_define_global(rt, "self", rt->window_val);
    js_define_global(rt, "fetch", js_native(rt, js_dom_fetch_native, "fetch"));
    js_define_global(rt, "XMLHttpRequest", js_native(rt, js_dom_xhr_ctor, "XMLHttpRequest"));
}

bjs_runtime_t* bjs_create(bengine_doc_t* doc, const char* page_url, const bjs_host_t* host) {
    bjs_runtime_t* rt = (bjs_runtime_t*)calloc(1, sizeof(bjs_runtime_t));
    if (!rt) return NULL;
    rt->doc = (bdoc_t*)doc;
    if (page_url) {
        strncpy(rt->page_url, page_url, sizeof(rt->page_url) - 1);
    }
    if (host) rt->host = *host;
    rt->mem_limit = BJS_MEM_LIMIT_BYTES;
    rt->next_timer_id = 0;
    js_init_globals(rt);
    if (rt->has_exception) {
        /* creation failed (out of memory): still return a usable-ish runtime */
        rt->has_exception = 0;
        rt->error[0] = 0;
    }
    return rt;
}

void bjs_destroy(bjs_runtime_t* rt) {
    if (!rt) return;
    jmem_t* m = rt->allocs;
    while (m) {
        jmem_t* n = m->next;
        free(m);
        m = n;
    }
    free(rt);
}

void bjs_set_document(bjs_runtime_t* rt, bengine_doc_t* doc, const char* page_url) {
    if (!rt) return;
    rt->doc = (bdoc_t*)doc;
    if (page_url) {
        strncpy(rt->page_url, page_url, sizeof(rt->page_url) - 1);
        rt->page_url[sizeof(rt->page_url) - 1] = 0;
    }
    js_dom_reset(rt);
    /* refresh document-dependent globals */
    js_define_global(rt, "document", js_make_document(rt));
    js_define_global(rt, "location", js_make_location(rt));
    js_define_global(rt, "window", js_make_window(rt));
    js_define_global(rt, "self", rt->window_val);
    js_dom_load_storage(rt, rt->storage_origin);
}

int bjs_eval(bjs_runtime_t* rt, const char* code, const char* filename) {
    if (!rt) return -1;
    rt->has_exception = 0;
    rt->error[0] = 0;
    rt->steps = 0;
    rt->eval_start = rt->host.now_ms ? rt->host.now_ms(rt->host.user) : 0;
    rt->timing = rt->host.now_ms != NULL;
    rt->depth = 0;
    jast_t* prog = js_parse(rt, code);
    if (!prog) {
        if (!rt->has_exception) js_throwf(rt, "SyntaxError: parse failed%s%s", filename ? " in " : "", filename ? filename : "");
        return -1;
    }
    if (rt->has_exception) return -1;
    js_exec_program(rt, prog);
    if (rt->has_exception) {
        if (rt->host.log) rt->host.log(rt->host.user, rt->error);
        return -1;
    }
    return 0;
}

const char* bjs_last_error(bjs_runtime_t* rt) {
    return (rt && rt->error[0]) ? rt->error : "";
}

void bjs_set_global(bjs_runtime_t* rt, const char* name, const char* string_value) {
    if (!rt || !name) return;
    js_set_global_val(rt, name, js_str(rt, string_value ? string_value : ""));
}

int bjs_dom_dirty(const bjs_runtime_t* rt) { return rt ? rt->dom_dirty : 0; }
void bjs_clear_dom_dirty(bjs_runtime_t* rt) { if (rt) rt->dom_dirty = 0; }

int bjs_eval_function_source(bjs_runtime_t* rt, const char* code, jval_t* out) {
    /* internal helper exported via js_internal.h */
    rt->has_exception = 0;
    rt->error[0] = 0;
    rt->steps = 0;
    rt->eval_start = rt->host.now_ms ? rt->host.now_ms(rt->host.user) : 0;
    rt->timing = rt->host.now_ms != NULL;
    rt->depth = 0;
    jast_t* prog = js_parse(rt, code);
    if (!prog || rt->has_exception) return -1;
    if (prog->list && prog->list->kind == J_EXPR_STMT && prog->list->a &&
        (prog->list->a->kind == J_FUNC)) {
        jval_t fv = js_undef();
        fv.tag = JV_FUNCTION;
        fv.u.fn = (jfunc_t*)js_alloc(rt, sizeof(jfunc_t));
        if (!fv.u.fn) return -1;
        jast_t* n = prog->list->a;
        fv.u.fn->body = n->a;
        fv.u.fn->params = n->list;
        fv.u.fn->nparams = n->nparams;
        fv.u.fn->closure = rt->global;
        fv.u.fn->name = n->str ? n->str->data : "";
        if (out) *out = fv;
        return 0;
    }
    return -1;
}

void bjs_tick(bjs_runtime_t* rt, uint32_t now_ms) {
    if (!rt) return;
    rt->clock_ms = now_ms ? now_ms : (rt->host.now_ms ? rt->host.now_ms(rt->host.user) : rt->clock_ms + 1);
    uint32_t now = rt->clock_ms;
    int guard = 0;
    for (;;) {
        jstim_t* due = NULL;
        for (jstim_t* t = rt->timers; t; t = t->next) {
            if (!t->active) continue;
            if ((int32_t)(now - t->due) >= 0) {
                if (!due || (int32_t)(t->due - due->due) < 0) due = t;
            }
        }
        if (!due || guard++ > 64) break;
        jval_t fn = due->fn;
        if (due->interval) due->due = now + due->interval;
        else due->active = 0;
        if (js_is_callable(fn)) {
            rt->has_exception = 0;
            rt->error[0] = 0;
            rt->steps = 0;
            rt->eval_start = rt->host.now_ms ? rt->host.now_ms(rt->host.user) : now;
            rt->timing = rt->host.now_ms != NULL;
            rt->depth = 0;
            js_call(rt, fn, rt->window_val, 0, NULL);
            if (rt->has_exception) {
                if (rt->host.log) rt->host.log(rt->host.user, rt->error);
                break;
            }
        }
    }
}

int bjs_has_pending_timers(const bjs_runtime_t* rt) {
    if (!rt) return 0;
    for (jstim_t* t = rt->timers; t; t = t->next) if (t->active) return 1;
    return 0;
}

uint32_t bjs_next_timer_ms(bjs_runtime_t* rt) {
    if (!rt) return 0;
    uint32_t best = 0;
    int have = 0;
    for (jstim_t* t = rt->timers; t; t = t->next) {
        if (!t->active) continue;
        if (!have || (int32_t)(t->due - best) < 0) { best = t->due; have = 1; }
    }
    return have ? best : 0;
}
