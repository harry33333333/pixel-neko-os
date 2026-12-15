/* ==========================================================================
 * Neko Browse v3 build-time helper: compile runtime/*.js shims into QuickJS
 * bytecode and emit a C table (used by tools/precompile_runtime.py).
 *
 * Usage: neko_precompile <manifest.txt> <out.c> <out.h>
 * Manifest: lines "<name> <relative-path>", '#' comments, blank lines skipped.
 * Missing files are skipped with a warning so optional bundles can be listed.
 * ==========================================================================
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"

typedef struct {
    char *name;
    char *filename;
    uint8_t *data;
    size_t len;
} entry_t;

static char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long size;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) {
        fclose(f);
        return NULL;
    }
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[size] = 0;
    fclose(f);
    if (out_len)
        *out_len = (size_t)size;
    return buf;
}

static char *path_dirname(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    const char *cut = slash > bslash ? slash : bslash;
    size_t n;
    char *dir;
    if (!cut)
        return strdup(".");
    n = (size_t)(cut - path);
    dir = (char *)malloc(n + 1);
    if (!dir)
        return NULL;
    memcpy(dir, path, n);
    dir[n] = 0;
    return dir;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fclose(f);
    return 1;
}

int main(int argc, char **argv)
{
    FILE *mf, *out_c, *out_h;
    char line[1024];
    char *dir;
    entry_t *entries = NULL;
    size_t count = 0, cap = 0;
    JSRuntime *rt = NULL;
    JSContext *ctx = NULL;
    size_t i;
    int rc = 1;

    if (argc < 4) {
        fprintf(stderr, "usage: %s <manifest.txt> <out.c> <out.h>\n", argv[0]);
        return 2;
    }
    dir = path_dirname(argv[1]);
    mf = fopen(argv[1], "rb");
    if (!mf) {
        fprintf(stderr, "precompile: cannot open manifest %s\n", argv[1]);
        free(dir);
        return 1;
    }
    rt = JS_NewRuntime();
    if (!rt) {
        fclose(mf);
        free(dir);
        return 1;
    }
    ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        fclose(mf);
        free(dir);
        return 1;
    }
    while (fgets(line, sizeof(line), mf)) {
        char *p = line, *name, *path, *end;
        char full[2048];
        char *src;
        size_t src_len = 0;
        JSValue func, exc;
        uint8_t *bc = NULL;
        size_t bc_len = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == 0)
            continue;
        name = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = 0;
        while (*p == ' ' || *p == '\t') p++;
        path = p;
        end = path + strlen(path);
        while (end > path && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
            *--end = 0;
        if (!*path) {
            fprintf(stderr, "precompile: bad manifest line for %s\n", name);
            goto fail;
        }
        if (path[0] == '/' || (path[0] && path[1] == ':'))
            snprintf(full, sizeof(full), "%s", path);
        else
            snprintf(full, sizeof(full), "%s/%s", dir, path);
        if (!file_exists(full)) {
            fprintf(stderr, "precompile: skipping missing optional shim %s (%s)\n", name, full);
            continue;
        }
        src = read_file(full, &src_len);
        if (!src) {
            fprintf(stderr, "precompile: cannot read %s\n", full);
            goto fail;
        }
        func = JS_Eval(ctx, src, src_len, full, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        free(src);
        if (JS_IsException(func)) {
            exc = JS_GetException(ctx);
            {
                const char *s = JS_ToCString(ctx, exc);
                fprintf(stderr, "precompile: syntax error in %s: %s\n", full, s ? s : "?");
                if (s) JS_FreeCString(ctx, s);
            }
            JS_FreeValue(ctx, exc);
            goto fail;
        }
        bc = JS_WriteObject(ctx, &bc_len, func, JS_WRITE_OBJ_BYTECODE);
        JS_FreeValue(ctx, func);
        if (!bc || bc_len == 0) {
            fprintf(stderr, "precompile: cannot serialize %s\n", full);
            goto fail;
        }
        if (count >= cap) {
            size_t ncap = cap ? cap * 2 : 8;
            entry_t *ne = (entry_t *)realloc(entries, ncap * sizeof(*ne));
            if (!ne) {
                js_free(ctx, bc);
                goto fail;
            }
            entries = ne;
            cap = ncap;
        }
        entries[count].name = strdup(name);
        entries[count].filename = strdup(full);
        entries[count].data = (uint8_t *)malloc(bc_len);
        if (!entries[count].name || !entries[count].filename || !entries[count].data) {
            js_free(ctx, bc);
            goto fail;
        }
        memcpy(entries[count].data, bc, bc_len);
        entries[count].len = bc_len;
        js_free(ctx, bc);
        count++;
        fprintf(stderr, "precompile: %s <- %s (%zu bytes bytecode)\n", name, full, bc_len);
    }

    out_h = fopen(argv[3], "wb");
    if (!out_h) {
        fprintf(stderr, "precompile: cannot write %s\n", argv[3]);
        goto fail;
    }
    fprintf(out_h,
        "/* Generated by tools/precompile_js.c - do not edit. */\n"
        "#ifndef NEKO_RUNTIME_BYTECODE_H\n"
        "#define NEKO_RUNTIME_BYTECODE_H\n"
        "#include <stddef.h>\n"
        "#include <stdint.h>\n"
        "#ifdef __cplusplus\nextern \"C\" {\n#endif\n"
        "typedef struct neko_runtime_script {\n"
        "    const char *name;\n"
        "    const char *filename;\n"
        "    const unsigned char *bytecode;\n"
        "    unsigned int bytecode_len;\n"
        "    const char *source; /* non-NULL: evaluate UTF-8 source instead of bytecode */\n"
        "    const unsigned char *source_deflate; /* optional zlib-compressed UTF-8 source */\n"
        "    unsigned int source_deflate_len;\n"
        "    unsigned int source_len;\n"
        "} neko_runtime_script_t;\n"
        "extern const neko_runtime_script_t neko_runtime_scripts[];\n"
        "extern const size_t neko_runtime_scripts_count;\n"
        "#ifdef __cplusplus\n}\n#endif\n"
        "#endif /* NEKO_RUNTIME_BYTECODE_H */\n");
    fclose(out_h);

    out_c = fopen(argv[2], "wb");
    if (!out_c) {
        fprintf(stderr, "precompile: cannot write %s\n", argv[2]);
        goto fail;
    }
    fprintf(out_c,
        "/* Generated by tools/precompile_js.c - do not edit. */\n"
        "#include \"neko_runtime_bytecode.h\"\n\n");
    for (i = 0; i < count; i++) {
        size_t j;
        fprintf(out_c, "static const unsigned char neko_runtime_script_%zu[] = {", i);
        for (j = 0; j < entries[i].len; j++) {
            if (j % 16 == 0)
                fprintf(out_c, "\n    ");
            fprintf(out_c, "0x%02x,", entries[i].data[j]);
        }
        fprintf(out_c, "\n};\n\n");
    }
    fprintf(out_c, "const neko_runtime_script_t neko_runtime_scripts[] = {\n");
    for (i = 0; i < count; i++) {
        fprintf(out_c, "    { \"%s\", \"%s\", neko_runtime_script_%zu, (unsigned int)sizeof(neko_runtime_script_%zu), 0, 0, 0, 0 },\n",
                entries[i].name, entries[i].filename, i, i);
    }
    if (count == 0)
        fprintf(out_c, "    { \"\", \"\", NULL, 0, 0, 0, 0, 0 },\n");
    fprintf(out_c, "};\nconst size_t neko_runtime_scripts_count = %zu;\n", count);
    fclose(out_c);
    rc = 0;
    fprintf(stderr, "precompile: wrote %zu shim(s) to %s\n", count, argv[2]);

fail:
    for (i = 0; i < count; i++) {
        free(entries[i].name);
        free(entries[i].filename);
        free(entries[i].data);
    }
    free(entries);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    fclose(mf);
    free(dir);
    return rc;
}
