/* axdeploy - install axiomeOS system images onto storage targets.
 *
 * Usage:
 *   axdeploy list-disks
 *   axdeploy inspect TARGET
 *   axdeploy verify IMAGE
 *   axdeploy install --image IMAGE --target TARGET [--yes] [--mkfs-axfs2 PATH]
 */
#define _GNU_SOURCE

#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "deploylib.h"
#include "gpt.h"

/* ------------------------------------------------------------------ */
/* error handling                                                    */
/* ------------------------------------------------------------------ */

static char s_error[512];
static int s_error_set;

static int failf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_error, sizeof(s_error), fmt, ap);
    va_end(ap);
    s_error_set = 1;
    return -1;
}

static void usage(void)
{
    printf("usage: axdeploy list-disks\n"
           "       axdeploy inspect TARGET\n"
           "       axdeploy verify IMAGE\n"
           "       axdeploy install --image IMAGE --target TARGET "
           "[--yes] [--mkfs-axfs2 PATH]\n");
}

/* ------------------------------------------------------------------ */
/* allocation helpers                                                */
/* ------------------------------------------------------------------ */

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "axdeploy: error: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fprintf(stderr, "axdeploy: error: out of memory\n");
        exit(1);
    }
    return q;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)xmalloc(n);
    memcpy(r, s, n);
    return r;
}

/* ------------------------------------------------------------------ */
/* string helpers                                                    */
/* ------------------------------------------------------------------ */

/* Concatenate two strings: a + b. */
static char *s_concat(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 1;
    char *r = (char *)xmalloc(n);
    strcpy(r, a);
    strcat(r, b);
    return r;
}

/* Join path components: a + "/" + b. */
static char *join_path(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *r = (char *)xmalloc(n);
    snprintf(r, n, "%s/%s", a, b);
    return r;
}

/* Directory part of a POSIX relative path ("" if none). */
static char *posix_dirname(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash) return xstrdup("");
    if (slash == path) return xstrdup("/");
    size_t n = (size_t)(slash - path);
    char *r = (char *)xmalloc(n + 1);
    memcpy(r, path, n);
    r[n] = '\0';
    return r;
}

static void s_trim(char *s)
{
    size_t n = strlen(s);
    size_t b = 0;
    while (s[b] && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' ||
                     s[b] == '\r')) {
        b++;
    }
    size_t e = n;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' ||
                      s[e - 1] == '\n' || s[e - 1] == '\r')) {
        e--;
    }
    if (b > 0) memmove(s, s + b, e - b);
    s[e - b] = '\0';
}

/* Read a whole file into a malloc'd buffer. */
static int read_file(const char *path, uint8_t **data_out, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t cap = 4096;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)xmalloc(cap);
    for (;;) {
        if (len == cap) {
            cap *= 2;
            buf = (uint8_t *)xrealloc(buf, cap);
        }
        size_t n = fread(buf + len, 1, cap - len, f);
        if (n == 0) break;
        len += n;
    }
    if (ferror(f)) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    *data_out = buf;
    *len_out = len;
    return 0;
}

/* Python %r-like quoting for a C string (used for GPT partition names). */
/* Convert the little-endian GUID bytes of a GPT header field to the
 * canonical "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" string. */
static void s_guid_bytes_to_str(const uint8_t b[16], char *out)
{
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

/* Read the disk GUID from the GPT header at sector 1 of `path`. */
static int read_disk_guid(const char *path, char *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t sector[GPT_SECTOR];
    if (fseek(f, GPT_SECTOR, SEEK_SET) != 0 ||
        fread(sector, 1, sizeof(sector), f) != sizeof(sector)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    if (memcmp(sector, "EFI PART", 8) != 0) return -1;
    s_guid_bytes_to_str(sector + 56, out);
    return 0;
}

static void s_py_repr(const char *s, char *out, size_t outsz)
{
    size_t len = strlen(s);
    char *buf = (char *)xmalloc(len * 4 + 8);
    size_t k = 0;
    int use_dq = (strchr(s, '\'') != NULL && strchr(s, '"') == NULL);
    char q = use_dq ? '"' : '\'';
    buf[k++] = q;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
        case '\\':
            buf[k++] = '\\';
            buf[k++] = '\\';
            break;
        case '\'':
        case '"':
            buf[k++] = '\\';
            buf[k++] = (char)c;
            break;
        case '\n':
            buf[k++] = '\\';
            buf[k++] = 'n';
            break;
        case '\r':
            buf[k++] = '\\';
            buf[k++] = 'r';
            break;
        case '\t':
            buf[k++] = '\\';
            buf[k++] = 't';
            break;
        default:
            if (c < 0x20 || c == 0x7f) {
                k += (size_t)snprintf(buf + k, 5, "\\x%02x", (unsigned)c);
            } else {
                buf[k++] = (char)c;
            }
            break;
        }
    }
    buf[k++] = q;
    buf[k] = '\0';
    if (outsz > 0) snprintf(out, outsz, "%s", buf);
    free(buf);
}

