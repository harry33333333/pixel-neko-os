/*
 * Pixel Neko OS — Ring 3 theme (.pth) parser / serializer (Phase 4, §5)
 *
 * Pure UTF-8 INI text handling in userland.  The kernel never parses text;
 * it only receives validated pxe_theme_desc_t binary descriptors.
 */
#include <pxe/theme.h>
#include <pxe/str.h>
#include <pxe/fs.h>
#include <pxe/sys.h>
#include <pxe/mem.h>

#define THEME_DEFAULT_WALLPAPER "%SYSTEM%\\wallpapers\\neko_aurora.png"
#define THEME_DEFAULT_STARTUP   "%SYSTEM%\\sounds\\startup.wav"
#define THEME_DEFAULT_SHUTDOWN  "%SYSTEM%\\sounds\\shutdown.wav"

static char theme_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int theme_ieq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = theme_upper(*a);
        char cb = theme_upper(*b);
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int theme_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static void theme_copy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (i + 1 < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void theme_err(pxe_theme_error_t* err, int line, const char* msg) {
    if (!err) return;
    err->line = line;
    theme_copy(err->message, sizeof(err->message), msg ? msg : "");
}

static char theme_drive(char drive) {
    if (drive >= 'a' && drive <= 'z') drive = (char)(drive - 'a' + 'A');
    if (drive < 'A' || drive > 'Z') drive = 'C';
    return drive;
}

/* ====================================================================== */
/* Defaults & built-in descriptors                                        */
/* ====================================================================== */

void pxe_theme_desc_default(char drive, pxe_theme_desc_t* desc) {
    if (!desc) return;
    drive = theme_drive(drive);
    memset(desc, 0, sizeof(*desc));
    desc->size = (uint16_t)sizeof(*desc);
    desc->version = PXE_THEME_DESC_VERSION;
    desc->tier = PXE_THEME_TIER_NEKO_BASIC;
    desc->font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
    desc->glass_opacity = 55;
    desc->desktop_mode = PXE_THEME_DESKTOP_WALLPAPER;
    desc->glass_color = 0x00F4EEF8u;
    desc->desktop_color = 0x00C8D8F0u;
    desc->wallpaper_mode = 0; /* Fill */
    desc->sound_scheme = PXE_THEME_SOUND_WAV;
    desc->sound_volume = 80;
    desc->reserved0 = 0;
    pxe_theme_path_expand(THEME_DEFAULT_WALLPAPER, drive, desc->wallpaper_path,
                          sizeof(desc->wallpaper_path));
    pxe_theme_path_expand(THEME_DEFAULT_STARTUP, drive, desc->startup_wav,
                          sizeof(desc->startup_wav));
    pxe_theme_path_expand(THEME_DEFAULT_SHUTDOWN, drive, desc->shutdown_wav,
                          sizeof(desc->shutdown_wav));
    theme_copy(desc->theme_name, sizeof(desc->theme_name), "Neko Basic");
}

static const char* const k_builtin_files[PXE_THEME_BUILTIN_COUNT] = {
    "Neko Crystal.pth",
    "Neko Basic.pth",
    "Classic.pth"
};
static const char* const k_builtin_names_en[PXE_THEME_BUILTIN_COUNT] = {
    "Neko Crystal", "Neko Basic", "Classic"
};
static const char* const k_builtin_names_zh[PXE_THEME_BUILTIN_COUNT] = {
    "Neko 水晶", "Neko 基础", "经典"
};

int pxe_theme_builtin_desc(int index, char drive, pxe_theme_desc_t* out) {
    if (!out || index < 0 || index >= (int)PXE_THEME_BUILTIN_COUNT) return -1;
    pxe_theme_desc_default(drive, out);
    theme_copy(out->theme_name, sizeof(out->theme_name), k_builtin_names_en[index]);
    if (index == 0) {           /* Neko Crystal */
        out->tier = PXE_THEME_TIER_NEKO_CRYSTAL;
        out->glass_opacity = 50;
    } else if (index == 1) {    /* Neko Basic (system default) */
        out->tier = PXE_THEME_TIER_NEKO_BASIC;
        out->glass_opacity = 55;
    } else {                    /* Classic */
        out->tier = PXE_THEME_TIER_CLASSIC;
        out->font_aa = PXE_FONT_AA_BITMAP;
        out->desktop_mode = PXE_THEME_DESKTOP_COLOR;
        out->desktop_color = 0x00A8A8A8u;
        out->wallpaper_mode = 0;
    }
    return 0;
}

const char* pxe_theme_builtin_filename(int index) {
    if (index < 0 || index >= (int)PXE_THEME_BUILTIN_COUNT) return "";
    return k_builtin_files[index];
}

const char* pxe_theme_builtin_name(int index, int zh) {
    if (index < 0 || index >= (int)PXE_THEME_BUILTIN_COUNT) return "";
    return zh ? k_builtin_names_zh[index] : k_builtin_names_en[index];
}

int pxe_theme_builtin_index_of_file(const char* filename) {
    if (!filename || !*filename) return -1;
    const char* base = filename;
    for (const char* p = filename; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    for (int i = 0; i < (int)PXE_THEME_BUILTIN_COUNT; i++) {
        if (theme_ieq(base, k_builtin_files[i])) return i;
    }
    return -1;
}

int pxe_theme_name_is_builtin_file(const char* filename) {
    return pxe_theme_builtin_index_of_file(filename) >= 0;
}

int pxe_theme_is_builtin_name(const char* theme_name) {
    if (!theme_name || !*theme_name) return 0;
    for (int i = 0; i < (int)PXE_THEME_BUILTIN_COUNT; i++) {
        if (theme_ieq(theme_name, k_builtin_names_en[i]) ||
            theme_ieq(theme_name, k_builtin_names_zh[i])) {
            return 1;
        }
    }
    return 0;
}

/* ====================================================================== */
/* Paths                                                                  */
/* ====================================================================== */

static int theme_match_system_token(const char* p) {
    static const char k_tok[] = "%SYSTEM%";
    for (int i = 0; k_tok[i]; i++) {
        if (theme_upper(p[i]) != k_tok[i]) return 0;
    }
    return 1;
}

/* Joins "<dir>\\<name>" into out without triggering snprintf truncation
 * diagnostics; returns 0 on success, -1 when the result does not fit. */
static int theme_path_join(char* out, size_t cap, const char* dir, const char* name) {
    if (!out || cap == 0 || !dir || !name) return -1;
    size_t di = strlen(dir);
    size_t ni = strlen(name);
    if (di + 1 + ni + 1 > cap) {
        out[0] = '\0';
        return -1;
    }
    memcpy(out, dir, di);
    out[di] = '\\';
    memcpy(out + di + 1, name, ni + 1);
    return 0;
}

int pxe_theme_path_expand(const char* in, char drive, char* out, size_t cap) {
    if (!out || cap < 2) return -1;
    out[0] = '\0';
    if (!in) return 0;
    drive = theme_drive(drive);
    const char* p = in;
    while (theme_is_space(*p)) p++;
    size_t oi = 0;
    if (theme_match_system_token(p)) {
        char prefix[16];
        snprintf(prefix, sizeof(prefix), "%c:\\system", drive);
        for (size_t i = 0; prefix[i]; i++) {
            if (oi + 1 >= cap) return -1;
            out[oi++] = prefix[i];
        }
        p += 8;
    }
    while (*p) {
        char c = *p++;
        if (c == '/') c = '\\';
        if (oi + 1 >= cap) { out[0] = '\0'; return -1; }
        out[oi++] = c;
    }
    while (oi > 0 && theme_is_space(out[oi - 1])) oi--;
    out[oi] = '\0';
    return 0;
}

void pxe_theme_dir(char drive, char* out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "%c:\\system\\themes", theme_drive(drive));
}

int pxe_theme_path_for_name(char drive, const char* name, char* out, size_t cap) {
    if (!out || cap == 0 || !name || !*name) return -1;
    int n = snprintf(out, cap, "%c:\\system\\themes\\%s.pth",
                     theme_drive(drive), name);
    if (n < 0 || (size_t)n >= cap) {
        if (cap) out[0] = '\0';
        return -1;
    }
    return 0;
}

static void theme_normalize_rel(const char* path, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path) return;
    const char* p = path;
    /* skip drive prefix "X:" */
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':') {
        p += 2;
    }
    size_t oi = 0;
    while (*p) {
        char c = *p++;
        if (c == '/') c = '\\';
        if (c == '\\' && oi == 0) continue;       /* leading separators */
        if (c == '\\' && oi > 0 && out[oi - 1] == '\\') continue;
        if (oi + 1 >= cap) break;
        out[oi++] = c;
    }
    while (oi > 0 && out[oi - 1] == '\\') oi--;
    out[oi] = '\0';
}

