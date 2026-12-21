/* gpt.c - GPT partition table handling for deployment targets.
 * Ported from tools/deploy/gpt.c for the in-OS axdeploy.
 * File I/O goes through the userspace syscall layer.
 */
#include "gpt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscall.h"

/* ------------------------------------------------------------------ */
/* CRC32                                                            */
/* ------------------------------------------------------------------ */

static uint32_t s_crc_table[256];

static void s_crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
        s_crc_table[i] = c;
    }
}

static uint32_t s_crc32(const uint8_t *data, size_t len)
{
    uint32_t c = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++)
        c = s_crc_table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFF;
}

/* ------------------------------------------------------------------ */
/* little-endian helpers                                            */
/* ------------------------------------------------------------------ */

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xFF);
}

static uint64_t get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Case-insensitive compare (replaces strcasecmp; the OS has no
 * <strings.h>). */
static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* ------------------------------------------------------------------ */
/* GUIDs                                                            */
/* ------------------------------------------------------------------ */

/* bytes_le form of the EFI System partition type GUID:
 * C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
static const uint8_t gpt_esp_guid[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
};

/* bytes_le form of the axiomeOS system partition type GUID:
 * 7C3A9F1B-2D4E-4F5A-9B6C-8D7E6F5A4B3C */
static const uint8_t gpt_axfs2_guid[16] = {
    0x1B, 0x9F, 0x3A, 0x7C, 0x4E, 0x2D, 0x5A, 0x4F,
    0x9B, 0x6C, 0x8D, 0x7E, 0x6F, 0x5A, 0x4B, 0x3C
};

static uint64_t s_rng_state = 0x123456789abcdefULL;

static uint64_t s_rng(void)
{
    s_rng_state ^= s_rng_state << 13;
    s_rng_state ^= s_rng_state >> 7;
    s_rng_state ^= s_rng_state << 17;
    return s_rng_state;
}

static void guid_new(uint8_t out[16])
{
    for (int i = 0; i < 16; i++) out[i] = (uint8_t)(s_rng() >> (8 * (i % 8)));
}

static void guid_bytes_to_str(const uint8_t b[16], char *out)
{
    /* bytes_le -> canonical: the 128-bit value is assembled from the
     * five uuid fields (g1:32, g2:16, g3:16, g4:16, g5:48). */
    uint64_t g1 = ((uint64_t)b[3] << 24) | ((uint64_t)b[2] << 16) |
                  ((uint64_t)b[1] << 8) | (uint64_t)b[0];
    uint64_t g2 = ((uint64_t)b[5] << 8) | (uint64_t)b[4];
    uint64_t g3 = ((uint64_t)b[7] << 8) | (uint64_t)b[6];
    uint64_t g4 = ((uint64_t)b[8] << 8) | (uint64_t)b[9];
    uint64_t g5 = ((uint64_t)b[10] << 40) | ((uint64_t)b[11] << 32) |
                   ((uint64_t)b[12] << 24) | ((uint64_t)b[13] << 16) |
                   ((uint64_t)b[14] << 8) | (uint64_t)b[15];
    snprintf(out, 37, "%08llx-%04llx-%04llx-%04llx-%012llx",
             (unsigned long long)g1, (unsigned long long)g2,
             (unsigned long long)g3, (unsigned long long)g4,
             (unsigned long long)g5);
}

/* ------------------------------------------------------------------ */
/* sector I/O via the syscall layer                                 */
/* ------------------------------------------------------------------ */

