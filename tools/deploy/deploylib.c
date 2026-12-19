/* deploylib.c - shared library for the axiomeOS deployment utilities.
 *
 * Implements the .aximage image format (docs/deployment.md section 2):
 * SHA-256 checksums, a minimal JSON reader for manifest.json,
 * a minimal tar reader/writer, safe archive member name checks,
 * version comparison, and image build / verify / extract.
 */
#include "deploylib.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "json.h"
#include "tar.h"

/* ------------------------------------------------------------------ */
/* small helpers                                                     */
/* ------------------------------------------------------------------ */

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

static char *join_path(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *r = (char *)malloc(n);
    if (!r) return NULL;
    snprintf(r, n, "%s/%s", a, b);
    return r;
}

static int read_whole_file(const char *path, uint8_t **data, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc(sz > 0 ? (size_t)sz : 1);
    if (!buf) { fclose(f); return -1; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    *data = buf;
    *len = (size_t)sz;
    return 0;
}

/* ------------------------------------------------------------------ */
/* SHA-256                                                          */
/* ------------------------------------------------------------------ */

static const uint32_t s_sha_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t s_rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32 - n));
}

static void s_sha256_block(uint32_t h[8], const uint8_t block[64])
{
    uint32_t w[64];
    for (int t = 0; t < 16; t++)
        w[t] = ((uint32_t)block[t * 4] << 24) |
               ((uint32_t)block[t * 4 + 1] << 16) |
               ((uint32_t)block[t * 4 + 2] << 8) |
               ((uint32_t)block[t * 4 + 3]);
    for (int t = 16; t < 64; t++) {
        uint32_t s0 = s_rotr(w[t - 15], 7) ^ s_rotr(w[t - 15], 18) ^ (w[t - 15] >> 3);
        uint32_t s1 = s_rotr(w[t - 2], 17) ^ s_rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int t = 0; t < 64; t++) {
        uint32_t S1 = s_rotr(e, 6) ^ s_rotr(e, 11) ^ s_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + s_sha_k[t] + w[t];
        uint32_t S0 = s_rotr(a, 2) ^ s_rotr(a, 13) ^ s_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

int dl_sha256_hex(const uint8_t *data, size_t len, char out[65])
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t padded = ((len + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(padded ? padded : 1, 1);
    if (!buf) return -1;
    if (len) memcpy(buf, data, len);
    buf[len] = 0x80;
    uint64_t bitlen = (uint64_t)len * 8;
    for (int j = 0; j < 8; j++)
        buf[padded - 1 - j] = (uint8_t)(bitlen >> (8 * j));
    for (size_t off = 0; off < padded; off += 64) {
        uint8_t block[64];
        for (int i = 0; i < 64; i++) block[i] = buf[off + i];
        s_sha256_block(h, block);
    }
    free(buf);
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) {
            uint8_t byte = (uint8_t)(h[i] >> (24 - 8 * j));
            out[i * 8 + j * 2] = hx[byte >> 4];
            out[i * 8 + j * 2 + 1] = hx[byte & 0xF];
        }
    out[64] = '\0';
    return 0;
}

/* ------------------------------------------------------------------ */
/* version comparison                                                */
/* ------------------------------------------------------------------ */

static void version_part_parse(const char *s, size_t len, long *out)
{
    char buf[32];
    if (len == 0 || len >= sizeof(buf)) { *out = 0; return; }
    memcpy(buf, s, len);
    buf[len] = '\0';
    char *end = NULL;
    long val = strtol(buf, &end, 10);
    if (end != buf && *end == '\0') {
        *out = val;
        return;
    }
    long digits = 0;
    int any = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] >= '0' && buf[i] <= '9') {
            digits = digits * 10 + (buf[i] - '0');
            any = 1;
        }
    }
    *out = any ? digits : 0;
}

