/* Font service implementation (stb_truetype). */
#include "font_service.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <math.h>
#include <strings.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

extern int neko_woff2_decode(const uint8_t *data, size_t len, uint8_t **out, size_t *out_len);

#define NEKO_MAX_RANGES 32

typedef struct neko_unicode_range {
    uint32_t first, last;
} neko_unicode_range;

typedef struct neko_face {
    char     *family;        /* registered canonical name, original case */
    char     *family_key;    /* ASCII-lowercased trimmed lookup key */
    int       weight;
    int       italic;
    uint8_t  *data;
    size_t    len;
    int       owns_data;
    int       is_system;
    stbtt_fontinfo info;
    int       asc, desc, gap; /* font units */
    int       order;
    int       has_range;
    neko_unicode_range ranges[NEKO_MAX_RANGES];
    int       range_count;
} neko_face;

typedef struct neko_alias {
    char *key;
    char *family;
} neko_alias;

struct neko_font_service {
    neko_face **faces;
    size_t face_count, face_cap;
    neko_alias *aliases;
    size_t alias_count, alias_cap;
    neko_font_read_fn read_file;
    void *file_user;
    char default_family[128];
    char sans_chain[256];
    char serif_chain[256];
    char mono_chain[256];
    int order_counter;
    char last_dir[256];
};

struct neko_font {
    neko_font_service *fs;
    char family_list[512];
    float size;
    int weight, italic;
    neko_face *primary;
    float ascent, descent, height, x_height, ch_width, line_gap;
    int synth_bold;
    int decoration_line;
    uint32_t decoration_rgba;
    int decoration_current;
    float decoration_thickness;
};

/* ------------------------------------------------------------------ */
/* Utilities                                                           */
/* ------------------------------------------------------------------ */