/* ------------------------------------------------------------------ */
/* string list                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char **items;
    int n;
    int cap;
} strlist_t;

static void strlist_init(strlist_t *l)
{
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

static void strlist_free(strlist_t *l)
{
    for (int i = 0; i < l->n; i++) free(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

static int strlist_add(strlist_t *l, const char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = (char **)xrealloc(l->items, (size_t)l->cap * sizeof(char *));
    }
    l->items[l->n] = xstrdup(s);
    l->n++;
    return 0;
}

/* Add `s` to the list unless it is already present. */
static int strlist_add_unique(strlist_t *l, const char *s)
{
    for (int i = 0; i < l->n; i++) {
        if (strcmp(l->items[i], s) == 0) return 0;
    }
    return strlist_add(l, s);
}

static int s_str_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void strlist_sort(strlist_t *l)
{
    if (l->n > 1) qsort(l->items, (size_t)l->n, sizeof(char *), s_str_cmp);
}

static int list_dir(const char *dir, strlist_t *out)
{
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!de) continue;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (strlist_add(out, de->d_name) != 0) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
    return 0;
}

/* ------------------------------------------------------------------ */
/* directory tree scanning (for the axfs2 root manifest)             */
/* ------------------------------------------------------------------ */

typedef struct {
    strlist_t dirs;
    strlist_t files;
} tree_t;

static void tree_free(tree_t *t)
{
    strlist_free(&t->dirs);
    strlist_free(&t->files);
}

static int scan_tree_rec(const char *dirpath, const char *rel, tree_t *t)
{
    strlist_t entries;
    strlist_init(&entries);
    if (list_dir(dirpath, &entries) != 0) {
        strlist_free(&entries);
        return -1;
    }
    for (int i = 0; i < entries.n; i++) {
        const char *name = entries.items[i];
        char *full = join_path(dirpath, name);
        char *sub = (rel[0] != '\0') ? join_path(rel, name) : xstrdup(name);
        struct stat st;
        if (stat(full, &st) != 0) {
            free(full);
            free(sub);
            strlist_free(&entries);
            return -1;
        }
        if (S_ISDIR(st.st_mode)) {
            if (strlist_add(&t->dirs, sub) != 0) {
                free(full);
                free(sub);
                strlist_free(&entries);
                return -1;
            }
            if (scan_tree_rec(full, sub, t) != 0) {
                free(full);
                free(sub);
                strlist_free(&entries);
                return -1;
            }
        } else {
            if (strlist_add(&t->files, sub) != 0) {
                free(full);
                free(sub);
                strlist_free(&entries);
                return -1;
            }
        }
        free(full);
        free(sub);
    }
    strlist_free(&entries);
    return 0;
}

/* Scan `root` and collect directory and file paths relative to it.
 * Directories include the root itself as "". */
static int scan_tree(const char *root, tree_t *t)
{
    memset(t, 0, sizeof(*t));
    if (strlist_add(&t->dirs, "") != 0) return -1;
    if (scan_tree_rec(root, "", t) != 0) return -1;
    strlist_sort(&t->dirs);
    strlist_sort(&t->files);
    return 0;
}

/* ------------------------------------------------------------------ */
/* subprocess execution                                              */
/* ------------------------------------------------------------------ */

static void s_buf_append(char **buf, size_t *len, size_t *cap,
                         const char *s, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t ncap = *cap ? *cap : 256;
        while (*len + n + 1 > ncap) ncap *= 2;
        *buf = (char *)xrealloc(*buf, ncap);
        *cap = ncap;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
}

static void s_buf_append_str(char **buf, size_t *len, size_t *cap,
                             const char *s)
{
    s_buf_append(buf, len, cap, s, strlen(s));
}

/* Quote a string for /bin/sh. */
static void s_buf_append_quote(char **buf, size_t *len, size_t *cap,
                                const char *s)
{
    s_buf_append_str(buf, len, cap, "'");
    for (; *s; s++) {
        if (*s == '\'') {
            s_buf_append_str(buf, len, cap, "'\\''");
        } else {
            char c = *s;
            s_buf_append(buf, len, cap, &c, 1);
        }
    }
    s_buf_append_str(buf, len, cap, "'");
}

/* Run argv through popen with stderr merged into stdout.
 * Returns 0 on exit status 0. On failure returns -1 and stores the
 * captured output in *out (malloc'd) with *outlen set. */
static int s_run_argv(char *const argv[], char **out, size_t *outlen)
{
    size_t cap = 256;
    size_t len = 0;
    char *cmd = (char *)xmalloc(cap);
    for (int i = 0; argv[i] != NULL; i++) {
        if (i > 0) s_buf_append_str(&cmd, &len, &cap, " ");
        s_buf_append_quote(&cmd, &len, &cap, argv[i]);
    }
    s_buf_append_str(&cmd, &len, &cap, " 2>&1");
    cmd[len] = '\0';
    FILE *f = popen(cmd, "r");
    free(cmd);
    if (!f) return -1;
    size_t rcap = 512;
    size_t rlen = 0;
    char *rbuf = (char *)xmalloc(rcap);
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) {
        if (rlen + n > rcap) {
            while (rlen + n > rcap) rcap *= 2;
            rbuf = (char *)xrealloc(rbuf, rcap);
        }
        memcpy(rbuf + rlen, tmp, n);
        rlen += n;
    }
    int st = pclose(f);
    if (st == -1) {
        free(rbuf);
        return -1;
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        if (rlen == rcap) {
            rcap = rlen + 1;
            rbuf = (char *)xrealloc(rbuf, rcap);
        }
        rbuf[rlen] = '\0';
        *out = rbuf;
        *outlen = rlen;
        return -1;
    }
    *out = NULL;
    *outlen = 0;
    free(rbuf);
    return 0;
}

