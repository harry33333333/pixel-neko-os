/* Pure bookmark / history list helpers for Neko Browse v3. */
#include "shell_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void bs_copy(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int bs_strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void bshell_entries_init(bshell_entries_t* list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bshell_entries_free(bshell_entries_t* list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

int bshell_entries_find(const bshell_entries_t* list, const char* url) {
    if (!list || !url) return -1;
    for (int i = 0; i < list->count; ++i)
        if (strcmp(list->items[i].url, url) == 0) return i;
    return -1;
}

const bshell_entry_t* bshell_entries_get(const bshell_entries_t* list, int index) {
    if (!list || index < 0 || index >= list->count) return NULL;
    return &list->items[index];
}

static int bs_reserve(bshell_entries_t* list, int want) {
    if (want <= list->cap) return 0;
    int nc = list->cap ? list->cap * 2 : 16;
    while (nc < want) nc *= 2;
    bshell_entry_t* ni = (bshell_entry_t*)realloc(list->items, (size_t)nc * sizeof(bshell_entry_t));
    if (!ni) return -1;
    list->items = ni;
    list->cap = nc;
    return 0;
}

static int bs_append(bshell_entries_t* list, const char* title, const char* url, int max_entries) {
    if (!list || !url || !url[0]) return -1;
    if (max_entries > 0 && list->count >= max_entries) return -1;
    if (bs_reserve(list, list->count + 1) != 0) return -1;
    bshell_entry_t* e = &list->items[list->count];
    bs_copy(e->title, sizeof(e->title), title && title[0] ? title : url);
    bs_copy(e->url, sizeof(e->url), url);
    list->count++;
    return list->count - 1;
}

int bstore_bookmark_add(bshell_entries_t* list, const char* title, const char* url) {
    if (!list || !url || !url[0]) return -1;
    int idx = bshell_entries_find(list, url);
    if (idx >= 0) {
        if (title && title[0]) bs_copy(list->items[idx].title, sizeof(list->items[idx].title), title);
        return idx;
    }
    return bs_append(list, title, url, BSTORE_MAX_BOOKMARKS);
}

int bstore_bookmark_toggle(bshell_entries_t* list, const char* title, const char* url) {
    if (!list || !url || !url[0]) return -1;
    int idx = bshell_entries_find(list, url);
    if (idx >= 0) {
        bstore_remove_at(list, idx);
        return 0; /* removed */
    }
    return bstore_bookmark_add(list, title, url) >= 0 ? 1 : -1; /* added */
}

int bstore_remove_at(bshell_entries_t* list, int index) {
    if (!list || index < 0 || index >= list->count) return -1;
    for (int i = index + 1; i < list->count; ++i) list->items[i - 1] = list->items[i];
    list->count--;
    return 0;
}

int bstore_history_add(bshell_entries_t* list, const char* title, const char* url) {
    if (!list || !url || !url[0]) return -1;
    int idx = bshell_entries_find(list, url);
    char t[BSTORE_TITLE_MAX];
    if (title && title[0]) bs_copy(t, sizeof(t), title);
    else if (idx >= 0) bs_copy(t, sizeof(t), list->items[idx].title);
    else bs_copy(t, sizeof(t), url);
    if (idx >= 0) bstore_remove_at(list, idx);
    if (list->count >= BSTORE_MAX_HISTORY) list->count = BSTORE_MAX_HISTORY - 1;
    if (bs_reserve(list, list->count + 1) != 0) return -1;
    for (int i = list->count; i > 0; --i) list->items[i] = list->items[i - 1];
    list->count++;
    bs_copy(list->items[0].title, sizeof(list->items[0].title), t);
    bs_copy(list->items[0].url, sizeof(list->items[0].url), url);
    return 0;
}

int bstore_history_remove_url(bshell_entries_t* list, const char* url) {
    int idx = bshell_entries_find(list, url);
    if (idx < 0) return -1;
    return bstore_remove_at(list, idx);
}

static void bs_strip_eol(char* s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
}

