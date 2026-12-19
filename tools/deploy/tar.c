/* tar.c - minimal tar reader/writer for .aximage archives. */
#include "tar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

static void free_entry(tar_entry_t *e)
{
    if (!e) return;
    free(e->name);
    free(e->data);
    free(e);
}

static tar_entry_t *entry_new_dir(const char *name)
{
    tar_entry_t *e = (tar_entry_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->name = xstrdup(name);
    if (!e->name) { free(e); return NULL; }
    e->data = NULL;
    e->size = 0;
    e->is_dir = 1;
    return e;
}

static tar_entry_t *entry_new_file(const char *name, const uint8_t *data,
                                   size_t size)
{
    tar_entry_t *e = (tar_entry_t *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->name = xstrdup(name);
    if (!e->name) { free(e); return NULL; }
    e->data = (uint8_t *)malloc(size ? size : 1);
    if (!e->data) { free(e->name); free(e); return NULL; }
    if (size) memcpy(e->data, data, size);
    e->size = size;
    e->is_dir = 0;
    return e;
}

void tar_free(tar_t *t)
{
    if (!t) return;
    for (int i = 0; i < t->n; i++) {
        free(t->entries[i].name);
        free(t->entries[i].data);
    }
    free(t->entries);
    free(t);
}

/* ------------------------------------------------------------------ */
/* writing                                                           */
/* ------------------------------------------------------------------ */

static int tar_put_octal(char *buf, size_t bufsz, unsigned long val)
{
    int n = snprintf(buf, bufsz, "%0*lo", (int)(bufsz - 1), val);
    if (n < 0) return -1;
    return n;
}

static void tar_make_header(uint8_t header[512], const char *name,
                             size_t size, int is_dir)
{
    memset(header, 0, 512);
    size_t n = strlen(name);
    if (n > 99) n = 99;
    memcpy(header, name, n);
    tar_put_octal((char *)header + 100, 8, 0644);
    tar_put_octal((char *)header + 108, 8, 0);
    tar_put_octal((char *)header + 116, 8, 0);
    tar_put_octal((char *)header + 124, 12, is_dir ? 0 : (unsigned long)size);
    tar_put_octal((char *)header + 136, 12, 0);
    memset(header + 148, ' ', 8);
    header[156] = is_dir ? '5' : '0';
    memcpy(header + 257, "ustar", 6);
    header[263] = '\0';
    header[264] = '0';
    header[265] = '0';
}

static void tar_header_checksum(uint8_t header[512])
{
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += header[i];
    char buf[8];
    int n = snprintf(buf, sizeof(buf), "%06o", sum);
    if (n < 0) n = 0;
    memcpy(header + 148, buf, (size_t)n);
    header[148 + n] = '\0';
    header[155] = ' ';
}

int tar_add_dir(tar_t *t, const char *name)
{
    if (!t || !name || !*name) return -1;
    tar_entry_t *e = entry_new_dir(name);
    if (!e) return -1;
    tar_entry_t *ne = (tar_entry_t *)realloc(t->entries,
        (size_t)(t->n + 1) * sizeof(tar_entry_t));
    if (!ne) { free_entry(e); return -1; }
    t->entries = ne;
    t->entries[t->n++] = *e;
    free(e);
    return 0;
}

int tar_add_file(tar_t *t, const char *name, const uint8_t *data, size_t size)
{
    if (!t || !name || !*name || !data) return -1;
    tar_entry_t *e = entry_new_file(name, data, size);
    if (!e) return -1;
    tar_entry_t *ne = (tar_entry_t *)realloc(t->entries,
        (size_t)(t->n + 1) * sizeof(tar_entry_t));
    if (!ne) { free_entry(e); return -1; }
    t->entries = ne;
    t->entries[t->n++] = *e;
    free(e);
    return 0;
}

int tar_write(const char *path, const tar_t *t)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    for (int i = 0; i < t->n; i++) {
        const tar_entry_t *e = &t->entries[i];
        uint8_t header[512];
        tar_make_header(header, e->name, e->size, e->is_dir);
        tar_header_checksum(header);
        if (fwrite(header, 1, 512, f) != 512) { fclose(f); return -1; }
        if (!e->is_dir && e->size > 0) {
            if (fwrite(e->data, 1, e->size, f) != e->size) {
                fclose(f);
                return -1;
            }
            size_t rem = (512 - (e->size % 512)) % 512;
            if (rem > 0) {
                uint8_t pad[512];
                memset(pad, 0, sizeof(pad));
                if (fwrite(pad, 1, rem, f) != rem) { fclose(f); return -1; }
            }
        }
    }
    uint8_t zero[512];
    memset(zero, 0, sizeof(zero));
    if (fwrite(zero, 1, 512, f) != 512) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* reading                                                           */
/* ------------------------------------------------------------------ */

static int tar_parse_octal(const uint8_t *buf, size_t n, unsigned long *out)
{
    char tmp[32];
    size_t i = 0;
    size_t d = 0;
    while (i < n && (buf[i] == ' ' || buf[i] == '\0')) i++;
    while (i < n && buf[i] >= '0' && buf[i] <= '7') {
        if (d >= sizeof(tmp) - 1) return -1;
        tmp[d++] = (char)buf[i];
        i++;
    }
    if (d == 0) { *out = 0; return 0; }
    tmp[d] = '\0';
    *out = strtoul(tmp, NULL, 8);
    return 0;
}

static char *tar_header_name(const uint8_t *header)
{
    char name[256];
    size_t n = 0;
    while (n < 100 && header[n] != '\0') n++;
    memcpy(name, header, n);
    name[n] = '\0';
    char prefix[155];
    size_t pn = 0;
    while (pn < 155 && header[345 + pn] != '\0') pn++;
    if (pn > 0) {
        memcpy(prefix, header + 345, pn);
        prefix[pn] = '\0';
        size_t total = strlen(prefix) + 1 + strlen(name);
        char *full = (char *)malloc(total + 1);
        if (!full) return NULL;
        snprintf(full, total + 1, "%s/%s", prefix, name);
        return full;
    }
    return xstrdup(name);
}

int tar_read(const char *path, tar_t **out)
{
    if (!out) return -1;
    *out = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    tar_t *t = (tar_t *)calloc(1, sizeof(tar_t));
    if (!t) { fclose(f); return -1; }
    uint8_t block[512];
    for (;;) {
        if (fread(block, 1, 512, f) != 512) break;
        int all_zero = 1;
        for (int i = 0; i < 512; i++) if (block[i]) { all_zero = 0; break; }
        if (all_zero) break;
        unsigned long size = 0;
        if (tar_parse_octal(block + 124, 12, &size) != 0) {
            fclose(f);
            tar_free(t);
            return -1;
        }
        char *name = tar_header_name(block);
        if (!name) { fclose(f); tar_free(t); return -1; }
        /* strip trailing slashes (directory entries) */
        {
            size_t nl = strlen(name);
            while (nl > 0 && name[nl - 1] == '/') name[--nl] = '\0';
        }
        tar_entry_t *e = NULL;
        if (block[156] == '5') {
            e = entry_new_dir(name);
            free(name);
        } else {
            size_t padded = ((size + 511) / 512) * 512;
            uint8_t *data = (uint8_t *)malloc(size ? size : 1);
            if (!data) { free(name); fclose(f); tar_free(t); return -1; }
            if (size && fread(data, 1, size, f) != size) {
                free(data);
                free(name);
                fclose(f);
                tar_free(t);
                return -1;
            }
            if (padded > size) {
                uint8_t pad[512];
                if (fread(pad, 1, padded - size, f) != padded - size) {
                    free(data);
                    free(name);
                    fclose(f);
                    tar_free(t);
                    return -1;
                }
            }
            e = entry_new_file(name, data, size);
            free(name);
            if (!e) { free(data); fclose(f); tar_free(t); return -1; }
            free(data);
        }
        if (!e) { free(name); fclose(f); tar_free(t); return -1; }
        tar_entry_t *ne = (tar_entry_t *)realloc(t->entries,
            (size_t)(t->n + 1) * sizeof(tar_entry_t));
        if (!ne) { free_entry(e); free(name); fclose(f); tar_free(t); return -1; }
        t->entries = ne;
        t->entries[t->n++] = *e;
        free(e);
    }
    fclose(f);
    *out = t;
    return 0;
}