/* Run a command; on failure record "what failed: <output>" in the
 * global error and return -1. */
static int run_checked(const char *what, char *const argv[])
{
    char *out = NULL;
    size_t len = 0;
    if (s_run_argv(argv, &out, &len) != 0) {
        char text[512];
        const char *t = (out && len > 0) ? out : "";
        size_t b = 0;
        size_t e = strlen(t);
        while (b < e && (t[b] == ' ' || t[b] == '\t' || t[b] == '\n' ||
                          t[b] == '\r')) {
            b++;
        }
        while (e > b && (t[e - 1] == ' ' || t[e - 1] == '\t' ||
                          t[e - 1] == '\n' || t[e - 1] == '\r')) {
            e--;
        }
        if (e - b > sizeof(text) - 1) e = b + sizeof(text) - 1;
        memcpy(text, t + b, e - b);
        text[e - b] = '\0';
        free(out);
        return failf("%s failed: %s", what, text);
    }
    free(out);
    return 0;
}

/* ------------------------------------------------------------------ */
/* path helpers                                                     */
/* ------------------------------------------------------------------ */

static int path_is_file(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return S_ISREG(st.st_mode);
}

/* ------------------------------------------------------------------ */
/* image <-> ESP path mapping and repo bootloader lookup            */
/* ------------------------------------------------------------------ */

static const char *esp_dest(const char *relname)
{
    if (strcmp(relname, "BOOTX64.EFI") == 0) return "EFI/BOOT/BOOTX64.EFI";
    if (strcmp(relname, "axboot.efi") == 0) return "axiomeOS/axboot.efi";
    return relname;
}

