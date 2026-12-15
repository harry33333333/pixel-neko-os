/* Bookmarks / history entry lists for Neko Browse v3.
 *
 * The on-disk format is compatible with the v2 ui/bookmarks.c writer/reader
 * (repeated [section] url=... title=... blocks) so upgrading keeps existing
 * user data; a simple "url<TAB>title" line format is also accepted.
 * Pure C: persistence is driven by the UI shell through platform callbacks.
 */
#ifndef BUI_SHELL_STORE_H
#define BUI_SHELL_STORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BSTORE_TITLE_MAX 120
#define BSTORE_URL_MAX 512
#define BSTORE_MAX_BOOKMARKS 256
#define BSTORE_MAX_HISTORY 200

typedef struct bshell_entry {
    char title[BSTORE_TITLE_MAX];
    char url[BSTORE_URL_MAX];
} bshell_entry_t;

typedef struct bshell_entries {
    bshell_entry_t* items;
    int count;
    int cap;
} bshell_entries_t;

void bshell_entries_init(bshell_entries_t* list);
void bshell_entries_free(bshell_entries_t* list);
int  bshell_entries_find(const bshell_entries_t* list, const char* url);
const bshell_entry_t* bshell_entries_get(const bshell_entries_t* list, int index);

/* Bookmarks: dedupe by URL keeping position, cap BSTORE_MAX_BOOKMARKS. */
int  bstore_bookmark_add(bshell_entries_t* list, const char* title, const char* url);
int  bstore_bookmark_toggle(bshell_entries_t* list, const char* title, const char* url);
int  bstore_remove_at(bshell_entries_t* list, int index);
/* History: most-recent-first, dedupe by URL moving to front, cap. */
int  bstore_history_add(bshell_entries_t* list, const char* title, const char* url);
int  bstore_history_remove_url(bshell_entries_t* list, const char* url);

/* Parse v2-style INI or TSV data.  Returns number of entries loaded. */
int  bstore_parse(bshell_entries_t* list, const char* data, size_t len,
                  int is_history, int max_entries);
/* Serialize v2-compatible INI. Returns bytes written (no NUL) or -1. */
int  bstore_serialize(const bshell_entries_t* list, char* out, size_t cap,
                      int is_history);

#ifdef __cplusplus
}
#endif

#endif /* BUI_SHELL_STORE_H */
