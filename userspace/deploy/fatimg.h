/* fatimg.h - shared FAT32 image file helpers for mmd/mcopy. */
#ifndef FATIMG_H
#define FATIMG_H

#include <stddef.h>
#include <stdint.h>

#define FATIMG_SECTOR 512

typedef struct {
    int fd;
    uint64_t total_sectors;
    uint32_t sec_per_clus;
    uint32_t rsvd_sec_cnt;
    uint32_t num_fats;
    uint32_t fatsz32;
    uint32_t root_clus;
    uint64_t fat_start_lba;
    uint64_t data_start_lba;
    uint8_t *fat;       /* copy of FAT1 (fatsz32*SECTOR bytes) */
    size_t fat_entries; /* number of 32-bit FAT entries */
} fatimg_t;

int fatimg_open(const char *path, fatimg_t *fi);
/* Flush the FAT copy back to the image. Returns 0 or -1. */
int fatimg_close(fatimg_t *fi);

/* --- Directory access on the image. dir_clus is the first
 * cluster of the directory (the root uses fi->root_clus). --- */

/* Read the 32-byte directory entry at index idx. */
int fatimg_dir_entry(fatimg_t *fi, uint32_t dir_clus, int idx, uint8_t *out);

/* Find the entry whose 11-byte name matches `name`
 * (e.g. "FOO    " or "FOO    TXT"). Returns the entry index
 * or -1. */
int fatimg_dir_find(fatimg_t *fi, uint32_t dir_clus, const char *name);

/* Create a new directory entry in the directory with first
 * cluster dir_clus. `name` is the 8.3 name. attr is 0x10 for a
 * directory, 0x20 for a file. Returns the entry index. */
int fatimg_dir_create(fatimg_t *fi, uint32_t dir_clus, const char *name,
                      uint8_t attr, uint32_t first_clus, uint32_t size);

/* Overwrite the entry at index idx of the directory with first
 * cluster dir_clus. */
int fatimg_dir_set(fatimg_t *fi, uint32_t dir_clus, int idx,
                   const char *name, uint8_t attr, uint32_t first_clus,
                   uint32_t size);

/* Find the first free entry index (first byte 0x00), or -1. */
int fatimg_dir_free_slot(fatimg_t *fi, uint32_t dir_clus);

/* Create a new directory named `name` (8.3) in the directory
 * whose first cluster is parent_clus. Returns the new
 * directory's first cluster via out_clus. */
int fatimg_mkdir(fatimg_t *fi, uint32_t parent_clus, const char *name,
                  uint32_t *out_clus);

/* Convert a host filename to the 11-byte on-disk 8.3 name. */
void fatimg_name_to_8_3(const char *name, uint8_t out[11]);

/* --- FAT chains and file data. --- */

/* Allocate count free clusters and chain them.
 * *out_first receives the first cluster number. */
int fatimg_alloc_range(fatimg_t *fi, uint32_t count, uint32_t *out_first);

/* Set the chain of an allocated range: first..first+count-1,
 * last is EOC. */
void fatimg_set_chain(fatimg_t *fi, uint32_t first, uint32_t count);

/* Read len bytes of file data starting at cluster first. */
int fatimg_read_data(fatimg_t *fi, uint32_t first, uint8_t *buf, size_t len);

/* Write len bytes of file data starting at cluster first. */
int fatimg_write_data(fatimg_t *fi, uint32_t first, const uint8_t *data,
                      size_t len);

#endif