static char *xstrdup(const char *s)
{
    if(!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if(p) memcpy(p, s, n);
    return p;
}

static void key_lower(const char *s, char *out, size_t cap)
{
    while(*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while(n > 0 && isspace((unsigned char)s[n - 1])) n--;
    size_t j = 0;
    for(size_t i = 0; i < n && j + 1 < cap; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if(c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        out[j++] = (char)c;
    }
    out[j] = 0;
}

static char *trim_dup(const char *s, size_t n)
{
    while(n > 0 && isspace((unsigned char)*s)) { s++; n--; }
    while(n > 0 && isspace((unsigned char)s[n - 1])) n--;
    char *p = (char *)malloc(n + 1);
    if(!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* ------------------------------------------------------------------ */
/* Creation / destruction                                              */
/* ------------------------------------------------------------------ */

neko_font_service *neko_fonts_create(neko_font_read_fn read_file, void *file_user)
{
    neko_font_service *fs = (neko_font_service *)calloc(1, sizeof(*fs));
    if(!fs) return NULL;
    fs->read_file = read_file;
    fs->file_user = file_user;
    snprintf(fs->default_family, sizeof(fs->default_family), "Noto Sans SC");
    return fs;
}

static void face_free(neko_face *f)
{
    if(!f) return;
    free(f->family);
    free(f->family_key);
    if(f->owns_data) free(f->data);
    free(f);
}

void neko_fonts_clear_document_faces(neko_font_service *fs)
{
    if(!fs) return;
    size_t out = 0;
    for(size_t i = 0; i < fs->face_count; i++)
    {
        neko_face *f = fs->faces[i];
        if(f && !f->is_system)
            face_free(f);
        else
            fs->faces[out++] = f;
    }
    fs->face_count = out;
}

void neko_fonts_destroy(neko_font_service *fs)
{
    if(!fs) return;
    for(size_t i = 0; i < fs->face_count; i++) face_free(fs->faces[i]);
    free(fs->faces);
    for(size_t i = 0; i < fs->alias_count; i++) { free(fs->aliases[i].key); free(fs->aliases[i].family); }
    free(fs->aliases);
    free(fs);
}

void neko_fonts_set_default_family(neko_font_service *fs, const char *family)
{
    if(!fs || !family || !*family) return;
    snprintf(fs->default_family, sizeof(fs->default_family), "%s", family);
}

const char *neko_fonts_default_family(neko_font_service *fs)
{
    return fs ? fs->default_family : "sans-serif";
}

/* ------------------------------------------------------------------ */
/* Aliases                                                             */
/* ------------------------------------------------------------------ */

void neko_fonts_add_alias(neko_font_service *fs, const char *alias, const char *family)
{
    if(!fs || !alias || !family) return;
    char key[160];
    key_lower(alias, key, sizeof(key));
    if(!key[0]) return;
    for(size_t i = 0; i < fs->alias_count; i++)
    {
        if(strcmp(fs->aliases[i].key, key) == 0)
        {
            free(fs->aliases[i].family);
            fs->aliases[i].family = xstrdup(family);
            return;
        }
    }
    if(fs->alias_count == fs->alias_cap)
    {
        size_t ncap = fs->alias_cap ? fs->alias_cap * 2 : 32;
        neko_alias *na = (neko_alias *)realloc(fs->aliases, ncap * sizeof(*na));
        if(!na) return;
        fs->aliases = na; fs->alias_cap = ncap;
    }
    fs->aliases[fs->alias_count].key = xstrdup(key);
    fs->aliases[fs->alias_count].family = xstrdup(family);
    fs->alias_count++;
}

/* Resolve one CSS family name (trim quotes) to canonical name. Returns 1 if
 * an alias was applied. */
static int resolve_family_name(neko_font_service *fs, const char *name, size_t n, char *out, size_t cap)
{
    while(n > 0 && isspace((unsigned char)*name)) { name++; n--; }
    while(n > 0 && isspace((unsigned char)name[n - 1])) n--;
    if(n >= 2 && ((name[0] == '"' && name[n - 1] == '"') || (name[0] == '\'' && name[n - 1] == '\'')))
    {
        name++; n -= 2;
    }
    char key[160];
    size_t j = 0;
    for(size_t i = 0; i < n && j + 1 < sizeof(key); i++)
    {
        unsigned char c = (unsigned char)name[i];
        if(c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        if(isspace(c))
        {
            if(j == 0 || key[j - 1] == ' ') continue;
            key[j++] = ' ';
        }
        else key[j++] = (char)c;
    }
    while(j > 0 && key[j - 1] == ' ') j--;
    key[j] = 0;
    if(!key[0]) return 0;
    for(size_t i = 0; i < fs->alias_count; i++)
    {
        if(strcmp(fs->aliases[i].key, key) == 0)
        {
            snprintf(out, cap, "%s", fs->aliases[i].family);
            return 1;
        }
    }
    /* copy original name (without quotes) */
    size_t copy = n < cap - 1 ? n : cap - 1;
    memcpy(out, name, copy); out[copy] = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Face registration                                                   */
/* ------------------------------------------------------------------ */

static int parse_unicode_range(const char *s, neko_unicode_range *out, int max)
{
    int count = 0;
    if(!s) return 0;
    const char *p = s;
    while(*p && count < max)
    {
        while(*p && (*p == ',' || isspace((unsigned char)*p))) p++;
        if(!*p) break;
        if(p[0] != 'U' && p[0] != 'u') { while(*p && *p != ',') p++; continue; }
        p++;
        if(*p != '+') { while(*p && *p != ',') p++; continue; }
        p++;
        char *endp = NULL;
        unsigned long first = strtoul(p, &endp, 16);
        if(endp == p) { while(*p && *p != ',') p++; continue; }
        p = endp;
        unsigned long last = first;
        if(*p == '-')
        {
            p++;
            last = strtoul(p, &endp, 16);
            if(endp == p) { while(*p && *p != ',') p++; continue; }
            p = endp;
        }
        if(first > 0x10FFFF) first = 0x10FFFF;
        if(last > 0x10FFFF) last = 0x10FFFF;
        if(last < first) { unsigned long t = first; first = last; last = t; }
        out[count].first = (uint32_t)first;
        out[count].last = (uint32_t)last;
        count++;
        while(*p && *p != ',') p++;
    }
    return count;
}

static uint16_t sfnt_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t sfnt_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Validate SFNT header and table directory bounds before calling stb_truetype
 * (stbtt_InitFont has no buffer-length check and crashes if offset < 0). */
static int sfnt_validate(const uint8_t *data, size_t len, int offset)
{
    if(!data || offset < 0 || len < 12) return 0;
    size_t off = (size_t)offset;
    if(off > len || len - off < 12) return 0;
    uint16_t num_tables = sfnt_be16(data + off + 4);
    if(num_tables == 0 || num_tables > 512) return 0;
    size_t dir_bytes = (size_t)num_tables * 16u;
    if(dir_bytes > len - off - 12) return 0;
    const uint8_t *rec = data + off + 12;
    for(uint16_t i = 0; i < num_tables; i++, rec += 16)
    {
        uint32_t toff = sfnt_be32(rec + 8);
        uint32_t tlen = sfnt_be32(rec + 12);
        if((uint64_t)toff > (uint64_t)len || (uint64_t)tlen > (uint64_t)len - (uint64_t)toff)
            return 0;
    }
    return 1;
}

static int register_face_data(neko_font_service *fs, const char *family, int weight, int italic,
                              const uint8_t *data, size_t len, const char *unicode_range,
                              int borrow_data, int is_system)
{
    if(!fs || !family || !data || len < 12) return -1;
    uint8_t *buf = NULL;
    int owns = 0;

    /* WOFF2? decode first (always produces an owned TTF buffer). */
    if(len >= 4 && data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == '2')
    {
        uint8_t *ttf = NULL; size_t ttf_len = 0;
        if(neko_woff2_decode(data, len, &ttf, &ttf_len) == 0 && ttf && ttf_len >= 12)
        {
            buf = ttf; len = ttf_len; owns = 1;
        }
        else
        {
            free(ttf);
            return -1;
        }
    }
    else if(borrow_data)
    {
        /* Caller guarantees read-only buffer outlives this font service (e.g.
         * kernel TTF SHM or process-wide font cache). Zero copy. */
        buf = (uint8_t *)data;
        owns = 0;
    }
    else
    {
        buf = (uint8_t *)malloc(len);
        if(!buf) return -1;
        memcpy(buf, data, len);
        owns = 1;
    }

    /* WOFF1 / EOT / non-SFNT data: stbtt_GetFontOffsetForIndex returns -1,
     * which must be rejected before calling stbtt_InitFont. */
    if(len < 12) { if(owns) free(buf); return -1; }
    int font_offset = stbtt_GetFontOffsetForIndex(buf, 0);
    if(!sfnt_validate(buf, len, font_offset))
    {
        if(owns) free(buf);
        return -1;
    }
    neko_face *face = (neko_face *)calloc(1, sizeof(*face));
    if(!face) { if(owns) free(buf); return -1; }
    if(!stbtt_InitFont(&face->info, buf, font_offset))
    {
        if(owns) free(buf);
        free(face);
        return -1;
    }
    stbtt_GetFontVMetrics(&face->info, &face->asc, &face->desc, &face->gap);
    face->data = buf; face->len = len;
    face->owns_data = owns;
    face->is_system = is_system ? 1 : 0;
    face->family = xstrdup(family);
    {
        char key[160];
        key_lower(family, key, sizeof(key));
        face->family_key = xstrdup(key);
    }
    face->weight = weight;
    face->italic = italic;
    face->order = fs->order_counter++;
    if(unicode_range && unicode_range[0])
    {
        face->range_count = parse_unicode_range(unicode_range, face->ranges, NEKO_MAX_RANGES);
        face->has_range = face->range_count > 0;
    }
    if(fs->face_count == fs->face_cap)
    {
        size_t ncap = fs->face_cap ? fs->face_cap * 2 : 16;
        neko_face **nf = (neko_face **)realloc(fs->faces, ncap * sizeof(*nf));
        if(!nf) { face_free(face); return -1; }
        fs->faces = nf; fs->face_cap = ncap;
    }
    fs->faces[fs->face_count++] = face;
    return 0;
}

int neko_fonts_add_face(neko_font_service *fs, const char *family, int weight, int italic,
                        const uint8_t *data, size_t len, const char *unicode_range)
{
    return register_face_data(fs, family, weight, italic, data, len, unicode_range, 0, 0);
}

int neko_fonts_load_file(neko_font_service *fs, const char *family, int weight, int italic, const char *path)
{
    if(!fs || !fs->read_file || !path) return -1;
    const uint8_t *data = NULL; size_t len = 0; void *cookie = NULL;
    void (*release)(void *) = NULL;
    if(fs->read_file(fs->file_user, path, &data, &len, &cookie, &release) != 0 || !data || len == 0)
    {
        if(release) release(cookie);
        return -1;
    }
    int borrow = (release == NULL) ? 1 : 0;
    int rc = register_face_data(fs, family, weight, italic, data, len, NULL, borrow, 1);
    if(release) release(cookie);
    return rc;
}

/* ------------------------------------------------------------------ */
/* fonts.ini                                                           */
/* ------------------------------------------------------------------ */

static char *join_path(const char *dir, const char *file)
{
    if(!dir || !*dir) return xstrdup(file);
    if(file[0] == '/') return xstrdup(file);
    size_t dl = strlen(dir), fl = strlen(file);
    char *p = (char *)malloc(dl + fl + 2);
    if(!p) return NULL;
    memcpy(p, dir, dl);
    if(dl > 0 && dir[dl - 1] != '/' && dir[dl - 1] != '\\') p[dl++] = '/';
    memcpy(p + dl, file, fl + 1);
    return p;
}

static void split_and_trim(char *s, char delim, char ***out, size_t *count)
{
    size_t cap = 8, n = 0;
    char **items = (char **)malloc(cap * sizeof(char *));
    char *p = s;
    while(p && items)
    {
        char *comma = strchr(p, delim);
        if(comma) *comma = 0;
        char *t = trim_dup(p, strlen(p));
        if(t && *t)
        {
            if(n == cap) { cap *= 2; items = (char **)realloc(items, cap * sizeof(char *)); if(!items) break; }
            items[n++] = t;
        }
        else free(t);
        p = comma ? comma + 1 : NULL;
    }
    *out = items; *count = n;
}

int neko_fonts_load_ini(neko_font_service *fs, const char *ini_path, const char *fonts_dir)
{
    if(!fs || !fs->read_file || !ini_path) return -1;
    const uint8_t *data = NULL; size_t len = 0; void *cookie = NULL;
    void (*release)(void *) = NULL;
    if(fs->read_file(fs->file_user, ini_path, &data, &len, &cookie, &release) != 0 || !data || len == 0)
    {
        if(release) release(cookie);
        return -1;
    }
    char *text = (char *)malloc(len + 1);
    if(!text) { if(release) release(cookie); return -1; }
    memcpy(text, data, len); text[len] = 0;
    if(release) release(cookie);
    if(fonts_dir) snprintf(fs->last_dir, sizeof(fs->last_dir), "%s", fonts_dir);

    int section = 0; /* 1 fonts, 2 aliases, 3 defaults */
    int fail = 0;
    char *line = text;
    while(line && *line)
    {
        char *eol = strpbrk(line, "\r\n");
        if(eol) { *eol = 0; char *next = eol + 1; while(*next == '\r' || *next == '\n') next++; }
        char *s = trim_dup(line, strlen(line));
        if(s && *s && *s != ';' && *s != '#')
        {
            if(s[0] == '[')
            {
                if(strncasecmp(s, "[fonts]", 7) == 0) section = 1;
                else if(strncasecmp(s, "[aliases]", 9) == 0) section = 2;
                else if(strncasecmp(s, "[defaults]", 10) == 0) section = 3;
                else section = 0;
            }
            else
            {
                char *eq = strchr(s, '=');
                if(eq)
                {
                    *eq = 0;
                    char *k = trim_dup(s, strlen(s));
                    char *v = trim_dup(eq + 1, strlen(eq + 1));
                    if(k && v)
                    {
                        if(section == 1)
                        {
                            char **files = NULL; size_t nf = 0;
                            split_and_trim(v, ',', &files, &nf);
                            for(size_t i = 0; i < nf; i++)
                            {
                                char *path = join_path(fonts_dir, files[i]);
                                int weight = (i == 0) ? 400 : 700;
                                if(path && neko_fonts_load_file(fs, k, weight, 0, path) != 0) fail++;
                                free(path);
                                free(files[i]);
                            }
                            free(files);
                        }
                        else if(section == 2)
                        {
                            /* value may be a fallback list; the first family is canonical */
                            char *comma = strchr(v, ',');
                            if(comma) *comma = 0;
                            char *fam = trim_dup(v, strlen(v));
                            if(fam) { neko_fonts_add_alias(fs, k, fam); free(fam); }
                        }
                        else if(section == 3)
                        {
                            char key[32];
                            key_lower(k, key, sizeof(key));
                            if(strcmp(key, "sans") == 0) snprintf(fs->sans_chain, sizeof(fs->sans_chain), "%s", v);
                            else if(strcmp(key, "serif") == 0) snprintf(fs->serif_chain, sizeof(fs->serif_chain), "%s", v);
                            else if(strcmp(key, "mono") == 0 || strcmp(key, "monospace") == 0)
                                snprintf(fs->mono_chain, sizeof(fs->mono_chain), "%s", v);
                        }
                    }
                    free(k); free(v);
                }
            }
        }
        free(s);
        line = eol ? (eol + 1) : NULL;
    }
    free(text);

    /* Generic aliases if the INI did not define them. */
    if(fs->sans_chain[0])
    {
        char *comma = strchr(fs->sans_chain, ',');
        char first[160];
        size_t n = comma ? (size_t)(comma - fs->sans_chain) : strlen(fs->sans_chain);
        if(n >= sizeof(first)) n = sizeof(first) - 1;
        memcpy(first, fs->sans_chain, n); first[n] = 0;
        char *t = trim_dup(first, strlen(first));
        if(t)
        {
            const char *names[] = { "sans-serif", "system-ui", "-apple-system", "ui-sans-serif", "segoe ui",
                                    "arial", "helvetica", "microsoft yahei", "微软雅黑", "pingfang sc",
                                    "hiragino sans gb", "source han sans", "noto sans cjk sc", "simhei",
                                    "noto sans sc", NULL };
            for(int i = 0; names[i]; i++) neko_fonts_add_alias(fs, names[i], t);
            if(fs->default_family[0] && strcmp(fs->default_family, "Noto Sans SC") == 0)
                snprintf(fs->default_family, sizeof(fs->default_family), "%s", t);
            free(t);
        }
    }
    if(fs->serif_chain[0])
    {
        const char *names[] = { "serif", "songti sc", "simsun", "宋体", "noto serif sc", "georgia", "times new roman", NULL };
        for(int i = 0; names[i]; i++) neko_fonts_add_alias(fs, names[i], fs->serif_chain);
    }
    else
    {
        const char *names[] = { "serif", "songti sc", "simsun", "宋体", "noto serif sc", NULL };
        for(int i = 0; names[i]; i++) neko_fonts_add_alias(fs, names[i], fs->sans_chain[0] ? fs->sans_chain : fs->default_family);
    }
    if(fs->mono_chain[0])
    {
        const char *names[] = { "monospace", "consolas", "menlo", "courier new", "noto sans mono", "dejavu sans mono", NULL };
        for(int i = 0; names[i]; i++) neko_fonts_add_alias(fs, names[i], fs->mono_chain);
    }
    else
    {
        const char *names[] = { "monospace", "consolas", "menlo", "courier new", NULL };
        for(int i = 0; names[i]; i++) neko_fonts_add_alias(fs, names[i], fs->sans_chain[0] ? fs->sans_chain : fs->default_family);
    }
    return fail == 0 ? 0 : 0; /* best effort: individual missing files are not fatal */
}

int neko_fonts_add_system_fallback(neko_font_service *fs, const char *regular_path,
                                   const char *bold_path, const char *mono_path, const char *mono_bold_path)
{
    if(!fs) return -1;
    const char *fam = fs->default_family;
    int ok = 0;
    if(regular_path && neko_fonts_load_file(fs, fam, 400, 0, regular_path) == 0) ok++;
    if(bold_path) neko_fonts_load_file(fs, fam, 700, 0, bold_path);
    if(mono_path)
    {
        if(neko_fonts_load_file(fs, "Noto Sans Mono", 400, 0, mono_path) == 0) ok++;
        if(mono_bold_path) neko_fonts_load_file(fs, "Noto Sans Mono", 700, 0, mono_bold_path);
    }
    const char *sans_aliases[] = { "sans-serif", "system-ui", "-apple-system", "ui-sans-serif", "segoe ui",
                                   "arial", "helvetica", "microsoft yahei", "微软雅黑", "pingfang sc",
                                   "hiragino sans gb", "source han sans", "noto sans cjk sc", "simhei",
                                   "noto sans sc", NULL };
    for(int i = 0; sans_aliases[i]; i++) neko_fonts_add_alias(fs, sans_aliases[i], fam);
    const char *serif_aliases[] = { "serif", "songti sc", "simsun", "宋体", "noto serif sc", NULL };
    for(int i = 0; serif_aliases[i]; i++) neko_fonts_add_alias(fs, serif_aliases[i], fam);
    const char *mono_aliases[] = { "monospace", "consolas", "menlo", "courier new", "noto sans mono", NULL };
    for(int i = 0; mono_aliases[i]; i++) neko_fonts_add_alias(fs, mono_aliases[i], mono_path ? "Noto Sans Mono" : fam);
    return ok > 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Paragraph-level font selection                                      */
/* ------------------------------------------------------------------ */

static int face_supports(const neko_face *f, uint32_t cp)
{
    if(f->has_range)
    {
        int in = 0;
        for(int i = 0; i < f->range_count; i++)
            if(cp >= f->ranges[i].first && cp <= f->ranges[i].last) { in = 1; break; }
        if(!in) return 0;
    }
    return stbtt_FindGlyphIndex(&f->info, (int)cp) != 0;
}

/* Find a face for a codepoint, walking the family list. `families` is an
 * array of resolved family names. Returns NULL when no face has the glyph. */
static neko_face *find_face_for_cp(neko_font_service *fs, char **families, size_t nfam, int weight, int italic,
                                   uint32_t cp, neko_face *primary)
{
    for(size_t fi = 0; fi < nfam; fi++)
    {
        neko_face *best = NULL;
        int best_score = 0x7fffffff;
        for(size_t i = 0; i < fs->face_count; i++)
        {
            neko_face *f = fs->faces[i];
            if(strcmp(f->family_key, families[fi]) != 0) continue;
            if(!face_supports(f, cp)) continue;
            int score = abs(f->weight - weight) + (f->italic != italic ? 1000 : 0);
            if(score < best_score) { best_score = score; best = f; }
        }
        if(best) return best;
    }
    /* fallback: default family chain and @font-face subsets that carry the glyph */
    if(primary && face_supports(primary, cp)) return primary;
    for(size_t i = 0; i < fs->face_count; i++)
    {
        neko_face *f = fs->faces[i];
        if(face_supports(f, cp))
        {
            /* only use faces from the default family chain or custom subsets */
            return f;
        }
    }
    (void)primary;
    return NULL;
}

static neko_face *pick_primary(neko_font_service *fs, char **families, size_t nfam, int weight, int italic)
{
    for(size_t fi = 0; fi < nfam; fi++)
    {
        neko_face *best = NULL;
        int best_score = 0x7fffffff;
        for(size_t i = 0; i < fs->face_count; i++)
        {
            neko_face *f = fs->faces[i];
            if(strcmp(f->family_key, families[fi]) != 0) continue;
            if(f->has_range) continue; /* unicode-range subset faces do not define primary metrics */
            int score = abs(f->weight - weight) + (f->italic != italic ? 1000 : 0);
            if(score < best_score) { best_score = score; best = f; }
        }
        if(best) return best;
    }
    /* any face at all (e.g. only unicode-range subsets registered) */
    neko_face *best = NULL;
    int best_score = 0x7fffffff;
    for(size_t i = 0; i < fs->face_count; i++)
    {
        neko_face *f = fs->faces[i];
        int score = abs(f->weight - weight) + (f->italic != italic ? 1000 : 0);
        if(score < best_score) { best_score = score; best = f; }
    }
    return best;
}

static size_t split_families(neko_font_service *fs, const char *list, char ***out)
{
    char **items = NULL; size_t n = 0, cap = 0;
    const char *p = list ? list : "";
    while(*p)
    {
        const char *comma = strchr(p, ',');
        const char *end = comma ? comma : p + strlen(p);
        if(end > p)
        {
            size_t bl = (size_t)(end - p);
            char resolved[160];
            resolve_family_name(fs, p, bl, resolved, sizeof(resolved));
            char key[160];
            key_lower(resolved, key, sizeof(key));
            if(key[0])
            {
                if(n == cap) { cap = cap ? cap * 2 : 4; items = (char **)realloc(items, cap * sizeof(char *)); }
                if(items) items[n++] = xstrdup(key);
            }
        }
        if(!comma) break;
        p = comma + 1;
    }
    /* append default family chain if list was empty or ended with a generic */
    if(n == 0)
    {
        char key[160];
        key_lower(fs->default_family, key, sizeof(key));
        items = (char **)realloc(items, sizeof(char *));
        if(items) items[n++] = xstrdup(key);
    }
    *out = items;
    return n;
}

static void free_families(char **fams, size_t n)
{
    for(size_t i = 0; i < n; i++) free(fams[i]);
    free(fams);
}

neko_font *neko_font_create(neko_font_service *fs, const char *family_list, float size_px, int weight, int italic)
{
    if(!fs) return NULL;
    neko_font *f = (neko_font *)calloc(1, sizeof(*f));
    if(!f) return NULL;
    f->fs = fs;
    snprintf(f->family_list, sizeof(f->family_list), "%s", family_list ? family_list : "");
    f->size = size_px > 0 ? size_px : 16.0f;
    f->weight = weight > 0 ? weight : 400;
    f->italic = italic ? 1 : 0;
    if(size_px <= 0)
    {
        /* litehtml may ask for zero-size fonts; keep a tiny valid primary */
    }
    char **fams = NULL; size_t nfam = split_families(fs, family_list, &fams);
    f->primary = pick_primary(fs, fams, nfam, f->weight, f->italic);
    if(f->primary)
    {
        float scale = stbtt_ScaleForPixelHeight(&f->primary->info, f->size);
        f->ascent = (float)f->primary->asc * scale;
        f->descent = -(float)f->primary->desc * scale;
        if(f->descent < 0) f->descent = 0;
        f->line_gap = (float)f->primary->gap * scale;
        if(f->line_gap < 0) f->line_gap = 0;
        f->height = f->ascent + f->descent;
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->primary->info, 'x', &adv, &lsb);
        f->x_height = adv > 0 ? 0.5f * f->size : 0.5f * f->size;
        stbtt_GetCodepointHMetrics(&f->primary->info, '0', &adv, &lsb);
        f->ch_width = adv * scale;
        if(f->ch_width <= 0) f->ch_width = f->size * 0.5f;
        /* synthetic bold: requested bold/black but the face is lighter */
        f->synth_bold = f->weight >= 600 && f->primary->weight < 600;
    }
    else
    {
        f->ascent = f->size * 0.8f; f->descent = f->size * 0.2f; f->height = f->size;
        f->x_height = f->size * 0.5f; f->ch_width = f->size * 0.5f; f->line_gap = 0;
    }
    free_families(fams, nfam);
    return f;
}

void neko_fonts_delete_font(neko_font_service *fs, neko_font *font)
{
    (void)fs;
    free(font);
}

void neko_font_set_decoration(neko_font *font, int line, uint32_t rgba, int color_is_current, float thickness)
{
    if(!font) return;
    font->decoration_line = line;
    font->decoration_rgba = rgba;
    font->decoration_current = color_is_current;
    font->decoration_thickness = thickness;
}

void neko_font_get_decoration(const neko_font *font, int *line, uint32_t *rgba, int *color_is_current, float *thickness)
{
    if(line) *line = font ? font->decoration_line : 0;
    if(rgba) *rgba = font ? font->decoration_rgba : 0;
    if(color_is_current) *color_is_current = font ? font->decoration_current : 1;
    if(thickness) *thickness = font ? font->decoration_thickness : 0;
}

void neko_font_get_metrics(const neko_font *f, float *ascent, float *descent, float *height,
                           float *x_height, float *ch_width, float *line_gap)
{
    if(ascent) *ascent = f ? f->ascent : 0;
    if(descent) *descent = f ? f->descent : 0;
    if(height) *height = f ? f->height : 0;
    if(x_height) *x_height = f ? f->x_height : 0;
    if(ch_width) *ch_width = f ? f->ch_width : 0;
    if(line_gap) *line_gap = f ? f->line_gap : 0;
}

static uint32_t utf8_next(const uint8_t *s, size_t len, size_t *pos)
{
    size_t i = *pos;
    if(i >= len) return 0;
    uint8_t c = s[i];
    uint32_t cp; size_t n;
    if(c < 0x80) { cp = c; n = 1; }
    else if((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
    else if((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
    else if((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
    else { *pos = i + 1; return 0xFFFD; }
    if(i + n > len) { *pos = i + 1; return 0xFFFD; }
    for(size_t k = 1; k < n; k++)
    {
        if((s[i + k] & 0xC0) != 0x80) { *pos = i + 1; return 0xFFFD; }
        cp = (cp << 6) | (s[i + k] & 0x3F);
    }
    *pos = i + n;
    return cp;
}

/* Faces for each codepoint, cached for the duration of one measure/draw. */
static neko_face *face_for(neko_font *f, char **fams, size_t nfam, uint32_t cp)
{
    if(f->primary && face_supports(f->primary, cp)) return f->primary;
    neko_face *face = find_face_for_cp(f->fs, fams, nfam, f->weight, f->italic, cp, f->primary);
    return face ? face : f->primary;
}

static float advance_for(neko_font *f, neko_face *face, uint32_t cp, int next_cp, size_t *advance_css_out)
{
    (void)advance_css_out;
    if(!face) return f->size * 0.5f;
    float scale = stbtt_ScaleForPixelHeight(&face->info, f->size);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&face->info, (int)cp, &adv, &lsb);
    float w = adv * scale;
    if(next_cp >= 0 && f->primary && face == f->primary)
        w += stbtt_GetCodepointKernAdvance(&face->info, (int)cp, next_cp) * scale;
    return w;
}

float neko_font_width(const neko_font *font, const char *text, size_t len)
{
    return neko_font_width_spacing((neko_font *)font, text, len, 0.0f);
}

float neko_font_width_spacing(neko_font *f, const char *text, size_t len, float letter_spacing)
{
    if(!f || !text) return 0;
    char **fams = NULL; size_t nfam = split_families(f->fs, f->family_list, &fams);
    const uint8_t *s = (const uint8_t *)text;
    size_t pos = 0;
    float w = 0;
    while(pos < len)
    {
        uint32_t cp = utf8_next(s, len, &pos);
        if(cp == 0) break;
        if(cp == '\n' || cp == '\r') continue;
        neko_face *face = face_for(f, fams, nfam, cp);
        uint32_t ncp = 0;
        if(pos < len)
        {
            size_t save = pos;
            ncp = utf8_next(s, len, &save);
        }
        w += advance_for(f, face, cp, ncp ? (int)ncp : -1, NULL);
        w += letter_spacing;
    }
    free_families(fams, nfam);
    return w;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static inline void blend_alpha(uint32_t *dst, uint32_t sr, uint32_t sg, uint32_t sb, int a)
{
    if(a <= 0) return;
    uint32_t d = *dst;
    uint32_t dr = (d >> 16) & 0xFF, dg = (d >> 8) & 0xFF, db = d & 0xFF;
    if(a >= 255)
    {
        *dst = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
        return;
    }
    uint32_t ia = (uint32_t)(255 - a);
    dr = (sr * (uint32_t)a + dr * ia + 127) / 255;
    dg = (sg * (uint32_t)a + dg * ia + 127) / 255;
    db = (sb * (uint32_t)a + db * ia + 127) / 255;
    *dst = 0xFF000000u | (dr << 16) | (dg << 8) | db;
}

static void draw_glyph_bitmap(uint32_t *pixels, int stride, int width, int height,
                              int x0, int y0, int gw, int gh, const unsigned char *bmp,
                              uint8_t r, uint8_t g, uint8_t b, float opacity,
                              int cx0, int cy0, int cx1, int cy1)
{
    if(!bmp || gw <= 0 || gh <= 0) return;
    int sx0 = x0 < cx0 ? cx0 - x0 : 0;
    int sy0 = y0 < cy0 ? cy0 - y0 : 0;
    int sx1 = x0 + gw > cx1 ? cx1 - x0 : gw;
    int sy1 = y0 + gh > cy1 ? cy1 - y0 : gh;
    if(sx0 < 0) sx0 = 0;
    if(sy0 < 0) sy0 = 0;
    if(sx1 > width - x0) sx1 = width - x0;
    if(sy1 > height - y0) sy1 = height - y0;
    for(int y = sy0; y < sy1; y++)
    {
        uint32_t *row = pixels + (size_t)(y0 + y) * (size_t)stride + (size_t)x0;
        const unsigned char *srow = bmp + (size_t)y * (size_t)gw;
        for(int x = sx0; x < sx1; x++)
        {
            int a = srow[x];
            if(!a) continue;
            int fa = (int)(a * opacity + 0.5f);
            if(fa <= 0) continue;
            blend_alpha(&row[x], r, g, b, fa);
        }
    }
}

float neko_font_draw(neko_font_service *fs, neko_font *f, const char *text, size_t len,
                     float x, float y, float scale, neko_font_color color, float opacity,
                     uint32_t *pixels, int stride, int width, int height,
                     int cx0, int cy0, int cx1, int cy1)
{
    if(!fs || !f || !text || !pixels) return 0;
    if(scale <= 0) scale = 1;
    if(opacity <= 0) return 0;
    if(opacity > 1) opacity = 1;
    char **fams = NULL; size_t nfam = split_families(fs, f->family_list, &fams);
    const uint8_t *s = (const uint8_t *)text;
    size_t pos = 0;
    float pen = x;
    const float dev_size = f->size * scale;
    while(pos < len)
    {
        uint32_t cp = utf8_next(s, len, &pos);
        if(cp == 0) break;
        if(cp == '\n' || cp == '\r') continue;
        neko_face *face = face_for(f, fams, nfam, cp);
        if(!face) continue;
        float fscale = stbtt_ScaleForPixelHeight(&face->info, dev_size);
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&face->info, (int)cp, &adv, &lsb);
        float advance = adv * fscale;
        int next_cp = -1;
        if(pos < len)
        {
            size_t save = pos;
            uint32_t nc = utf8_next(s, len, &save);
            if(nc) next_cp = (int)nc;
        }
        if(next_cp >= 0 && f->primary && face == f->primary)
            advance += stbtt_GetCodepointKernAdvance(&face->info, (int)cp, next_cp) * fscale;
        int gx = 0, gy = 0, gw = 0, gh = 0;
        float sx = pen, sy = y;
        unsigned char *bmp = stbtt_GetCodepointBitmap(&face->info, fscale, fscale, (int)cp, &gw, &gh, &gx, &gy);
        if(bmp)
        {
            int dx = (int)floorf(sx + 0.5f) + gx;
            int dy = (int)floorf(sy + 0.5f) + gy;
            draw_glyph_bitmap(pixels, stride, width, height, dx, dy, gw, gh, bmp,
                              color.r, color.g, color.b, opacity, cx0, cy0, cx1, cy1);
            if(f->synth_bold)
            {
                int ox = (int)(scale + 0.5f);
                if(ox < 1) ox = 1;
                draw_glyph_bitmap(pixels, stride, width, height, dx + ox, dy, gw, gh, bmp,
                                  color.r, color.g, color.b, opacity, cx0, cy0, cx1, cy1);
                advance += scale * 0.5f;
            }
            stbtt_FreeBitmap(bmp, NULL);
        }
        pen += advance;
    }
    free_families(fams, nfam);
    return pen - x;
}
