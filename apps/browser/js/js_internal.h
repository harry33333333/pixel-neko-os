/* Internal definitions shared by js_runtime.c and js_dom.c. */
#ifndef BJS_INTERNAL_H
#define BJS_INTERNAL_H

#include "../browser_js.h"
#include "../engine/dom.h"
#include <stddef.h>
#include <stdint.h>

/* ---- arena ---- */
typedef struct jmem {
    struct jmem* next;
    size_t size;
} jmem_t;

/* ---- values ---- */
typedef enum {
    JV_UNDEFINED = 0,
    JV_NULL,
    JV_BOOL,
    JV_NUMBER,
    JV_STRING,
    JV_FUNCTION,
    JV_OBJECT
} jv_tag_t;

typedef struct jval jval_t;
typedef struct jstr { size_t len; char data[1]; } jstr_t;
typedef struct jobj jobj_t;
typedef struct jfunc jfunc_t;
typedef struct jast jast_t;
typedef struct jscope jscope_t;
typedef struct jvar jvar_t;

struct jval {
    uint8_t tag;
    union {
        int b;
        double num;
        jstr_t* str;
        jfunc_t* fn;
        jobj_t* obj;
    } u;
};

typedef struct jprop {
    char* key;
    jval_t val;
    struct jprop* next;
} jprop_t;

/* Host object kinds (interpretation lives in js_dom.c). */
enum {
    JHOST_NONE = 0,
    JHOST_WINDOW,
    JHOST_DOCUMENT,
    JHOST_LOCATION,
    JHOST_STORAGE,
    JHOST_CONSOLE,
    JHOST_ELEMENT,
    JHOST_STYLE,
    JHOST_CLASSLIST,
    JHOST_NODELIST,
    JHOST_RESPONSE,
    JHOST_XHR,
    JHOST_EVENT,
    JHOST_MATH,
    JHOST_JSON,
    JHOST_THENABLE
};

struct jobj {
    jprop_t* props;
    uint8_t is_host;
    uint8_t is_array;
    int8_t host_kind;
    int length;             /* array length */
    bnode_t* node;          /* DOM node for element/style/classList wrappers */
    void* extra;            /* host-specific data */
    const char* class_name; /* "Object", "Array", ... (static string) */
};

typedef jval_t (*jnative_fn)(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv);

struct jfunc {
    uint8_t is_native;
    uint8_t is_constructor;
    uint8_t reserved[2];
    jnative_fn native;
    jast_t* body;           /* J_BLOCK node */
    jast_t* params;         /* J_IDENT list */
    int nparams;
    jscope_t* closure;
    const char* name;
};

struct jvar {
    const char* name;
    jval_t val;
    struct jvar* next;
};
struct jscope {
    jscope_t* parent;
    jvar_t* vars;
};

/* ---- AST ---- */
enum {
    J_NUM = 1, J_STR, J_BOOL, J_NULL, J_UNDEF, J_IDENT, J_ARRAY, J_OBJECT, J_PROP,
    J_FUNC, J_BINARY, J_UNARY, J_ASSIGN, J_TERNARY, J_CALL, J_MEMBER, J_UPDATE,
    J_NEW, J_THIS, J_SEQ,
    J_BLOCK, J_EXPR_STMT, J_VAR, J_IF, J_FOR, J_WHILE, J_DO, J_RETURN,
    J_BREAK, J_CONTINUE, J_FUNC_DECL, J_EMPTY
};

/* expression operators */
enum {
    OP_NONE = 0,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD,
    OP_EQ, OP_NE, OP_SEQ, OP_SNE, OP_LT, OP_LE, OP_GT, OP_GE,
    OP_AND, OP_OR, OP_NOT, OP_NEG, OP_POS, OP_TYPEOF,
    OP_ASSIGN, OP_ADD_ASSIGN, OP_SUB_ASSIGN, OP_MUL_ASSIGN, OP_DIV_ASSIGN, OP_MOD_ASSIGN,
    OP_INC, OP_DEC
};

struct jast {
    uint8_t kind;
    uint8_t op;
    uint8_t flags;          /* J_MEMBER: 1 = computed; J_UPDATE: 1 = prefix; J_VAR: kind 0 var,1 let,2 const */
    uint8_t pad;
    double num;
    jstr_t* str;            /* literal string, identifier name, property name, function name */
    jast_t* a;
    jast_t* b;
    jast_t* c;
    jast_t* d;
    jast_t* list;           /* statements / args / elements / params / declarators */
    jast_t* next;
    int nparams;            /* J_FUNC: parameter count */
};

/* ---- timers / listeners / wrappers ---- */
typedef struct jstim {
    int id;
    uint32_t due;
    uint32_t interval;      /* 0 = one-shot */
    jval_t fn;
    int active;
    struct jstim* next;
} jstim_t;

typedef struct jslistener {
    bnode_t* node;          /* NULL = document/window */
    char type[24];
    jval_t fn;
    struct jslistener* next;
} jslistener_t;

