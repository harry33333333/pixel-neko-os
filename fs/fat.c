#include "fat.h"
#include "vfs.h"
#include "log.h"
#include "string.h"
#include "utf8.h"

#define SECTOR_SIZE 512
#define FAT_MAX_HANDLES 64
#define FAT_MAX_FILE_SIZE 0xFFFFFFFFULL

int fat_create_ext(const char* name, int is_dir);
void fat_sync_fsinfo(fat_fs_t* vol);
static int plain_short_name(const char* name);

fat_fs_t g_volumes[MAX_VOLUMES];
static file_handle_t g_handles[FAT_MAX_HANDLES];

static file_handle_t* fat_alloc_handle(void) {
    for (int i = 0; i < FAT_MAX_HANDLES; i++) {
        if (!g_handles[i].is_open) {
            memset(&g_handles[i], 0, sizeof(g_handles[i]));
            return &g_handles[i];
        }
    }
    return 0;
}

static int str_casecmp(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return (int)ca - (int)cb;
        if (ca == 0) return 0;
    }
    return 0;
}

static int str_len(const char* s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void str_copy(char* dst, const char* src, int max) {
    int i;
    for (i = 0; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void fat_name_to_str(const unsigned char* raw_name, char* out) {
    int p = 0;
    for (int i = 0; i < 8; i++) {
        if (raw_name[i] == ' ' || raw_name[i] == 0) break;
        out[p++] = raw_name[i];
    }
    if (raw_name[8] != ' ' && raw_name[8] != 0) {
        out[p++] = '.';
        for (int i = 8; i < 11; i++) {
            if (raw_name[i] == ' ' || raw_name[i] == 0) break;
            out[p++] = raw_name[i];
        }
    }
    out[p] = '\0';
}

static void str_to_fat_name(const char* input, unsigned char* name, unsigned char* ext) {
    for (int i = 0; i < 8; i++) name[i] = ' ';
    for (int i = 0; i < 3; i++) ext[i] = ' ';
    int dot_pos = -1, len = str_len(input);
    for (int i = 0; i < len; i++) {
        if (input[i] == '.') { dot_pos = i; break; }
    }
    int main_len = (dot_pos >= 0) ? dot_pos : len;
    if (main_len > 8) main_len = 8;
    for (int i = 0; i < main_len; i++) {
        char c = input[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        name[i] = c;
    }
    if (dot_pos >= 0) {
        int ext_start = dot_pos + 1, ext_len = len - ext_start;
        if (ext_len > 3) ext_len = 3;
        for (int i = 0; i < ext_len; i++) {
            char c = input[ext_start + i];
            if (c >= 'a' && c <= 'z') c -= 32;
            ext[i] = c;
        }
    }
}

static inline int vol_read_sec(fat_fs_t* vol, unsigned int rel_sec, unsigned char* buf) {
    if (!vol || !vol->dev || !vol->dev->read_sectors) return -1;
    return vol->dev->read_sectors(vol->dev, vol->partition_lba + rel_sec, 1, buf);
}

static inline int vol_write_sec(fat_fs_t* vol, unsigned int rel_sec, const unsigned char* buf) {
    if (!vol || !vol->dev || !vol->dev->write_sectors) return -1;
    return vol->dev->write_sectors(vol->dev, vol->partition_lba + rel_sec, 1, buf);
}

// Drive parser: e.g. "C:\dir\file.txt" -> volume 2, returns "dir\file.txt"
static fat_fs_t* get_vol(const char** path) {
    if (!path || !*path) return 0;
    int v = -1;
    if ((*path)[0] >= 'A' && (*path)[0] <= 'Z' && (*path)[1] == ':') {
        char letter = (*path)[0];
        *path += 2;
        while (**path == '\\' || **path == '/') (*path)++;
        v = letter - 'A';
    } else if ((*path)[0] >= 'a' && (*path)[0] <= 'z' && (*path)[1] == ':') {
        char letter = (*path)[0] - 32;
        *path += 2;
        while (**path == '\\' || **path == '/') (*path)++;
        v = letter - 'A';
    } else if ((*path)[0] == '\\' || (*path)[0] == '/') {
        while (**path == '\\' || **path == '/') (*path)++;
        v = 'C' - 'A'; // Default C:
    }
    if (v >= 0 && v < MAX_VOLUMES) {
        if (g_volumes[v].type != 0) return &g_volumes[v];
        vfs_drive_t* d = vfs_get_drive('A' + v);
        if (d && d->is_supported && d->dev) {
            if (fat_mount_dev('A' + v, d->dev, d->start_lba) == 0) {
                d->mounted = 1;
                return &g_volumes[v];
            }
        }
    }
    return 0;
}

// Split next path component: "dir\file.txt" -> comp="dir", returns "file.txt"
// Returns pointer to next component, or end of string
static const char* split_path(const char* path, char* comp) {
    while (*path == '\\' || *path == '/') path++;
    int i = 0;
    while (path[i] && path[i] != '\\' && path[i] != '/') {
        if (i < 127) comp[i] = path[i];
        i++;
    }
    comp[i < 127 ? i : 127] = '\0';
    while (path[i] == '\\' || path[i] == '/') i++;
    return path + i;
}

int mount_fat(fat_fs_t* vol, blkdev_t* dev, unsigned int lba, unsigned char* boot_sector) {
    bpb_t* bpb = (bpb_t*)&boot_sector[11];
    
    if (bpb->bytes_per_sector != 512) return -1;
    if (bpb->sectors_per_cluster == 0) return -1;
    if (bpb->num_fats == 0 || bpb->num_fats > 4) return -1;
    
    unsigned int root_sectors = ((bpb->root_entries * 32) + 511) / 512;
    unsigned int fat_size = bpb->sectors_per_fat ? bpb->sectors_per_fat : bpb->sectors_per_fat_32;
    unsigned int total_sectors = bpb->total_sectors_16 ? bpb->total_sectors_16 : bpb->total_sectors_32;
    unsigned int data_sectors = total_sectors - (bpb->reserved_sectors + (bpb->num_fats * fat_size) + root_sectors);
    unsigned int total_clusters = data_sectors / bpb->sectors_per_cluster;
    
    if (total_clusters < 4085) vol->type = 12;
    else if (total_clusters < 65525) vol->type = 16;
    else vol->type = 32;

    vol->dev = dev;
    vol->partition_lba = lba;
    vol->sectors_per_cluster = bpb->sectors_per_cluster;
    vol->reserved_sectors   = bpb->reserved_sectors;
    vol->num_fats           = bpb->num_fats;
    vol->root_entries       = bpb->root_entries;
    vol->sectors_per_fat    = fat_size;
    vol->root_dir_sectors   = root_sectors;
    vol->total_clusters     = total_clusters;
    vol->first_data_sector  = bpb->reserved_sectors + (bpb->num_fats * fat_size) + root_sectors;
    
    if (vol->type == 32) vol->root_cluster = bpb->root_cluster;
    else vol->root_cluster = 0; 
    
    vol->cached_fat_sector = 0xFFFFFFFF;
    vol->free_clusters = 0;
    vol->is_free_calculated = 0;
    vol->alloc_hint = 2;
    return 0;
}

int fat_mount_dev(char letter, blkdev_t* dev, unsigned int lba) {
    if (letter >= 'a' && letter <= 'z') letter -= 32;
    int idx = letter - 'A';
    if (idx < 0 || idx >= MAX_VOLUMES || !dev || !dev->read_sectors) return -1;
    memset(&g_volumes[idx], 0, sizeof(g_volumes[idx]));

    unsigned char sec[512];
    if (dev->read_sectors(dev, lba, 1, sec) != 0) return -1;

    return mount_fat(&g_volumes[idx], dev, lba, sec);
}

void fat_unmount_dev(char letter) {
    if (letter >= 'a' && letter <= 'z') letter -= 32;
    int index = letter - 'A';
    if (index >= 0 && index < MAX_VOLUMES) {
        memset(&g_volumes[index], 0, sizeof(g_volumes[index]));
    }
}

int fat_init(void) {
    for (int i=0; i<MAX_VOLUMES; i++) g_volumes[i].type = 0;
    return 0;
}

static unsigned int fat_read_entry(fat_fs_t* vol, unsigned int cluster) {
    if (vol->type == 12) {
        unsigned int fat_offset = cluster + (cluster / 2);
        unsigned int fat_sector = vol->reserved_sectors + (fat_offset / 512);
        unsigned int ent_offset = fat_offset % 512;
        unsigned char b0, b1;

        if (vol->cached_fat_sector != fat_sector) {
            if (vol_read_sec(vol, fat_sector, vol->fat_sector_buf) != 0) return 0x0FFFFFFF;
            vol->cached_fat_sector = fat_sector;
        }
        b0 = vol->fat_sector_buf[ent_offset];

        if (ent_offset == 511) {
            unsigned char next_buf[512];
            if (vol_read_sec(vol, fat_sector + 1, next_buf) != 0) return 0x0FFFFFFF;
            b1 = next_buf[0];
        } else {
            b1 = vol->fat_sector_buf[ent_offset + 1];
        }

        unsigned short val = (unsigned short)b0 | (((unsigned short)b1) << 8);
        return (cluster & 1) ? ((val >> 4) & 0x0FFF) : (val & 0x0FFF);
    } else if (vol->type == 32) {
        unsigned int fat_offset = cluster * 4;
        unsigned int fat_sector = vol->reserved_sectors + (fat_offset / 512);
        unsigned int ent_offset = fat_offset % 512;
        if (vol->cached_fat_sector != fat_sector) {
            if (vol_read_sec(vol, fat_sector, vol->fat_sector_buf) != 0) return 0x0FFFFFFF;
            vol->cached_fat_sector = fat_sector;
        }
        return (*(unsigned int*)&vol->fat_sector_buf[ent_offset]) & 0x0FFFFFFF;
    } else {
        unsigned int fat_offset = cluster * 2;
        unsigned int fat_sector = vol->reserved_sectors + (fat_offset / 512);
        unsigned int ent_offset = fat_offset % 512;
        if (vol->cached_fat_sector != fat_sector) {
            if (vol_read_sec(vol, fat_sector, vol->fat_sector_buf) != 0) return 0x0FFFFFFF;
            vol->cached_fat_sector = fat_sector;
        }
        return *(unsigned short*)&vol->fat_sector_buf[ent_offset];
    }
}

static int fat_write_entry(fat_fs_t* vol, unsigned int cluster, unsigned int next_cluster) {
    unsigned int fat_offset = (vol->type == 32) ? (cluster * 4) : (cluster * 2);
    unsigned int fat_sector = vol->reserved_sectors + (fat_offset / 512);
    unsigned int ent_offset = fat_offset % 512;
    
    if (vol->cached_fat_sector != fat_sector) {
        if (vol_read_sec(vol, fat_sector, vol->fat_sector_buf) != 0) return -1;
        vol->cached_fat_sector = fat_sector;
    }
    
    if (vol->type == 32) {
        unsigned int val = *(unsigned int*)&vol->fat_sector_buf[ent_offset];
        val = (val & 0xF0000000) | (next_cluster & 0x0FFFFFFF);
        *(unsigned int*)&vol->fat_sector_buf[ent_offset] = val;
    } else {
        *(unsigned short*)&vol->fat_sector_buf[ent_offset] = (unsigned short)next_cluster;
    }
    
    if (vol_write_sec(vol, fat_sector, vol->fat_sector_buf) != 0) return -1;
    for (int i = 1; i < vol->num_fats; i++) {
        vol_write_sec(vol, fat_sector + i * vol->sectors_per_fat, vol->fat_sector_buf);
    }
    return 0;
}

static unsigned int cluster_to_sector(fat_fs_t* vol, unsigned int cluster) {
    return vol->first_data_sector + (cluster - 2) * vol->sectors_per_cluster;
}

static unsigned int get_first_cluster(fat_fs_t* vol, dir_entry_t* entry) {
    unsigned int cluster = entry->first_cluster;
    if (vol && vol->type == 32) {
        cluster |= ((unsigned int)entry->first_cluster_high) << 16;
    }
    return cluster;
}
static void set_first_cluster(fat_fs_t* vol, dir_entry_t* entry, unsigned int cluster) {
    entry->first_cluster = cluster & 0xFFFF;
    if (vol && vol->type == 32) {
        entry->first_cluster_high = (cluster >> 16) & 0xFFFF;
    } else {
        entry->first_cluster_high = 0;
    }
}

typedef struct {
    unsigned char  order;
    unsigned short name1[5];
    unsigned char  attr;
    unsigned char  type;
    unsigned char  checksum;
    unsigned short name2[6];
    unsigned short first_cluster;
    unsigned short name3[2];
} __attribute__((packed)) fat_lfn_entry_t;

static unsigned char calc_lfn_checksum(const unsigned char* short_name_11) {
    unsigned char sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = ((sum & 1) ? 0x80 : 0) + (sum >> 1) + short_name_11[i];
    }
    return sum;
}

typedef int (*dir_callback_t)(fat_fs_t* vol, dir_entry_t* entry, const char* lfn_name, unsigned int sector, unsigned int offset, void* user_data);

struct lfn_slot {
    unsigned int sector;
    int offset;
};

typedef struct {
    uint16_t lfn_u16[260];
    char lfn_buf[512];
    int lfn_valid;
    unsigned char lfn_chksum;
    int lfn_last_seq;
    struct lfn_slot lfn_slots[20];
    int lfn_slot_count;
} dir_scan_state_t;

static void reset_lfn_scan_state(dir_scan_state_t* st) {
    st->lfn_valid = 0;
    st->lfn_chksum = 0;
    st->lfn_last_seq = 0;
    st->lfn_slot_count = 0;
    st->lfn_buf[0] = 0;
    memset(st->lfn_u16, 0, sizeof(st->lfn_u16));
}

static int wipe_slot_list(fat_fs_t* vol, const struct lfn_slot* slots, int count,
                          unsigned int already_sec, unsigned char* already_buf,
                          int* already_dirty) {
    unsigned int cur_sec = 0;
    unsigned char other_buf[512];
    int other_dirty = 0;

    for (int i = 0; i < count; i++) {
        unsigned int sec = slots[i].sector;
        int off = slots[i].offset;
        if (off < 0 || off + 32 > 512) continue;
        if (already_buf && sec == already_sec) {
            memset(&already_buf[off], 0, 32);
            already_buf[off] = 0xE5;
            if (already_dirty) *already_dirty = 1;
            continue;
        }
        if (!other_dirty || sec != cur_sec) {
            if (other_dirty) {
                if (vol_write_sec(vol, cur_sec, other_buf) != 0) return -1;
                other_dirty = 0;
            }
            if (vol_read_sec(vol, sec, other_buf) != 0) return -1;
            cur_sec = sec;
        }
        memset(&other_buf[off], 0, 32);
        other_buf[off] = 0xE5;
        other_dirty = 1;
    }

    if (other_dirty) {
        if (vol_write_sec(vol, cur_sec, other_buf) != 0) return -1;
    }
    return 0;
}

static void decode_lfn_slot_chars(const fat_lfn_entry_t* lfn, int seq, uint16_t* lfn_u16) {
    int base_char = (seq - 1) * 13;
    unsigned short ucs[13];
    for (int k = 0; k < 5; k++) ucs[k] = lfn->name1[k];
    for (int k = 0; k < 6; k++) ucs[5 + k] = lfn->name2[k];
    for (int k = 0; k < 2; k++) ucs[11 + k] = lfn->name3[k];

    for (int k = 0; k < 13; k++) {
        unsigned short c = ucs[k];
        int pos = base_char + k;
        if (pos < 255) {
            if (c == 0x0000 || c == 0xFFFF) {
                lfn_u16[pos] = 0;
            } else {
                lfn_u16[pos] = c;
            }
        }
    }
}

/* Returns 0 to continue, 1 to stop cleanly, -1 on I/O error. */
static int traverse_dir_sector(fat_fs_t* vol, unsigned int sec,
                               dir_scan_state_t* st, dir_callback_t cb,
                               void* user_data) {
    unsigned char buf[512];
    if (vol_read_sec(vol, sec, buf) != 0) return -1;

    for (int j = 0; j < 16; j++) {
        dir_entry_t* entry = (dir_entry_t*)&buf[j * 32];
        if (entry->name[0] == 0x00 || entry->name[0] == 0xE5) {
            reset_lfn_scan_state(st);
            int ret = cb(vol, entry, 0, sec, j * 32, user_data);
            if (ret == 1) return 1;
            if (ret == 2) {
                if (vol_write_sec(vol, sec, buf) != 0) return -1;
                return 1;
            }
            continue;
        }

        if (entry->attr == 0x0F) {
            fat_lfn_entry_t* lfn = (fat_lfn_entry_t*)entry;
            int seq = lfn->order & 0x1F;
            if (seq >= 1 && seq <= 20) {
                if (lfn->order & 0x40) {
                    st->lfn_valid = 1;
                    st->lfn_chksum = lfn->checksum;
                    st->lfn_last_seq = seq;
                    st->lfn_slot_count = 0;
                    memset(st->lfn_u16, 0, sizeof(st->lfn_u16));
                    st->lfn_buf[0] = 0;
                }
                if (st->lfn_valid && lfn->checksum == st->lfn_chksum && seq <= st->lfn_last_seq) {
                    st->lfn_last_seq = seq;
                    if (st->lfn_slot_count < 20) {
                        st->lfn_slots[st->lfn_slot_count].sector = sec;
                        st->lfn_slots[st->lfn_slot_count].offset = j * 32;
                        st->lfn_slot_count++;
                    }
                    decode_lfn_slot_chars(lfn, seq, st->lfn_u16);
                } else {
                    reset_lfn_scan_state(st);
                }
            } else {
                reset_lfn_scan_state(st);
            }
            continue;
        }

        const char* lfn_to_pass = 0;
        if (st->lfn_valid && st->lfn_u16[0] != 0 && !(entry->attr & 0x08)) {
            if (calc_lfn_checksum(entry->name) == st->lfn_chksum) {
                utf16le_to_utf8(st->lfn_u16, 255, st->lfn_buf, sizeof(st->lfn_buf));
                if (st->lfn_buf[0] != 0) {
                    lfn_to_pass = st->lfn_buf;
                }
            }
        }

        int ret = cb(vol, entry, lfn_to_pass, sec, j * 32, user_data);
        if (ret == 3) {
            int cur_dirty = 1;
            if (lfn_to_pass && st->lfn_slot_count > 0) {
                if (wipe_slot_list(vol, st->lfn_slots, st->lfn_slot_count,
                                   sec, buf, &cur_dirty) != 0) {
                    return -1;
                }
            }
            if (cur_dirty && vol_write_sec(vol, sec, buf) != 0) return -1;
            reset_lfn_scan_state(st);
            return 1;
        }
        reset_lfn_scan_state(st);

        if (ret == 1) return 1;
        if (ret == 2) {
            if (vol_write_sec(vol, sec, buf) != 0) return -1;
            return 1;
        }
    }
    return 0;
}

/* Remove orphaned or corrupted LFN slots left by older directory writers. */
static void scrub_orphan_lfns(fat_fs_t* vol, unsigned int start_cluster) {
    struct lfn_slot pending[64];
    int pending_count = 0;
    int chain_valid = 0;
    int expected_seq = 0;
    unsigned char expected_chksum = 0;

    int fixed_root = (start_cluster == 0 && (vol->type == 12 || vol->type == 16));
    unsigned int current = start_cluster;
    if (!fixed_root && current == 0 && vol->type == 32) current = vol->root_cluster;
    unsigned int end_cluster_mark = (vol->type == 12) ? 0x0FF8 : ((vol->type == 16) ? 0xFFF8 : 0x0FFFFFF8);

    unsigned int root_start = vol->reserved_sectors + vol->num_fats * vol->sectors_per_fat;
    unsigned int sector_count = fixed_root ? vol->root_dir_sectors : vol->sectors_per_cluster;

    while (fixed_root || (current >= 2 && current < end_cluster_mark)) {
        unsigned int base_sector = fixed_root ? root_start : cluster_to_sector(vol, current);
        for (unsigned int i = 0; i < sector_count; i++) {
            unsigned char buf[512];
            unsigned int sec = base_sector + i;
            if (vol_read_sec(vol, sec, buf) != 0) return;
            int dirty = 0;
            int end_of_dir = 0;

            for (int j = 0; j < 16; j++) {
                dir_entry_t* entry = (dir_entry_t*)&buf[j * 32];
                if (entry->name[0] == 0x00) {
                    if (pending_count > 0) {
                        wipe_slot_list(vol, pending, pending_count, sec, buf, &dirty);
                        pending_count = 0;
                    }
                    chain_valid = 0;
                    end_of_dir = 1;
                    break;
                }
                if (entry->name[0] == 0xE5) {
                    if (pending_count > 0) {
                        wipe_slot_list(vol, pending, pending_count, sec, buf, &dirty);
                        pending_count = 0;
                    }
                    chain_valid = 0;
                    if (entry->attr == 0x0F) {
                        memset(entry, 0, 32);
                        entry->name[0] = 0xE5;
                        dirty = 1;
                    }
                    continue;
                }
                if (entry->attr == 0x0F) {
                    fat_lfn_entry_t* lfn = (fat_lfn_entry_t*)entry;
                    int seq = lfn->order & 0x1F;
                    if ((lfn->order & 0x40) && pending_count > 0) {
                        wipe_slot_list(vol, pending, pending_count, sec, buf, &dirty);
                        pending_count = 0;
                        chain_valid = 0;
                    }
                    if (pending_count == 0 && (lfn->order & 0x40) && seq >= 1 && seq <= 20) {
                        chain_valid = 1;
                        expected_seq = seq;
                        expected_chksum = lfn->checksum;
                    } else if (!(chain_valid && !(lfn->order & 0x40) &&
                                 seq == expected_seq - 1 && seq >= 1 &&
                                 lfn->checksum == expected_chksum)) {
                        chain_valid = 0;
                    } else {
                        expected_seq = seq;
                    }
                    if (pending_count < 64) {
                        pending[pending_count].sector = sec;
                        pending[pending_count].offset = j * 32;
                        pending_count++;
                    } else {
                        wipe_slot_list(vol, pending, pending_count, sec, buf, &dirty);
                        pending_count = 0;
                        memset(entry, 0, 32);
                        entry->name[0] = 0xE5;
                        dirty = 1;
                        chain_valid = 0;
                    }
                    continue;
                }

                if (pending_count > 0) {
                    int attached = !(entry->attr & 0x08) && chain_valid &&
                                   expected_seq == 1 &&
                                   calc_lfn_checksum(entry->name) == expected_chksum;
                    if (!attached) {
                        wipe_slot_list(vol, pending, pending_count, sec, buf, &dirty);
                    }
                    pending_count = 0;
                    chain_valid = 0;
                }
            }

            if (dirty) {
                if (vol_write_sec(vol, sec, buf) != 0) return;
            }
            if (end_of_dir) return;
        }
        if (fixed_root) break;
        unsigned int next = fat_read_entry(vol, current);
        if (next >= end_cluster_mark || next == 0) break;
        current = next;
    }

    if (pending_count > 0) {
        wipe_slot_list(vol, pending, pending_count, 0, 0, 0);
    }
}

static int traverse_dir(fat_fs_t* vol, unsigned int start_cluster, dir_callback_t cb, void* user_data) {
    dir_scan_state_t st;
    reset_lfn_scan_state(&st);

    if (start_cluster == 0 && (vol->type == 12 || vol->type == 16)) {
        unsigned int root_start = vol->reserved_sectors + vol->num_fats * vol->sectors_per_fat;
        for (unsigned int i = 0; i < vol->root_dir_sectors; i++) {
            int r = traverse_dir_sector(vol, root_start + i, &st, cb, user_data);
            if (r < 0) return -1;
            if (r > 0) return 0;
        }
        return 0;
    }

    unsigned int current = start_cluster;
    if (current == 0 && vol->type == 32) current = vol->root_cluster;

    unsigned int end_cluster_mark = (vol->type == 12) ? 0x0FF8 : ((vol->type == 16) ? 0xFFF8 : 0x0FFFFFF8);

    while (current >= 2 && current < end_cluster_mark) {
        unsigned int start_sector = cluster_to_sector(vol, current);
        for (unsigned int i = 0; i < vol->sectors_per_cluster; i++) {
            int r = traverse_dir_sector(vol, start_sector + i, &st, cb, user_data);
            if (r < 0) return -1;
            if (r > 0) return 0;
        }
        unsigned int next = fat_read_entry(vol, current);
        if (next >= end_cluster_mark || next == 0) break;
        current = next;
    }
    return 0;
}

// ---------------------------------------------------------
// Find file in specific dir
// ---------------------------------------------------------
struct find_cb_data {
    const char* target_name;
    file_info_t* info;
    unsigned int sector;
    unsigned int offset;
    int found;
};

static int find_cb(fat_fs_t* vol, dir_entry_t* entry, const char* lfn_name, unsigned int sector, unsigned int offset, void* ud) {
    if (entry->name[0] == 0x00) return 1;
    if (entry->name[0] == 0xE5 || (entry->attr & 0x08)) return 0;
    
    struct find_cb_data* data = (struct find_cb_data*)ud;
    int target_len = str_len(data->target_name);

    int matched = 0;
    // 1. Match against Long File Name
    if (lfn_name && lfn_name[0]) {
        int lfn_len = str_len(lfn_name);
        if (lfn_len == target_len && str_casecmp(lfn_name, data->target_name, target_len) == 0) {
            matched = 1;
        }
    }

    // 2. Match against 8.3 formatted string (e.g. "FILE.TXT")
    if (!matched) {
        char short_str[16];
        fat_name_to_str(entry->name, short_str);
        int short_len = str_len(short_str);
        if (short_len == target_len && str_casecmp(short_str, data->target_name, target_len) == 0) {
            matched = 1;
        }
    }

    // 3. Match against 8.3 raw name (only for plain 8.3 targets so e.g. file.conf never matches file.con)
    if (!matched && plain_short_name(data->target_name)) {
        unsigned char fat_name[8], fat_ext[3];
        str_to_fat_name(data->target_name, fat_name, fat_ext);
        if (str_casecmp((const char*)entry->name, (const char*)fat_name, 8) == 0 &&
            str_casecmp((const char*)&entry->name[8], (const char*)fat_ext, 3) == 0) {
            matched = 1;
        }
    }

    if (matched) {
        if (lfn_name && lfn_name[0]) {
            str_copy(data->info->name, lfn_name, sizeof(data->info->name));
        } else {
            fat_name_to_str(entry->name, data->info->name);
        }
        data->info->attr = entry->attr;
        data->info->size = entry->file_size;
        data->info->first_cluster = get_first_cluster(vol, entry);
        data->sector = sector;
        data->offset = offset;
        data->found = 1;
        return 1;
    }
    return 0;
}

static int fat_find_in_dir_loc(fat_fs_t* vol, unsigned int dir_cluster, const char* comp,
                               file_info_t* info, unsigned int* out_sec, unsigned int* out_off) {
    struct find_cb_data data = { comp, info, 0, 0, 0 };
    if (traverse_dir(vol, dir_cluster, find_cb, &data) != 0) return -1;
    if (!data.found) return -1;
    if (out_sec) *out_sec = data.sector;
    if (out_off) *out_off = data.offset;
    return 0;
}

static int fat_find_in_dir(fat_fs_t* vol, unsigned int dir_cluster, const char* comp, file_info_t* info) {
    return fat_find_in_dir_loc(vol, dir_cluster, comp, info, 0, 0);
}

static int fat_find_loc(const char* name, file_info_t* info, int* out_vol_idx,
                        unsigned int* out_sec, unsigned int* out_off) {
    const char* path = name;
    fat_fs_t* vol = get_vol(&path);
    if (!vol) return -1;
    if (out_vol_idx) {
        int vi = (int)(vol - g_volumes);
        if (vi < 0 || vi >= MAX_VOLUMES) vi = 0;
        *out_vol_idx = vi;
    }

    if (!*path) {
        if (info) {
            info->name[0] = '\\';
            info->name[1] = '\0';
            info->attr = 0x10;
            info->size = 0;
            info->first_cluster = 0;
        }
        if (out_sec) *out_sec = 0;
        if (out_off) *out_off = 0;
        return 0;
    }
    unsigned int cluster = 0;
    char comp[128];
    unsigned int last_sec = 0, last_off = 0;
    while (*path) {
        path = split_path(path, comp);
        if (comp[0] == 0) break;
        if (fat_find_in_dir_loc(vol, cluster, comp, info, &last_sec, &last_off) != 0) return -1;
        cluster = info->first_cluster;
    }
    if (out_sec) *out_sec = last_sec;
    if (out_off) *out_off = last_off;
    return 0;
}

int fat_find(const char* name, file_info_t* info) {
    return fat_find_loc(name, info, 0, 0, 0);
}

// ---------------------------------------------------------
// List specific dir
// ---------------------------------------------------------
struct list_cb_data {
    void (*callback)(const file_info_t*);
};

static int list_cb(fat_fs_t* vol, dir_entry_t* entry, const char* lfn_name, unsigned int sector, unsigned int offset, void* ud) {
    (void)vol; (void)sector; (void)offset;
    if (entry->name[0] == 0x00) return 1;
    if (entry->name[0] == 0xE5 || (entry->attr & 0x08)) return 0;
    
    struct list_cb_data* data = (struct list_cb_data*)ud;
    file_info_t info;
    if (lfn_name && lfn_name[0]) {
        str_copy(info.name, lfn_name, sizeof(info.name));
    } else {
        fat_name_to_str(entry->name, info.name);
    }
    info.attr = entry->attr;
    info.size = entry->file_size;
    info.first_cluster = get_first_cluster(vol, entry);
    if (data->callback) data->callback(&info);
    return 0;
}

int fat_list_dir(const char* path, void (*callback)(const file_info_t*)) {
    fat_fs_t* vol = get_vol(&path);
    if (!vol) return -1;
    
    unsigned int cluster = 0;
    char comp[128];
    file_info_t info;
    
    while (*path) {
        path = split_path(path, comp);
        if (comp[0] == 0) break;
        if (fat_find_in_dir(vol, cluster, comp, &info) != 0) return -1;
        if (!(info.attr & 0x10)) return -1; // Not a directory
        cluster = info.first_cluster;
    }
    
    struct list_cb_data data = { callback };
    return traverse_dir(vol, cluster, list_cb, &data);
}

int fat_list_root(void (*callback)(const file_info_t*)) {
    return fat_list_dir("C:\\", callback);
}

file_handle_t* fat_open(const char* name) {
    file_info_t info;
    int vol_idx = 0;
    if (fat_find_loc(name, &info, &vol_idx, 0, 0) != 0) return 0;
    if (info.attr & 0x10) return 0;
    file_handle_t* h = fat_alloc_handle();
    if (!h) return 0;
    str_copy(h->name, info.name, sizeof(h->name));
    h->size = (uint64_t)info.size;
    h->first_cluster = info.first_cluster;
    h->current_cluster = info.first_cluster;
    h->last_cluster = info.first_cluster;
    h->current_offset = 0;
    h->cluster_offset = 0;
    h->volume_idx = (unsigned char)vol_idx;
    h->write_mode = 0;
    h->is_open = 1;
    return h;
}

file_handle_t* fat_open_write(const char* name) {
    if (!name) return 0;
    file_info_t info;
    int vol_idx = 0;
    unsigned int dir_sec = 0, dir_off = 0;
    if (fat_find_loc(name, &info, &vol_idx, &dir_sec, &dir_off) == 0) {
        if (info.attr & 0x10) return 0;
        if (fat_delete(name) != 0) return 0;
    }
    if (fat_create_ext(name, 0) != 0) return 0;
    if (fat_find_loc(name, &info, &vol_idx, &dir_sec, &dir_off) != 0) return 0;

    file_handle_t* h = fat_alloc_handle();
    if (!h) return 0;
    str_copy(h->name, info.name, sizeof(h->name));
    h->size = 0;
    h->first_cluster = 0;
    h->current_cluster = 0;
    h->last_cluster = 0;
    h->current_offset = 0;
    h->cluster_offset = 0;
    h->dir_sector = dir_sec;
    h->dir_offset = dir_off;
    h->volume_idx = (unsigned char)vol_idx;
    h->write_mode = 1;
    h->is_open = 1;
    return h;
}

int fat_read(file_handle_t* handle, unsigned char* buf, unsigned int size) {
    if (!handle || !handle->is_open || !buf) return -1;
    int v_idx = handle->volume_idx;
    if (v_idx < 0 || v_idx >= MAX_VOLUMES || g_volumes[v_idx].type == 0) v_idx = 0;
    fat_fs_t* vol = &g_volumes[v_idx];

    if (handle->current_offset >= handle->size) return 0;
    uint64_t avail = handle->size - handle->current_offset;
    unsigned int remaining = ((uint64_t)size < avail) ? size : (unsigned int)avail;
    if (remaining == 0) return 0;
    if (handle->current_cluster < 2) return 0;

    unsigned int bytes_read = 0;
    unsigned int bytes_per_cluster = vol->sectors_per_cluster * 512;
    if (bytes_per_cluster == 0) bytes_per_cluster = 512;
    unsigned char sector_buf[512];

    while (remaining > 0) {
        if (handle->cluster_offset >= bytes_per_cluster) {
            unsigned int next = fat_read_entry(vol, handle->current_cluster);
            if (next >= 0x0FFFFFF8 || next < 2) break;
            handle->current_cluster = next;
            handle->cluster_offset = 0;
            uint64_t cidx = handle->current_offset / bytes_per_cluster;
            if ((cidx % FAT_SEEK_CACHE_STRIDE) == 0) {
                uint64_t slot = cidx / FAT_SEEK_CACHE_STRIDE;
                if (slot < FAT_SEEK_CACHE_SLOTS) {
                    handle->cluster_cache[slot] = next;
                    if (slot + 1 > handle->cluster_cache_count) {
                        handle->cluster_cache_count = (unsigned int)(slot + 1);
                    }
                }
            }
        }

        unsigned int sec_in_cluster = handle->cluster_offset / 512;
        unsigned int offset_in_sector = handle->cluster_offset % 512;
        if (offset_in_sector == 0 && remaining >= 512) {
            unsigned int secs_left = vol->sectors_per_cluster - sec_in_cluster;
            unsigned int want_secs = remaining / 512;
            if (want_secs > secs_left) want_secs = secs_left;
            if (want_secs > 64) want_secs = 64;
            uint64_t lba = vol->partition_lba +
                           (uint64_t)cluster_to_sector(vol, handle->current_cluster) +
                           (uint64_t)sec_in_cluster;
            if (block_read(vol->dev, lba, want_secs, buf + bytes_read) != 0) break;
            unsigned int chunk = want_secs * 512;
            bytes_read += chunk;
            remaining -= chunk;
            handle->current_offset += chunk;
            handle->cluster_offset += chunk;
            continue;
        }

        unsigned int sector = cluster_to_sector(vol, handle->current_cluster) + sec_in_cluster;
        if (vol_read_sec(vol, sector, sector_buf) != 0) break;
        unsigned int to_read = 512 - offset_in_sector;
        if (to_read > remaining) to_read = remaining;
        memcpy(buf + bytes_read, sector_buf + offset_in_sector, to_read);
        bytes_read += to_read;
        remaining -= to_read;
        handle->current_offset += to_read;
        handle->cluster_offset += to_read;
    }

    /*
     * Keep handle->current_cluster authoritative.  When a read stops exactly
     * on a cluster boundary the lazy chain advance in the loop above leaves
     * cluster_offset == bytes_per_cluster with current_cluster still pointing
     * at the cluster we just finished.  Advancing here keeps the invariant
     *     current_cluster == cluster( current_offset / bytes_per_cluster )
     * true for every code path that resumes from the handle (notably
     * fat_seek()'s forward optimisation, which otherwise lands one cluster
     * early and corrupts large random-access reads such as PXE ELF loads).
     */
    if (handle->cluster_offset >= bytes_per_cluster &&
        handle->current_offset < handle->size) {
        unsigned int next = fat_read_entry(vol, handle->current_cluster);
        if (next >= 2 && next < 0x0FFFFFF8) {
            handle->current_cluster = next;
            handle->cluster_offset = 0;
        }
    }
    return (int)bytes_read;
}

static unsigned int allocate_cluster(fat_fs_t* vol);

int fat_write(file_handle_t* handle, const unsigned char* buf, unsigned int size) {
    if (!handle || !handle->is_open || !handle->write_mode) return -1;
    if (size == 0) return 0;
    if (!buf) return -1;
    if (handle->current_offset > FAT_MAX_FILE_SIZE ||
        (uint64_t)size > FAT_MAX_FILE_SIZE - handle->current_offset) {
        return -1;
    }

    int v_idx = handle->volume_idx;
    if (v_idx < 0 || v_idx >= MAX_VOLUMES || g_volumes[v_idx].type == 0) return -1;
    fat_fs_t* vol = &g_volumes[v_idx];
    unsigned int bytes_per_cluster = vol->sectors_per_cluster * 512;
    if (bytes_per_cluster == 0) bytes_per_cluster = 512;

    unsigned int written = 0;
    unsigned char sector_buf[512];

    while (written < size) {
        if (handle->first_cluster == 0 || handle->cluster_offset >= bytes_per_cluster) {
            unsigned int new_c = allocate_cluster(vol);
            if (new_c == 0) return -1;
            if (handle->first_cluster == 0) {
                handle->first_cluster = new_c;
            } else {
                fat_write_entry(vol, handle->last_cluster, new_c);
            }
            handle->last_cluster = new_c;
            handle->current_cluster = new_c;
            handle->cluster_offset = 0;
        }

        unsigned int sec_in_cluster = handle->cluster_offset / 512;
        unsigned int offset_in_sector = handle->cluster_offset % 512;
        unsigned int rem = size - written;

        if (offset_in_sector == 0 && rem >= 512) {
            unsigned int secs_left = vol->sectors_per_cluster - sec_in_cluster;
            unsigned int want_secs = rem / 512;
            if (want_secs > secs_left) want_secs = secs_left;
            if (want_secs > 64) want_secs = 64;
            uint64_t lba = vol->partition_lba +
                           (uint64_t)cluster_to_sector(vol, handle->current_cluster) +
                           (uint64_t)sec_in_cluster;
            if (block_write(vol->dev, lba, want_secs, buf + written) != 0) return -1;
            unsigned int chunk = want_secs * 512;
            written += chunk;
            handle->current_offset += chunk;
            handle->cluster_offset += chunk;
            if (handle->current_offset > handle->size) handle->size = handle->current_offset;
            continue;
        }

        unsigned int sector = cluster_to_sector(vol, handle->current_cluster) + sec_in_cluster;
        unsigned int to_write = 512 - offset_in_sector;
        if (to_write > rem) to_write = rem;
        if (offset_in_sector != 0 || handle->current_offset + to_write < handle->size) {
            if (vol_read_sec(vol, sector, sector_buf) != 0) memset(sector_buf, 0, 512);
        } else {
            memset(sector_buf, 0, 512);
        }
        memcpy(sector_buf + offset_in_sector, buf + written, to_write);
        if (vol_write_sec(vol, sector, sector_buf) != 0) return -1;
        written += to_write;
        handle->current_offset += to_write;
        handle->cluster_offset += to_write;
        if (handle->current_offset > handle->size) handle->size = handle->current_offset;
    }

    return (int)written;
}

int fat_seek(file_handle_t* handle, uint64_t offset) {
    if (!handle || !handle->is_open) return -1;
    if (offset > handle->size) offset = handle->size;
    int v_idx = handle->volume_idx;
    if (v_idx < 0 || v_idx >= MAX_VOLUMES || g_volumes[v_idx].type == 0) v_idx = 0;
    fat_fs_t* vol = &g_volumes[v_idx];
    unsigned int bytes_per_cluster = vol->sectors_per_cluster * 512;
    if (bytes_per_cluster == 0) bytes_per_cluster = 512;

    /* Index of the cluster that handle->current_cluster refers to.
     * A handle resting exactly on a cluster boundary can carry
     * cluster_offset == bytes_per_cluster with current_cluster pointing at
     * the cluster just consumed; in that state the authoritative index is one
     * lower. */
    uint64_t cur_cluster_idx = handle->current_offset / bytes_per_cluster;
    if (handle->cluster_offset >= bytes_per_cluster && cur_cluster_idx > 0) {
        cur_cluster_idx--;
    }
    uint64_t target_cluster_idx = offset / bytes_per_cluster;

    /* Ensure slot 0 holds first_cluster */
    if (handle->first_cluster >= 2 && handle->cluster_cache_count == 0) {
        handle->cluster_cache[0] = handle->first_cluster;
        handle->cluster_cache_count = 1;
    }

    /* Pick the closest known cluster checkpoint <= target_cluster_idx. */
    uint64_t start_idx = 0;
    unsigned int cur_cluster = handle->first_cluster;

    if (handle->cluster_cache_count > 0) {
        uint64_t want_slot = target_cluster_idx / FAT_SEEK_CACHE_STRIDE;
        if (want_slot >= handle->cluster_cache_count) {
            want_slot = handle->cluster_cache_count - 1;
        }
        while (want_slot > 0 && handle->cluster_cache[want_slot] < 2) {
            want_slot--;
        }
        if (handle->cluster_cache[want_slot] >= 2) {
            start_idx = want_slot * FAT_SEEK_CACHE_STRIDE;
            cur_cluster = handle->cluster_cache[want_slot];
        }
    }

    if (handle->current_cluster >= 2 &&
        target_cluster_idx >= cur_cluster_idx &&
        cur_cluster_idx >= start_idx) {
        start_idx = cur_cluster_idx;
        cur_cluster = handle->current_cluster;
    }

    for (uint64_t idx = start_idx; idx < target_cluster_idx; idx++) {
        unsigned int next = fat_read_entry(vol, cur_cluster);
        if (next >= 0x0FFFFFF8 || next < 2) break;
        cur_cluster = next;
        uint64_t next_idx = idx + 1;
        if ((next_idx % FAT_SEEK_CACHE_STRIDE) == 0) {
            uint64_t slot = next_idx / FAT_SEEK_CACHE_STRIDE;
            if (slot < FAT_SEEK_CACHE_SLOTS) {
                handle->cluster_cache[slot] = cur_cluster;
                if (slot + 1 > handle->cluster_cache_count) {
                    handle->cluster_cache_count = (unsigned int)(slot + 1);
                }
            }
        }
    }
    handle->current_cluster = cur_cluster;
    handle->cluster_offset = (unsigned int)(offset % bytes_per_cluster);
    handle->current_offset = offset;
    return 0;
}

int fat_sync(file_handle_t* handle) {
    if (!handle || !handle->is_open || !handle->write_mode ||
        handle->dir_sector == 0) {
        return -1;
    }
    int v_idx = handle->volume_idx;
    if (v_idx < 0 || v_idx >= MAX_VOLUMES || g_volumes[v_idx].type == 0) {
        return -1;
    }
    fat_fs_t* vol = &g_volumes[v_idx];
    unsigned char sec_buf[512];
    if (vol_read_sec(vol, handle->dir_sector, sec_buf) != 0) {
        return -1;
    }
    dir_entry_t* de = (dir_entry_t*)(sec_buf + handle->dir_offset);
    set_first_cluster(vol, de, handle->first_cluster);
    de->file_size = (unsigned int)(handle->size <= FAT_MAX_FILE_SIZE
                                       ? handle->size : FAT_MAX_FILE_SIZE);
    if (vol_write_sec(vol, handle->dir_sector, sec_buf) != 0) {
        return -1;
    }
    fat_sync_fsinfo(vol);
    return 0;
}

void fat_close(file_handle_t* handle) {
    if (!handle) return;
    if (handle->is_open && handle->write_mode && handle->dir_sector != 0) {
        (void)fat_sync(handle);
    }
    handle->is_open = 0;
    handle->write_mode = 0;
}

static void free_chain(fat_fs_t* vol, unsigned int cluster) {
    while (cluster >= 2 && cluster < 0x0FFFFFF8) {
        unsigned int next = fat_read_entry(vol, cluster);
        fat_write_entry(vol, cluster, 0);
        if (vol->is_free_calculated) vol->free_clusters++;
        if (vol->alloc_hint == 0 || cluster < vol->alloc_hint) {
            vol->alloc_hint = cluster;
        }
        cluster = next;
    }
}

// ---------------------------------------------------------
// Deletion
// ---------------------------------------------------------
struct del_cb_data {
    const char* target_name;
    const char* fat_name;
    const char* fat_ext;
    int free_clusters;
    int found;
};

static int del_cb(fat_fs_t* vol, dir_entry_t* entry, const char* lfn_name, unsigned int sector, unsigned int offset, void* ud) {
    (void)sector; (void)offset;
    if (entry->name[0] == 0x00) return 1;
    if (entry->name[0] == 0xE5 || (entry->attr & 0x08)) return 0;
    
    struct del_cb_data* data = (struct del_cb_data*)ud;
    int matched = 0;
    int tlen = data->target_name ? str_len(data->target_name) : 0;
    if (lfn_name && lfn_name[0] && data->target_name) {
        if (str_len(lfn_name) == tlen && str_casecmp(lfn_name, data->target_name, tlen) == 0) {
            matched = 1;
        }
    }
    if (!matched && data->target_name) {
        char short_str[16];
        fat_name_to_str(entry->name, short_str);
        if (str_len(short_str) == tlen && str_casecmp(short_str, data->target_name, tlen) == 0) {
            matched = 1;
        }
    }
    if (!matched && data->target_name && plain_short_name(data->target_name) &&
        str_casecmp((const char*)entry->name, data->fat_name, 8) == 0 &&
        str_casecmp((const char*)&entry->name[8], data->fat_ext, 3) == 0) {
        matched = 1;
    }

    if (matched) {
        unsigned int cluster = get_first_cluster(vol, entry);
        entry->name[0] = 0xE5;
        if (data->free_clusters && !(entry->attr & 0x10)) {
            free_chain(vol, cluster);
        }
        
        data->found = 1;
        return 3;
    }
    return 0;
}

static int fat_delete_in_dir(fat_fs_t* vol, unsigned int dir_cluster,
                             const char* comp, int free_clusters) {
    unsigned char fat_name[8], fat_ext[3];
    str_to_fat_name(comp, fat_name, fat_ext);
    struct del_cb_data data = {
        comp, (const char*)fat_name, (const char*)fat_ext, free_clusters, 0
    };
    if (traverse_dir(vol, dir_cluster, del_cb, &data) != 0) return -1;
    if (data.found) {
        scrub_orphan_lfns(vol, dir_cluster);
        return 0;
    }
    return -1;
}

int fat_delete(const char* name) {
    const char* path = name;
    fat_fs_t* vol = get_vol(&path);
    if (!vol) return -1;
    
    unsigned int cluster = 0;
    char comp[128];
    file_info_t info;
    
    // traverse to parent directory
    while (*path) {
        const char* next_path = split_path(path, comp);
        if (*next_path == 0) break; // last component
        if (fat_find_in_dir(vol, cluster, comp, &info) != 0) return -1;
        cluster = info.first_cluster;
        path = next_path;
    }
    
    return fat_delete_in_dir(vol, cluster, comp, 1);
}

static int fat_insert_entry(fat_fs_t* vol, unsigned int dir_cluster,
                            const char* comp, unsigned char attr,
                            unsigned int first_cluster, unsigned int file_size,
                            int init_new_dir);

// ---------------------------------------------------------
// Rename
// ---------------------------------------------------------
int fat_rename(const char* old_name, const char* new_name) {
    if (!old_name || !new_name) return -1;
    file_info_t dummy;
    if (fat_find(new_name, &dummy) == 0) return -2;

    const char* old_path = old_name;
    fat_fs_t* vol = get_vol(&old_path);
    if (!vol) return -1;

    const char* new_path = new_name;
    fat_fs_t* new_vol = get_vol(&new_path);
    if (!new_vol || new_vol != vol) return -1;
    
    unsigned int old_parent = 0;
    char old_comp[128];
    old_comp[0] = '\0';
    while (*old_path) {
        const char* next_path = split_path(old_path, old_comp);
        if (*next_path == 0) break;
        if (fat_find_in_dir(vol, old_parent, old_comp, &dummy) != 0) return -1;
        old_parent = dummy.first_cluster;
        old_path = next_path;
    }
    if (old_comp[0] == '\0') return -1;

    file_info_t old_info;
    if (fat_find_in_dir(vol, old_parent, old_comp, &old_info) != 0) return -1;

    unsigned int new_parent = 0;
    char new_comp[128];
    new_comp[0] = '\0';
    while (*new_path) {
        const char* next_path = split_path(new_path, new_comp);
        if (*next_path == 0) break;
        if (fat_find_in_dir(vol, new_parent, new_comp, &dummy) != 0) return -1;
        if (!(dummy.attr & 0x10)) return -1;
        new_parent = dummy.first_cluster;
        new_path = next_path;
    }
    if (new_comp[0] == '\0') return -1;

    if (fat_insert_entry(vol, new_parent, new_comp, old_info.attr,
                         old_info.first_cluster, old_info.size, 0) != 0) {
        return -1;
    }

    if (fat_delete_in_dir(vol, old_parent, old_comp, 0) != 0) {
        (void)fat_delete_in_dir(vol, new_parent, new_comp, 0);
        return -1;
    }

    if ((old_info.attr & 0x10) && old_parent != new_parent &&
        old_info.first_cluster >= 2) {
        unsigned char sec_buf[512];
        unsigned int dir_sec = cluster_to_sector(vol, old_info.first_cluster);
        if (vol_read_sec(vol, dir_sec, sec_buf) == 0) {
            dir_entry_t* dotdot = (dir_entry_t*)(sec_buf + 32);
            if (dotdot->name[0] == '.' && dotdot->name[1] == '.') {
                set_first_cluster(vol, dotdot, new_parent);
                vol_write_sec(vol, dir_sec, sec_buf);
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------
// Creation
// ---------------------------------------------------------
static void ensure_free_calculated(fat_fs_t* vol) {
    if (vol->is_free_calculated) return;
    if (vol->type == 32) {
        unsigned char fsinfo[512];
        if (vol_read_sec(vol, 1, fsinfo) == 0) {
            unsigned int lead_sig = *(unsigned int*)&fsinfo[0];
            unsigned int struct_sig = *(unsigned int*)&fsinfo[484];
            unsigned int free_count = *(unsigned int*)&fsinfo[488];
            if (lead_sig == 0x41615252 && struct_sig == 0x61417272 && free_count != 0xFFFFFFFF && free_count <= vol->total_clusters) {
                vol->free_clusters = free_count;
                vol->is_free_calculated = 1;
                return;
            }
        }
    }
    unsigned int free_cnt = 0;
    for (unsigned int i = 2; i < vol->total_clusters + 2; i++) {
        if (fat_read_entry(vol, i) == 0) free_cnt++;
    }
    vol->free_clusters = free_cnt;
    vol->is_free_calculated = 1;
}

void fat_sync_fsinfo(fat_fs_t* vol) {
    if (!vol || vol->type != 32 || !vol->dev || !vol->is_free_calculated) return;
    unsigned char fsinfo[512];
    if (vol_read_sec(vol, 1, fsinfo) != 0) return;
    unsigned int lead_sig = *(unsigned int*)&fsinfo[0];
    unsigned int struct_sig = *(unsigned int*)&fsinfo[484];
    if (lead_sig == 0x41615252 && struct_sig == 0x61417272) {
        *(unsigned int*)&fsinfo[488] = vol->free_clusters;
        vol_write_sec(vol, 1, fsinfo);
    }
}

static unsigned int allocate_cluster(fat_fs_t* vol) {
    ensure_free_calculated(vol);
    if (vol->total_clusters == 0) return 0;
    unsigned int start = vol->alloc_hint;
    if (start < 2 || start >= vol->total_clusters + 2) start = 2;
    for (unsigned int n = 0; n < vol->total_clusters; n++) {
        unsigned int i = start + n;
        if (i >= vol->total_clusters + 2) i -= vol->total_clusters;
        if (fat_read_entry(vol, i) == 0) {
            fat_write_entry(vol, i, 0x0FFFFFFF);
            if (vol->free_clusters > 0) vol->free_clusters--;
            vol->alloc_hint = (i + 1 < vol->total_clusters + 2) ? (i + 1) : 2;
            return i;
        }
    }
    return 0;
}

static int plain_short_name(const char* name) {
    int length = str_len(name);
    int dot = -1;
    if (length < 1 || length > 12) return 0;
    for (int index = 0; index < length; index++) {
        unsigned char c = (unsigned char)name[index];
        if (c >= 0x80u) return 0;
        if (c == '.') {
            if (dot >= 0) return 0;
            dot = index;
            continue;
        }
        if (c <= ' ' || c == '/' || c == '\\' || c == ':' ||
            c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|') {
            return 0;
        }
    }
    if (dot < 0) return length <= 8;
    return dot >= 1 && dot <= 8 && length - dot - 1 <= 3;
}

static void make_short_alias(fat_fs_t* vol, unsigned int dir_cluster,
                             const char* long_name, unsigned char* name,
                             unsigned char* ext) {
    char raw_base[9];
    int base_length = str_len((char*)long_name);
    int first_dot = -1;
    int last_dot = -1;
    for (int index = 0; index < base_length; index++) {
        if (long_name[index] == '.') {
            if (first_dot < 0) first_dot = index;
            last_dot = index;
        }
    }
    if (first_dot >= 0) base_length = first_dot;
    int out = 0;
    for (int index = 0; index < base_length && out < 6; index++) {
        char c = long_name[index];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-') {
            if (c >= 'a' && c <= 'z') c -= 32;
            raw_base[out++] = c;
        }
    }
    if (out == 0) raw_base[out++] = 'P';

    char ext_buf[4];
    int ext_out = 0;
    if (last_dot >= 0) {
        for (int index = last_dot + 1; long_name[index] && ext_out < 3; index++) {
            unsigned char uc = (unsigned char)long_name[index];
            if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') ||
                (uc >= '0' && uc <= '9') || uc == '-' || uc == '_') {
                if (uc >= 'a' && uc <= 'z') uc -= 32;
                ext_buf[ext_out++] = (char)uc;
            }
        }
    }

    char candidate[13];
    file_info_t existing;
    for (int number = 1; number < 10000; number++) {
        char digits[6];
        int digit_count = 0;
        int value = number;
        while (value > 0) {
            digits[digit_count++] = (char)('0' + value % 10);
            value /= 10;
        }
        int max_base = 8 - 1 - digit_count;
        if (max_base < 1) max_base = 1;
        int stop = (out < max_base) ? out : max_base;
        int position = 0;
        for (int k = 0; k < stop; k++) candidate[position++] = raw_base[k];
        candidate[position++] = '~';
        while (digit_count > 0 && position < 8) {
            candidate[position++] = digits[--digit_count];
        }
        if (ext_out > 0) {
            candidate[position++] = '.';
            for (int k = 0; k < ext_out && position < 12; k++) {
                candidate[position++] = ext_buf[k];
            }
        }
        candidate[position] = '\0';
        str_to_fat_name(candidate, name, ext);
        if (fat_find_in_dir(vol, dir_cluster, candidate, &existing) != 0) {
            return;
        }
    }
    str_to_fat_name("PIXEL~1", name, ext);
}

static unsigned int directory_last_cluster(fat_fs_t* vol,
                                           unsigned int start_cluster) {
    unsigned int cluster = start_cluster;
    if (cluster == 0 && vol->type == 32) cluster = vol->root_cluster;
    unsigned int end_mark = (vol->type == 12) ? 0x0FF8 :
                            ((vol->type == 16) ? 0xFFF8 : 0x0FFFFFF8);
    while (cluster >= 2 && cluster < end_mark) {
        unsigned int next = fat_read_entry(vol, cluster);
        if (next < 2 || next >= end_mark) return cluster;
        cluster = next;
    }
    return cluster;
}

/* FAT spec forbids 0x00 (end-of-directory) entries before any allocated
 * entry in a later slot/cluster.  Convert any 0x00 slots strictly preceding
 * (stop_sector, stop_offset) (or across the whole chain if stop_sector == 0)
 * into 0xE5 (deleted/unused) so directory scans never terminate prematurely. */
static int clear_leading_eod_markers(fat_fs_t* vol, unsigned int dir_cluster,
                                     unsigned int stop_sector, int stop_offset) {
    int fixed_root = (dir_cluster == 0 && (vol->type == 12 || vol->type == 16));
    unsigned int cluster = dir_cluster;
    unsigned int first_sector;
    unsigned int sector_count;
    if (fixed_root) {
        first_sector = vol->reserved_sectors + vol->num_fats * vol->sectors_per_fat;
        sector_count = vol->root_dir_sectors;
    } else {
        if (cluster == 0 && vol->type == 32) cluster = vol->root_cluster;
        if (cluster < 2 || cluster >= 0x0FFFFFF8) return 0;
        first_sector = cluster_to_sector(vol, cluster);
        sector_count = vol->sectors_per_cluster;
    }

    unsigned int end_mark = (vol->type == 12) ? 0x0FF8 :
                            ((vol->type == 16) ? 0xFFF8 : 0x0FFFFFF8);

    while (sector_count > 0) {
        for (unsigned int si = 0; si < sector_count; si++) {
            unsigned int sec = first_sector + si;
            unsigned char buf[512];
            if (vol_read_sec(vol, sec, buf) != 0) return -1;
            int dirty = 0;
            for (int ei = 0; ei < 16; ei++) {
                int off = ei * 32;
                if (stop_sector != 0 && sec == stop_sector && off == stop_offset) {
                    if (dirty && vol_write_sec(vol, sec, buf) != 0) return -1;
                    return 0;
                }
                if (buf[off] == 0x00) {
                    buf[off] = 0xE5;
                    dirty = 1;
                }
            }
            if (dirty && vol_write_sec(vol, sec, buf) != 0) return -1;
        }
        if (fixed_root) break;
        unsigned int next = fat_read_entry(vol, cluster);
        if (next < 2 || next >= end_mark) break;
        cluster = next;
        first_sector = cluster_to_sector(vol, cluster);
    }
    return 0;
}

static int extend_directory(fat_fs_t* vol, unsigned int dir_cluster,
                            unsigned int* new_cluster) {
    if (dir_cluster == 0 && vol->type != 32) return -1;
    unsigned int last = directory_last_cluster(vol, dir_cluster);
    if (last < 2 || last >= 0x0FFFFFF8) return -1;
    if (clear_leading_eod_markers(vol, dir_cluster, 0, 0) != 0) return -1;
    unsigned int allocated = allocate_cluster(vol);
    if (allocated == 0) return -1;
    if (fat_write_entry(vol, last, allocated) != 0) return -1;
    unsigned char zero[512] = {0};
    unsigned int first_sector = cluster_to_sector(vol, allocated);
    for (unsigned int sector = 0; sector < vol->sectors_per_cluster;
         sector++) {
        if (vol_write_sec(vol, first_sector + sector, zero) != 0) return -1;
    }
    *new_cluster = allocated;
    return 0;
}

static int write_lfn_component(fat_fs_t* vol, unsigned int dir_cluster,
                               const char* long_name, unsigned char attr,
                               unsigned int first_cluster, unsigned int file_size,
                               int init_new_dir) {
    scrub_orphan_lfns(vol, dir_cluster);
    unsigned char short_name[8], short_ext[3];
    make_short_alias(vol, dir_cluster, long_name, short_name, short_ext);
    uint16_t u16_buf[256];
    int name_length = (int)utf8_to_utf16le(long_name, u16_buf, 255);
    if (name_length <= 0 || name_length > 255) return -1;
    int lfn_entries = (name_length + 12) / 13;
    int needed = lfn_entries + 1;
    if (needed > 21) return -1;

    struct lfn_slot slots[21];
    int found = 0;
    unsigned int scan_cluster = dir_cluster;
    for (int pass = 0; pass < 2 && !found; pass++) {
        int run = 0;
        unsigned int cluster = scan_cluster;
        int fixed_root = dir_cluster == 0 &&
                         (vol->type == 12 || vol->type == 16);
        unsigned int first_sector;
        unsigned int sector_count;
        if (fixed_root) {
            first_sector = vol->reserved_sectors +
                           vol->num_fats * vol->sectors_per_fat;
            sector_count = vol->root_dir_sectors;
        } else {
            if (cluster == 0 && vol->type == 32) cluster = vol->root_cluster;
            if (cluster < 2 || cluster >= 0x0FFFFFF8) return -1;
            first_sector = cluster_to_sector(vol, cluster);
            sector_count = vol->sectors_per_cluster;
        }

        while (sector_count > 0) {
            for (unsigned int sector_index = 0;
                 sector_index < sector_count; sector_index++) {
                unsigned char buffer[512];
                unsigned int sector = first_sector + sector_index;
                if (vol_read_sec(vol, sector, buffer) != 0) return -1;
                for (int entry_index = 0; entry_index < 16; entry_index++) {
                    dir_entry_t* entry =
                        (dir_entry_t*)&buffer[entry_index * 32];
                    int free_slot = entry->name[0] == 0x00 ||
                                    entry->name[0] == 0xE5;
                    if (free_slot) {
                        if (run < needed) {
                            slots[run].sector = sector;
                            slots[run].offset = entry_index * 32;
                        }
                        run++;
                        if (run >= needed) {
                            found = 1;
                            break;
                        }
                    } else {
                        run = 0;
                    }
                }
                if (found) break;
            }
            if (found || fixed_root) break;
            unsigned int next = fat_read_entry(vol, cluster);
            unsigned int end_mark = (vol->type == 12) ? 0x0FF8 :
                                    ((vol->type == 16) ? 0xFFF8 :
                                                         0x0FFFFFF8);
            if (next < 2 || next >= end_mark) break;
            cluster = next;
            first_sector = cluster_to_sector(vol, cluster);
        }

        if (!found && !fixed_root) {
            unsigned int extension = 0;
            if (extend_directory(vol, dir_cluster, &extension) != 0) return -1;
            scan_cluster = extension;
        } else if (!found && fixed_root) {
            return -1;
        }
    }
    if (!found) return -1;
    if (clear_leading_eod_markers(vol, dir_cluster, slots[0].sector, slots[0].offset) != 0) {
        return -1;
    }
    unsigned char short_name_11[11];
    memcpy(short_name_11, short_name, 8);
    memcpy(short_name_11 + 8, short_ext, 3);
    unsigned char checksum = calc_lfn_checksum(short_name_11);
    int physical = 0;
    for (int sequence = lfn_entries; sequence >= 1; sequence--) {
        unsigned char entry[32];
        memset(entry, 0, sizeof(entry));
        entry[0] = (unsigned char)sequence;
        if (sequence == lfn_entries) entry[0] |= 0x40;
        entry[11] = 0x0F;
        entry[13] = checksum;
        for (int item = 0; item < 13; item++) {
            int source = (sequence - 1) * 13 + item;
            unsigned short character = 0xFFFF;
            if (source < name_length) {
                character = u16_buf[source];
            } else if (source == name_length) {
                character = 0;
            }
            int offset;
            if (item < 5) offset = 1 + item * 2;
            else if (item < 11) offset = 14 + (item - 5) * 2;
            else offset = 28 + (item - 11) * 2;
            entry[offset] = (unsigned char)(character & 0xFF);
            entry[offset + 1] = (unsigned char)(character >> 8);
        }
        unsigned int sector = slots[physical].sector;
        int offset = slots[physical].offset;
        unsigned char buffer[512];
        if (vol_read_sec(vol, sector, buffer) != 0) return -1;
        memcpy(&buffer[offset], entry, sizeof(entry));
        if (vol_write_sec(vol, sector, buffer) != 0) return -1;
        physical++;
    }

    unsigned char entry[32];
    memset(entry, 0, sizeof(entry));
    for (int index = 0; index < 8; index++) entry[index] = short_name[index];
    for (int index = 0; index < 3; index++) entry[8 + index] = short_ext[index];
    entry[11] = attr;
    unsigned int new_cluster = first_cluster;
    if (init_new_dir) {
        new_cluster = allocate_cluster(vol);
        if (new_cluster == 0) return -1;
        unsigned char sector_buffer[512] = {0};
        dir_entry_t* dot = (dir_entry_t*)sector_buffer;
        memset(dot, 0, sizeof(*dot));
        memset(dot->name, ' ', 11);
        dot->name[0] = '.';
        dot->attr = 0x10;
        set_first_cluster(vol, dot, new_cluster);
        dir_entry_t* dotdot = (dir_entry_t*)(sector_buffer + 32);
        memset(dotdot, 0, sizeof(*dotdot));
        memset(dotdot->name, ' ', 11);
        dotdot->name[0] = '.';
        dotdot->name[1] = '.';
        dotdot->attr = 0x10;
        set_first_cluster(vol, dotdot, dir_cluster);
        unsigned int first_sector = cluster_to_sector(vol, new_cluster);
        if (vol_write_sec(vol, first_sector, sector_buffer) != 0) return -1;
        unsigned char zero[512] = {0};
        for (unsigned int sector = 1; sector < vol->sectors_per_cluster;
             sector++) {
            if (vol_write_sec(vol, first_sector + sector, zero) != 0) return -1;
        }
    }
    set_first_cluster(vol, (dir_entry_t*)entry, new_cluster);
    ((dir_entry_t*)entry)->file_size = file_size;
    unsigned int sector = slots[physical].sector;
    int offset = slots[physical].offset;
    unsigned char buffer[512];
    if (vol_read_sec(vol, sector, buffer) != 0) return -1;
    memcpy(&buffer[offset], entry, sizeof(entry));
    if (vol_write_sec(vol, sector, buffer) != 0) return -1;
    return 0;
}

int fat_get_volume_space(char letter, unsigned int* total_kb, unsigned int* free_kb) {
    char path_buf[4] = { letter, ':', '\\', 0 };
    const char* p = path_buf;
    fat_fs_t* vol = get_vol(&p);
    if (!vol || vol->type == 0) return -1;

    unsigned int total_k = (unsigned int)(((unsigned long long)vol->total_clusters * vol->sectors_per_cluster * 512) / 1024);
    if (total_kb) *total_kb = total_k;

    ensure_free_calculated(vol);
    if (free_kb) *free_kb = (unsigned int)(((unsigned long long)vol->free_clusters * vol->sectors_per_cluster * 512) / 1024);
    return 0;
}

struct cre_cb_data {
    const char* fat_name;
    const char* fat_ext;
    unsigned char attr;
    unsigned int first_cluster;
    unsigned int file_size;
    int init_new_dir;
    unsigned int parent_cluster;
    int found;
};

static int cre_cb(fat_fs_t* vol, dir_entry_t* entry, const char* lfn_name, unsigned int sector, unsigned int offset, void* ud) {
    (void)vol; (void)sector; (void)offset; (void)lfn_name;
    if (entry->name[0] == 0x00 || entry->name[0] == 0xE5) {
        struct cre_cb_data* data = (struct cre_cb_data*)ud;
        
        unsigned char* p = (unsigned char*)entry;
        for (int k = 0; k < 32; k++) p[k] = 0;
        
        for (int k = 0; k < 8; k++) entry->name[k] = data->fat_name[k];
        for (int k = 0; k < 3; k++) entry->ext[k] = data->fat_ext[k];
        
        entry->attr = data->attr;
        unsigned int new_cluster = data->first_cluster;
        if (data->init_new_dir) {
            new_cluster = allocate_cluster(vol);
            if (new_cluster == 0) return 1;
            unsigned char sector_buf[512] = {0};

            // '.' entry pointing to self
            dir_entry_t* dot = (dir_entry_t*)sector_buf;
            for (int k = 0; k < 8; k++) dot->name[k] = ' ';
            for (int k = 0; k < 3; k++) dot->ext[k] = ' ';
            dot->name[0] = '.';
            dot->attr = 0x10;
            set_first_cluster(vol, dot, new_cluster);
            dot->file_size = 0;

            // '..' entry pointing to parent directory
            dir_entry_t* dotdot = (dir_entry_t*)(sector_buf + sizeof(dir_entry_t));
            for (int k = 0; k < 8; k++) dotdot->name[k] = ' ';
            for (int k = 0; k < 3; k++) dotdot->ext[k] = ' ';
            dotdot->name[0] = '.';
            dotdot->name[1] = '.';
            dotdot->attr = 0x10;
            set_first_cluster(vol, dotdot, data->parent_cluster);
            dotdot->file_size = 0;

            vol_write_sec(vol, cluster_to_sector(vol, new_cluster), sector_buf);

            unsigned char zero[512] = {0};
            for (unsigned int i = 1; i < vol->sectors_per_cluster; i++) {
                vol_write_sec(vol, cluster_to_sector(vol, new_cluster) + i, zero);
            }
        }
        set_first_cluster(vol, entry, new_cluster);
        entry->file_size = data->file_size;
        
        data->found = 1;
        return 2; 
    }
    return 0;
}

static int fat_insert_entry(fat_fs_t* vol, unsigned int dir_cluster,
                            const char* comp, unsigned char attr,
                            unsigned int first_cluster, unsigned int file_size,
                            int init_new_dir) {
    if (!plain_short_name(comp)) {
        return write_lfn_component(vol, dir_cluster, comp, attr,
                                   first_cluster, file_size, init_new_dir);
    }

    unsigned char fat_name[8], fat_ext[3];
    str_to_fat_name(comp, fat_name, fat_ext);

    struct cre_cb_data data = {
        (const char*)fat_name, (const char*)fat_ext, attr,
        first_cluster, file_size, init_new_dir, dir_cluster, 0
    };
    if (traverse_dir(vol, dir_cluster, cre_cb, &data) != 0) return -1;
    if (data.found) return 0;

    // If directory was full and is cluster-based (subdirectory or FAT32 root), allocate new cluster
    if (dir_cluster != 0 || vol->type == 32) {
        unsigned int dir_c = (dir_cluster != 0) ? dir_cluster : vol->root_cluster;
        unsigned int end_mark = (vol->type == 12) ? 0x0FF8 : ((vol->type == 16) ? 0xFFF8 : 0x0FFFFFF8);
        while (1) {
            unsigned int next_c = fat_read_entry(vol, dir_c);
            if (next_c < 2 || next_c >= end_mark) break;
            dir_c = next_c;
        }
        unsigned int new_dir_c = allocate_cluster(vol);
        if (new_dir_c != 0) {
            fat_write_entry(vol, dir_c, new_dir_c);
            unsigned char zero_buf[512] = {0};
            unsigned int start_sec = cluster_to_sector(vol, new_dir_c);
            for (unsigned int s = 0; s < vol->sectors_per_cluster; s++) {
                vol_write_sec(vol, start_sec + s, zero_buf);
            }
            if (traverse_dir(vol, new_dir_c, cre_cb, &data) == 0 && data.found) {
                return 0;
            }
        }
    }
    return -3;
}

int fat_create_ext(const char* name, int is_dir) {
    file_info_t dummy;
    if (fat_find(name, &dummy) == 0) return -2;

    const char* path = name;
    fat_fs_t* vol = get_vol(&path);
    if (!vol) return -1;
    
    unsigned int cluster = 0;
    char comp[128];
    while (*path) {
        const char* next_path = split_path(path, comp);
        if (*next_path == 0) break;
        if (fat_find_in_dir(vol, cluster, comp, &dummy) != 0) return -1;
        cluster = dummy.first_cluster;
        path = next_path;
    }

    return fat_insert_entry(vol, cluster, comp,
                            is_dir ? 0x10 : 0x20, 0, 0, is_dir ? 1 : 0);
}

int fat_create(const char* name) { return fat_create_ext(name, 0); }
int fat_create_dir(const char* name) { return fat_create_ext(name, 1); }

static void (*g_fat_write_progress_cb)(unsigned int written, unsigned int total) = 0;

void fat_set_write_progress_cb(void (*cb)(unsigned int written, unsigned int total)) {
    g_fat_write_progress_cb = cb;
}

int fat_write_file(const char* name, const unsigned char* buf, unsigned int size) {
    file_handle_t* h = fat_open_write(name);
    if (!h) return -1;

    unsigned int offset = 0;
    while (offset < size) {
        unsigned int chunk = size - offset;
        if (chunk > 65536u) chunk = 65536u;
        int w = fat_write(h, buf + offset, chunk);
        if (w <= 0) {
            fat_close(h);
            return -1;
        }
        offset += (unsigned int)w;
        if (g_fat_write_progress_cb) {
            g_fat_write_progress_cb(offset, size);
        }
    }

    fat_close(h);
    return 0;
}

void fat_flush_all(void) {
    for (int i = 0; i < MAX_VOLUMES; i++) {
        if (g_volumes[i].type == 32) {
            fat_sync_fsinfo(&g_volumes[i]);
        }
    }
}
