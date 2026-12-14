/* Bookmarks and history lists with INI persistence under
 *   <sysdrive>:\system\browser\bookmarks.ini
 *   <sysdrive>:\system\browser\history.ini
 * Files are simple repeated INI sections; loading is tolerant of missing
 * files/directories and malformed lines. */
#ifndef BUI_BOOKMARKS_H
#define BUI_BOOKMARKS_H

#include <stddef.h>

#define BBK_TITLE_MAX 120
#define BBK_URL_MAX 512
#define BBK_MAX_BOOKMARKS 256
#define BHIST_MAX_ENTRIES 200

typedef struct bbk_entry {
    char title[BBK_TITLE_MAX];
    char url[BBK_URL_MAX];
} bbk_entry_t;

typedef struct bbk_list {
    bbk_entry_t* items;
    int count;
    int cap;
} bbk_list_t;

/* ---- generic list (used for bookmarks and history) ---- */
void bbk_list_init(bbk_list_t* list);
void bbk_list_free(bbk_list_t* list);
int  bbk_count(const bbk_list_t* list);
const bbk_entry_t* bbk_get(const bbk_list_t* list, int index);
int  bbk_find(const bbk_list_t* list, const char* url);
/* Append/replace: bookmarks dedupe by URL keeping position; returns index. */
int  bbk_add(bbk_list_t* list, const char* title, const char* url);
int  bbk_remove(bbk_list_t* list, int index);
int  bbk_remove_url(bbk_list_t* list, const char* url);

/* History: most-recent-first, dedupes by URL (moves to front), capped. */
int  bhist_add(bbk_list_t* list, const char* title, const char* url);

/* ---- persistence ---- */
/* Default paths (uses the system drive from pxe_sys_get_basic_info, 'C' fallback) */
int bbk_default_path(char* out, size_t cap);   /* bookmarks.ini */
int bhist_default_path(char* out, size_t cap); /* history.ini */
/* Load replaces the list.  Returns number of entries loaded, or -1 if the
 * file is missing/unreadable (the list is left empty). */
int bbk_load(bbk_list_t* list, const char* path, int max_entries, int is_history);
/* Save creates the parent directory if needed.  Returns 0 on success. */
int bbk_save(const bbk_list_t* list, const char* path, const char* section);
int bbk_load_default(bbk_list_t* list);   /* bookmarks.ini */
int bbk_save_default(const bbk_list_t* list);
int bhist_load_default(bbk_list_t* list); /* history.ini */
int bhist_save_default(const bbk_list_t* list);

#endif /* BUI_BOOKMARKS_H */
