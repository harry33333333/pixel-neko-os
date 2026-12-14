/* Bookmarks / history persistence for Neko Browse v2. */
#include "bookmarks.h"
#include "../browser_engine.h"
#include <pxe/fs.h>
#include <pxe/sys.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void bk_copy(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    /* avoid splitting a UTF-8 sequence when truncating */
    if (src[n] & 0x80) {
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int bk_strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void bbk_list_init(bbk_list_t* list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bbk_list_free(bbk_list_t* list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

int bbk_count(const bbk_list_t* list) { return list ? list->count : 0; }

const bbk_entry_t* bbk_get(const bbk_list_t* list, int index) {
    if (!list || index < 0 || index >= list->count) return NULL;
    return &list->items[index];
}

int bbk_find(const bbk_list_t* list, const char* url) {
    if (!list || !url) return -1;
    for (int i = 0; i < list->count; ++i) {
        if (strcmp(list->items[i].url, url) == 0) return i;
    }
    return -1;
}

static int bk_reserve(bbk_list_t* list, int want) {
    if (want <= list->cap) return 0;
    int nc = list->cap ? list->cap * 2 : 16;
    while (nc < want) nc *= 2;
    bbk_entry_t* ni = (bbk_entry_t*)realloc(list->items, (size_t)nc * sizeof(bbk_entry_t));
    if (!ni) return -1;
    list->items = ni;
    list->cap = nc;
    return 0;
}

static int bk_append(bbk_list_t* list, const char* title, const char* url, int max_entries) {
    if (!list || !url || !url[0]) return -1;
    if (max_entries > 0 && list->count >= max_entries) return -1;
    if (bk_reserve(list, list->count + 1) != 0) return -1;
    bbk_entry_t* e = &list->items[list->count];
    bk_copy(e->title, sizeof(e->title), title ? title : url);
    bk_copy(e->url, sizeof(e->url), url);
    list->count++;
    return list->count - 1;
}

int bbk_add(bbk_list_t* list, const char* title, const char* url) {
    if (!list || !url || !url[0]) return -1;
    int idx = bbk_find(list, url);
    if (idx >= 0) {
        bk_copy(list->items[idx].title, sizeof(list->items[idx].title), title ? title : url);
        return idx;
    }
    return bk_append(list, title, url, BBK_MAX_BOOKMARKS);
}

int bbk_remove(bbk_list_t* list, int index) {
    if (!list || index < 0 || index >= list->count) return -1;
    for (int i = index + 1; i < list->count; ++i) list->items[i - 1] = list->items[i];
    list->count--;
    return 0;
}

int bbk_remove_url(bbk_list_t* list, const char* url) {
    int idx = bbk_find(list, url);
    if (idx < 0) return -1;
    return bbk_remove(list, idx);
}

int bhist_add(bbk_list_t* list, const char* title, const char* url) {
    if (!list || !url || !url[0]) return -1;
    int idx = bbk_find(list, url);
    char t[BBK_TITLE_MAX];
    if (title && title[0]) bk_copy(t, sizeof(t), title);
    else if (idx >= 0) bk_copy(t, sizeof(t), list->items[idx].title);
    else bk_copy(t, sizeof(t), url);
    if (idx >= 0) bbk_remove(list, idx);
    if (list->count >= BHIST_MAX_ENTRIES) list->count = BHIST_MAX_ENTRIES - 1;
    if (bk_reserve(list, list->count + 1) != 0) return -1;
    for (int i = list->count; i > 0; --i) list->items[i] = list->items[i - 1];
    list->count++;
    bk_copy(list->items[0].title, sizeof(list->items[0].title), t);
    bk_copy(list->items[0].url, sizeof(list->items[0].url), url);
    return 0;
}

/* ---- paths ---- */

static int bk_sys_drive(void) {
    pxe_basic_sysinfo_t info;
    memset(&info, 0, sizeof(info));
    if (pxe_sys_get_basic_info(&info) == 0 && info.system_drive >= 'A' && info.system_drive <= 'Z')
        return info.system_drive;
    return 'C';
}

static int bk_make_path(char* out, size_t cap, const char* leaf) {
    if (!out || !cap) return -1;
    int n = snprintf(out, cap, "%c:\\system\\browser\\%s", bk_sys_drive(), leaf);
    if (n <= 0 || (size_t)n >= cap) return -1;
    return 0;
}

int bbk_default_path(char* out, size_t cap) { return bk_make_path(out, cap, "bookmarks.ini"); }
int bhist_default_path(char* out, size_t cap) { return bk_make_path(out, cap, "history.ini"); }

static void bk_ensure_parent_dir(const char* path) {
    if (!path || !path[0]) return;
    char dir[520];
    bk_copy(dir, sizeof(dir), path);
    char* sep = NULL;
    for (char* p = dir; *p; ++p) {
        if (*p == '\\' || *p == '/') sep = p;
    }
    if (!sep || sep == dir) return;
    *sep = 0;
    (void)pxe_mkdir(dir);
    /* Some systems need the intermediate directory separately. */
    char* sep2 = NULL;
    for (char* p = dir; *p; ++p) {
        if (*p == '\\' || *p == '/') sep2 = p;
    }
    if (sep2 && sep2 != dir) {
        char parent[520];
        bk_copy(parent, sizeof(parent), dir);
        parent[sep2 - dir] = 0;
        if (parent[0] && strchr(parent, '\\')) (void)pxe_mkdir(parent);
    }
}

/* ---- parsing and writing ---- */

static void bk_strip_eol(char* s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}

typedef struct bk_pending {
    char title[BBK_TITLE_MAX];
    char url[BBK_URL_MAX];
    int have;
} bk_pending_t;

int bbk_load(bbk_list_t* list, const char* path, int max_entries, int is_history) {
    if (!list) return -1;
    list->count = 0;
    if (!path || !path[0]) return -1;
    const size_t cap = 96 * 1024;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    int n = pxe_read_file(path, buf, cap - 1);
    if (n < 0) { free(buf); return -1; }
    if ((size_t)n >= cap) n = (int)(cap - 1);
    buf[n] = 0;
    bk_pending_t pend;
    memset(&pend, 0, sizeof(pend));
    char* p = buf;
    while (*p) {
        char* line = p;
        char* nl = p;
        while (*nl && *nl != '\n') ++nl;
        if (*nl == '\n') { *nl = 0; p = nl + 1; } else p = nl;
        bk_strip_eol(line);
        /* trim leading spaces */
        while (*line == ' ' || *line == '\t') ++line;
        if (!*line || *line == '#' || *line == ';') continue;
        if (*line == '[') {
            if (pend.have && pend.url[0]) {
                if (is_history) bhist_add(list, pend.title, pend.url);
                else bk_append(list, pend.title, pend.url, max_entries > 0 ? max_entries : BBK_MAX_BOOKMARKS);
            }
            memset(&pend, 0, sizeof(pend));
            continue;
        }
        char* eq = line;
        while (*eq && *eq != '=') ++eq;
        if (!*eq) continue;
        *eq = 0;
        const char* key = line;
        const char* val = eq + 1;
        if (bk_strcasecmp(key, "url") == 0) {
            bk_copy(pend.url, sizeof(pend.url), val);
            pend.have = 1;
        } else if (bk_strcasecmp(key, "title") == 0) {
            bk_copy(pend.title, sizeof(pend.title), val);
        }
    }
    if (pend.have && pend.url[0]) {
        if (is_history) bhist_add(list, pend.title, pend.url);
        else bk_append(list, pend.title, pend.url, max_entries > 0 ? max_entries : BBK_MAX_BOOKMARKS);
    }
    free(buf);
    return list->count;
}

int bbk_save(const bbk_list_t* list, const char* path, const char* section) {
    if (!list || !path || !path[0]) return -1;
    if (!section) section = "bookmark";
    bk_ensure_parent_dir(path);
    size_t cap = 64 * 1024;
    char* buf = (char*)malloc(cap);
    if (!buf) return -1;
    size_t len = 0;
    int n = snprintf(buf, cap, "# Neko Browse %s list\n", section);
    if (n > 0) len = (size_t)n;
    for (int i = 0; i < list->count; ++i) {
        const bbk_entry_t* e = &list->items[i];
        char title[BBK_TITLE_MAX];
        bk_copy(title, sizeof(title), e->title);
        for (char* t = title; *t; ++t) if (*t == '\n' || *t == '\r') *t = ' ';
        n = snprintf(buf + len, cap - len, "[%s]\nurl=%s\ntitle=%s\n", section, e->url, title);
        if (n <= 0 || (size_t)n >= cap - len) break;
        len += (size_t)n;
    }
    int rc = pxe_write_file(path, buf, len);
    free(buf);
    return rc == 0 ? 0 : -1;
}

int bbk_load_default(bbk_list_t* list) {
    char path[520];
    if (bbk_default_path(path, sizeof(path)) != 0) return -1;
    return bbk_load(list, path, BBK_MAX_BOOKMARKS, 0);
}

int bbk_save_default(const bbk_list_t* list) {
    char path[520];
    if (bbk_default_path(path, sizeof(path)) != 0) return -1;
    return bbk_save(list, path, "bookmark");
}

int bhist_load_default(bbk_list_t* list) {
    char path[520];
    if (bhist_default_path(path, sizeof(path)) != 0) return -1;
    return bbk_load(list, path, BHIST_MAX_ENTRIES, 1);
}

int bhist_save_default(const bbk_list_t* list) {
    char path[520];
    if (bhist_default_path(path, sizeof(path)) != 0) return -1;
    return bbk_save(list, path, "entry");
}
