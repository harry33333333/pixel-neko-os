/*
 * Host regression test for fs/fat.c:
 *  1. Multi-cluster FAT32 LFN directory extension (no stale 0x00 EOD markers).
 *  2. make_short_alias() for 150+ colliding 6-char prefixes (ZombieHead001..150).
 *  3. Long-name subdirectory '..' cluster integrity across cluster extension.
 *  4. Automatic self-healing when an older cluster contains trailing 0x00 slots.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blkdev.h"
#include "fat.h"
#include "vfs.h"
#include "utf8.h"

/* Minimal RAM block device (70000 sectors = ~35 MiB, >= 65525 clusters -> true FAT32) */
#define RAM_SECTORS 70000u
static uint8_t* g_disk = NULL;

static int ram_read(blkdev_t* dev, uint64_t lba, uint32_t count, void* buf) {
    (void)dev;
    if (lba + count > RAM_SECTORS) return -1;
    memcpy(buf, g_disk + lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(blkdev_t* dev, uint64_t lba, uint32_t count, const void* buf) {
    (void)dev;
    if (lba + count > RAM_SECTORS) return -1;
    memcpy(g_disk + lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

int block_read(blkdev_t* dev, uint64_t lba, uint32_t count, void* buf) {
    return ram_read(dev, lba, count, buf);
}

int block_write(blkdev_t* dev, uint64_t lba, uint32_t count, const void* buf) {
    return ram_write(dev, lba, count, buf);
}

vfs_drive_t* vfs_get_drive(char letter) {
    (void)letter;
    return NULL;
}

/* Simple ASCII UTF-8 <-> UTF-16LE stubs for host test */
size_t utf8_to_utf16le(const char* src, uint16_t* dst, size_t max_units) {
    size_t n = 0;
    while (src && src[n] && n < max_units) {
        dst[n] = (uint8_t)src[n];
        n++;
    }
    if (n < max_units) dst[n] = 0;
    return n;
}

size_t utf16le_to_utf8(const uint16_t* src, size_t src_units, char* dst, size_t dst_cap) {
    size_t n = 0;
    for (size_t i = 0; i < src_units && src[i] != 0 && n + 1 < dst_cap; i++) {
        dst[n++] = (char)(src[i] & 0x7Fu);
    }
    if (dst_cap > 0) dst[n] = '\0';
    return n;
}

static void init_fat32_image(void) {
    g_disk = (uint8_t*)calloc(RAM_SECTORS, 512u);
    if (!g_disk) abort();
    uint8_t* bs = g_disk;
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90;
    memcpy(bs + 3, "MSWIN4.1", 8);

    /* BPB at offset 11: 512 B/sec, 1 sec/cluster (512B clusters -> 16 dirents/cluster) */
    *(uint16_t*)(bs + 11) = 512;
    bs[13] = 1;                     /* sectors_per_cluster */
    *(uint16_t*)(bs + 14) = 32;     /* reserved_sectors */
    bs[16] = 2;                     /* num_fats */
    *(uint16_t*)(bs + 17) = 0;      /* root_entries (0 for FAT32) */
    *(uint16_t*)(bs + 19) = 0;      /* total_sectors_16 */
    bs[21] = 0xF8;
    *(uint16_t*)(bs + 22) = 0;      /* sectors_per_fat_16 */
    *(uint32_t*)(bs + 32) = RAM_SECTORS;
    *(uint32_t*)(bs + 36) = 550;    /* sectors_per_fat_32 (550*128 = 70400 entries) */
    *(uint32_t*)(bs + 44) = 2;      /* root_cluster = 2 */
    *(uint16_t*)(bs + 48) = 1;      /* FSInfo sector */
    bs[510] = 0x55; bs[511] = 0xAA;

    /* FAT entries 0, 1, 2 (root dir EOC) in both FAT copies */
    for (int f = 0; f < 2; f++) {
        uint32_t* fat = (uint32_t*)(g_disk + (32u + (uint32_t)f * 550u) * 512u);
        fat[0] = 0x0FFFFFF8u;
        fat[1] = 0x0FFFFFFFu;
        fat[2] = 0x0FFFFFFFu;
    }
}

static int g_list_count = 0;
static void count_cb(const file_info_t* info) {
    if (info && strcmp(info->name, ".") != 0 && strcmp(info->name, "..") != 0) {
        g_list_count++;
    }
}

int main(void) {
    init_fat32_image();

    blkdev_t dev;
    memset(&dev, 0, sizeof(dev));
    dev.sector_size = 512;
    dev.total_sectors = RAM_SECTORS;
    dev.read_sectors = ram_read;
    dev.write_sectors = ram_write;

    if (fat_mount_dev('C', &dev, 0) != 0) {
        fprintf(stderr, "FAIL: fat_mount_dev\n");
        return 1;
    }

    if (fat_create_dir("C:\\PVZ") != 0 ||
        fat_create_dir("C:\\PVZ\\compiled") != 0 ||
        fat_create_dir("C:\\PVZ\\compiled\\particles") != 0) {
        fprintf(stderr, "FAIL: create parent dirs\n");
        return 1;
    }

    /* 1 & 2. Create 150 long-name files with colliding 6-char prefix spanning ~18 clusters */
    const int N = 150;
    for (int i = 1; i <= N; i++) {
        char path[256];
        char payload[64];
        snprintf(path, sizeof(path), "C:\\PVZ\\compiled\\particles\\ZombieHead%03d.xml.compiled", i);
        int plen = snprintf(payload, sizeof(payload), "PARTICLE_PAYLOAD_%03d", i);
        if (fat_write_file(path, (const unsigned char*)payload, (unsigned int)plen) != 0) {
            fprintf(stderr, "FAIL: fat_write_file failed at file #%d (%s)\n", i, path);
            return 1;
        }
    }

    /* Verify every single one can be found and read back byte-for-byte */
    for (int i = 1; i <= N; i++) {
        char path[256];
        char expected[64];
        unsigned char actual[64];
        snprintf(path, sizeof(path), "C:\\PVZ\\compiled\\particles\\ZombieHead%03d.xml.compiled", i);
        int elen = snprintf(expected, sizeof(expected), "PARTICLE_PAYLOAD_%03d", i);

        file_info_t info;
        if (fat_find(path, &info) != 0) {
            fprintf(stderr, "FAIL: fat_find failed at file #%d (%s)\n", i, path);
            return 1;
        }
        if ((int)info.size != elen) {
            fprintf(stderr, "FAIL: size mismatch at #%d: got %u want %d\n", i, info.size, elen);
            return 1;
        }
        file_handle_t* h = fat_open(path);
        if (!h) {
            fprintf(stderr, "FAIL: fat_open failed at #%d\n", i);
            return 1;
        }
        memset(actual, 0, sizeof(actual));
        int r = fat_read(h, actual, sizeof(actual));
        fat_close(h);
        if (r != elen || memcmp(actual, expected, (size_t)elen) != 0) {
            fprintf(stderr, "FAIL: content mismatch at #%d\n", i);
            return 1;
        }
    }

    g_list_count = 0;
    if (fat_list_dir("C:\\PVZ\\compiled\\particles", count_cb) != 0 || g_list_count != N) {
        fprintf(stderr, "FAIL: fat_list_dir count=%d expected=%d\n", g_list_count, N);
        return 1;
    }

    /* 3. Create a long-name subdirectory after multi-cluster growth; verify '..' points to parent's first cluster */
    file_info_t parent_info;
    if (fat_find("C:\\PVZ\\compiled\\particles", &parent_info) != 0) {
        fprintf(stderr, "FAIL: find parent dir\n");
        return 1;
    }
    if (fat_create_dir("C:\\PVZ\\compiled\\particles\\LongSubDirectoryNameAfterGrowth") != 0) {
        fprintf(stderr, "FAIL: create long subdir after growth\n");
        return 1;
    }
    file_info_t sub_info;
    if (fat_find("C:\\PVZ\\compiled\\particles\\LongSubDirectoryNameAfterGrowth", &sub_info) != 0) {
        fprintf(stderr, "FAIL: find long subdir\n");
        return 1;
    }
    unsigned int sub_sec = g_volumes['C' - 'A'].first_data_sector +
                           (sub_info.first_cluster - 2u) * g_volumes['C' - 'A'].sectors_per_cluster;
    dir_entry_t* dotdot = (dir_entry_t*)(g_disk + (size_t)sub_sec * 512u + 32u);
    unsigned int dotdot_cluster = ((unsigned int)dotdot->first_cluster_high << 16) | dotdot->first_cluster;
    if (dotdot_cluster != parent_info.first_cluster) {
        fprintf(stderr, "FAIL: subdir '..' cluster=%u expected parent first_cluster=%u\n",
                dotdot_cluster, parent_info.first_cluster);
        return 1;
    }

    /* 4. Inject a stale 0x00 slot in cluster 1 (simulating pre-fix disk) and verify self-heal on next LFN create */
    unsigned int p_last_sec = g_volumes['C' - 'A'].first_data_sector +
                              (parent_info.first_cluster - 2u) * g_volumes['C' - 'A'].sectors_per_cluster;
    /* Find an 0xE5 slot in cluster 1 and flip it to 0x00 */
    int injected = 0;
    for (int ei = 0; ei < 16; ei++) {
        uint8_t* ent = g_disk + (size_t)p_last_sec * 512u + (size_t)ei * 32u;
        if (ent[0] == 0xE5) {
            ent[0] = 0x00;
            injected = 1;
            break;
        }
    }
    if (injected) {
        const char* heal_path = "C:\\PVZ\\compiled\\particles\\ZombieHeadSelfHeal999.xml.compiled";
        if (fat_write_file(heal_path, (const unsigned char*)"HEALED", 6) != 0) {
            fprintf(stderr, "FAIL: write after stale 0x00 injection failed\n");
            return 1;
        }
        file_info_t hinfo;
        if (fat_find(heal_path, &hinfo) != 0 || hinfo.size != 6) {
            fprintf(stderr, "FAIL: self-healed file not found\n");
            return 1;
        }
        if (fat_find("C:\\PVZ\\compiled\\particles\\ZombieHead150.xml.compiled", &hinfo) != 0) {
            fprintf(stderr, "FAIL: existing file #150 still unreachable after self-heal\n");
            return 1;
        }
    }

    printf("test_fat32_lfn: PASS (%d colliding LFN files across multi-cluster FAT32 dir + self-heal)\n", N);
    return 0;
}