static const char *find_repo_bootloader(void)
{
    const char *rels[2] = {"build/bootloader/BOOTX64.EFI",
                            "bootloader/BOOTX64.EFI"};
    for (int i = 0; i < 2; i++) {
        if (path_is_file(rels[i])) return rels[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* partition extraction / copy                                      */
/* ------------------------------------------------------------------ */

/* Extract `sectors` sectors starting at `first_lba` from `target`
 * into the file at `path`. */
static int extract_partition(const char *target, uint64_t first_lba,
                             uint64_t sectors, const char *path)
{
    FILE *src = fopen(target, "rb");
    FILE *dst = fopen(path, "wb");
    if (!src || !dst) {
        if (src) fclose(src);
        if (dst) fclose(dst);
        return failf("cannot open %s for partition extraction", path);
    }
    if (fseeko(src, (off_t)(first_lba * GPT_SECTOR), SEEK_SET) != 0) {
        fclose(src);
        fclose(dst);
        return failf("cannot seek in %s", target);
    }
    uint64_t remaining = sectors * GPT_SECTOR;
    uint8_t buf[65536];
    while (remaining > 0) {
        size_t chunk = (remaining > sizeof(buf)) ? sizeof(buf) : (size_t)remaining;
        size_t n = fread(buf, 1, chunk, src);
        if (n == 0) break;
        if (fwrite(buf, 1, n, dst) != n) {
            fclose(src);
            fclose(dst);
            return failf("short write while extracting %s", path);
        }
        remaining -= n;
    }
    fclose(src);
    fclose(dst);
    return 0;
}

/* Write the file at `src_path` back into the partition of `target`
 * starting at `first_lba`. */
static int copy_partition(const char *target, uint64_t first_lba,
                          uint64_t sectors, const char *src_path)
{
    FILE *src = fopen(src_path, "rb");
    FILE *dst = fopen(target, "r+b");
    if (!src || !dst) {
        if (src) fclose(src);
        if (dst) fclose(dst);
        return failf("cannot open %s for partition copy", target);
    }
    if (fseeko(dst, (off_t)(first_lba * GPT_SECTOR), SEEK_SET) != 0) {
        fclose(src);
        fclose(dst);
        return failf("cannot seek in %s", target);
    }
    uint64_t remaining = sectors * GPT_SECTOR;
    uint8_t buf[65536];
    while (remaining > 0) {
        size_t chunk = (remaining > sizeof(buf)) ? sizeof(buf) : (size_t)remaining;
        size_t n = fread(buf, 1, chunk, src);
        if (n == 0) break;
        if (fwrite(buf, 1, n, dst) != n) {
            fclose(src);
            fclose(dst);
            return failf("short write while copying %s", src_path);
        }
        remaining -= n;
    }
    uint64_t end = first_lba * GPT_SECTOR + sectors * GPT_SECTOR;
    if (fseeko(dst, 0, SEEK_END) != 0) {
        fclose(src);
        fclose(dst);
        return failf("cannot seek in %s", target);
    }
    off_t cur = ftello(dst);
    if (cur < 0) {
        fclose(src);
        fclose(dst);
        return failf("cannot determine size of %s", target);
    }
    if ((uint64_t)cur < end) {
        if (ftruncate(fileno(dst), (off_t)end) != 0) {
            fclose(src);
            fclose(dst);
            return failf("cannot extend %s", target);
        }
    }
    fclose(src);
    fclose(dst);
    return 0;
}

/* ------------------------------------------------------------------ */
/* FAT file read via mtools                                          */
/* ------------------------------------------------------------------ */

/* Read the file `fat_path` (a mtools path such as "::EFI/BOOT/BOOTX64.EFI")
 * from the FAT filesystem image at `part_path`, writing the result to
 * a temp file and returning its bytes. */
static int fat_read_file(const char *part_path, const char *fat_path,
                         uint8_t **data_out, size_t *len_out)
{
    char *out_path = s_concat(part_path, ".out");
    char *argv[6] = {"mcopy", "-i", (char *)part_path,
                     (char *)fat_path, out_path, NULL};
    char *cmdout = NULL;
    size_t cmdlen = 0;
    if (s_run_argv(argv, &cmdout, &cmdlen) != 0) {
        char text[512];
        const char *t = (cmdout && cmdlen > 0) ? cmdout : "";
        size_t b = 0;
        size_t e = strlen(t);
        while (b < e && (t[b] == ' ' || t[b] == '\t' || t[b] == '\n' ||
                          t[b] == '\r')) {
            b++;
        }
        while (e > b && (t[e - 1] == ' ' || t[e - 1] == '\t' ||
                          t[e - 1] == '\n' || t[e - 1] == '\r')) {
            e--;
        }
        if (e - b > sizeof(text) - 1) e = b + sizeof(text) - 1;
        memcpy(text, t + b, e - b);
        text[e - b] = '\0';
        free(cmdout);
        free(out_path);
        return failf("mcopy failed for %s: %s", fat_path, text);
    }
    free(cmdout);
    uint8_t *data = NULL;
    size_t len = 0;
    if (read_file(out_path, &data, &len) != 0) {
        int bad = failf("cannot read %s", out_path);
        free(out_path);
        return bad;
    }
    remove(out_path);
    free(out_path);
    *data_out = data;
    *len_out = len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* axfs2 root manifest from a system directory tree                 */
/* ------------------------------------------------------------------ */

static int axfs2_manifest_from_tree(const char *system_dir,
                                    const char *manifest_path)
{
    tree_t t;
    if (scan_tree(system_dir, &t) != 0) {
        tree_free(&t);
        return failf("cannot scan system directory %s", system_dir);
    }
    FILE *f = fopen(manifest_path, "wb");
    if (!f) {
        tree_free(&t);
        return failf("cannot write %s", manifest_path);
    }
    int ok = 1;
    for (int i = 0; i < t.dirs.n && ok; i++) {
        const char *d = t.dirs.items[i];
        if (d[0] == '\0') continue;
        if (fprintf(f, "%s 0755 0 0 d\n", d) < 0) ok = 0;
    }
    for (int i = 0; i < t.files.n && ok; i++) {
        const char *rel = t.files.items[i];
        char *src = join_path(system_dir, rel);
        struct stat st;
        if (stat(src, &st) != 0) {
            free(src);
            ok = 0;
            break;
        }
        int mode = (access(src, X_OK) == 0) ? 0755 : 0644;
        char mode_str[8];
        snprintf(mode_str, sizeof(mode_str), "%o", mode);
        if ((uint64_t)st.st_size > 0) {
            if (fprintf(f, "%s %s 0 0 f bin:%s\n", rel, mode_str, src) < 0) {
                ok = 0;
            }
        } else {
            if (fprintf(f, "%s %s 0 0 f content:\n", rel, mode_str) < 0) {
                ok = 0;
            }
        }
        free(src);
    }
    if (fclose(f) != 0) ok = 0;
    tree_free(&t);
    if (!ok) return failf("cannot write manifest %s", manifest_path);
    return 0;
}

/* ------------------------------------------------------------------ */
/* ESP build                                                         */
/* ------------------------------------------------------------------ */

static int s_needed_dir_cmp(const void *a, const void *b)
{
    const char *x = *(const char *const *)a;
    const char *y = *(const char *const *)b;
    int dx = 0;
    int dy = 0;
    for (const char *p = x; *p; p++) if (*p == '/') dx++;
    for (const char *p = y; *p; p++) if (*p == '/') dy++;
    if (dx != dy) return dx - dy;
    return strcmp(x, y);
}

/* Format the ESP partition as FAT32 and copy the boot files into it,
 * then write the partition back into the target. */
static int build_esp(const char *target, const char *staging,
                     const char *tmpdir, uint64_t total_sectors)
{
    uint64_t total = total_sectors;
    struct stat st;
    if (stat(target, &st) == 0 && !S_ISBLK(st.st_mode) && st.st_size >= 0) {
        total = (uint64_t)(st.st_size / GPT_SECTOR);
    }
    gpt_table_t ptotal;
    memset(&ptotal, 0, sizeof(ptotal));
    if (gpt_plan(total, &ptotal) != 0) {
        return failf("insufficient target storage for %s", target);
    }
    if (ptotal.npartitions < 1 || !ptotal.partitions) {
        gpt_free(&ptotal);
        return failf("no partitions planned for %s", target);
    }
    gpt_partition_t *esp = &ptotal.partitions[0];
    uint64_t part_sectors = esp->last_lba - esp->first_lba + 1;
    char *part_path = join_path(tmpdir, "esp-part.img");
    if (extract_partition(target, esp->first_lba, part_sectors,
                          part_path) != 0) {
        gpt_free(&ptotal);
        free(part_path);
        return -1;
    }
    char *argv[7] = {"mkfs.vfat", "-F", "32", "-n", "BOOT", part_path,
                     NULL};
    if (run_checked("mkfs.vfat", argv) != 0) {
        gpt_free(&ptotal);
        free(part_path);
        return -1;
    }
    char *boot_dir = join_path(staging, "boot");
    strlist_t boot_entries;
    strlist_init(&boot_entries);
    if (list_dir(boot_dir, &boot_entries) != 0) {
        failf("cannot list %s", boot_dir);
        strlist_free(&boot_entries);
        gpt_free(&ptotal);
        free(part_path);
        free(boot_dir);
        return -1;
    }
    strlist_sort(&boot_entries);
    /* Directories needed by the ESP contents. */
    strlist_t needed;
    strlist_init(&needed);
    for (int i = 0; i < boot_entries.n; i++) {
        const char *rel = boot_entries.items[i];
        const char *dest = esp_dest(rel);
        char *d = posix_dirname(dest);
        while (d[0] != '\0') {
            if (strlist_add_unique(&needed, d) != 0) {
                free(d);
                strlist_free(&needed);
                strlist_free(&boot_entries);
                gpt_free(&ptotal);
                free(part_path);
                free(boot_dir);
                return failf("out of memory");
            }
            char *next = posix_dirname(d);
            free(d);
            d = next;
        }
        free(d);
    }
    if (strlist_add_unique(&needed, "EFI") != 0 ||
        strlist_add_unique(&needed, "EFI/BOOT") != 0) {
        strlist_free(&needed);
        strlist_free(&boot_entries);
        gpt_free(&ptotal);
        free(part_path);
        free(boot_dir);
        return failf("out of memory");
    }
    qsort(needed.items, (size_t)needed.n, sizeof(char *), s_needed_dir_cmp);
    for (int i = 0; i < needed.n; i++) {
        char *fat_dir = s_concat("::", needed.items[i]);
        char *mmd_argv[5] = {"mmd", "-i", part_path, fat_dir, NULL};
        if (run_checked("mmd", mmd_argv) != 0) {
            free(fat_dir);
            strlist_free(&needed);
            strlist_free(&boot_entries);
            gpt_free(&ptotal);
            free(part_path);
            free(boot_dir);
            return -1;
        }
        free(fat_dir);
    }
    /* Copy the image boot files into the FAT volume. */
    for (int i = 0; i < boot_entries.n; i++) {
        const char *rel = boot_entries.items[i];
        char *src = join_path(boot_dir, rel);
        struct stat st;
        if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) {
            free(src);
            continue;
        }
        const char *dest = esp_dest(rel);
        char *fat_dest = s_concat("::", dest);
        char *mcopy_argv[6] = {"mcopy", "-i", part_path, src, fat_dest,
                               NULL};
        if (run_checked("mcopy", mcopy_argv) != 0) {
            free(src);
            free(fat_dest);
            strlist_free(&needed);
            strlist_free(&boot_entries);
            gpt_free(&ptotal);
            free(part_path);
            free(boot_dir);
            return -1;
        }
        free(src);
        free(fat_dest);
    }
    /* Also install the UEFI fallback bootloader if the tree provides it. */
    const char *repo_boot = find_repo_bootloader();
    char *stage_boot = NULL;
    if (!repo_boot) {
        /* No repo checkout (e.g. in-OS): use the bootloader from
           the extracted image staging tree instead. */
        stage_boot = join_path(boot_dir, "axboot.efi");
        if (path_is_file(stage_boot))
            repo_boot = stage_boot;
    }
    if (repo_boot) {
        char *fat_dest = s_concat("::", "EFI/BOOT/BOOTX64.EFI");
        char *mcopy_argv[6] = {"mcopy", "-i", part_path, (char *)repo_boot,
                               fat_dest, NULL};
        if (run_checked("mcopy", mcopy_argv) != 0) {
            free(fat_dest);
            free(stage_boot);
            strlist_free(&needed);
            strlist_free(&boot_entries);
            gpt_free(&ptotal);
            free(part_path);
            free(boot_dir);
            return -1;
        }
        free(fat_dest);
    }
    free(stage_boot);
    /* Write the ESP partition back into the target. */
    if (copy_partition(target, esp->first_lba, part_sectors,
                       part_path) != 0) {
        strlist_free(&needed);
        strlist_free(&boot_entries);
        gpt_free(&ptotal);
        free(part_path);
        free(boot_dir);
        return -1;
    }
    strlist_free(&needed);
    strlist_free(&boot_entries);
    gpt_free(&ptotal);
    free(part_path);
    free(boot_dir);
    return 0;
}

/* ------------------------------------------------------------------ */
/* target verification                                              */
/* ------------------------------------------------------------------ */

#define DEPLOY_EFI_TYPE_GUID "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
#define DEPLOY_AXFS2_TYPE_GUID "7c3a9f1b-2d4e-4f5a-9b6c-8d7e6f5a4b3c"

static int verify_target(const char *target, const char *staging,
                         const char *tmpdir)
{
    gpt_table_t gpt;
    memset(&gpt, 0, sizeof(gpt));
    if (gpt_read(target, &gpt) != 0) {
        return failf("cannot read GPT from %s", target);
    }
    if (gpt.npartitions != 2) {
        char msg[128];
        snprintf(msg, sizeof(msg), "unexpected partition layout: %d partitions",
                 gpt.npartitions);
        gpt_free(&gpt);
        return failf("%s", msg);
    }
    if (strcasecmp(gpt.partitions[0].type, DEPLOY_EFI_TYPE_GUID) != 0 ||
        strcasecmp(gpt.partitions[1].type, DEPLOY_AXFS2_TYPE_GUID) != 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "unexpected partition layout: %s, %s",
                 gpt.partitions[0].type, gpt.partitions[1].type);
        gpt_free(&gpt);
        return failf("%s", msg);
    }
    gpt_partition_t *esp = &gpt.partitions[0];
    uint64_t part_sectors = esp->last_lba - esp->first_lba + 1;
    char *part_path = join_path(tmpdir, "verify-esp.img");
    if (extract_partition(target, esp->first_lba, part_sectors,
                          part_path) != 0) {
        gpt_free(&gpt);
        free(part_path);
        return -1;
    }
    char *boot_dir = join_path(staging, "boot");
    strlist_t entries;
    strlist_init(&entries);
    if (list_dir(boot_dir, &entries) != 0) {
        failf("cannot list %s", boot_dir);
        free(part_path);
        gpt_free(&gpt);
        free(boot_dir);
        strlist_free(&entries);
        return -1;
    }
    strlist_sort(&entries);
    for (int i = 0; i < entries.n; i++) {
        const char *rel = entries.items[i];
        char *src = join_path(boot_dir, rel);
        struct stat st;
        if (stat(src, &st) != 0 || !S_ISREG(st.st_mode)) {
            free(src);
            continue;
        }
        const char *dest = esp_dest(rel);
        char *fat_path = s_concat("::", dest);
        uint8_t *data = NULL;
        size_t data_len = 0;
        if (fat_read_file(part_path, fat_path, &data, &data_len) != 0) {
            free(src);
            free(fat_path);
            goto fail;
        }
        uint8_t *expected = NULL;
        size_t expected_len = 0;
        if (read_file(src, &expected, &expected_len) != 0) {
            failf("cannot read %s", src);
            free(data);
            free(src);
            free(fat_path);
            goto fail;
        }
        if (data_len != expected_len ||
            memcmp(data, expected, data_len) != 0) {
            failf("ESP file %s does not match the image", dest);
            free(data);
            free(expected);
            free(src);
            free(fat_path);
            goto fail;
        }
        free(data);
        free(expected);
        free(src);
        free(fat_path);
    }
    /* Fallback bootloader installed from the repo, if present. */
    const char *repo_boot = find_repo_bootloader();
    if (repo_boot) {
        uint8_t *data = NULL;
        size_t data_len = 0;
        if (fat_read_file(part_path, "::EFI/BOOT/BOOTX64.EFI",
                         &data, &data_len) != 0) {
            goto fail;
        }
        uint8_t *expected = NULL;
        size_t expected_len = 0;
        if (read_file(repo_boot, &expected, &expected_len) != 0) {
            failf("cannot read %s", repo_boot);
            free(data);
            goto fail;
        }
        if (data_len != expected_len ||
            memcmp(data, expected, data_len) != 0) {
            failf("ESP file EFI/BOOT/BOOTX64.EFI does not match the repo "
                  "bootloader");
            free(data);
            free(expected);
            goto fail;
        }
        free(data);
        free(expected);
    }
    /* System partition: the axfs2 superblock magic must be present. */
    {
        gpt_partition_t *sys = &gpt.partitions[1];
        FILE *f = fopen(target, "rb");
        if (!f) {
            failf("cannot open %s", target);
            goto fail;
        }
        uint8_t magic[8];
        int got = (fseeko(f, (off_t)(sys->first_lba * GPT_SECTOR),
                          SEEK_SET) == 0) &&
                  (fread(magic, 1, sizeof(magic), f) == sizeof(magic));
        fclose(f);
        if (!got) {
            failf("cannot read system partition from %s", target);
            goto fail;
        }
        if (memcmp(magic, "AXFS2", 5) != 0) {
            failf("system partition does not contain an axfs2 volume");
            goto fail;
        }
    }
    gpt_free(&gpt);
    strlist_free(&entries);
    free(part_path);
    free(boot_dir);
    return 0;
fail:
    gpt_free(&gpt);
    strlist_free(&entries);
    free(part_path);
    free(boot_dir);
    return -1;
}

/* ------------------------------------------------------------------ */
/* commands                                                          */
/* ------------------------------------------------------------------ */

static int cmd_list_disks(void)
{
    strlist_t devs;
    strlist_init(&devs);
    DIR *d = opendir("/dev");
    if (!d) {
        strlist_free(&devs);
        return failf("cannot open /dev");
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!de) continue;
        const char *name = de->d_name;
        if (!(strncmp(name, "sd", 2) == 0 || strncmp(name, "nvme", 5) == 0 ||
              strncmp(name, "mmc", 4) == 0 || strncmp(name, "loop", 4) == 0)) {
            continue;
        }
        char full[512];
        snprintf(full, sizeof(full), "/dev/%s", name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (!S_ISBLK(st.st_mode)) continue;
        if (strlist_add(&devs, full) != 0) {
            closedir(d);
            strlist_free(&devs);
            return failf("out of memory");
        }
    }
    closedir(d);
    strlist_sort(&devs);
    for (int i = 0; i < devs.n; i++) printf("%s\n", devs.items[i]);
    strlist_free(&devs);
    return 0;
}

static int cmd_inspect(const char *target)
{
    char *path = NULL;
    uint64_t sectors = 0;
    if (gpt_resolve_target(target, &path, &sectors) != 0) {
        return failf("cannot resolve target %s", target);
    }
    gpt_table_t gpt;
    memset(&gpt, 0, sizeof(gpt));
    if (gpt_read(path, &gpt) != 0) {
        int bad = failf("no GPT found on %s", path);
        free(path);
        return bad;
    }
    printf("target: %s\n", path);
    char disk_guid[37];
    if (read_disk_guid(path, disk_guid) != 0) {
        free(path);
        return failf("cannot read GPT from %s", path);
    }
    printf("disk GUID: %s\n", disk_guid);
    for (int i = 0; i < gpt.npartitions; i++) {
        char name[256];
        s_py_repr(gpt.partitions[i].name, name, sizeof(name));
        printf("partition %d: name=%s type=%s first_lba=%llu last_lba=%llu\n",
               i, name, gpt.partitions[i].type,
               (unsigned long long)gpt.partitions[i].first_lba,
               (unsigned long long)gpt.partitions[i].last_lba);
    }
    gpt_free(&gpt);
    free(path);
    return 0;
}

static int cmd_verify(const char *image)
{
    dep_manifest_t m;
    memset(&m, 0, sizeof(m));
    if (!path_is_file(image)) {
        return failf("image %s does not exist", image);
    }
    if (dl_verify_image(image, &m) != 0) {
        return failf("%s is not a valid image", image);
    }
    printf("axdeploy: %s is a valid image (release %s)\n", image, m.release);
    dl_manifest_free(&m);
    return 0;
}

/* ------------------------------------------------------------------ */
/* install                                                           */
/* ------------------------------------------------------------------ */

static int remove_tree(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) {
        remove(path);
        return 0;
    }
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!de || strcmp(de->d_name, ".") == 0 ||
            strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char *child = join_path(path, de->d_name);
        remove_tree(child);
        free(child);
    }
    closedir(d);
    rmdir(path);
    return 0;
}