/* Read len bytes starting at sector lba of the file at path. */
static int gpt_read_at(const char *path, uint64_t lba, void *buf, size_t len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    if (lseek(fd, (long)(lba * GPT_SECTOR), SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    size_t got = 0;
    while (got < len) {
        long n = read(fd, (char *)buf + got, len - got);
        if (n <= 0) { close(fd); return -1; }
        got += (size_t)n;
    }
    close(fd);
    return 0;
}

/* ------------------------------------------------------------------ */
/* gpt_read                                                         */
/* ------------------------------------------------------------------ */

static void copy_utf16_name(const uint8_t *src, char *dst, size_t dstsz)
{
    size_t k = 0;
    for (int j = 56; j < 128 && k + 1 < dstsz; j += 2) {
        uint16_t u = (uint16_t)(src[j] | ((uint16_t)src[j + 1] << 8));
        if (u == 0) break;
        dst[k++] = (char)u;
    }
    dst[k] = '\0';
}

int gpt_read(const char *path, gpt_table_t *out)
{
    memset(out, 0, sizeof(*out));
    uint8_t sector[GPT_SECTOR];
    if (gpt_read_at(path, 1, sector, GPT_SECTOR) != 0)
        return -1;
    if (memcmp(sector, "EFI PART", 8) != 0) return -1;
    uint64_t entries_lba = get_le64(sector + 72);
    uint32_t num_entries = get_le32(sector + 80);
    uint32_t entry_size = get_le32(sector + 84);
    if (num_entries == 0 || entry_size < 128) return -1;
    uint8_t *entries = (uint8_t *)malloc((size_t)num_entries * entry_size);
    if (!entries) return -1;
    if (gpt_read_at(path, entries_lba,
                    entries, (size_t)num_entries * entry_size) != 0) {
        free(entries);
        return -1;
    }
    out->partitions = (gpt_partition_t *)calloc((size_t)num_entries,
                                                 sizeof(gpt_partition_t));
    if (!out->partitions) { free(entries); return -1; }
    for (uint32_t i = 0; i < num_entries; i++) {
        const uint8_t *e = entries + (size_t)i * entry_size;
        int all_zero = 1;
        for (int j = 0; j < 16; j++) if (e[j]) { all_zero = 0; break; }
        if (all_zero) continue;
        char type_str[37];
        guid_bytes_to_str(e, type_str);
        gpt_partition_t *p = &out->partitions[out->npartitions];
        snprintf(p->type, sizeof(p->type), "%s", type_str);
        p->first_lba = get_le64(e + 32);
        p->last_lba = get_le64(e + 40);
        copy_utf16_name(e, p->name, sizeof(p->name));
        out->npartitions++;
    }
    free(entries);
    return 0;
}

void gpt_free(gpt_table_t *t)
{
    if (!t) return;
    free(t->partitions);
    memset(t, 0, sizeof(*t));
}

/* ------------------------------------------------------------------ */
/* gpt_plan                                                         */
/* ------------------------------------------------------------------ */

int gpt_plan(uint64_t total_sectors, gpt_table_t *out)
{
    memset(out, 0, sizeof(*out));
    if (total_sectors < GPT_SYSTEM_FIRST_LBA + GPT_SYSTEM_MIN_SECTORS +
        GPT_ENTRIES_SECTORS + 1)
        return -1;
    uint64_t entries_backup_lba = total_sectors - 1 - GPT_ENTRIES_SECTORS;
    if (entries_backup_lba < GPT_SYSTEM_FIRST_LBA + GPT_SYSTEM_MIN_SECTORS)
        return -1;
    uint64_t last_usable = entries_backup_lba - 1;
    uint64_t esp_last = GPT_ESP_FIRST_LBA + GPT_ESP_SECTORS - 1;
    if (esp_last > last_usable) esp_last = last_usable;
    if (esp_last < GPT_ESP_FIRST_LBA) return -1;
    uint64_t sys_last = last_usable;
    if (sys_last - GPT_SYSTEM_FIRST_LBA + 1 < GPT_SYSTEM_MIN_SECTORS) return -1;

    out->npartitions = 2;
    out->partitions = (gpt_partition_t *)calloc((size_t)out->npartitions,
                                                 sizeof(gpt_partition_t));
    if (!out->partitions) return -1;
    gpt_partition_t *esp = &out->partitions[0];
    char tstr[37];
    guid_bytes_to_str(gpt_esp_guid, tstr);
    snprintf(esp->type, sizeof(esp->type), "%s", tstr);
    snprintf(esp->name, sizeof(esp->name), "EFI System Partition");
    esp->first_lba = GPT_ESP_FIRST_LBA;
    esp->last_lba = esp_last;
    gpt_partition_t *sys = &out->partitions[1];
    guid_bytes_to_str(gpt_axfs2_guid, tstr);
    snprintf(sys->type, sizeof(sys->type), "%s", tstr);
    snprintf(sys->name, sizeof(sys->name), "axiomeOS system");
    sys->first_lba = GPT_SYSTEM_FIRST_LBA;
    sys->last_lba = sys_last;
    return 0;
}

/* ------------------------------------------------------------------ */
/* gpt_write                                                        */
/* ------------------------------------------------------------------ */

static int gpt_write_at(int fd, uint64_t off, const uint8_t *buf, size_t len)
{
    if (lseek(fd, (long)off, SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = write(fd, (const char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

static void gpt_fill_header(uint8_t header[GPT_SECTOR],
                            uint64_t total_sectors, const uint8_t dguid[16],
                            uint64_t my_lba, uint64_t alternate_lba,
                            uint64_t entries_lba, uint32_t entries_crc)
{
    memset(header, 0, GPT_SECTOR);
    memcpy(header, "EFI PART", 8);
    put_le32(header + 8, 0x00010000);
    put_le32(header + 12, 92);
    put_le64(header + 24, my_lba);
    put_le64(header + 32, alternate_lba);
    put_le64(header + 40, 34);
    put_le64(header + 48, total_sectors - 1 - GPT_ENTRIES_SECTORS - 1);
    memcpy(header + 56, dguid, 16);
    put_le64(header + 72, entries_lba);
    put_le32(header + 80, GPT_ENTRIES);
    put_le32(header + 84, GPT_ENTRY_SIZE);
    put_le32(header + 88, entries_crc);
    put_le32(header + 16, s_crc32(header, 92));
}

int gpt_write(const char *path, const gpt_table_t *table,
               uint64_t total_sectors)
{
    s_crc_init();
    if (total_sectors < 34 + GPT_ENTRIES_SECTORS + 1)
        return -1;
    uint8_t *entries = (uint8_t *)calloc(GPT_ENTRIES * GPT_ENTRY_SIZE, 1);
    if (!entries) return -1;
    for (int i = 0; i < table->npartitions; i++) {
        uint8_t *e = entries + (size_t)i * GPT_ENTRY_SIZE;
        const uint8_t *type = NULL;
        if (ci_equal(table->partitions[i].type,
                      "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"))
            type = gpt_esp_guid;
        else if (ci_equal(table->partitions[i].type,
                          "7C3A9F1B-2D4E-4F5A-9B6C-8D7E6F5A4B3C"))
            type = gpt_axfs2_guid;
        else { free(entries); return -1; }
        memcpy(e, type, 16);
        uint8_t uniq[16];
        guid_new(uniq);
        memcpy(e + 16, uniq, 16);
        put_le64(e + 32, table->partitions[i].first_lba);
        put_le64(e + 40, table->partitions[i].last_lba);
        put_le64(e + 48, 0);
        size_t n = strlen(table->partitions[i].name);
        for (size_t j = 0; j < n && j < 36; j++) {
            e[56 + j * 2] = (uint8_t)(unsigned char)(table->partitions[i].name[j] & 0xFF);
            e[57 + j * 2] = (uint8_t)((unsigned char)table->partitions[i].name[j] >> 8);
        }
    }
    uint32_t entries_crc = s_crc32(entries, (size_t)GPT_ENTRIES * GPT_ENTRY_SIZE);
    uint64_t entries_lba = 2;
    uint64_t backup_entries_lba = total_sectors - 1 - GPT_ENTRIES_SECTORS;

    uint8_t mbr[GPT_SECTOR];
    memset(mbr, 0, sizeof(mbr));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    mbr[450] = 0xEE; mbr[451] = 0xFF;
    mbr[452] = 0xFF; mbr[453] = 0xFF;
    put_le32(mbr + 454, 1);
    put_le32(mbr + 458,
             (uint32_t)(total_sectors > 0xFFFFFFFF ? 0xFFFFFFFF
                                                  : total_sectors - 1));

    uint8_t dguid[16];
    guid_new(dguid);
    uint8_t header[GPT_SECTOR];
    uint8_t back[GPT_SECTOR];
    gpt_fill_header(header, total_sectors, dguid, 1, total_sectors - 1,
                    entries_lba, entries_crc);
    gpt_fill_header(back, total_sectors, dguid, total_sectors - 1, 1,
                    backup_entries_lba, entries_crc);

    /* Write only the GPT structures at their final offsets. The
       rest of the target keeps its previous contents (the mkfs
       steps that follow overwrite the partitions). Building and
       writing a whole-disk zero blob instead would need a
       total_sectors * GPT_SECTOR allocation, which cannot be
       satisfied in-OS. O_TRUNC is deliberately not used: for
       block device targets (devfs vnodes) vfs_truncate fails,
       which would make open(O_TRUNC) fail; callers size the
       target (image file or device capacity) already. */
    int fd = open(path, O_WRONLY | O_CREAT);
    if (fd < 0) { free(entries); return -1; }
    int ok = gpt_write_at(fd, 0, mbr, GPT_SECTOR) == 0 &&
             gpt_write_at(fd, GPT_SECTOR, header, GPT_SECTOR) == 0 &&
             gpt_write_at(fd, entries_lba * GPT_SECTOR, entries,
                          (size_t)GPT_ENTRIES * GPT_ENTRY_SIZE) == 0 &&
             gpt_write_at(fd, backup_entries_lba * GPT_SECTOR, entries,
                          (size_t)GPT_ENTRIES * GPT_ENTRY_SIZE) == 0 &&
             gpt_write_at(fd, (total_sectors - 1) * GPT_SECTOR, back,
                          GPT_SECTOR) == 0;
    close(fd);
    free(entries);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* resolve_target                                                   */
/* ------------------------------------------------------------------ */

static char *xstrdup_local(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

int gpt_resolve_target(const char *target, char **path_out,
                       uint64_t *sectors_out)
{
    if (!target || !*target) return -1;
    struct stat st;
    if (stat(target, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return -1;
        if (S_ISREG(st.st_mode) &&
            st.st_size >= (unsigned long long)GPT_SECTOR &&
            st.st_size % GPT_SECTOR == 0) {
            *sectors_out = (uint64_t)(st.st_size / GPT_SECTOR);
            *path_out = xstrdup_local(target);
            return 0;
        }
        /* Block device: stat may not report its size (it does not
         * for all vnodes); fall back to lseek on an open fd. */
        int fd = open(target, O_RDONLY);
        if (fd >= 0) {
            long end = lseek(fd, 0, SEEK_END);
            close(fd);
            if (end > 0) {
                *sectors_out = (uint64_t)end / GPT_SECTOR;
                *path_out = xstrdup_local(target);
                return 0;
            }
        }
        return -1;
    }
    /* create a new disk image with the default capacity */
    uint64_t total = 524400;
    if (truncate(target, (unsigned long long)(total * GPT_SECTOR)) != 0)
        return -1;
    *sectors_out = total;
    *path_out = xstrdup_local(target);
    return 0;
}
