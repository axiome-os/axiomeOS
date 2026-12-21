/* mkfs_vfat.c - FAT32 formatter for the axiomeOS deployment tools.
 * Port of mtools mkfs.vfat (FAT32 only). CLI: mkfs_vfat -F 32 -n LABEL <img>.
 * Operates on a plain file (the partition image).
 */
#include "syscall.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR_SIZE 512u
#define FAT32_MEDIA 0xF8u

/* Parse argv: -F <num> (must be 32), -n <label>, then the image path. */
static int parse_args(int argc, char **argv, const char **img,
                      const char **label)
{
    *img = NULL;
    *label = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-F") == 0) {
            if (i + 1 >= argc || strcmp(argv[i + 1], "32") != 0) {
                printf("mkfs_vfat: only -F 32 is supported\n");
                return -1;
            }
            i++;
        } else if (strcmp(argv[i], "-n") == 0) {
            if (i + 1 >= argc) {
                printf("mkfs_vfat: -n needs a label\n");
                return -1;
            }
            *label = argv[i + 1];
            i++;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            printf("mkfs_vfat: unknown option %s\n", argv[i]);
            return -1;
        } else if (*img == NULL) {
            *img = argv[i];
        } else {
            printf("mkfs_vfat: too many arguments\n");
            return -1;
        }
    }
    if (*img == NULL) {
        printf("mkfs_vfat: missing image path\n");
        return -1;
    }
    return 0;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFF);
}

/* Compute FAT32 geometry: rsvd=1, nfats=2, sec_per_clus=1, minimal fatsz32
 * such that the FAT covers (clusters+2) entries. */
static int compute_geometry(uint64_t total_sectors, uint32_t *fatsz32_out)
{
    uint32_t fatsz32 = 1;
    for (;;) {
        uint64_t data_start = 1 + 2 * (uint64_t)fatsz32;
        if (data_start >= total_sectors) return -1;
        uint64_t clusters = (total_sectors - data_start) / 1;
        if (clusters == 0) return -1;
        uint64_t need = (clusters + 2) * 4;
        uint64_t f = (need + SECTOR_SIZE - 1) / SECTOR_SIZE;
        if (f <= fatsz32) break;
        fatsz32 = (uint32_t)f;
    }
    uint64_t data_start = 1 + 2 * (uint64_t)fatsz32;
    uint64_t clusters = (total_sectors - data_start) / 1;
    if (clusters == 0) return -1;
    if ((uint64_t)fatsz32 * SECTOR_SIZE < (clusters + 2) * 4) return -1;
    *fatsz32_out = fatsz32;
    return 0;
}

/* Build the 512-byte FAT32 boot sector. */
static void build_boot_sector(uint8_t *bs, uint64_t total_sectors,
                              uint32_t fatsz32, const char *label)
{
    memset(bs, 0, SECTOR_SIZE);
    bs[0] = 0xEB;
    bs[1] = 0x3C;
    bs[2] = 0x90;
    memcpy(bs + 3, "mkfs.vfat", 8);
    put_le16(bs + 11, SECTOR_SIZE);
    bs[13] = 1;              /* sectors per cluster */
    put_le16(bs + 14, 1);    /* reserved sectors */
    bs[16] = 2;             /* number of FATs */
    put_le16(bs + 17, 0);   /* root entries (FAT32: 0) */
    put_le16(bs + 19, 0);   /* total sectors 16 (FAT32: 0) */
    bs[21] = FAT32_MEDIA;
    put_le16(bs + 22, 0);   /* FAT size 16 (FAT32: 0) */
    put_le16(bs + 24, 32);  /* sectors per track */
    put_le16(bs + 26, 8);   /* heads */
    put_le32(bs + 28, 0);   /* hidden sectors */
    put_le32(bs + 32, (uint32_t)total_sectors);
    put_le32(bs + 36, fatsz32);
    put_le16(bs + 40, 0);   /* ext flags: mirror both FATs */
    put_le16(bs + 42, 0);   /* filesystem version 0.0 */
    put_le32(bs + 44, 2);   /* root cluster (FAT32) */
    put_le16(bs + 48, 0);   /* FSInfo sector (none) */
    put_le16(bs + 50, 0);   /* backup boot sector (none) */
    /* Extended boot signature and volume id belong at offsets 66/67:
       firmware FAT drivers reject the volume when 0x29 is missing
       there (it was previously written at 42, the FS version field). */
    bs[66] = 0x29;
    put_le32(bs + 67, 0);   /* volume id */
    /* volume label (11 bytes) and fs type, at the offsets mtools
     * uses (label at 71, fstype at 82). */
    size_t n = strlen(label ? label : "");
    if (n > 11) n = 11;
    if (n > 0)
        memcpy(bs + 71, label, n);
    memcpy(bs + 82, "FAT32   ", 8);
    bs[510] = 0x55;
    bs[511] = 0xAA;
}

/* Write a whole buffer to fd, retrying on short writes. */
static int write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        long n = write(fd, buf + done, len - done);
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *img = NULL;
    const char *label = NULL;
    if (parse_args(argc, argv, &img, &label) != 0)
        return 1;
    if (label == NULL)
        label = "";

    /* stat the image: must be a regular file, size a positive
     * multiple of 512. */
    struct stat st;
    if (stat(img, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("mkfs_vfat: cannot stat %s\n", img);
        return 1;
    }
    if (st.st_size == 0 || (st.st_size % SECTOR_SIZE) != 0) {
        printf("mkfs_vfat: image size must be a positive multiple of 512\n");
        return 1;
    }
    uint64_t total_sectors = (uint64_t)st.st_size / SECTOR_SIZE;

    uint32_t fatsz32 = 0;
    if (compute_geometry(total_sectors, &fatsz32) != 0) {
        printf("mkfs_vfat: volume too small for FAT32\n");
        return 1;
    }

    uint8_t bs[SECTOR_SIZE];
    build_boot_sector(bs, total_sectors, fatsz32, label);

    /* FAT: FAT[0] = 0xFFFFFFF8, FAT[1] = 0xFFFFFFFF, rest free (0). */
    uint8_t *fat = (uint8_t *)malloc((size_t)fatsz32 * SECTOR_SIZE);
    if (!fat) {
        printf("mkfs_vfat: out of memory\n");
        return 1;
    }
    memset(fat, 0, (size_t)fatsz32 * SECTOR_SIZE);
    put_le32(fat + 0, 0xFFFFFFF8u);
    put_le32(fat + 4, 0xFFFFFFFFu);
    /* The root directory occupies cluster 2 (root_clus). */
    put_le32(fat + 8, 0x0FFFFFF8u);

    int fd = open(img, O_WRONLY | O_CREAT);
    if (fd < 0) {
        printf("mkfs_vfat: cannot open %s\n", img);
        free(fat);
        return 1;
    }
    int wok = 1;
    if (write_all(fd, bs, SECTOR_SIZE) != 0) wok = 0;
    if (wok && write_all(fd, fat, (size_t)fatsz32 * SECTOR_SIZE) != 0) wok = 0;
    if (wok && write_all(fd, fat, (size_t)fatsz32 * SECTOR_SIZE) != 0) wok = 0;
    close(fd);
    free(fat);
    if (!wok) {
        printf("mkfs_vfat: write failed\n");
        return 1;
    }
    printf("mkfs_vfat: FAT32 volume, %llu sectors, FAT size %u\n",
           (unsigned long long)total_sectors, fatsz32);
    return 0;
}