int bstore_parse(bshell_entries_t* list, const char* data, size_t len,
                 int is_history, int max_entries) {
    if (!list) return -1;
    if (!data) return 0;
    if (max_entries <= 0) max_entries = is_history ? BSTORE_MAX_HISTORY : BSTORE_MAX_BOOKMARKS;
    if (max_entries > (is_history ? BSTORE_MAX_HISTORY : BSTORE_MAX_BOOKMARKS))
        max_entries = is_history ? BSTORE_MAX_HISTORY : BSTORE_MAX_BOOKMARKS;
    size_t pos = 0;
    char line[1024];
    char pending_title[BSTORE_TITLE_MAX];
    char pending_url[BSTORE_URL_MAX];
    int have_pending = 0;
    int pending_tsv = 0;
    int loaded = 0;
    pending_title[0] = 0;
    pending_url[0] = 0;

    while (pos < len) {
        size_t end = pos;
        while (end < len && data[end] != '\n') ++end;
        size_t linelen = end - pos;
        if (linelen >= sizeof(line)) linelen = sizeof(line) - 1;
        memcpy(line, data + pos, linelen);
        line[linelen] = 0;
        pos = end + 1;
        bs_strip_eol(line);
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (line[0] != ' ' && line[0] != '\t') {
            /* A non-indented line ends a TSV-style raw pair. */
            if (pending_tsv && have_pending && pending_url[0]) {
                if (is_history) bstore_history_add(list, pending_title, pending_url);
                else bs_append(list, pending_title, pending_url, max_entries);
                loaded++;
                have_pending = 0;
                pending_tsv = 0;
            }
        }
        if (!*p || *p == '#' || *p == ';') continue;
        if (*p == '[') {
            if (have_pending && pending_url[0]) {
                if (is_history) bstore_history_add(list, pending_title, pending_url);
                else bs_append(list, pending_title, pending_url, max_entries);
                loaded++;
            }
            have_pending = 0;
            pending_url[0] = 0;
            pending_title[0] = 0;
            continue;
        }
        /* TSV form: url<TAB>title */
        if (!pending_tsv) {
            char* tab = strchr(p, '\t');
            if (tab && strchr(p, '=') == NULL) {
                *tab = 0;
                bs_copy(pending_url, sizeof(pending_url), p);
                bs_copy(pending_title, sizeof(pending_title), tab + 1);
                have_pending = 1;
                pending_tsv = 1;
                continue;
            }
        }
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char* key = p;
        char* val = eq + 1;
        if (bs_strcasecmp(key, "url") == 0) {
            bs_copy(pending_url, sizeof(pending_url), val);
            have_pending = 1;
        } else if (bs_strcasecmp(key, "title") == 0) {
            bs_copy(pending_title, sizeof(pending_title), val);
        }
    }
    if (have_pending && pending_url[0]) {
        if (is_history) bstore_history_add(list, pending_title, pending_url);
        else bs_append(list, pending_title, pending_url, max_entries);
        loaded++;
    }
    return loaded;
}

int bstore_serialize(const bshell_entries_t* list, char* out, size_t cap, int is_history) {
    if (!list || !out || cap == 0) return -1;
    const char* section = is_history ? "entry" : "bookmark";
    size_t len = 0;
    int n = snprintf(out, cap, "# Neko Browse %s list\n", is_history ? "history" : "bookmark");
    if (n < 0 || (size_t)n >= cap) return -1;
    len = (size_t)n;
    for (int i = 0; i < list->count; ++i) {
        const bshell_entry_t* e = &list->items[i];
        char title[BSTORE_TITLE_MAX];
        bs_copy(title, sizeof(title), e->title);
        for (char* t = title; *t; ++t) if (*t == '\n' || *t == '\r' || *t == '\t') *t = ' ';
        n = snprintf(out + len, cap - len, "[%s]\nurl=%s\ntitle=%s\n", section, e->url, title);
        if (n < 0 || (size_t)n >= cap - len) return -1;
        len += (size_t)n;
    }
    return (int)len;
}
