/* axfs2_manifest.c - generate an axfs2 root manifest from a
 * directory tree (the system/ tree).
 * Port of axfs2_manifest_from_tree from tools/deploy/axdeploy.c.
 */
#include "syscall.h"
#include "axfs2_manifest.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENTS 1024

/* ------------------------------------------------------------------ */
/* small helpers                                                     */
/* ------------------------------------------------------------------ */

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (!r)
        return NULL;
    memcpy(r, s, n);
    return r;
}

static char *join_path(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *r = (char *)malloc(n);
    if (!r)
        return NULL;
    snprintf(r, n, "%s/%s", a, b);
    return r;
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
    for (int i = 0; i < l->n; i++)
        free(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}

static int strlist_add(strlist_t *l, const char *s)
{
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        char **items =
            (char **)realloc(l->items, (size_t)cap * sizeof(char *));
        if (!items)
            return -1;
        l->items = items;
        l->cap = cap;
    }
    char *dup = xstrdup(s);
    if (!dup)
        return -1;
    l->items[l->n++] = dup;
    return 0;
}

static int s_str_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void strlist_sort(strlist_t *l)
{
    if (l->n > 1)
        qsort(l->items, (size_t)l->n, sizeof(char *), s_str_cmp);
}

/* ------------------------------------------------------------------ */
/* directory listing (vfs readdir)                                 */
/* ------------------------------------------------------------------ */

static int list_dir(const char *dir, strlist_t *out)
{
    /* readdir is stateless (each call re-lists from the start) and the
       kernel caps one call at MAX_ENTS entries, so ask for the cap in
       one go. The array is heap-backed: MAX_ENTS vfs_dirents do not
       fit the 128 KiB user stack. A full result means truncation -
       fail instead of silently writing an incomplete rootfs. */
    struct vfs_dirent *ents =
        (struct vfs_dirent *)malloc(sizeof(*ents) * MAX_ENTS);
    if (!ents)
        return -1;
    int n = readdir(dir, ents, MAX_ENTS);
    if (n < 0) {
        free(ents);
        return -1;
    }
    if (n >= MAX_ENTS) {
        printf("axfs2_manifest: %s has more than %d entries\n",
               dir, MAX_ENTS);
        free(ents);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(ents[i].name, ".") == 0 ||
            strcmp(ents[i].name, "..") == 0)
            continue;
        if (strlist_add(out, ents[i].name) != 0) {
            free(ents);
            return -1;
        }
    }
    free(ents);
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
        if (!full || !sub) {
            free(full);
            free(sub);
            strlist_free(&entries);
            return -1;
        }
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
    if (strlist_add(&t->dirs, "") != 0)
        return -1;
    if (scan_tree_rec(root, "", t) != 0)
        return -1;
    strlist_sort(&t->dirs);
    strlist_sort(&t->files);
    return 0;
}

/* ------------------------------------------------------------------ */
/* axfs2 root manifest from a system directory tree                 */
/* ------------------------------------------------------------------ */

int axfs2_manifest_from_tree(const char *system_dir,
                              const char *manifest_path)
{
    tree_t t;
    memset(&t, 0, sizeof(t));
    if (scan_tree(system_dir, &t) != 0) {
        printf("axfs2_manifest: cannot scan system directory %s\n",
               system_dir);
        tree_free(&t);
        return -1;
    }
    FILE *f = fopen(manifest_path, "wb");
    if (!f) {
        printf("axfs2_manifest: cannot write %s\n", manifest_path);
        tree_free(&t);
        return -1;
    }
    int ok = 1;
    for (int i = 0; i < t.dirs.n && ok; i++) {
        const char *d = t.dirs.items[i];
        if (d[0] == '\0')
            continue;
        if (fprintf(f, "%s 0755 0 0 d\n", d) < 0)
            ok = 0;
    }
    for (int i = 0; i < t.files.n && ok; i++) {
        const char *rel = t.files.items[i];
        char *src = join_path(system_dir, rel);
        if (!src) {
            ok = 0;
            break;
        }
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
            if (fprintf(f, "%s %s 0 0 f bin:%s\n",
                         rel, mode_str, src) < 0) {
                free(src);
                ok = 0;
            }
        } else {
            if (fprintf(f, "%s %s 0 0 f content:\n",
                         rel, mode_str) < 0) {
                free(src);
                ok = 0;
            }
        }
        free(src);
    }
    if (fclose(f) != 0)
        ok = 0;
    tree_free(&t);
    if (!ok) {
        printf("axfs2_manifest: cannot write manifest %s\n",
               manifest_path);
        return -1;
    }
    return 0;
}