static int install_image(const char *image, const char *target_arg,
                         int yes, const char *mkfs_axfs2)
{
    dep_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    int manifest_owned = 0;
    char *target = NULL;
    uint64_t total_sectors = 0;
    gpt_table_t plan;
    memset(&plan, 0, sizeof(plan));
    char *work = NULL;
    char *staging = NULL;
    char *system_dir = NULL;
    char *manifest_path = NULL;
    gpt_table_t gpt;
    memset(&gpt, 0, sizeof(gpt));
    int rc = -1;

    if (!path_is_file(image)) {
        return failf("image %s does not exist", image);
    }
    if (dl_verify_image(image, &manifest) != 0) {
        return failf("%s is not a valid image", image);
    }
    manifest_owned = 1;
    if (gpt_resolve_target(target_arg, &target, &total_sectors) != 0) {
        if (manifest_owned) dl_manifest_free(&manifest);
        return failf("cannot resolve target %s", target_arg);
    }
    if (gpt_plan(total_sectors, &plan) != 0) {
        free(target);
        if (manifest_owned) dl_manifest_free(&manifest);
        return failf("insufficient target storage for %s", target_arg);
    }
    if (!yes) {
        printf("This will DESTROY ALL DATA on %s and create a new GPT with "
               "two partitions.\n", target);
        printf("Are you sure? (type YES to continue): ");
        fflush(stdout);
        char line[256];
        if (!fgets(line, sizeof(line), stdin)) line[0] = '\0';
        s_trim(line);
        if (strcmp(line, "YES") != 0) {
            printf("Aborted.\n");
            free(target);
            gpt_free(&plan);
            if (manifest_owned) dl_manifest_free(&manifest);
            return 1;
        }
    }
    char tbuf[512];
    const char *tmpbase = getenv("TMPDIR");
    if (tmpbase && *tmpbase) {
        snprintf(tbuf, sizeof(tbuf), "%s/axdeploy-XXXXXX", tmpbase);
    } else {
        /* Default to /tmp (aliased to /Temporary in-OS). Create it
           if the rootfs lacks it - the slim preconfig image has no
           Temporary directory. A pre-existing /tmp is fine. */
        mkdir("/tmp", 0777);
        snprintf(tbuf, sizeof(tbuf), "/tmp/axdeploy-XXXXXX");
    }
    work = mkdtemp(tbuf);
    if (!work && tmpbase && *tmpbase) {
        /* TMPDIR unusable (e.g. parent missing): fall back to /tmp. */
        mkdir("/tmp", 0777);
        snprintf(tbuf, sizeof(tbuf), "/tmp/axdeploy-XXXXXX");
        work = mkdtemp(tbuf);
    }
    if (!work) {
        free(target);
        gpt_free(&plan);
        if (manifest_owned) dl_manifest_free(&manifest);
        return failf("cannot create temporary directory");
    }
    staging = join_path(work, "image");
    if (mkdir(staging, 0755) != 0) {
        failf("cannot create %s", staging);
        goto out;
    }
    if (dl_extract_image(image, staging) != 0) {
        failf("cannot extract image %s", image);
        goto out;
    }
    if (gpt_write(target, &plan, total_sectors) != 0) {
        failf("cannot write GPT to %s", target);
        goto out;
    }
    if (build_esp(target, staging, work, total_sectors) != 0) goto out;
    system_dir = join_path(staging, "system");
    manifest_path = join_path(work, "root.manifest");
    if (axfs2_manifest_from_tree(system_dir, manifest_path) != 0) goto out;
    const char *mk = (mkfs_axfs2 && *mkfs_axfs2) ? mkfs_axfs2
                                                    : "build/kernel/mkfs_axfs2";
    if (!path_is_file(mk)) {
        failf("mkfs_axfs2 not found at %s; build it with `make kernel`", mk);
        goto out;
    }
    char first_lba[32];
    snprintf(first_lba, sizeof(first_lba), "%llu",
             (unsigned long long)plan.partitions[1].first_lba);
    char *mk_argv[5] = {(char *)mk, target, first_lba, manifest_path,
                        NULL};
    if (run_checked("mkfs_axfs2", mk_argv) != 0) goto out;
    if (verify_target(target, staging, work) != 0) goto out;
    memset(&gpt, 0, sizeof(gpt));
    if (gpt_read(target, &gpt) != 0) {
        failf("cannot read GPT from %s", target);
        goto out;
    }
    printf("axdeploy: installed %s onto %s\n", manifest.release, target);
    for (int i = 0; i < gpt.npartitions; i++) {
        printf("  partition %s (%s): LBA %llu..%llu\n",
               gpt.partitions[i].name, gpt.partitions[i].type,
               (unsigned long long)gpt.partitions[i].first_lba,
               (unsigned long long)gpt.partitions[i].last_lba);
    }
    rc = 0;
out:
    if (work) remove_tree(work);
    free(target);
    gpt_free(&gpt);
    gpt_free(&plan);
    if (manifest_owned) dl_manifest_free(&manifest);
    free(staging);
    free(system_dir);
    free(manifest_path);
    return rc;
}

