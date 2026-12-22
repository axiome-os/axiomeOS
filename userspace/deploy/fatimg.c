/* fatimg.c - shared FAT32 image file helpers for mmd/mcopy. */
#include "fatimg.h"

#include <stdlib.h>
#include <string.h>
#include "syscall.h"

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void set_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFF);
}

/* Read len bytes at sector lba via lseek+read on fi->fd. */
static int read_at(fatimg_t *fi, uint64_t lba, void *buf, size_t len)
{
    if (lseek(fi->fd, (long)(lba * FATIMG_SECTOR), SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = read(fi->fd, (char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

/* Write len bytes at sector lba. */
static int write_at(fatimg_t *fi, uint64_t lba, const void *buf, size_t len)
{
    if (lseek(fi->fd, (long)(lba * FATIMG_SECTOR), SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = write(fi->fd, (const char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

/* Read len bytes at byte offset off within the image. */
static int read_at_off(fatimg_t *fi, uint64_t off, void *buf, size_t len)
{
    if (lseek(fi->fd, (long)off, SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = read(fi->fd, (char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

/* Write len bytes at byte offset off within the image. */
static int write_at_off(fatimg_t *fi, uint64_t off, const void *buf,
                        size_t len)
{
    if (lseek(fi->fd, (long)off, SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = write(fi->fd, (const char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

static uint32_t fat_get(const fatimg_t *fi, uint32_t clus)
{
    if (clus >= fi->fat_entries)
        return 0;
    return get_le32(fi->fat + (size_t)clus * 4);
}

static void fat_set(fatimg_t *fi, uint32_t clus, uint32_t v)
{
    if (clus >= fi->fat_entries)
        return;
    set_le32(fi->fat + (size_t)clus * 4, v);
}

int fatimg_open(const char *path, fatimg_t *fi)
{
    memset(fi, 0, sizeof(*fi));
    fi->fd = open(path, O_RDWR);
    if (fi->fd < 0)
        return -1;
    uint8_t bs[FATIMG_SECTOR];
    if (read_at(fi, 0, bs, sizeof(bs)) != 0) {
        close(fi->fd);
        return -1;
    }
    if (bs[510] != 0x55 || bs[511] != 0xAA) {
        close(fi->fd);
        return -1;
    }
    if (get_le16(bs + 11) != FATIMG_SECTOR) {
        close(fi->fd);
        return -1;
    }
    fi->sec_per_clus = bs[13];
    fi->rsvd_sec_cnt = get_le16(bs + 14);
    fi->num_fats = bs[16];
    fi->fatsz32 = get_le32(bs + 36);
    fi->root_clus = get_le32(bs + 44);
    fi->total_sectors = get_le32(bs + 32);
    if (fi->sec_per_clus == 0 ||
        (fi->sec_per_clus & (fi->sec_per_clus - 1)) != 0 ||
        fi->rsvd_sec_cnt == 0 || fi->num_fats == 0 ||
        fi->fatsz32 == 0 || fi->total_sectors == 0 ||
        fi->root_clus < 2) {
        close(fi->fd);
        return -1;
    }
    fi->fat_start_lba = fi->rsvd_sec_cnt;
    fi->data_start_lba = (uint64_t)fi->rsvd_sec_cnt +
                         (uint64_t)fi->num_fats * fi->fatsz32;
    fi->fat_entries = (fi->fatsz32 * FATIMG_SECTOR) / 4;
    fi->fat = (uint8_t *)malloc(fi->fat_entries * 4);
    if (!fi->fat) {
        close(fi->fd);
        return -1;
    }
    if (read_at(fi, fi->fat_start_lba, fi->fat,
                 fi->fat_entries * 4) != 0) {
        free(fi->fat);
        close(fi->fd);
        return -1;
    }
    return 0;
}

int fatimg_close(fatimg_t *fi)
{
    if (!fi)
        return -1;
    int rc = 0;
    if (fi->fd >= 0) {
        /* Persist the FAT copy back to the image (FAT1 and,
         * when present, FAT2). A failed write-back leaves the
         * image's allocation marks stale, which lets the next
         * tool hand out clusters that are already in use and
         * overwrite live data - report it so callers fail loudly. */
        if (fi->fat) {
            if (write_at(fi, fi->fat_start_lba, fi->fat,
                         fi->fat_entries * 4) != 0)
                rc = -1;
            if (fi->num_fats >= 2 &&
                write_at(fi, fi->fat_start_lba + (uint64_t)fi->fatsz32,
                         fi->fat, fi->fat_entries * 4) != 0)
                rc = -1;
        }
        close(fi->fd);
    }
    free(fi->fat);
    fi->fd = -1;
    return rc;
}

/* Read the 32-byte directory entry at index idx. */
int fatimg_dir_entry(fatimg_t *fi, uint32_t dir_clus, int idx, uint8_t *out)
{
    if (!fi || !out || dir_clus < 2 || idx < 0)
        return -1;
    uint64_t byte_off = (uint64_t)idx * 32;
    uint64_t abs = fi->data_start_lba * FATIMG_SECTOR +
                   (uint64_t)(dir_clus - 2) * fi->sec_per_clus *
                   FATIMG_SECTOR + byte_off;
    uint8_t buf[32];
    if (read_at_off(fi, abs, buf, sizeof(buf)) != 0)
        return -1;
    memcpy(out, buf, 32);
    return 0;
}

/* Find the entry whose 11-byte name matches `name`
 * (an already 8.3 formatted name). */
int fatimg_dir_find(fatimg_t *fi, uint32_t dir_clus, const char *name)
{
    uint8_t want[11];
    memset(want, ' ', 11);
    size_t n = 0;
    while (n < 11 && name[n])
        n++;
    memcpy(want, name, n);
    uint8_t e[32];
    for (int i = 0; ; i++) {
        if (fatimg_dir_entry(fi, dir_clus, i, e) != 0)
            return -1;
        if (e[0] == 0x00)
            return -1;
        if (memcmp(e, want, 11) == 0)
            return i;
    }
}

/* Find the first free entry index. */
int fatimg_dir_free_slot(fatimg_t *fi, uint32_t dir_clus)
{
    uint8_t e[32];
    for (int i = 0; ; i++) {
        if (fatimg_dir_entry(fi, dir_clus, i, e) != 0)
            return -1;
        if (e[0] == 0x00)
            return i;
    }
}

/* Make a 32-byte directory entry. */
static void make_entry(uint8_t *de, const char *name, uint8_t attr,
                       uint32_t first_clus, uint32_t size)
{
    memset(de, 0, 32);
    memcpy(de, name, 11);
    de[11] = attr;
    de[26] = (uint8_t)(first_clus & 0xFF);
    de[27] = (uint8_t)((first_clus >> 8) & 0xFF);
    de[28] = (uint8_t)(size & 0xFF);
    de[29] = (uint8_t)((size >> 8) & 0xFF);
    de[30] = (uint8_t)((size >> 16) & 0xFF);
    de[31] = (uint8_t)((size >> 24) & 0xFF);
}

/* Write a 32-byte entry into the directory at byte offset
 * idx*32 of the directory whose first cluster is dir_clus. */
static int dir_put(fatimg_t *fi, uint32_t dir_clus, int idx,
                   const uint8_t *de)
{
    uint64_t byte_off = (uint64_t)idx * 32;
    uint64_t abs = fi->data_start_lba * FATIMG_SECTOR +
                   (uint64_t)(dir_clus - 2) * fi->sec_per_clus *
                   FATIMG_SECTOR + byte_off;
    return write_at_off(fi, abs, de, 32);
}

/* Create a new directory entry in the directory with first
 * cluster dir_clus. `name` is the 8.3 name. attr is 0x10 for a
 * directory, 0x20 for a file. */
int fatimg_dir_create(fatimg_t *fi, uint32_t dir_clus, const char *name,
                      uint8_t attr, uint32_t first_clus, uint32_t size)
{
    int idx = fatimg_dir_free_slot(fi, dir_clus);
    if (idx < 0)
        return -1;
    uint8_t de[32];
    make_entry(de, name, attr, first_clus, size);
    if (dir_put(fi, dir_clus, idx, de) != 0)
        return -1;
    return idx;
}

/* Overwrite the entry at index idx of the directory with first
 * cluster dir_clus. */
int fatimg_dir_set(fatimg_t *fi, uint32_t dir_clus, int idx,
                   const char *name, uint8_t attr, uint32_t first_clus,
                   uint32_t size)
{
    uint8_t de[32];
    make_entry(de, name, attr, first_clus, size);
    if (dir_put(fi, dir_clus, idx, de) != 0)
        return -1;
    return 0;
}

/* Create a new directory named name (8.3) in the directory whose
 * first cluster is parent_clus. The new directory gets one
 * cluster, with "." and ".." entries. */
int fatimg_mkdir(fatimg_t *fi, uint32_t parent_clus, const char *name,
                  uint32_t *out_clus)
{
    uint8_t nm[11];
    fatimg_name_to_8_3(name, nm);
    uint32_t clus;
    if (fatimg_alloc_range(fi, 1, &clus) != 0)
        return -1;
    /* "." entry: first cluster is clus, parent for "..". */
    uint8_t dot[32];
    make_entry(dot, ".          ", 0x10, clus, 0);
    uint8_t dotdot[32];
    make_entry(dotdot, "..         ", 0x10, parent_clus, 0);
    uint64_t lba = fi->data_start_lba +
                   (uint64_t)(clus - 2) * fi->sec_per_clus;
    uint8_t buf[64];
    memcpy(buf, dot, 32);
    memcpy(buf + 32, dotdot, 32);
    if (write_at(fi, lba, buf, 64) != 0)
        return -1;
    if (fatimg_dir_create(fi, parent_clus, name, 0x10, clus, 0) < 0)
        return -1;
    if (out_clus)
        *out_clus = clus;
    return 0;
}

/* Convert a host filename to the 11-byte on-disk 8.3 name
 * (8 base chars, space padded, then 3 extension chars). */
void fatimg_name_to_8_3(const char *name, uint8_t out[11])
{
    char base[9];
    char ext[4];
    size_t bn = 0;
    size_t en = 0;
    int dot = 0;
    for (size_t i = 0; name[i]; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (name[i] == '.') {
            if (dot || bn > 8 || i + 1 >= 256)
                continue;
            dot = 1;
            continue;
        }
        if (dot) {
            if (en < 3)
                ext[en++] = c;
        } else {
            if (bn < 8)
                base[bn++] = c;
        }
    }
    base[bn] = '\0';
    ext[en] = '\0';
    memset(out, ' ', 11);
    for (size_t i = 0; i < bn; i++)
        out[i] = (uint8_t)base[i];
    for (size_t i = 0; i < en; i++)
        out[8 + i] = (uint8_t)ext[i];
}

/* Allocate count free clusters and chain them.
 * *out_first receives the first cluster number. */
int fatimg_alloc_range(fatimg_t *fi, uint32_t count, uint32_t *out_first)
{
    uint32_t first = 0;
    uint32_t c = 2;
    for (uint32_t i = 0; i < count; i++) {
        for (;;) {
            if (c >= fi->fat_entries)
                return -1;
            if (fat_get(fi, c) == 0)
                break;
            c++;
        }
        if (i == 0)
            first = c;
        c++;
    }
    if (out_first)
        *out_first = first;
    fatimg_set_chain(fi, first, count);
    return 0;
}

/* Set the chain of an allocated range: first..first+count-1,
 * last is EOC. */
void fatimg_set_chain(fatimg_t *fi, uint32_t first, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v = (i + 1 < count) ? (first + i + 1) : 0x0FFFFFF8u;
        fat_set(fi, first + i, v);
    }
}

/* Read len bytes of file data starting at cluster first. */
int fatimg_read_data(fatimg_t *fi, uint32_t first, uint8_t *buf, size_t len)
{
    size_t done = 0;
    uint32_t c = first;
    while (done < len) {
        size_t chunk = len - done;
        size_t clus_size = (size_t)fi->sec_per_clus * FATIMG_SECTOR;
        if (chunk > clus_size)
            chunk = clus_size;
        uint64_t lba = fi->data_start_lba +
                       (uint64_t)(c - 2) * fi->sec_per_clus;
        if (read_at(fi, lba, buf + done, chunk) != 0)
            return -1;
        done += chunk;
        c++;
    }
    return 0;
}

/* Write len bytes of file data starting at cluster first. */
int fatimg_write_data(fatimg_t *fi, uint32_t first, const uint8_t *data,
                      size_t len)
{
    size_t done = 0;
    uint32_t c = first;
    while (done < len) {
        size_t chunk = len - done;
        size_t clus_size = (size_t)fi->sec_per_clus * FATIMG_SECTOR;
        if (chunk > clus_size)
            chunk = clus_size;
        uint64_t lba = fi->data_start_lba +
                       (uint64_t)(c - 2) * fi->sec_per_clus;
        if (write_at(fi, lba, data + done, chunk) != 0)
            return -1;
        done += chunk;
        c++;
    }
    return 0;
}
