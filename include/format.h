#ifndef FORMAT_H
#define FORMAT_H

#include "blkdev.h"
#include "part.h"

int format_partition(block_device_t* dev, uint64_t start_lba,
                     uint64_t sector_count, part_fs_type_t type);
int format_partition_with_label(block_device_t* dev, uint64_t start_lba,
                                uint64_t sector_count, part_fs_type_t type,
                                const char* custom_label);
int set_partition_volume_label(block_device_t* dev, uint64_t start_lba,
                               uint64_t sector_count, const char* custom_label);

#endif