static int cmd_install(int argc, char **argv)
{
    const char *image = NULL;
    const char *target = NULL;
    const char *mkfs = NULL;
    int yes = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) {
            image = argv[++i];
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            target = argv[++i];
        } else if (strcmp(argv[i], "--yes") == 0) {
            yes = 1;
        } else if (strcmp(argv[i], "--mkfs-axfs2") == 0 && i + 1 < argc) {
            mkfs = argv[++i];
        } else {
            return failf("unknown argument %s", argv[i]);
        }
    }
    if (!image) return failf("install: --image is required");
    if (!target) return failf("install: --target is required");
    return install_image(image, target, yes, mkfs);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 1;
    }
    int rc;
    if (strcmp(argv[1], "list-disks") == 0) {
        if (argc != 2) {
            usage();
            return 1;
        }
        rc = cmd_list_disks();
    } else if (strcmp(argv[1], "inspect") == 0) {
        if (argc != 3) {
            usage();
            return 1;
        }
        rc = cmd_inspect(argv[2]);
    } else if (strcmp(argv[1], "verify") == 0) {
        if (argc != 3) {
            usage();
            return 1;
        }
        rc = cmd_verify(argv[2]);
    } else if (strcmp(argv[1], "install") == 0) {
        rc = cmd_install(argc, argv);
    } else {
        usage();
        return 1;
    }
    if (rc != 0) {
        if (rc > 0) return 1;
        fprintf(stderr, "axdeploy: error: %s\n",
                s_error_set ? s_error : "unknown error");
        return 1;
    }
    return 0;
}
