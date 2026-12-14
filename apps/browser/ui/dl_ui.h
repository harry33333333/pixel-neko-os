/* Download list model and human-readable progress text (UI helpers). */
#ifndef BUI_DL_UI_H
#define BUI_DL_UI_H

#include <stddef.h>
#include <stdint.h>

#define BDL_MAX_ITEMS 32
#define BDL_URL_MAX 512
#define BDL_NAME_MAX 128
#define BDL_PATH_MAX 384

enum {
    BDL_QUEUED = 0,
    BDL_ACTIVE,
    BDL_DONE,
    BDL_FAILED,
    BDL_CANCELLED
};

typedef struct bdl_item {
    uint32_t id;
    char url[BDL_URL_MAX];
    char filename[BDL_NAME_MAX];
    char path[BDL_PATH_MAX];
    uint64_t received;
    uint64_t total;        /* 0 when unknown */
    uint64_t speed_bps;
    int status;
    char error[96];
} bdl_item_t;

typedef struct bdl_list {
    bdl_item_t* items;
    int count;
    int cap;
} bdl_list_t;

void bdl_list_init(bdl_list_t* list);
void bdl_list_free(bdl_list_t* list);
int  bdl_count(const bdl_list_t* list);
const bdl_item_t* bdl_get(const bdl_list_t* list, int index);
bdl_item_t* bdl_find(bdl_list_t* list, uint32_t id);
/* Add a download (id must be unique).  Returns list index or -1. */
int  bdl_add(bdl_list_t* list, uint32_t id, const char* url, const char* filename,
             const char* path, uint64_t total);
int  bdl_update(bdl_list_t* list, uint32_t id, uint64_t received, uint64_t total, uint64_t speed_bps);
int  bdl_set_status(bdl_list_t* list, uint32_t id, int status, const char* error);
int  bdl_remove(bdl_list_t* list, uint32_t id);

const char* bdl_status_name(int status);
/* "1.5 MB", "512 KB", ... */
void bdl_format_bytes(uint64_t bytes, char* out, size_t cap);
/* Short progress text, e.g. "45%  1.2 MB / 2.6 MB  512 KB/s". */
void bdl_progress_text(const bdl_item_t* item, char* out, size_t cap);
/* Status line, e.g. "Downloading 45% (1.2 MB / 2.6 MB, 512 KB/s)". */
void bdl_status_text(const bdl_item_t* item, char* out, size_t cap);

#endif /* BUI_DL_UI_H */
