/* Multi-tab model for Neko Browse v2.
 * Each tab owns a URL/title, a URL history stack, scroll position and opaque
 * page state pointers (the browser stores its engine/JS objects there). */
#ifndef BUI_TABS_H
#define BUI_TABS_H

#include <stddef.h>
#include <stdint.h>
#include "../browser_engine.h"

#define BTAB_MAX_TABS 16
#define BTAB_MAX_HISTORY 32
#define BTAB_TITLE_MAX 160
#define BTAB_URL_MAX BENGINE_URL_MAX

typedef struct btab {
    uint32_t id;
    char url[BTAB_URL_MAX];
    char title[BTAB_TITLE_MAX];
    char history[BTAB_MAX_HISTORY][BTAB_URL_MAX];
    int hist_count;
    int hist_pos;
    int loading;
    int scroll_y;
    int content_height;
    void* doc;              /* opaque page state (owned by the browser) */
    void* js;
    void* user;
} btab_t;

typedef void (*btab_close_fn)(btab_t* tab, void* user);

typedef struct btabs {
    btab_t* tabs[BTAB_MAX_TABS];
    int count;
    int current;
    int max_tabs;
    uint32_t next_id;
    btab_close_fn close_cb;
    void* close_user;
} btabs_t;

btabs_t* btabs_create(int max_tabs);
void     btabs_destroy(btabs_t* t);           /* invokes close_cb for each tab */
void     btabs_set_close_cb(btabs_t* t, btab_close_fn cb, void* user);
int      btabs_count(const btabs_t* t);
int      btabs_current_index(const btabs_t* t);
btab_t*  btabs_active(btabs_t* t);
btab_t*  btabs_get(btabs_t* t, int idx);
btab_t*  btabs_find(btabs_t* t, uint32_t id);
/* Create a tab and select it.  Returns the new tab index or -1. */
int      btabs_new(btabs_t* t, const char* url);
/* Close tab idx (calls close_cb).  Selects a neighbour when the active tab
 * was closed.  Returns 0 on success. */
int      btabs_close(btabs_t* t, int idx);
int      btabs_select(btabs_t* t, int idx);
int      btabs_next(btabs_t* t);              /* cycle to next tab, returns index */
int      btabs_prev(btabs_t* t);

/* Per-tab navigation. */
void btab_init(btab_t* tab, uint32_t id, const char* url);
void btab_set_title(btab_t* tab, const char* title);
void btab_set_loading(btab_t* tab, int loading);
void btab_set_scroll(btab_t* tab, int scroll_y, int content_height);
void btab_navigate(btab_t* tab, const char* url);      /* push history entry */
void btab_replace_url(btab_t* tab, const char* url);   /* redirect / location.replace */
int  btab_back(btab_t* tab);
int  btab_forward(btab_t* tab);
int  btab_can_back(const btab_t* tab);
int  btab_can_forward(const btab_t* tab);

#endif /* BUI_TABS_H */