int pxe_theme_path_in_themes_dir(const char* path, char drive) {
    if (!path || !*path) return 0;
    const char* p = path;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':') {
        if (drive) {
            char want = theme_drive(drive);
            if (theme_upper(p[0]) != want) return 0;
        }
        p += 2;
    } else if (drive) {
        return 0;
    }
    char rel[PXE_THEME_PATH_MAX];
    theme_normalize_rel(p, rel, sizeof(rel));
    static const char k_prefix[] = "system\\themes\\";
    for (size_t i = 0; k_prefix[i]; i++) {
        if (theme_upper(rel[i]) != theme_upper(k_prefix[i])) return 0;
    }
    const char* name = rel + sizeof(k_prefix) - 1;
    if (!*name) return 0;
    if (strchr(name, '\\')) return 0; /* nested subdirectory */
    return 1;
}

/* ====================================================================== */
/* Theme name validation                                                  */
/* ====================================================================== */

static int theme_utf8_decode_checked(const char* s, uint32_t* out_cp, int* out_len) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char c = p[0];
    if (c == 0) return 0;
    if (c < 0x80u) { *out_cp = c; *out_len = 1; return 1; }
    if ((c & 0xE0u) == 0xC0u) {
        if ((p[1] & 0xC0u) != 0x80u) return 0;
        uint32_t cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
        if (cp < 0x80u) return 0; /* overlong */
        *out_cp = cp; *out_len = 2; return 1;
    }
    if ((c & 0xF0u) == 0xE0u) {
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) return 0;
        uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) |
                      ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
        *out_cp = cp; *out_len = 3; return 1;
    }
    if ((c & 0xF8u) == 0xF0u) {
        if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u ||
            (p[3] & 0xC0u) != 0x80u) return 0;
        uint32_t cp = ((uint32_t)(c & 0x07u) << 18) |
                      ((uint32_t)(p[1] & 0x3Fu) << 12) |
                      ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
        *out_cp = cp; *out_len = 4; return 1;
    }
    return 0;
}

