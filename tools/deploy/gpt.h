/* gpt.h - GPT partition table handling for deployment targets. */
#ifndef GPT_H
#define GPT_H

#include <stddef.h>
#include <stdint.h>

#define GPT_SECTOR 512
#define GPT_ENTRIES 128
#define GPT_ENTRY_SIZE 128
#define GPT_ENTRIES_SECTORS 32

/* Default layout constants (docs/deployment.md). */
#define GPT_ESP_FIRST_LBA 2048
#define GPT_ESP_SECTORS 129024
#define GPT_SYSTEM_FIRST_LBA 131072
#define GPT_SYSTEM_MIN_SECTORS 393216

typedef struct {
    char type[37];       /* canonical lowercase GUID string */
    uint64_t first_lba;
    uint64_t last_lba;
    char name[72];
} gpt_partition_t;

typedef struct {
    char disk_guid[37];
    uint64_t current_lba;
    uint64_t backup_lba;
    gpt_partition_t *partitions;
    int npartitions;
} gpt_table_t;

/* Read a GPT from a file. Returns 0 on success, -1 on failure. */
int gpt_read(const char *path, gpt_table_t *out);

/* Plan the default axdeploy layout for total_sectors.
 * Returns 0 on success, -1 on failure. */
int gpt_plan(uint64_t total_sectors, gpt_table_t *out);

/* Write a GPT to path. table must contain npartitions entries;
 * total_sectors is the disk size in sectors. Returns 0 on success. */
int gpt_write(const char *path, const gpt_table_t *table,
               uint64_t total_sectors);

/* Resolve a target: a block device, a disk image file, or a new
 * image path. On success *path_out is a malloc'd path (the target,
 * or the path to create) and *sectors_out the sector count.
 * Returns 0 on success, -1 on failure. */
int gpt_resolve_target(const char *target, char **path_out,
                       uint64_t *sectors_out);

/* Release a gpt_table_t. */
void gpt_free(gpt_table_t *t);

#endif
