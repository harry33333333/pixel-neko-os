/* Download list model + progress text helpers for Neko Browse v2. */
#include "dl_ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dl_copy(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    if (src[n] & 0x80) {
        while (n > 0 && (((unsigned char)src[n]) & 0xC0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

void bdl_list_init(bdl_list_t* list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bdl_list_free(bdl_list_t* list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

int bdl_count(const bdl_list_t* list) { return list ? list->count : 0; }

const bdl_item_t* bdl_get(const bdl_list_t* list, int index) {
    if (!list || index < 0 || index >= list->count) return NULL;
    return &list->items[index];
}

bdl_item_t* bdl_find(bdl_list_t* list, uint32_t id) {
    if (!list) return NULL;
    for (int i = 0; i < list->count; ++i) {
        if (list->items[i].id == id) return &list->items[i];
    }
    return NULL;
}

int bdl_add(bdl_list_t* list, uint32_t id, const char* url, const char* filename,
            const char* path, uint64_t total) {
    if (!list || !url) return -1;
    if (bdl_find(list, id)) return -1;
    if (list->count >= BDL_MAX_ITEMS) return -1;
    if (list->count == list->cap) {
        int nc = list->cap ? list->cap * 2 : 8;
        if (nc > BDL_MAX_ITEMS) nc = BDL_MAX_ITEMS;
        bdl_item_t* ni = (bdl_item_t*)realloc(list->items, (size_t)nc * sizeof(bdl_item_t));
        if (!ni) return -1;
        list->items = ni;
        list->cap = nc;
    }
    bdl_item_t* it = &list->items[list->count];
    memset(it, 0, sizeof(*it));
    it->id = id;
    dl_copy(it->url, sizeof(it->url), url);
    dl_copy(it->filename, sizeof(it->filename), filename ? filename : "");
    dl_copy(it->path, sizeof(it->path), path ? path : "");
    it->total = total;
    it->status = BDL_QUEUED;
    return list->count++;
}

int bdl_update(bdl_list_t* list, uint32_t id, uint64_t received, uint64_t total, uint64_t speed_bps) {
    bdl_item_t* it = bdl_find(list, id);
    if (!it) return -1;
    it->received = received;
    if (total > 0) it->total = total;
    it->speed_bps = speed_bps;
    if (it->status == BDL_QUEUED) it->status = BDL_ACTIVE;
    return 0;
}

int bdl_set_status(bdl_list_t* list, uint32_t id, int status, const char* error) {
    bdl_item_t* it = bdl_find(list, id);
    if (!it) return -1;
    it->status = status;
    dl_copy(it->error, sizeof(it->error), error ? error : "");
    if (status != BDL_ACTIVE && status != BDL_QUEUED) it->speed_bps = 0;
    if (status == BDL_DONE && it->total > 0) it->received = it->total;
    return 0;
}

int bdl_remove(bdl_list_t* list, uint32_t id) {
    if (!list) return -1;
    for (int i = 0; i < list->count; ++i) {
        if (list->items[i].id == id) {
            for (int j = i + 1; j < list->count; ++j) list->items[j - 1] = list->items[j];
            list->count--;
            return 0;
        }
    }
    return -1;
}

const char* bdl_status_name(int status) {
    switch (status) {
        case BDL_QUEUED: return "Queued";
        case BDL_ACTIVE: return "Downloading";
        case BDL_DONE: return "Completed";
        case BDL_FAILED: return "Failed";
        case BDL_CANCELLED: return "Cancelled";
        default: return "Unknown";
    }
}

void bdl_format_bytes(uint64_t bytes, char* out, size_t cap) {
    if (!out || !cap) return;
    if (bytes < 1024ull) {
        snprintf(out, cap, "%u B", (unsigned)bytes);
    } else if (bytes < 1024ull * 1024ull) {
        unsigned whole = (unsigned)(bytes / 1024ull);
        unsigned frac = (unsigned)(((bytes % 1024ull) * 10ull) / 1024ull);
        snprintf(out, cap, "%u.%u KB", whole, frac);
    } else if (bytes < 1024ull * 1024ull * 1024ull) {
        unsigned whole = (unsigned)(bytes / (1024ull * 1024ull));
        unsigned frac = (unsigned)(((bytes % (1024ull * 1024ull)) * 10ull) / (1024ull * 1024ull));
        snprintf(out, cap, "%u.%u MB", whole, frac);
    } else {
        unsigned whole = (unsigned)(bytes / (1024ull * 1024ull * 1024ull));
        unsigned frac = (unsigned)(((bytes % (1024ull * 1024ull * 1024ull)) * 10ull) /
                                   (1024ull * 1024ull * 1024ull));
        snprintf(out, cap, "%u.%u GB", whole, frac);
    }
}

static void dl_percent(const bdl_item_t* item, unsigned* pct, int* known) {
    if (!item || item->total == 0) { *pct = 0; *known = 0; return; }
    uint64_t p = item->received * 100ull / item->total;
    if (p > 100ull) p = 100ull;
    *pct = (unsigned)p;
    *known = 1;
}

void bdl_progress_text(const bdl_item_t* item, char* out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!item) return;
    char rec[24], tot[24], spd[24];
    bdl_format_bytes(item->received, rec, sizeof(rec));
    bdl_format_bytes(item->total, tot, sizeof(tot));
    bdl_format_bytes(item->speed_bps, spd, sizeof(spd));
    unsigned pct;
    int known;
    dl_percent(item, &pct, &known);
    switch (item->status) {
        case BDL_DONE:
            snprintf(out, cap, "Completed (%s)", known ? tot : rec);
            break;
        case BDL_FAILED:
            if (item->error[0]) snprintf(out, cap, "Failed: %s", item->error);
            else snprintf(out, cap, "Failed");
            break;
        case BDL_CANCELLED:
            snprintf(out, cap, "Cancelled (%s)", rec);
            break;
        case BDL_QUEUED:
            snprintf(out, cap, "Queued%s%s", known ? " " : "", known ? tot : "");
            break;
        default:
            if (known) snprintf(out, cap, "%u%%  %s / %s  %s/s", pct, rec, tot, spd);
            else snprintf(out, cap, "%s  %s/s", rec, spd);
            break;
    }
}

void bdl_status_text(const bdl_item_t* item, char* out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!item) return;
    char rec[24], tot[24], spd[24];
    bdl_format_bytes(item->received, rec, sizeof(rec));
    bdl_format_bytes(item->total, tot, sizeof(tot));
    bdl_format_bytes(item->speed_bps, spd, sizeof(spd));
    unsigned pct;
    int known;
    dl_percent(item, &pct, &known);
    switch (item->status) {
        case BDL_DONE:
            snprintf(out, cap, "%s %s (%s)", bdl_status_name(item->status),
                     item->filename[0] ? item->filename : "", known ? tot : rec);
            break;
        case BDL_FAILED:
            snprintf(out, cap, "Failed: %s%s%s", item->filename[0] ? item->filename : "",
                     item->error[0] ? " - " : "", item->error);
            break;
        case BDL_CANCELLED:
            snprintf(out, cap, "Cancelled: %s (%s)", item->filename[0] ? item->filename : "", rec);
            break;
        case BDL_QUEUED:
            snprintf(out, cap, "Queued: %s", item->filename[0] ? item->filename : item->url);
            break;
        default:
            if (known) snprintf(out, cap, "Downloading %u%% (%s / %s, %s/s)", pct, rec, tot, spd);
            else snprintf(out, cap, "Downloading (%s, %s/s)", rec, spd);
            break;
    }
}