int pxe_theme_name_validate(const char* name, int* out_chars, int* out_bytes) {
    if (out_chars) *out_chars = 0;
    if (out_bytes) *out_bytes = 0;
    if (!name) return PXE_THEME_NAME_EMPTY;
    size_t bytes = strlen(name);
    if (out_bytes) *out_bytes = (int)bytes;
    if (bytes == 0) return PXE_THEME_NAME_EMPTY;
    if (bytes > PXE_THEME_NAME_BYTES) return PXE_THEME_NAME_TOO_LONG;

    /* Leading/trailing spaces or a trailing dot break FAT long file names. */
    if (theme_is_space(name[0]) || theme_is_space(name[bytes - 1])) {
        return PXE_THEME_NAME_BAD_CHAR;
    }
    if (name[bytes - 1] == '.') return PXE_THEME_NAME_BAD_CHAR;

    int chars = 0;
    const char* p = name;
    while (*p) {
        uint32_t cp = 0;
        int len = 0;
        if (!theme_utf8_decode_checked(p, &cp, &len)) return PXE_THEME_NAME_BAD_CHAR;
        if (cp < 0x20u || cp == 0x7Fu) return PXE_THEME_NAME_BAD_CHAR;
        switch (cp) {
            case '\\': case '/': case ':': case '*':
            case '?':  case '"': case '<': case '>': case '|':
                return PXE_THEME_NAME_BAD_CHAR;
            default: break;
        }
        chars++;
        if (chars > PXE_THEME_NAME_CHARS) return PXE_THEME_NAME_TOO_LONG;
        p += len;
    }
    if (out_chars) *out_chars = chars;
    return PXE_THEME_NAME_OK;
}

const char* pxe_theme_name_error_text(int code, int zh) {
    switch (code) {
        case PXE_THEME_NAME_OK:
            return zh ? "名称有效" : "Name is valid";
        case PXE_THEME_NAME_EMPTY:
            return zh ? "主题名不能为空" : "Theme name cannot be empty";
        case PXE_THEME_NAME_TOO_LONG:
            return zh ? "主题名过长（最多 48 个字符 / 159 字节）"
                      : "Theme name too long (max 48 chars / 159 bytes)";
        case PXE_THEME_NAME_BAD_CHAR:
            return zh ? "主题名含非法字符（不允许 \\ / : * ? \" < > | 或控制字符）"
                      : "Theme name has invalid characters (\\ / : * ? \" < > | are not allowed)";
        default:
            return zh ? "主题名无效" : "Invalid theme name";
    }
}

/* ====================================================================== */
/* Colour helpers                                                         */
/* ====================================================================== */

const char* pxe_theme_color_to_hex(uint32_t rgb, char* out, size_t cap) {
    if (!out || cap == 0) return "";
    snprintf(out, cap, "#%06X", (unsigned)(rgb & 0x00FFFFFFu));
    return out;
}

static int theme_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int pxe_theme_hex_to_color(const char* text, uint32_t* out) {
    if (!text || !out) return -1;
    const char* p = text;
    while (theme_is_space(*p)) p++;
    if (*p == '#') p++;
    else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t v = 0;
    int digits = 0;
    for (; digits < 6; digits++) {
        int d = theme_hex_digit(p[digits]);
        if (d < 0) return -1;
        v = (v << 4) | (uint32_t)d;
    }
    const char* tail = p + 6;
    while (theme_is_space(*tail)) tail++;
    if (*tail != '\0') return -1;
    *out = v & 0x00FFFFFFu;
    return 0;
}

/* ====================================================================== */
/* Descriptor validation                                                  */
/* ====================================================================== */

static int theme_field_nul_terminated(const char* field, size_t cap) {
    for (size_t i = 0; i < cap; i++) {
        if (field[i] == '\0') return 1;
    }
    return 0;
}

int pxe_theme_desc_validate(const pxe_theme_desc_t* d) {
    if (!d) return PXE_THEME_ERR_DESC;
    if (d->size != (uint16_t)sizeof(pxe_theme_desc_t)) return PXE_THEME_ERR_DESC;
    if (d->version != PXE_THEME_DESC_VERSION) return PXE_THEME_ERR_DESC;
    if (d->tier > PXE_THEME_TIER_NEKO_CRYSTAL) return PXE_THEME_ERR_DESC;
    if (d->font_aa > PXE_FONT_AA_CLEARTYPE_BGR) return PXE_THEME_ERR_DESC;
    if (d->glass_opacity > 100u) return PXE_THEME_ERR_DESC;
    if (d->desktop_mode > PXE_THEME_DESKTOP_WALLPAPER) return PXE_THEME_ERR_DESC;
    if (d->wallpaper_mode > 4u) return PXE_THEME_ERR_DESC;
    if (d->sound_scheme > PXE_THEME_SOUND_SILENT) return PXE_THEME_ERR_DESC;
    if (d->sound_volume > 100u) return PXE_THEME_ERR_DESC;
    if ((d->glass_color & 0xFF000000u) != 0u) return PXE_THEME_ERR_DESC;
    if ((d->desktop_color & 0xFF000000u) != 0u) return PXE_THEME_ERR_DESC;
    if (!theme_field_nul_terminated(d->wallpaper_path, sizeof(d->wallpaper_path)) ||
        !theme_field_nul_terminated(d->startup_wav, sizeof(d->startup_wav)) ||
        !theme_field_nul_terminated(d->shutdown_wav, sizeof(d->shutdown_wav)) ||
        !theme_field_nul_terminated(d->theme_name, sizeof(d->theme_name))) {
        return PXE_THEME_ERR_DESC;
    }
    if (pxe_theme_name_validate(d->theme_name, (int*)0, (int*)0) != PXE_THEME_NAME_OK) {
        return PXE_THEME_ERR_NAME;
    }
    return PXE_THEME_OK;
}

/* ====================================================================== */
/* Parser                                                                 */
/* ====================================================================== */