static int version_key(const char *v, long parts[], int *nparts)
{
    int n = 0;
    const char *p = v;
    for (;;) {
        const char *q = strchr(p, '.');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        long val = 0;
        version_part_parse(p, len, &val);
        if (n >= 16) break;
        parts[n++] = val;
        if (!q) break;
        p = q + 1;
    }
    *nparts = n;
    return n > 0;
}

int dl_version_at_least(const char *a, const char *b)
{
    long pa[16], pb[16];
    int na, nb;
    if (!version_key(a, pa, &na) || !version_key(b, pb, &nb)) return 0;
    int n = na < nb ? na : nb;
    for (int i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return pa[i] > pb[i];
    }
    return na >= nb;
}

/* ------------------------------------------------------------------ */
/* safe archive member names                                         */
/* ------------------------------------------------------------------ */

int dl_safe_member_name(const char *name)
{
    if (!name || !name[0]) return 0;
    if (name[0] == '/') return 0;
    if (strchr(name, '\\')) return 0;
    const char *p = name;
    for (;;) {
        const char *q = strchr(p, '/');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        if (len == 0) return 0;
        if (len == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (!q) break;
        p = q + 1;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* manifest parsing                                                  */
/* ------------------------------------------------------------------ */

static int manifest_string_field(const json_value_t *v, char *dst, size_t dstsz)
{
    if (!v || v->type != JSON_STRING) return -1;
    if (strlen(v->string) >= dstsz) return -1;
    strcpy(dst, v->string);
    return 0;
}

static json_value_t *obj_get(json_value_t *obj, const char *key)
{
    if (!obj || obj->type != JSON_OBJECT) return NULL;
    for (int i = 0; i < obj->n; i++)
        if (strcmp(obj->keys[i], key) == 0) return obj->items[i];
    return NULL;
}

static int manifest_parse_components(json_value_t *v, dep_manifest_t *m)
{
    if (!v || v->type != JSON_ARRAY) return -1;
    m->ncomponents = v->n;
    if (m->ncomponents > 0) {
        m->components = (char (*)[64])calloc((size_t)m->ncomponents,
                                               sizeof(m->components[0]));
        if (!m->components) return -1;
        for (int i = 0; i < m->ncomponents; i++) {
            json_value_t *c = v->items[i];
            if (c->type != JSON_STRING || strlen(c->string) >= 64) return -1;
            strcpy(m->components[i], c->string);
        }
    }
    return 0;
}

int dl_manifest_parse(const char *json, dep_manifest_t *m)
{
    json_value_t *root = NULL;
    if (json_parse(json, &root) != 0) return -1;
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        return -1;
    }
    memset(m, 0, sizeof(*m));
    int ok = 1;
    json_value_t *v;

    v = obj_get(root, "format_version");
    if (!v || v->type != JSON_NUMBER) ok = 0;
    else m->format_version = (int)v->number;

    v = obj_get(root, "distribution");
    if (manifest_string_field(v, m->distribution, sizeof(m->distribution))) ok = 0;
    v = obj_get(root, "release");
    if (manifest_string_field(v, m->release, sizeof(m->release))) ok = 0;
    v = obj_get(root, "architecture");
    if (manifest_string_field(v, m->architecture, sizeof(m->architecture))) ok = 0;
    v = obj_get(root, "boot_mode");
    if (manifest_string_field(v, m->boot_mode, sizeof(m->boot_mode))) ok = 0;
    v = obj_get(root, "filesystem");
    if (manifest_string_field(v, m->filesystem, sizeof(m->filesystem))) ok = 0;
    v = obj_get(root, "minimum_deploy_version");
    if (manifest_string_field(v, m->minimum_deploy_version,
                              sizeof(m->minimum_deploy_version))) ok = 0;

    v = obj_get(root, "components");
    if (manifest_parse_components(v, m)) ok = 0;

    v = obj_get(root, "checksums");
    if (v) {
        if (v->type != JSON_OBJECT) ok = 0;
        else {
            m->nchecksums = v->n;
            if (m->nchecksums > 0) {
                m->checksum_paths = (char (*)[256])calloc(
                    (size_t)m->nchecksums, sizeof(m->checksum_paths[0]));
                m->checksum_digests = (char (*)[65])calloc(
                    (size_t)m->nchecksums, sizeof(m->checksum_digests[0]));
                if (!m->checksum_paths || !m->checksum_digests) ok = 0;
                else for (int i = 0; i < m->nchecksums; i++) {
                    char *k = v->keys[i];
                    json_value_t *d = v->items[i];
                    if (!k || !d || d->type != JSON_STRING ||
                        strlen(k) >= 256 ||
                        strlen(d->string) >= 65) ok = 0;
                    else {
                        strcpy(m->checksum_paths[i], k);
                        strcpy(m->checksum_digests[i], d->string);
                    }
                }
            }
        }
    }

    json_free(root);
    if (!ok) {
        dl_manifest_free(m);
        return -1;
    }
    return 0;
}

void dl_manifest_free(dep_manifest_t *m)
{
    if (!m) return;
    free(m->components);
    free(m->checksum_paths);
    free(m->checksum_digests);
    memset(m, 0, sizeof(*m));
}

int dl_manifest_validate(const dep_manifest_t *m)
{
    if (!m) return -1;
    if (m->format_version != DEP_IMAGE_FORMAT_VERSION) return -1;
    if (strcmp(m->distribution, DEP_DISTRIBUTION) != 0) return -1;
    if (strcmp(m->architecture, DEP_ARCHITECTURE) != 0) return -1;
    if (strcmp(m->boot_mode, DEP_BOOT_MODE_UEFI) != 0) return -1;
    if (strcmp(m->filesystem, DEP_FILESYSTEM_AXFS2) != 0) return -1;
    if (m->release[0] == '\0' || m->minimum_deploy_version[0] == '\0')
        return -1;
    if (!dl_version_at_least(m->release, m->minimum_deploy_version)) return -1;
    if (m->ncomponents <= 0) return -1;
    for (int i = 0; i < m->ncomponents; i++)
        if (m->components[i][0] == '\0') return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* manifest serialization (json.dumps indent=2, sort_keys=True)      */
/* ------------------------------------------------------------------ */

typedef struct {
    char *s;
    size_t len;
    size_t cap;
    int bad;
} sbuf;

static void sbuf_reserve(sbuf *b, size_t extra)
{
    if (b->bad) return;
    if (b->len + extra + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 256;
        while (ncap < b->len + extra + 1) ncap *= 2;
        char *ns = (char *)realloc(b->s, ncap);
        if (!ns) { b->bad = 1; return; }
        b->s = ns;
        b->cap = ncap;
    }
}

static void sbuf_fmt(sbuf *b, const char *fmt, ...)
{
    if (b->bad) return;
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { b->bad = 1; va_end(ap2); return; }
    sbuf_reserve(b, (size_t)n);
    if (b->bad) { va_end(ap2); return; }
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}

static int str_list_cmp(const void *a, const void *b);

long dl_manifest_serialize(const dep_manifest_t *m, char *out, size_t outsz)
{
    if (!m || !out || outsz == 0) return -1;
    sbuf b = {NULL, 0, 0, 0};
    sbuf_fmt(&b, "{\n");
    sbuf_fmt(&b, "  \"architecture\": \"%s\",\n", m->architecture);
    sbuf_fmt(&b, "  \"boot_mode\": \"%s\",\n", m->boot_mode);
    sbuf_fmt(&b, "  \"checksums\": {");
    if (m->nchecksums > 0) sbuf_fmt(&b, "\n");
    if (m->nchecksums > 0) {
        /* json.dumps(sort_keys=True) sorts the checksum object by path. */
        char **order = (char **)malloc((size_t)m->nchecksums * sizeof(char *));
        if (!order) { free(b.s); return -1; }
        for (int i = 0; i < m->nchecksums; i++) order[i] = m->checksum_paths[i];
        qsort(order, (size_t)m->nchecksums, sizeof(char *), str_list_cmp);
        for (int i = 0; i < m->nchecksums; i++) {
            int j;
            for (j = 0; j < m->nchecksums; j++)
                if (strcmp(m->checksum_paths[j], order[i]) == 0) break;
            sbuf_fmt(&b, "    \"%s\": \"%s\"%s\n",
                     m->checksum_paths[j], m->checksum_digests[j],
                     i + 1 < m->nchecksums ? "," : "");
        }
        free(order);
    }
    if (m->nchecksums > 0) sbuf_fmt(&b, "  },\n");
    else sbuf_fmt(&b, "},\n");
    sbuf_fmt(&b, "  \"components\": [");
    if (m->ncomponents > 0) sbuf_fmt(&b, "\n");
    for (int i = 0; i < m->ncomponents; i++) {
        sbuf_fmt(&b, "    \"%s\"%s\n",
                 m->components[i], i + 1 < m->ncomponents ? "," : "");
    }
    if (m->ncomponents > 0) sbuf_fmt(&b, "  ],\n");
    else sbuf_fmt(&b, "],\n");
    sbuf_fmt(&b, "  \"distribution\": \"%s\",\n", m->distribution);
    sbuf_fmt(&b, "  \"filesystem\": \"%s\",\n", m->filesystem);
    sbuf_fmt(&b, "  \"format_version\": %d,\n", m->format_version);
    sbuf_fmt(&b, "  \"minimum_deploy_version\": \"%s\",\n",
             m->minimum_deploy_version);
    sbuf_fmt(&b, "  \"release\": \"%s\"\n", m->release);
    sbuf_fmt(&b, "}\n");
    if (b.bad || !b.s) { free(b.s); return -1; }
    if (b.len + 1 > outsz) { free(b.s); return -1; }
    memcpy(out, b.s, b.len + 1);
    free(b.s);
    return (long)b.len;
}

/* ------------------------------------------------------------------ */
/* tree scanning                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    char **items;
    int n;
} str_list;

static void str_list_free(str_list *l)
{
    for (int i = 0; i < l->n; i++) free(l->items[i]);
    free(l->items);
    memset(l, 0, sizeof(*l));
}

static int str_list_add(str_list *l, const char *s)
{
    char **ni = (char **)realloc(l->items, (size_t)(l->n + 1) * sizeof(char *));
    if (!ni) return -1;
    l->items = ni;
    l->items[l->n] = xstrdup(s);
    if (!l->items[l->n]) return -1;
    l->n++;
    return 0;
}

static int str_list_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

typedef struct {
    str_list dirs;
    str_list files;
} tree_t;

static void tree_free(tree_t *t)
{
    str_list_free(&t->dirs);
    str_list_free(&t->files);
    memset(t, 0, sizeof(*t));
}

static int scan_tree_rec(const char *dirpath, const char *rel, tree_t *t)
{
    DIR *d = opendir(dirpath);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        char *full = join_path(dirpath, de->d_name);
        char *sub = (rel[0] ? join_path(rel, de->d_name)
                             : xstrdup(de->d_name));
        if (!full || !sub) { free(full); free(sub); closedir(d); return -1; }
        struct stat st;
        if (stat(full, &st) != 0) {
            free(full);
            free(sub);
            closedir(d);
            return -1;
        }
        if (S_ISDIR(st.st_mode)) {
            if (str_list_add(&t->dirs, sub) != 0) {
                free(full);
                free(sub);
                closedir(d);
                return -1;
            }
            if (scan_tree_rec(full, sub, t) != 0) {
                free(full);
                free(sub);
                closedir(d);
                return -1;
            }
        } else {
            if (str_list_add(&t->files, sub) != 0) {
                free(full);
                free(sub);
                closedir(d);
                return -1;
            }
        }
        free(full);
        free(sub);
    }
    closedir(d);
    return 0;
}

static int scan_tree(const char *root, tree_t *t)
{
    memset(t, 0, sizeof(*t));
    if (scan_tree_rec(root, "", t) != 0) return -1;
    qsort(t->dirs.items, (size_t)t->dirs.n, sizeof(char *), str_list_cmp);
    qsort(t->files.items, (size_t)t->files.n, sizeof(char *), str_list_cmp);
    return 0;
}

static int tree_has(const str_list *l, const char *rel)
{
    for (int i = 0; i < l->n; i++)
        if (strcmp(l->items[i], rel) == 0) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* image build / verify / extract                                   */
/* ------------------------------------------------------------------ */

static tar_entry_t *tar_find(const tar_t *t, const char *name)
{
    if (!t) return NULL;
    for (int i = 0; i < t->n; i++)
        if (strcmp(t->entries[i].name, name) == 0)
            return &t->entries[i];
    return NULL;
}

static int check_image_layout(const tree_t *t)
{
    const char *tops[] = {"boot", "system", "metadata"};
    for (int i = 0; i < 3; i++)
        if (!tree_has(&t->dirs, tops[i])) return -1;
    if (!tree_has(&t->files, DEP_MANIFEST_NAME)) return -1;
    if (!tree_has(&t->files, DEP_VERSION_NAME)) return -1;
    return 0;
}

static int check_version_file(const char *root, const char *release)
{
    char *path = join_path(root, DEP_VERSION_NAME);
    if (!path) return -1;
    uint8_t *data = NULL;
    size_t len = 0;
    int rc = -1;
    if (read_whole_file(path, &data, &len) != 0) goto done;
    if (len >= 256) goto done;
    char vtext[256];
    memcpy(vtext, data, len);
    vtext[len] = '\0';
    size_t n = strlen(vtext);
    while (n > 0 && (vtext[n - 1] == '\n' || vtext[n - 1] == '\r' ||
                     vtext[n - 1] == ' ' || vtext[n - 1] == '\t'))
        vtext[--n] = '\0';
    if (strcmp(vtext, release) != 0) goto done;
    rc = 0;
done:
    free(data);
    free(path);
    return rc;
}

int dl_build_image(const char *root, const char *out_path)
{
    struct stat st;
    char *manifest_json = NULL;
    char *checksums_text = NULL;
    if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    tree_t t;
    if (scan_tree(root, &t) != 0) { tree_free(&t); return -1; }
    if (check_image_layout(&t) != 0) { tree_free(&t); return -1; }

    /* manifest.json */
    char *mpath = join_path(root, DEP_MANIFEST_NAME);
    if (!mpath) { tree_free(&t); return -1; }
    uint8_t *mdata = NULL;
    size_t mlen = 0;
    if (read_whole_file(mpath, &mdata, &mlen) != 0) {
        free(mpath);
        tree_free(&t);
        return -1;
    }
    char *manifest_text = (char *)malloc(mlen + 1);
    if (!manifest_text) {
        free(mdata);
        free(mpath);
        tree_free(&t);
        return -1;
    }
    memcpy(manifest_text, mdata, mlen);
    manifest_text[mlen] = '\0';
    free(mdata);
    dep_manifest_t m;
    if (dl_manifest_parse(manifest_text, &m) != 0 ||
        dl_manifest_validate(&m) != 0) {
        free(manifest_text);
        dl_manifest_free(&m);
        free(mpath);
        tree_free(&t);
        return -1;
    }
    free(manifest_text);
    if (check_version_file(root, m.release) != 0) {
        dl_manifest_free(&m);
        free(mpath);
        tree_free(&t);
        return -1;
    }

    /* checksums: every file except manifest.json and metadata/checksums */
    m.nchecksums = 0;
    for (int i = 0; i < t.files.n; i++) {
        const char *rel = t.files.items[i];
        if (strcmp(rel, DEP_MANIFEST_NAME) == 0) continue;
        if (strcmp(rel, DEP_CHECKSUMS_NAME) == 0) continue;
        char *fpath = join_path(root, rel);
        if (!fpath) goto fail;
        uint8_t *fdata = NULL;
        size_t flen = 0;
        if (read_whole_file(fpath, &fdata, &flen) != 0) {
            free(fpath);
            goto fail;
        }
        char digest[65];
        if (dl_sha256_hex(fdata, flen, digest) != 0) {
            free(fdata);
            free(fpath);
            goto fail;
        }
        free(fdata);
        char (*paths)[256] = (char (*)[256])realloc(
            m.checksum_paths, (size_t)(m.nchecksums + 1) * sizeof(m.checksum_paths[0]));
        char (*digests)[65] = (char (*)[65])realloc(
            m.checksum_digests, (size_t)(m.nchecksums + 1) * sizeof(m.checksum_digests[0]));
        if (!paths || !digests) { free(fpath); goto fail; }
        m.checksum_paths = paths;
        m.checksum_digests = digests;
        strcpy(m.checksum_paths[m.nchecksums], rel);
        strcpy(m.checksum_digests[m.nchecksums], digest);
        m.nchecksums++;
        free(fpath);
    }

    /* serialize manifest (the buffer is a generous upper bound) */
    {
        char *buf = (char *)malloc(65536);
        if (!buf) goto fail;
        long n2 = dl_manifest_serialize(&m, buf, 65536);
        if (n2 < 0) { free(buf); goto fail; }
        manifest_json = buf;
    }

    /* metadata/checksums text: "digest  path\n" per checksum */
    {
        sbuf b = {NULL, 0, 0, 0};
        for (int i = 0; i < m.nchecksums; i++) {
            sbuf_fmt(&b, "%s  %s\n", m.checksum_digests[i], m.checksum_paths[i]);
        }
        if (b.bad || !b.s) { free(b.s); goto fail; }
        char *buf = (char *)malloc(b.len + 1);
        if (!buf) { free(b.s); goto fail; }
        memcpy(buf, b.s, b.len + 1);
        free(b.s);
        checksums_text = buf;
    }

    /* assemble the tar */
    tar_t *tar = (tar_t *)calloc(1, sizeof(tar_t));
    if (!tar) goto fail;
    for (int i = 0; i < t.dirs.n; i++)
        if (tar_add_dir(tar, t.dirs.items[i]) != 0) goto fail2;
    {
        uint8_t *d = (uint8_t *)malloc(strlen(manifest_json));
        if (!d) goto fail2;
        memcpy(d, manifest_json, strlen(manifest_json));
        if (tar_add_file(tar, DEP_MANIFEST_NAME, d, strlen(manifest_json)) != 0) {
            free(d);
            goto fail2;
        }
        free(d);
    }
    {
        uint8_t *d = (uint8_t *)malloc(strlen(checksums_text));
        if (!d) goto fail2;
        memcpy(d, checksums_text, strlen(checksums_text));
        if (tar_add_file(tar, DEP_CHECKSUMS_NAME, d, strlen(checksums_text)) != 0) {
            free(d);
            goto fail2;
        }
        free(d);
    }
    for (int i = 0; i < t.files.n; i++) {
        const char *rel = t.files.items[i];
        if (strcmp(rel, DEP_MANIFEST_NAME) == 0 ||
            strcmp(rel, DEP_CHECKSUMS_NAME) == 0)
            continue;
        char *fpath = join_path(root, rel);
        if (!fpath) goto fail2;
        uint8_t *fdata = NULL;
        size_t flen = 0;
        if (read_whole_file(fpath, &fdata, &flen) != 0) {
            free(fpath);
            goto fail2;
        }
        if (tar_add_file(tar, rel, fdata, flen) != 0) {
            free(fdata);
            free(fpath);
            goto fail2;
        }
        free(fdata);
        free(fpath);
    }
    if (tar_write(out_path, tar) != 0) goto fail2;
    tar_free(tar);
    free(checksums_text);
    free(manifest_json);
    dl_manifest_free(&m);
    tree_free(&t);
    free(mpath);
    return 0;

fail2:
    tar_free(tar);
fail:
    free(checksums_text);
    free(manifest_json);
    dl_manifest_free(&m);
    tree_free(&t);
    free(mpath);
    return -1;
}

/* verify helpers */

static int verify_checksum_file_matches(const tar_t *t,
                                         const dep_manifest_t *m)
{
    tar_entry_t *e = tar_find(t, DEP_CHECKSUMS_NAME);
    if (!e || e->is_dir || e->size == 0) return -1;
    char *text = (char *)malloc(e->size + 1);
    if (!text) return -1;
    memcpy(text, e->data, e->size);
    text[e->size] = '\0';
    char (*paths)[256] = (char (*)[256])calloc((size_t)(m->nchecksums > 0 ? m->nchecksums : 1),
                                                 sizeof(paths[0]));
    char (*digests)[65] = (char (*)[65])calloc((size_t)(m->nchecksums > 0 ? m->nchecksums : 1),
                                                 sizeof(digests[0]));
    if (!paths || !digests) { free(text); free(paths); free(digests); return -1; }
    int n = 0;
    int ok = 1;
    char *p = text;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (!nl) { ok = 0; break; }
        *nl = '\0';
        char *sep = strstr(p, "  ");
        if (!sep || (size_t)(sep - p) != 64) { ok = 0; break; }
        *sep = '\0';
        char *rel = sep + 2;
        if (strlen(rel) >= 256 || n >= m->nchecksums) { ok = 0; break; }
        strcpy(paths[n], rel);
        strcpy(digests[n], p);
        n++;
        p = nl + 1;
    }
    free(text);
    if (!ok || n != m->nchecksums) {
        free(paths);
        free(digests);
        return -1;
    }
    for (int i = 0; i < m->nchecksums; i++) {
        if (strcmp(paths[i], m->checksum_paths[i]) != 0 ||
            strcmp(digests[i], m->checksum_digests[i]) != 0) {
            free(paths);
            free(digests);
            return -1;
        }
    }
    free(paths);
    free(digests);
    return 0;
}

int dl_verify_image(const char *path, dep_manifest_t *manifest)
{
    tar_t *tar = NULL;
    if (tar_read(path, &tar) != 0) return -1;
    for (int i = 0; i < tar->n; i++) {
        if (!dl_safe_member_name(tar->entries[i].name)) {
            tar_free(tar);
            return -1;
        }
    }
    /* required members */
    const char *tops[] = {"boot", "system", "metadata"};
    for (int i = 0; i < 3; i++) {
        if (!tar_find(tar, tops[i])) { tar_free(tar); return -1; }
    }
    tar_entry_t *mf = tar_find(tar, DEP_MANIFEST_NAME);
    tar_entry_t *vf = tar_find(tar, DEP_VERSION_NAME);
    tar_entry_t *cf = tar_find(tar, DEP_CHECKSUMS_NAME);
    if (!mf || mf->is_dir || !vf || vf->is_dir || !cf || cf->is_dir) {
        tar_free(tar);
        return -1;
    }
    /* manifest (needs a NUL-terminated copy of the tar member data) */
    char *manifest_buf = (char *)malloc(mf->size + 1);
    if (!manifest_buf) { tar_free(tar); return -1; }
    memcpy(manifest_buf, mf->data, mf->size);
    manifest_buf[mf->size] = '\0';
    dep_manifest_t m;
    memset(&m, 0, sizeof(m));
    if (dl_manifest_parse(manifest_buf, &m) != 0 ||
        dl_manifest_validate(&m) != 0 || m.nchecksums <= 0) {
        free(manifest_buf);
        dl_manifest_free(&m);
        tar_free(tar);
        return -1;
    }
    free(manifest_buf);
    /* version file must match the release */
    if (vf->size >= 256) {
        dl_manifest_free(&m);
        tar_free(tar);
        return -1;
    }
    {
        char vtext[256];
        memcpy(vtext, vf->data, vf->size);
        vtext[vf->size] = '\0';
        size_t n = strlen(vtext);
        while (n > 0 && (vtext[n - 1] == '\n' || vtext[n - 1] == '\r'))
            vtext[--n] = '\0';
        if (strcmp(vtext, m.release) != 0) {
            dl_manifest_free(&m);
            tar_free(tar);
            return -1;
        }
    }
    /* files in the image must be exactly the checksummed files plus
     * manifest.json and metadata/checksums */
    for (int i = 0; i < tar->n; i++) {
        const tar_entry_t *e = &tar->entries[i];
        if (e->is_dir) continue;
        if (strcmp(e->name, DEP_MANIFEST_NAME) == 0 ||
            strcmp(e->name, DEP_CHECKSUMS_NAME) == 0)
            continue;
        int found = 0;
        for (int j = 0; j < m.nchecksums; j++) {
            if (strcmp(m.checksum_paths[j], e->name) == 0) { found = 1; break; }
        }
        if (!found) {
            dl_manifest_free(&m);
            tar_free(tar);
            return -1;
        }
    }
    for (int i = 0; i < m.nchecksums; i++) {
        tar_entry_t *e = tar_find(tar, m.checksum_paths[i]);
        if (!e || e->is_dir) {
            dl_manifest_free(&m);
            tar_free(tar);
            return -1;
        }
        char digest[65];
        if (dl_sha256_hex(e->data, e->size, digest) != 0 ||
            strcmp(digest, m.checksum_digests[i]) != 0) {
            dl_manifest_free(&m);
            tar_free(tar);
            return -1;
        }
    }
    if (verify_checksum_file_matches(tar, &m) != 0) {
        dl_manifest_free(&m);
        tar_free(tar);
        return -1;
    }
    if (manifest) {
        *manifest = m;   /* ownership transferred */
    } else {
        dl_manifest_free(&m);
    }
    tar_free(tar);
    return 0;
}

/* extract helpers */

static int ensure_parent_dirs(const char *dest, const char *rel)
{
    char *dup = xstrdup(rel);
    if (!dup) return -1;
    for (char *p = dup; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            char *full = join_path(dest, dup);
            if (!full) { free(dup); return -1; }
            mkdir(full, 0755);
            free(full);
            *p = '/';
        }
    }
    free(dup);
    return 0;
}

int dl_extract_image(const char *path, const char *dest)
{
    struct stat st;
    if (stat(dest, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    tar_t *tar = NULL;
    if (tar_read(path, &tar) != 0) return -1;
    for (int i = 0; i < tar->n; i++) {
        if (!dl_safe_member_name(tar->entries[i].name)) {
            tar_free(tar);
            return -1;
        }
    }
    for (int i = 0; i < tar->n; i++) {
        const tar_entry_t *e = &tar->entries[i];
        if (ensure_parent_dirs(dest, e->name) != 0) {
            tar_free(tar);
            return -1;
        }
        char *full = join_path(dest, e->name);
        if (!full) { tar_free(tar); return -1; }
        if (e->is_dir) {
            mkdir(full, 0755);
        } else {
            FILE *f = fopen(full, "wb");
            if (!f) { free(full); tar_free(tar); return -1; }
            if (e->size > 0 && fwrite(e->data, 1, e->size, f) != e->size) {
                fclose(f);
                free(full);
                tar_free(tar);
                return -1;
            }
            fclose(f);
        }
        free(full);
    }
    tar_free(tar);
    return 0;
}
