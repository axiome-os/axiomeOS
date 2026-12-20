/* tar.c - minimal tar reader/writer for .aximage archives.
 * Ported to the userspace syscall layer (open/read/write/lseek).
 */
#include "tar.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "syscall.h"

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (!r) return NULL;
    memcpy(r, s, n);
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
/* low-level file I/O (syscall layer)                               */
/* ------------------------------------------------------------------ */

static int read_whole_file(const char *path, uint8_t **data, size_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    if (lseek(fd, 0, SEEK_END) < 0) { close(fd); return -1; }
    long sz = lseek(fd, 0, SEEK_CUR);
    if (sz < 0) { close(fd); return -1; }
    if (lseek(fd, 0, SEEK_SET) < 0) { close(fd); return -1; }
    uint8_t *buf = (uint8_t *)malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { close(fd); return -1; }
    size_t got = 0;
    while (got < (size_t)sz) {
        long n = read(fd, buf + got, (size_t)sz - got);
        if (n <= 0) { free(buf); close(fd); return -1; }
        got += (size_t)n;
    }
    close(fd);
    *data = buf;
    *len = (size_t)sz;
    return 0;
}

static int write_whole_file(const char *path, const uint8_t *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT);
    if (fd < 0) return -1;
    size_t done = 0;
    while (done < len) {
        long n = write(fd, data + done, len - done);
        if (n <= 0) { close(fd); return -1; }
        done += (size_t)n;
    }
    close(fd);
    return 0;
}

/* ------------------------------------------------------------------ */
/* writing                                                           */
/* ------------------------------------------------------------------ */

/* Format val as octal in buf (zero padded, NUL terminated). */
static int tar_put_octal(char *buf, size_t bufsz, unsigned long val)
{
    char tmp[32];
    int n = 0;
    if (val == 0) tmp[n++] = '0';
    while (val > 0 && n < (int)sizeof(tmp) - 1) {
        tmp[n++] = (char)('0' + (val & 7));
        val >>= 3;
    }
    size_t digits = (size_t)n;
    if (digits > bufsz - 1) digits = bufsz - 1;
    for (size_t i = 0; i < digits; i++)
        buf[i] = tmp[n - 1 - i];
    buf[digits] = '\0';
    return (int)digits;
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
    int n = tar_put_octal(buf, sizeof(buf), sum);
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
    /* serialize into a memory buffer first */
    size_t cap = 1024;
    for (int i = 0; i < t->n; i++) cap += 512 + ((t->entries[i].size + 511) / 512) * 512;
    cap += 1024;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) return -1;
    size_t off = 0;
    for (int i = 0; i < t->n; i++) {
        const tar_entry_t *e = &t->entries[i];
        uint8_t header[512];
        tar_make_header(header, e->name, e->size, e->is_dir);
        tar_header_checksum(header);
        memcpy(buf + off, header, 512);
        off += 512;
        if (!e->is_dir && e->size > 0) {
            memcpy(buf + off, e->data, e->size);
            off += e->size;
            size_t rem = (512 - (e->size % 512)) % 512;
            if (rem > 0) {
                memset(buf + off, 0, rem);
                off += rem;
            }
        }
    }
    memset(buf + off, 0, 1024);
    off += 1024;
    int rc = write_whole_file(path, buf, off);
    free(buf);
    return rc;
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
    uint8_t *buf = NULL;
    size_t len = 0;
    if (read_whole_file(path, &buf, &len) != 0) return -1;
    tar_t *t = (tar_t *)calloc(1, sizeof(tar_t));
    if (!t) { free(buf); return -1; }
    size_t off = 0;
    for (;;) {
        if (off + 512 > len) break;
        uint8_t *block = buf + off;
        off += 512;
        int all_zero = 1;
        for (int i = 0; i < 512; i++) if (block[i]) { all_zero = 0; break; }
        if (all_zero) break;
        unsigned long size = 0;
        if (tar_parse_octal(block + 124, 12, &size) != 0) {
            tar_free(t);
            free(buf);
            return -1;
        }
        char *name = tar_header_name(block);
        if (!name) { tar_free(t); free(buf); return -1; }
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
            if (!data) { free(name); tar_free(t); free(buf); return -1; }
            if (size > 0) {
                if (off + size > len) { free(data); free(name); tar_free(t); free(buf); return -1; }
                memcpy(data, buf + off, size);
                off += padded;
            }
            e = entry_new_file(name, data, size);
            free(name);
            if (!e) { free(data); tar_free(t); free(buf); return -1; }
            free(data);
        }
        if (!e) { tar_free(t); free(buf); return -1; }
        tar_entry_t *ne = (tar_entry_t *)realloc(t->entries,
            (size_t)(t->n + 1) * sizeof(tar_entry_t));
        if (!ne) { free_entry(e); tar_free(t); free(buf); return -1; }
        t->entries = ne;
        t->entries[t->n++] = *e;
        free(e);
    }
    free(buf);
    *out = t;
    return 0;
}