enum {
    SEC_NONE = 0,
    SEC_THEME,
    SEC_VISUAL,
    SEC_DESKTOP,
    SEC_SOUNDS,
    SEC_UNKNOWN
};

static int theme_parse_int(const char* s, int* out) {
    if (!s || !*s) return -1;
    int v = 0;
    int digits = 0;
    for (const char* p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        if (digits >= 5) return -1;
        v = v * 10 + (*p - '0');
        digits++;
    }
    *out = v;
    return 0;
}

/* Copies `src[0..len)` trimmed into dst (cap must be > len). */
static void theme_trim(char* dst, size_t cap, const char* src, size_t len) {
    size_t start = 0;
    while (start < len && theme_is_space(src[start])) start++;
    while (len > start && theme_is_space(src[len - 1])) len--;
    size_t n = len - start;
    if (n >= cap) n = cap - 1;
    if (n > 0) memcpy(dst, src + start, n);
    dst[n] = '\0';
}

int pxe_theme_parse_buf(const char* data, size_t len, char drive,
                        pxe_theme_desc_t* out, pxe_theme_error_t* err) {
    if (!data || !out) {
        theme_err(err, 0, "invalid arguments");
        return PXE_THEME_ERR_IO;
    }
    if (err) {
        err->line = 0;
        err->message[0] = '\0';
    }
    if (len > PXE_THEME_FILE_MAX) {
        theme_err(err, 0, "theme file is larger than 16 KiB");
        return PXE_THEME_ERR_TOO_LARGE;
    }

    drive = theme_drive(drive);
    pxe_theme_desc_default(drive, out);
    out->theme_name[0] = '\0'; /* filled by the `name=` key (or file stem) */

    int section = SEC_NONE;
    int format_seen = 0;
    int format_value = 1;
    int line_no = 0;
    size_t pos = 0;
    char line[PXE_THEME_LINE_MAX + 2];

    while (pos < len) {
        line_no++;
        size_t start = pos;
        while (pos < len && data[pos] != '\n') pos++;
        size_t raw_len = pos - start;
        if (pos < len && data[pos] == '\n') pos++;
        if (raw_len > 0 && data[start + raw_len - 1] == '\r') raw_len--;
        if (raw_len > PXE_THEME_LINE_MAX) {
            theme_err(err, line_no, "line is too long");
            return PXE_THEME_ERR_SYNTAX;
        }
        theme_trim(line, sizeof(line), data + start, raw_len);
        if (!line[0]) continue;
        if (line[0] == ';' || line[0] == '#') continue;

        /* Strip an inline ';' comment that follows whitespace
         * ("tier=basic   ; classic | basic | crystal"). */
        for (char* q = line; *q; q++) {
            if (*q == ';' && q > line && theme_is_space(q[-1])) {
                *q = '\0';
                break;
            }
        }
        size_t llen = strlen(line);
        while (llen > 0 && theme_is_space(line[llen - 1])) line[--llen] = '\0';
        if (!line[0]) continue;

        if (line[0] == '[') {
            char* close = strchr(line, ']');
            if (!close) {
                theme_err(err, line_no, "unterminated section header");
                return PXE_THEME_ERR_SYNTAX;
            }
            *close = '\0';
            char sec_name[32];
            theme_trim(sec_name, sizeof(sec_name), line + 1, strlen(line + 1));
            const char* tail = close + 1;
            while (theme_is_space(*tail)) tail++;
            if (*tail) {
                theme_err(err, line_no, "unexpected text after section header");
                return PXE_THEME_ERR_SYNTAX;
            }
            if (theme_ieq(sec_name, "theme")) section = SEC_THEME;
            else if (theme_ieq(sec_name, "visual")) section = SEC_VISUAL;
            else if (theme_ieq(sec_name, "desktop")) section = SEC_DESKTOP;
            else if (theme_ieq(sec_name, "sounds")) section = SEC_SOUNDS;
            else section = SEC_UNKNOWN;
            continue;
        }

        char* eq = strchr(line, '=');
        if (!eq) {
            theme_err(err, line_no, "expected key=value");
            return PXE_THEME_ERR_SYNTAX;
        }
        *eq = '\0';
        char key[32];
        theme_trim(key, sizeof(key), line, strlen(line));
        const char* val_src = eq + 1;
        char val[PXE_THEME_LINE_MAX + 1];
        theme_trim(val, sizeof(val), val_src, strlen(val_src));
        if (!key[0]) {
            theme_err(err, line_no, "missing key before '='");
            return PXE_THEME_ERR_SYNTAX;
        }

        if (section == SEC_UNKNOWN) continue; /* unknown sections ignored */
        if (section == SEC_NONE) {
            theme_err(err, line_no, "key outside of any [section]");
            return PXE_THEME_ERR_SYNTAX;
        }

        int iv = 0;
        uint32_t col = 0;
        if (section == SEC_THEME) {
            if (theme_ieq(key, "format")) {
                if (theme_parse_int(val, &iv) != 0 || iv < 1) {
                    theme_err(err, line_no, "invalid format version");
                    return PXE_THEME_ERR_VALUE;
                }
                if (iv > (int)PXE_THEME_DESC_VERSION) {
                    char msg[96];
                    snprintf(msg, sizeof(msg),
                             "format=%d is newer than supported format %u (upgrade the system)",
                             iv, (unsigned)PXE_THEME_DESC_VERSION);
                    theme_err(err, line_no, msg);
                    return PXE_THEME_ERR_FORMAT;
                }
                format_seen = 1;
                format_value = iv;
            } else if (theme_ieq(key, "name")) {
                int nrc = pxe_theme_name_validate(val, (int*)0, (int*)0);
                if (nrc != PXE_THEME_NAME_OK) {
                    theme_err(err, line_no, pxe_theme_name_error_text(nrc, 0));
                    return PXE_THEME_ERR_NAME;
                }
                theme_copy(out->theme_name, sizeof(out->theme_name), val);
            }
            /* name_zh / author / builtin: informational only */
            continue;
        }
        if (section == SEC_VISUAL) {
            if (theme_ieq(key, "tier")) {
                if (theme_ieq(val, "classic")) out->tier = PXE_THEME_TIER_CLASSIC;
                else if (theme_ieq(val, "basic")) out->tier = PXE_THEME_TIER_NEKO_BASIC;
                else if (theme_ieq(val, "crystal")) out->tier = PXE_THEME_TIER_NEKO_CRYSTAL;
                else {
                    theme_err(err, line_no, "invalid tier (classic | basic | crystal)");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "glass_color")) {
                if (pxe_theme_hex_to_color(val, &col) != 0) {
                    theme_err(err, line_no, "invalid glass_color (expected #RRGGBB)");
                    return PXE_THEME_ERR_VALUE;
                }
                out->glass_color = col;
            } else if (theme_ieq(key, "glass_opacity")) {
                if (theme_parse_int(val, &iv) != 0 || iv > 100) {
                    theme_err(err, line_no, "invalid glass_opacity (0..100)");
                    return PXE_THEME_ERR_VALUE;
                }
                out->glass_opacity = (uint8_t)iv;
            } else if (theme_ieq(key, "font_aa")) {
                if (theme_ieq(val, "bitmap")) out->font_aa = PXE_FONT_AA_BITMAP;
                else if (theme_ieq(val, "grayscale")) out->font_aa = PXE_FONT_AA_GRAYSCALE;
                else if (theme_ieq(val, "cleartype_rgb")) out->font_aa = PXE_FONT_AA_CLEARTYPE_RGB;
                else if (theme_ieq(val, "cleartype_bgr")) out->font_aa = PXE_FONT_AA_CLEARTYPE_BGR;
                else {
                    theme_err(err, line_no,
                              "invalid font_aa (bitmap | grayscale | cleartype_rgb | cleartype_bgr)");
                    return PXE_THEME_ERR_VALUE;
                }
            }
            continue;
        }
        if (section == SEC_DESKTOP) {
            if (theme_ieq(key, "mode")) {
                if (theme_ieq(val, "wallpaper")) out->desktop_mode = PXE_THEME_DESKTOP_WALLPAPER;
                else if (theme_ieq(val, "color")) out->desktop_mode = PXE_THEME_DESKTOP_COLOR;
                else {
                    theme_err(err, line_no, "invalid desktop mode (wallpaper | color)");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "wallpaper")) {
                if (!val[0]) out->wallpaper_path[0] = '\0';
                else if (pxe_theme_path_expand(val, drive, out->wallpaper_path,
                                               sizeof(out->wallpaper_path)) != 0) {
                    theme_err(err, line_no, "wallpaper path is too long");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "wallpaper_mode")) {
                if (theme_ieq(val, "fill")) out->wallpaper_mode = 0;
                else if (theme_ieq(val, "fit")) out->wallpaper_mode = 1;
                else if (theme_ieq(val, "stretch")) out->wallpaper_mode = 2;
                else if (theme_ieq(val, "tile")) out->wallpaper_mode = 3;
                else if (theme_ieq(val, "center")) out->wallpaper_mode = 4;
                else {
                    theme_err(err, line_no,
                              "invalid wallpaper_mode (fill | fit | stretch | tile | center)");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "color")) {
                if (pxe_theme_hex_to_color(val, &col) != 0) {
                    theme_err(err, line_no, "invalid color (expected #RRGGBB)");
                    return PXE_THEME_ERR_VALUE;
                }
                out->desktop_color = col;
            }
            continue;
        }
        if (section == SEC_SOUNDS) {
            if (theme_ieq(key, "scheme")) {
                if (theme_ieq(val, "wav")) out->sound_scheme = PXE_THEME_SOUND_WAV;
                else if (theme_ieq(val, "beeper")) out->sound_scheme = PXE_THEME_SOUND_BEEPER;
                else if (theme_ieq(val, "silent")) out->sound_scheme = PXE_THEME_SOUND_SILENT;
                else {
                    theme_err(err, line_no, "invalid scheme (wav | beeper | silent)");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "startup")) {
                if (!val[0]) out->startup_wav[0] = '\0';
                else if (pxe_theme_path_expand(val, drive, out->startup_wav,
                                               sizeof(out->startup_wav)) != 0) {
                    theme_err(err, line_no, "startup path is too long");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "shutdown")) {
                if (!val[0]) out->shutdown_wav[0] = '\0';
                else if (pxe_theme_path_expand(val, drive, out->shutdown_wav,
                                               sizeof(out->shutdown_wav)) != 0) {
                    theme_err(err, line_no, "shutdown path is too long");
                    return PXE_THEME_ERR_VALUE;
                }
            } else if (theme_ieq(key, "volume")) {
                if (theme_parse_int(val, &iv) != 0 || iv > 100) {
                    theme_err(err, line_no, "invalid volume (0..100)");
                    return PXE_THEME_ERR_VALUE;
                }
                out->sound_volume = (uint8_t)iv;
            }
            continue;
        }
    }

    (void)format_seen;
    (void)format_value;
    out->size = (uint16_t)sizeof(*out);
    out->version = PXE_THEME_DESC_VERSION;
    return PXE_THEME_OK;
}

