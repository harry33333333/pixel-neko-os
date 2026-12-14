/* Multi-tab model for Neko Browse v2 (pure C, no OS dependencies). */
#include "tabs.h"
#include <stdlib.h>
#include <string.h>

static void tab_copy(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void btab_init(btab_t* tab, uint32_t id, const char* url) {
    if (!tab) return;
    memset(tab, 0, sizeof(*tab));
    tab->id = id;
    tab_copy(tab->url, sizeof(tab->url), url);
    tab_copy(tab->history[0], sizeof(tab->history[0]), url);
    tab->hist_count = 1;
    tab->hist_pos = 0;
    tab_copy(tab->title, sizeof(tab->title), "");
}

void btab_set_title(btab_t* tab, const char* title) {
    if (!tab) return;
    tab_copy(tab->title, sizeof(tab->title), title ? title : "");
}

void btab_set_loading(btab_t* tab, int loading) { if (tab) tab->loading = loading ? 1 : 0; }

void btab_set_scroll(btab_t* tab, int scroll_y, int content_height) {
    if (!tab) return;
    tab->scroll_y = scroll_y < 0 ? 0 : scroll_y;
    tab->content_height = content_height < 0 ? 0 : content_height;
}

void btab_navigate(btab_t* tab, const char* url) {
    if (!tab) return;
    if (!url) url = "";
    if (tab->hist_count > 0 && tab->hist_pos >= 0 && tab->hist_pos < tab->hist_count &&
        strcmp(tab->history[tab->hist_pos], url) == 0) {
        tab_copy(tab->url, sizeof(tab->url), url);
        return;
    }
    if (tab->hist_count == 0) {
        tab_copy(tab->history[0], sizeof(tab->history[0]), url);
        tab->hist_count = 1;
        tab->hist_pos = 0;
    } else {
        /* truncate forward entries */
        tab->hist_count = tab->hist_pos + 1;
        if (tab->hist_count >= BTAB_MAX_HISTORY) {
            memmove(tab->history[0], tab->history[1], (BTAB_MAX_HISTORY - 1) * sizeof(tab->history[0]));
            tab->hist_count = BTAB_MAX_HISTORY - 1;
            tab->hist_pos--;
        }
        tab_copy(tab->history[tab->hist_pos + 1], sizeof(tab->history[0]), url);
        tab->hist_pos++;
        tab->hist_count = tab->hist_pos + 1;
    }
    tab_copy(tab->url, sizeof(tab->url), url);
}

void btab_replace_url(btab_t* tab, const char* url) {
    if (!tab) return;
    if (!url) url = "";
    tab_copy(tab->url, sizeof(tab->url), url);
    if (tab->hist_count == 0) {
        tab_copy(tab->history[0], sizeof(tab->history[0]), url);
        tab->hist_pos = 0;
        tab->hist_count = 1;
    } else {
        if (tab->hist_pos < 0) tab->hist_pos = 0;
        if (tab->hist_pos >= tab->hist_count) tab->hist_pos = tab->hist_count - 1;
        tab_copy(tab->history[tab->hist_pos], sizeof(tab->history[0]), url);
    }
}

int btab_can_back(const btab_t* tab) { return tab && tab->hist_pos > 0; }
int btab_can_forward(const btab_t* tab) { return tab && tab->hist_pos + 1 < tab->hist_count; }

int btab_back(btab_t* tab) {
    if (!btab_can_back(tab)) return 0;
    tab->hist_pos--;
    tab_copy(tab->url, sizeof(tab->url), tab->history[tab->hist_pos]);
    return 1;
}

int btab_forward(btab_t* tab) {
    if (!btab_can_forward(tab)) return 0;
    tab->hist_pos++;
    tab_copy(tab->url, sizeof(tab->url), tab->history[tab->hist_pos]);
    return 1;
}

btabs_t* btabs_create(int max_tabs) {
    if (max_tabs <= 0) max_tabs = 1;
    if (max_tabs > BTAB_MAX_TABS) max_tabs = BTAB_MAX_TABS;
    btabs_t* t = (btabs_t*)calloc(1, sizeof(btabs_t));
    if (!t) return NULL;
    t->max_tabs = max_tabs;
    t->current = -1;
    t->next_id = 1;
    return t;
}

void btabs_set_close_cb(btabs_t* t, btab_close_fn cb, void* user) {
    if (!t) return;
    t->close_cb = cb;
    t->close_user = user;
}

void btabs_destroy(btabs_t* t) {
    if (!t) return;
    for (int i = 0; i < t->count; ++i) {
        btab_t* tab = t->tabs[i];
        if (!tab) continue;
        if (t->close_cb) t->close_cb(tab, t->close_user);
        free(tab);
    }
    free(t);
}

int btabs_count(const btabs_t* t) { return t ? t->count : 0; }
int btabs_current_index(const btabs_t* t) { return t ? t->current : -1; }

btab_t* btabs_get(btabs_t* t, int idx) {
    if (!t || idx < 0 || idx >= t->count) return NULL;
    return t->tabs[idx];
}

btab_t* btabs_active(btabs_t* t) { return t ? btabs_get(t, t->current) : NULL; }

btab_t* btabs_find(btabs_t* t, uint32_t id) {
    if (!t) return NULL;
    for (int i = 0; i < t->count; ++i) {
        if (t->tabs[i] && t->tabs[i]->id == id) return t->tabs[i];
    }
    return NULL;
}

int btabs_new(btabs_t* t, const char* url) {
    if (!t || t->count >= t->max_tabs || t->count >= BTAB_MAX_TABS) return -1;
    btab_t* tab = (btab_t*)calloc(1, sizeof(btab_t));
    if (!tab) return -1;
    btab_init(tab, t->next_id++, url);
    int idx = t->count;
    t->tabs[t->count++] = tab;
    t->current = idx;
    return idx;
}

int btabs_close(btabs_t* t, int idx) {
    if (!t || idx < 0 || idx >= t->count) return -1;
    btab_t* tab = t->tabs[idx];
    if (tab) {
        if (t->close_cb) t->close_cb(tab, t->close_user);
        free(tab);
    }
    for (int i = idx + 1; i < t->count; ++i) t->tabs[i - 1] = t->tabs[i];
    t->count--;
    t->tabs[t->count] = NULL;
    if (t->count == 0) {
        t->current = -1;
    } else if (idx < t->current) {
        t->current--;
    } else if (idx == t->current) {
        if (t->current >= t->count) t->current = t->count - 1;
    }
    return 0;
}

int btabs_select(btabs_t* t, int idx) {
    if (!t || idx < 0 || idx >= t->count) return -1;
    t->current = idx;
    return idx;
}

int btabs_next(btabs_t* t) {
    if (!t || t->count == 0) return -1;
    if (t->current < 0) t->current = 0;
    else t->current = (t->current + 1) % t->count;
    return t->current;
}

int btabs_prev(btabs_t* t) {
    if (!t || t->count == 0) return -1;
    if (t->current < 0) t->current = 0;
    else t->current = (t->current + t->count - 1) % t->count;
    return t->current;
}