typedef struct jswrap {
    bnode_t* node;
    jval_t val;
    struct jswrap* next;
} jswrap_t;

typedef struct jskv {
    char* key;
    char* value;
    struct jskv* next;
} jskv_t;

typedef struct jshandler {
    bnode_t* node;
    char type[24];
    jval_t fn;
    struct jshandler* next;
} jshandler_t;

struct bjs_runtime {
    bdoc_t* doc;
    char page_url[BENGINE_URL_MAX];
    bjs_host_t host;
    jscope_t* global;
    jval_t window_val;
    jobj_t* window;
    /* arena accounting */
    jmem_t* allocs;
    size_t mem_used;
    size_t mem_limit;
    /* error state */
    int has_exception;
    char error[256];
    int dom_dirty;
    /* execution limits */
    long steps;
    uint32_t eval_start;
    int timing;
    int depth;
    jval_t this_val;
    /* timers & events */
    jstim_t* timers;
    int next_timer_id;
    uint32_t clock_ms;
    jslistener_t* listeners;
    jswrap_t* wrappers;
    jshandler_t* attr_handlers;
    jskv_t* storage;
    char storage_origin[192];
    int timer_running;
};

/* ---- runtime services (js_runtime.c) ---- */
void* js_alloc(bjs_runtime_t* rt, size_t size);
void  js_throw(bjs_runtime_t* rt, const char* message);
void  js_throwf(bjs_runtime_t* rt, const char* fmt, ...);
void  js_step(bjs_runtime_t* rt);

jval_t js_undef(void);
jval_t js_null(void);
jval_t js_bool(int b);
jval_t js_num(double d);
jval_t js_str_len(bjs_runtime_t* rt, const char* s, size_t n);
jval_t js_str(bjs_runtime_t* rt, const char* s);
jval_t js_obj(bjs_runtime_t* rt, const char* class_name);
jval_t js_array(bjs_runtime_t* rt);
jval_t js_native(bjs_runtime_t* rt, jnative_fn fn, const char* name);
jval_t js_host_obj(bjs_runtime_t* rt, int host_kind, const char* class_name);

jstr_t* js_tostr(bjs_runtime_t* rt, jval_t v);
double  js_tonum(bjs_runtime_t* rt, jval_t v);
int     js_truthy(jval_t v);
int     js_is_callable(jval_t v);
void    js_define_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t val);
jval_t  js_get_prop_vals(bjs_runtime_t* rt, jval_t obj, const char* key);
int     js_set_prop_vals(bjs_runtime_t* rt, jval_t obj, const char* key, jval_t val);
void    js_define_global(bjs_runtime_t* rt, const char* name, jval_t val);
int     js_get_global(bjs_runtime_t* rt, const char* name, jval_t* out);
void    js_set_global_val(bjs_runtime_t* rt, const char* name, jval_t val);
jval_t  js_call(bjs_runtime_t* rt, jval_t fn, jval_t thisv, int argc, jval_t* argv);
jast_t* js_parse(bjs_runtime_t* rt, const char* code);
jval_t  js_exec_program(bjs_runtime_t* rt, jast_t* stmts);
jval_t  js_eval_source(bjs_runtime_t* rt, const char* code, jscope_t* scope);
jstr_t* js_json_stringify(bjs_runtime_t* rt, jval_t v);
jval_t  js_json_parse(bjs_runtime_t* rt, const char* text);
int     js_value_equal_loose(jval_t a, jval_t b);
int     js_value_equal_strict(jval_t a, jval_t b);

/* ---- DOM bindings (js_dom.c) ---- */
int    js_dom_get_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t* out);
int    js_dom_set_prop(bjs_runtime_t* rt, jobj_t* obj, const char* key, jval_t val);
jval_t js_wrap_node(bjs_runtime_t* rt, bnode_t* node);
jval_t js_make_document(bjs_runtime_t* rt);
jval_t js_make_window(bjs_runtime_t* rt);
jval_t js_make_location(bjs_runtime_t* rt);
jval_t js_make_storage(bjs_runtime_t* rt);
jval_t js_make_console(bjs_runtime_t* rt);
jval_t js_make_style(bjs_runtime_t* rt, bnode_t* node);
jval_t js_make_classlist(bjs_runtime_t* rt, bnode_t* node);
jval_t js_make_math(bjs_runtime_t* rt);
jval_t js_make_json(bjs_runtime_t* rt);
jval_t js_dom_fetch_native(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv);
jval_t js_dom_xhr_ctor(bjs_runtime_t* rt, jval_t thisv, int argc, jval_t* argv);
jval_t js_require_doc(bjs_runtime_t* rt);
void   js_dom_reset(bjs_runtime_t* rt);
int    js_dom_dispatch(bjs_runtime_t* rt, bnode_t* target, const char* type);
void   js_dom_load_storage(bjs_runtime_t* rt, const char* origin);
int    js_dom_run_scripts(bjs_runtime_t* rt);
int    bjs_eval_function_source(bjs_runtime_t* rt, const char* code, jval_t* out);

#endif /* BJS_INTERNAL_H */