static void theme_stem_from_path(const char* path, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!path) return;
    const char* base = path;
    for (const char* p = path; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    size_t n = strlen(base);
    if (n > 4 && theme_ieq(base + n - 4, ".pth")) n -= 4;
    if (n >= cap) n = cap - 1;
    memcpy(out, base, n);
    out[n] = '\0';
    if (pxe_theme_name_validate(out, (int*)0, (int*)0) != PXE_THEME_NAME_OK) {
        theme_copy(out, cap, "Theme");
    }
}

int pxe_theme_parse_file(const char* path, char drive, pxe_theme_desc_t* out,
                         pxe_theme_error_t* err) {
    if (!path || !out) {
        theme_err(err, 0, "invalid arguments");
        return PXE_THEME_ERR_IO;
    }
    if (err) {
        err->line = 0;
        err->message[0] = '\0';
    }
    pxe_dirent_t st;
    if (pxe_stat(path, &st) != 0 || st.is_dir) {
        theme_err(err, 0, "theme file not found");
        return PXE_THEME_ERR_IO;
    }
    if (st.size > PXE_THEME_FILE_MAX) {
        theme_err(err, 0, "theme file is larger than 16 KiB");
        return PXE_THEME_ERR_TOO_LARGE;
    }
    char* buf = (char*)malloc(PXE_THEME_FILE_MAX + 1);
    if (!buf) {
        theme_err(err, 0, "out of memory");
        return PXE_THEME_ERR_IO;
    }
    int n = pxe_read_file(path, buf, PXE_THEME_FILE_MAX);
    if (n < 0) {
        free(buf);
        theme_err(err, 0, "cannot read theme file");
        return PXE_THEME_ERR_IO;
    }
    buf[n] = '\0';
    int rc = pxe_theme_parse_buf(buf, (size_t)n, drive, out, err);
    free(buf);
    if (rc != PXE_THEME_OK) return rc;

    if (out->theme_name[0] == '\0') {
        theme_stem_from_path(path, out->theme_name, sizeof(out->theme_name));
    }
    int vrc = pxe_theme_desc_validate(out);
    if (vrc != PXE_THEME_OK) {
        theme_err(err, 0, "theme descriptor failed validation");
        return vrc;
    }
    return PXE_THEME_OK;
}

/* ====================================================================== */
/* Serializer                                                             */
/* ====================================================================== */

static void theme_path_compress(const char* abs, char drive, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!abs || !*abs) return;
    drive = theme_drive(drive);
    char prefix[12];
    snprintf(prefix, sizeof(prefix), "%c:\\system", drive);
    size_t plen = strlen(prefix);
    int match = 1;
    for (size_t i = 0; i < plen; i++) {
        char a = abs[i];
        char b = prefix[i];
        if (a == '/' && b == '\\') continue;
        if (theme_upper(a) != theme_upper(b)) { match = 0; break; }
    }
    if (match && (abs[plen] == '\\' || abs[plen] == '/' || abs[plen] == '\0')) {
        size_t oi = 0;
        const char* tok = "%SYSTEM%";
        for (size_t i = 0; tok[i] && oi + 1 < cap; i++) out[oi++] = tok[i];
        const char* rest = abs + plen;
        while (*rest && oi + 1 < cap) {
            char c = *rest++;
            if (c == '/') c = '\\';
            out[oi++] = c;
        }
        out[oi] = '\0';
        return;
    }
    theme_copy(out, cap, abs);
}

static const char* theme_tier_token(uint8_t tier) {
    if (tier == PXE_THEME_TIER_CLASSIC) return "classic";
    if (tier == PXE_THEME_TIER_NEKO_CRYSTAL) return "crystal";
    return "basic";
}

static const char* theme_aa_token(uint8_t aa) {
    switch (aa) {
        case PXE_FONT_AA_BITMAP: return "bitmap";
        case PXE_FONT_AA_GRAYSCALE: return "grayscale";
        case PXE_FONT_AA_CLEARTYPE_BGR: return "cleartype_bgr";
        case PXE_FONT_AA_CLEARTYPE_RGB:
        default: return "cleartype_rgb";
    }
}

static const char* theme_mode_token(uint8_t mode) {
    return (mode == PXE_THEME_DESKTOP_COLOR) ? "color" : "wallpaper";
}

static const char* theme_wp_mode_token(uint8_t mode) {
    switch (mode) {
        case 1: return "fit";
        case 2: return "stretch";
        case 3: return "tile";
        case 4: return "center";
        case 0:
        default: return "fill";
    }
}

static const char* theme_scheme_token(uint8_t scheme) {
    switch (scheme) {
        case PXE_THEME_SOUND_BEEPER: return "beeper";
        case PXE_THEME_SOUND_SILENT: return "silent";
        case PXE_THEME_SOUND_WAV:
        default: return "wav";
    }
}

int pxe_theme_serialize(const pxe_theme_desc_t* d, char drive, char* out, size_t cap) {
    if (!d || !out || cap < 128) return -1;
    char glass_hex[16], color_hex[16];
    char wpath[PXE_THEME_PATH_MAX], spath[PXE_THEME_PATH_MAX], dpath[PXE_THEME_PATH_MAX];
    pxe_theme_color_to_hex(d->glass_color, glass_hex, sizeof(glass_hex));
    pxe_theme_color_to_hex(d->desktop_color, color_hex, sizeof(color_hex));
    theme_path_compress(d->wallpaper_path, drive, wpath, sizeof(wpath));
    theme_path_compress(d->startup_wav, drive, spath, sizeof(spath));
    theme_path_compress(d->shutdown_wav, drive, dpath, sizeof(dpath));

    int n = snprintf(out, cap,
        "; Pixel Neko OS Theme\n"
        "[theme]\n"
        "format=%u\n"
        "name=%s\n"
        "author=Virtual_Desktop\n"
        "builtin=0\n"
        "\n"
        "[visual]\n"
        "tier=%s\n"
        "glass_color=%s\n"
        "glass_opacity=%u\n"
        "font_aa=%s\n"
        "\n"
        "[desktop]\n"
        "mode=%s\n"
        "wallpaper=%s\n"
        "wallpaper_mode=%s\n"
        "color=%s\n"
        "\n"
        "[sounds]\n"
        "scheme=%s\n"
        "startup=%s\n"
        "shutdown=%s\n"
        "volume=%u\n",
        (unsigned)PXE_THEME_DESC_VERSION,
        d->theme_name,
        theme_tier_token(d->tier),
        glass_hex,
        (unsigned)d->glass_opacity,
        theme_aa_token(d->font_aa),
        theme_mode_token(d->desktop_mode),
        wpath,
        theme_wp_mode_token(d->wallpaper_mode),
        color_hex,
        theme_scheme_token(d->sound_scheme),
        spath,
        dpath,
        (unsigned)d->sound_volume);
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
}

/* ====================================================================== */
/* File persistence                                                       */
/* ====================================================================== */

int pxe_theme_save_file(const char* path, const pxe_theme_desc_t* desc, char drive) {
    if (!path || !*path || !desc) return -1;
    /* Built-in theme files are read-only: only the kernel may restore them. */
    if (pxe_theme_name_is_builtin_file(path)) return -1;
    int vrc = pxe_theme_desc_validate(desc);
    if (vrc != PXE_THEME_OK) return -1;

    char* buf = (char*)malloc(PXE_THEME_FILE_MAX + 1);
    if (!buf) return -1;
    int n = pxe_theme_serialize(desc, drive, buf, PXE_THEME_FILE_MAX + 1);
    if (n <= 0) {
        free(buf);
        return -1;
    }

    char tmp[PXE_THEME_PATH_MAX + 16];
    int tlen = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (tlen <= 0 || (size_t)tlen >= sizeof(tmp)) {
        free(buf);
        return -1;
    }

    /* 1) Write the complete new content to "<path>.tmp" (a read-only medium
     *    fails here, before anything is touched).
     * 2) Atomically swap it in: remove the previous file first because FAT
     *    rename() refuses to overwrite an existing name, then rename the
     *    temp file into place.
     * 3) If either step is refused, fall back to a direct overwrite so a
     *    theme can still be saved. */
    int rc = pxe_write_file(tmp, buf, (size_t)n);
    if (rc == 0) {
        pxe_dirent_t st;
        int existed = (pxe_stat(path, &st) == 0);
        int removed = 1;
        if (existed) removed = (pxe_unlink(path) == 0) ? 1 : 0;
        if (removed && pxe_rename(tmp, path) == 0) {
            free(buf);
            return 0;
        }
        rc = pxe_write_file(path, buf, (size_t)n);
    }
    free(buf);
    (void)pxe_unlink(tmp);
    return (rc == 0) ? 0 : -1;
}

int pxe_theme_delete_file(const char* path) {
    if (!path || !*path) return -1;
    if (pxe_theme_name_is_builtin_file(path)) return -1; /* built-ins are read-only */
    pxe_dirent_t st;
    if (pxe_stat(path, &st) != 0) return -1;
    if (st.is_dir) return -1;
    return (pxe_unlink(path) == 0) ? 0 : -1;
}

/* ====================================================================== */
/* Directory scan                                                         */
/* ====================================================================== */

static int theme_entry_name_cmp(const pxe_theme_entry_t* a, const pxe_theme_entry_t* b) {
    const unsigned char* pa = (const unsigned char*)a->name;
    const unsigned char* pb = (const unsigned char*)b->name;
    while (*pa && *pb) {
        int ca = (*pa >= 'A' && *pa <= 'Z') ? (*pa - 'A' + 'a') : *pa;
        int cb = (*pb >= 'A' && *pb <= 'Z') ? (*pb - 'A' + 'a') : *pb;
        if (ca != cb) return ca - cb;
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

static int theme_has_pth_ext(const char* name) {
    size_t n = strlen(name);
    return n > 4 && theme_ieq(name + n - 4, ".pth");
}

int pxe_theme_scan(char drive, pxe_theme_entry_t* out, int max_entries) {
    if (!out || max_entries <= 0) return 0;
    drive = theme_drive(drive);
    if (max_entries > PXE_THEME_SCAN_MAX) max_entries = PXE_THEME_SCAN_MAX;
    int count = 0;

    char dir[PXE_THEME_PATH_MAX];
    pxe_theme_dir(drive, dir, sizeof(dir));

    /* 1) Always list the three built-in themes first. */
    for (int i = 0; i < (int)PXE_THEME_BUILTIN_COUNT && count < max_entries; i++) {
        pxe_theme_entry_t* e = &out[count++];
        memset(e, 0, sizeof(*e));
        e->kind = PXE_THEME_ITEM_BUILTIN;
        e->builtin = 1;
        (void)theme_path_join(e->path, sizeof(e->path), dir, pxe_theme_builtin_filename(i));
        int rc = pxe_theme_parse_file(e->path, drive, &e->desc, &e->err);
        if (rc != PXE_THEME_OK) {
            /* File missing (LiveCD / deleted) or broken: fall back to the
             * in-memory read-only descriptor so the built-in stays usable. */
            pxe_theme_builtin_desc(i, drive, &e->desc);
            e->err.line = 0;
            e->err.message[0] = '\0';
        }
        e->valid = 1;
        theme_copy(e->name, sizeof(e->name), e->desc.theme_name);
        if (!e->name[0]) {
            theme_copy(e->name, sizeof(e->name), pxe_theme_builtin_name(i, 0));
        }
    }

    /* 2) Scan the directory for user themes. */
    pxe_dirent_t* ents = (pxe_dirent_t*)malloc(sizeof(pxe_dirent_t) * 512u);
    if (ents) {
        int n = pxe_listdir(dir, ents, 512);
        if (n > 0) {
            for (int i = 0; i < n && count < max_entries; i++) {
                if (ents[i].is_dir) continue;
                if (!theme_has_pth_ext(ents[i].name)) continue;
                if (pxe_theme_name_is_builtin_file(ents[i].name)) continue;

                pxe_theme_entry_t* e = &out[count++];
                memset(e, 0, sizeof(*e));
                e->builtin = 0;
                (void)theme_path_join(e->path, sizeof(e->path), dir, ents[i].name);
                int rc = pxe_theme_parse_file(e->path, drive, &e->desc, &e->err);
                if (rc == PXE_THEME_OK) {
                    e->kind = PXE_THEME_ITEM_USER;
                    e->valid = 1;
                    theme_copy(e->name, sizeof(e->name), e->desc.theme_name);
                    if (!e->name[0]) {
                        theme_stem_from_path(e->path, e->name, sizeof(e->name));
                    }
                } else {
                    e->kind = PXE_THEME_ITEM_BROKEN;
                    e->valid = 0;
                    theme_stem_from_path(e->path, e->name, sizeof(e->name));
                }
            }
        }
        free(ents);
    }

    /* 3) Sort the user entries (after the built-ins): valid themes first by
     * display name, then the broken/gray entries by file name. */
    int user_start = (count < (int)PXE_THEME_BUILTIN_COUNT)
                     ? count : (int)PXE_THEME_BUILTIN_COUNT;
    for (int i = user_start; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            int ai = out[i].kind == PXE_THEME_ITEM_BROKEN ? 1 : 0;
            int aj = out[j].kind == PXE_THEME_ITEM_BROKEN ? 1 : 0;
            int swap = 0;
            if (ai != aj) swap = ai > aj;
            else swap = theme_entry_name_cmp(&out[i], &out[j]) > 0;
            if (swap) {
                pxe_theme_entry_t tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
        }
    }
    return count;
}

/* ====================================================================== */
/* Labels                                                                 */
/* ====================================================================== */

const char* pxe_theme_tier_label(uint8_t tier, int zh) {
    switch (tier) {
        case PXE_THEME_TIER_CLASSIC:
            return zh ? "经典 (Classic)" : "Classic";
        case PXE_THEME_TIER_NEKO_CRYSTAL:
            return zh ? "Neko 水晶" : "Neko Crystal";
        case PXE_THEME_TIER_NEKO_BASIC:
        default:
            return zh ? "Neko 基础" : "Neko Basic";
    }
}

const char* pxe_theme_aa_label(uint8_t font_aa, int zh) {
    switch (font_aa) {
        case PXE_FONT_AA_BITMAP:
            return zh ? "点阵字体" : "Bitmap";
        case PXE_FONT_AA_GRAYSCALE:
            return zh ? "灰度抗锯齿" : "Grayscale AA";
        case PXE_FONT_AA_CLEARTYPE_BGR:
            return zh ? "ClearType (BGR)" : "ClearType (BGR)";
        case PXE_FONT_AA_CLEARTYPE_RGB:
        default:
            return zh ? "ClearType (RGB)" : "ClearType (RGB)";
    }
}

const char* pxe_theme_sound_label(uint8_t scheme, int zh) {
    switch (scheme) {
        case PXE_THEME_SOUND_BEEPER:
            return zh ? "蜂鸣器" : "Beeper";
        case PXE_THEME_SOUND_SILENT:
            return zh ? "静音" : "Silent";
        case PXE_THEME_SOUND_WAV:
        default:
            return zh ? "音频 WAV" : "WAV audio";
    }
}

const char* pxe_theme_wp_mode_label(uint8_t mode, int zh) {
    switch (mode) {
        case 1: return zh ? "适应" : "Fit";
        case 2: return zh ? "拉伸" : "Stretch";
        case 3: return zh ? "平铺" : "Tile";
        case 4: return zh ? "居中" : "Center";
        case 0:
        default: return zh ? "填充" : "Fill";
    }
}

const char* pxe_theme_rc_text(int rc, int zh) {
    switch (rc) {
        case PXE_THEME_RC_OK:
            return zh ? "已应用" : "Applied";
        case PXE_THEME_RC_CRYSTAL_UNAVAILABLE:
            return zh ? "Neko Crystal 当前不可用，已改用 Neko Basic 显示"
                      : "Neko Crystal is unavailable; showing Neko Basic instead";
        case PXE_THEME_RC_READONLY_FALLBACK:
            return zh ? "只读介质：主题仅在本次会话生效"
                      : "Read-only media: theme applied for this session only";
        case PXE_THEME_RC_ERR_BUSY:
            return zh ? "另一个程序正在修改主题" : "Another program is editing the theme";
        case PXE_THEME_RC_ERR_INVALID:
            return zh ? "主题数据无效" : "Invalid theme data";
        case PXE_THEME_RC_ERR_NO_SESSION:
            return zh ? "没有活动的主题预览会话" : "No active theme preview session";
        case PXE_THEME_RC_ERR_SHUTDOWN:
            return zh ? "系统正在关机，无法切换主题" : "System is shutting down";
        default:
            return zh ? "主题操作失败" : "Theme operation failed";
    }
}
