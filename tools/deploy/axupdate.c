/* axupdate.c - verify images and apply in-place system updates.
 *
 * Usage:
 *   axupdate verify IMAGE
 *   axupdate check IMAGE [IMAGE ...]
 *   axupdate apply OLD_IMAGE NEW_IMAGE [--work DIR]
 *   axupdate recover --work DIR
 */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "deploylib.h"
#include "json.h"

#define JOURNAL_NAME "update.journal"

/* Paths under the image tree that are user data or administrator
 * configuration (the VFS alias targets for /etc, /home and /var in
 * kernel/vfs.c, prefixed with the system/ directory): they are
 * preserved across updates. /tmp maps to /Temporary and may be
 * cleared. */
static const char *const PRESERVE_TOPS[] = {
    "system/System/Configuration/",
    "system/Users/",
    "system/System/Variable/"
};
#define PRESERVE_TOP_COUNT 3

/* Version file, replaced by the update version. */
#define VERSION_REL DEP_VERSION_NAME

/* ------------------------------------------------------------------ */
/* small helpers                                                     */
/* ------------------------------------------------------------------ */

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("axupdate: error: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) die("out of memory");
    return q;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static char *join_path(const char *a, const char *b)
{
    if (!a || !*a) return xstrdup(b);
    size_t la = strlen(a);
    size_t lb = strlen(b);
    int need_sep = (a[la - 1] != '/');
    char *p = xmalloc(la + (size_t)need_sep + lb + 1);
    if (need_sep) sprintf(p, "%s/%s", a, b);
    else sprintf(p, "%s%s", a, b);
    return p;
}

static int path_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int is_file_path(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void remove_path(const char *path)
{
    if (unlink(path) != 0) die("cannot remove %s", path);
}

static void mkdir_p(const char *path)
{
    char *dup = xstrdup(path);
    for (char *p = dup + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(dup, 0755);
            *p = '/';
        }
    }
    mkdir(dup, 0755);
    free(dup);
}

static void ensure_parent_of(const char *filepath)
{
    const char *slash = strrchr(filepath, '/');
    if (!slash || slash == filepath) return;
    size_t n = (size_t)(slash - filepath);
    char *dir = xmalloc(n + 1);
    memcpy(dir, filepath, n);
    dir[n] = '\0';
    mkdir_p(dir);
    free(dir);
}

static void copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) die("cannot open %s for reading", src);
    FILE *out = fopen(dst, "wb");
    if (!out) die("cannot open %s for writing", dst);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) die("cannot write %s", dst);
    }
    if (ferror(in)) die("cannot read %s", src);
    fclose(in);
    fclose(out);
}

static char *read_whole_file(const char *path, size_t *outlen)
{
    FILE *f = fopen(path, "rb");
    if (!f) die("cannot open %s", path);
    size_t cap = 4096;
    size_t len = 0;
    char *buf = xmalloc(cap);
    for (;;) {
        if (len + 1 >= cap) {
            cap *= 2;
            buf = xrealloc(buf, cap);
        }
        size_t n = fread(buf + len, 1, cap - len - 1, f);
        if (n == 0) break;
        len += n;
    }
    if (ferror(f)) die("cannot read %s", path);
    fclose(f);
    buf[len] = '\0';
    if (outlen) *outlen = len;
    return buf;
}

/* ------------------------------------------------------------------ */
/* string lists                                                      */
/* ------------------------------------------------------------------ */

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

typedef struct {
    char **items;
    int n;
    int cap;
} strlist_t;

static void sl_push(strlist_t *l, char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = xrealloc(l->items, (size_t)l->cap * sizeof(char *));
    }
    l->items[l->n++] = s;
}

static void sl_sort(strlist_t *l)
{
    if (l->n > 1) {
        qsort(l->items, (size_t)l->n, sizeof(char *), cmp_str);
    }
}

static int list_contains(const strlist_t *l, const char *s)
{
    for (int i = 0; i < l->n; i++) {
        if (strcmp(l->items[i], s) == 0) return 1;
    }
    return 0;
}

static void sl_free(strlist_t *l)
{
    if (!l->items) return;
    for (int i = 0; i < l->n; i++) free(l->items[i]);
    free(l->items);
    l->items = NULL;
    l->n = 0;
    l->cap = 0;
}


/* ------------------------------------------------------------------ */
/* tree scanning                                                    */
/* ------------------------------------------------------------------ */

static int scan_dir(const char *dirpath, const char *rel, strlist_t *out)
{
    DIR *d = opendir(dirpath);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char *full = join_path(dirpath, de->d_name);
        if (!full) { closedir(d); return -1; }
        struct stat st;
        if (stat(full, &st) != 0) {
            free(full);
            closedir(d);
            return -1;
        }
        char *childrel = (rel[0] == '\0') ? xstrdup(de->d_name)
                                           : join_path(rel, de->d_name);
        if (S_ISDIR(st.st_mode)) {
            if (scan_dir(full, childrel, out) != 0) {
                free(childrel);
                free(full);
                closedir(d);
                return -1;
            }
            free(childrel);
        } else {
            sl_push(out, childrel);
        }
        free(full);
    }
    closedir(d);
    return 0;
}

static int scan_tree_files(const char *root, strlist_t *out)
{
    return scan_dir(root, "", out);
}

/* ------------------------------------------------------------------ */
/* update entries and journal                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char *path;
    char *action;
    char *status;
    char *backup;
} entry_t;

static void entry_free(entry_t *e)
{
    if (!e) return;
    free(e->path);
    free(e->action);
    free(e->status);
    free(e->backup);
}

static void entries_free(entry_t *entries, int n)
{
    if (!entries) return;
    for (int i = 0; i < n; i++) entry_free(&entries[i]);
    free(entries);
}

typedef struct {
    char *previous_version;
    char *target_version;
    char *update_id;
    char *stage;
    entry_t *files;
    int nfiles;
} journal_t;

static int is_preserved(const char *rel)
{
    for (int i = 0; i < PRESERVE_TOP_COUNT; i++) {
        if (strncmp(rel, PRESERVE_TOPS[i], strlen(PRESERVE_TOPS[i])) == 0) {
            return 1;
        }
    }
    return 0;
}

static int entry_cmp(const void *a, const void *b)
{
    const entry_t *ea = (const entry_t *)a;
    const entry_t *eb = (const entry_t *)b;
    return strcmp(ea->path, eb->path);
}

static int entry_index_of_path(const entry_t *entries, int n, const char *path)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(entries[i].path, path) == 0) return i;
    }
    return -1;
}

static entry_t *classify(const strlist_t *old_files, const strlist_t *new_files,
                         int *count)
{
    int total = old_files->n + new_files->n;
    char **u = xmalloc(sizeof(char *) * (size_t)(total > 0 ? total : 1));
    int n = 0;
    for (int i = 0; i < old_files->n; i++) u[n++] = old_files->items[i];
    for (int i = 0; i < new_files->n; i++) u[n++] = new_files->items[i];
    if (n > 1) qsort(u, (size_t)n, sizeof(char *), cmp_str);
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m > 0 && strcmp(u[m - 1], u[i]) == 0) continue;
        u[m++] = u[i];
    }
    entry_t *entries = xmalloc(sizeof(entry_t) * (size_t)(m > 0 ? m : 1));
    for (int i = 0; i < m; i++) {
        const char *rel = u[i];
        const char *action;
        if (is_preserved(rel)) {
            action = "preserve";
        } else if (list_contains(new_files, rel)) {
            action = "replace";
        } else {
            action = "remove";
        }
        entries[i].path = xstrdup(rel);
        entries[i].action = xstrdup(action);
        entries[i].status = xstrdup("pending");
        entries[i].backup = NULL;
    }
    *count = m;
    free(u);
    return entries;
}

/* ------------------------------------------------------------------ */
/* journal writing (json.dump(..., indent=2, sort_keys=True))      */
/* ------------------------------------------------------------------ */

typedef struct {
    char *s;
    size_t len;
    size_t cap;
    int bad;
} sbuf;

static void sb_init(sbuf *b)
{
    b->cap = 256;
    b->len = 0;
    b->bad = 0;
    b->s = xmalloc(b->cap);
    b->s[0] = '\0';
}

static void sb_reserve(sbuf *b, size_t extra)
{
    if (b->bad) return;
    if (b->len + extra + 1 > b->cap) {
        size_t ncap = b->cap * 2;
        while (ncap < b->len + extra + 1) ncap *= 2;
        b->s = xrealloc(b->s, ncap);
        b->cap = ncap;
    }
}

static void sb_putc(sbuf *b, char c)
{
    sb_reserve(b, 1);
    if (b->bad) return;
    b->s[b->len++] = c;
    b->s[b->len] = '\0';
}

static void sb_puts(sbuf *b, const char *s)
{
    size_t n = strlen(s);
    sb_reserve(b, n);
    if (b->bad) return;
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void sb_json_string(sbuf *b, const char *s)
{
    sb_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"': sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\r': sb_puts(b, "\\r"); break;
        case '\t': sb_puts(b, "\\t"); break;
        default:
            if (*p < 0x20) {
                char tmp[8];
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)*p);
                sb_puts(b, tmp);
            } else {
                sb_putc(b, (char)*p);
            }
        }
    }
    sb_putc(b, '"');
}

static void write_journal(const char *work, const journal_t *j)
{
    sbuf b;
    sb_init(&b);
    sb_puts(&b, "{\n");
    sb_puts(&b, "  \"files\": ");
    if (j->nfiles == 0) {
        sb_puts(&b, "[]");
    } else {
        sb_puts(&b, "[\n");
        for (int i = 0; i < j->nfiles; i++) {
            sb_puts(&b, "    {\n");
            sb_puts(&b, "      \"action\": ");
            sb_json_string(&b, j->files[i].action);
            sb_puts(&b, ",\n");
            sb_puts(&b, "      \"backup\": ");
            if (j->files[i].backup) sb_json_string(&b, j->files[i].backup);
            else sb_puts(&b, "null");
            sb_puts(&b, ",\n");
            sb_puts(&b, "      \"path\": ");
            sb_json_string(&b, j->files[i].path);
            sb_puts(&b, ",\n");
            sb_puts(&b, "      \"status\": ");
            sb_json_string(&b, j->files[i].status);
            sb_puts(&b, "\n");
            sb_puts(&b, "    }");
            if (i + 1 < j->nfiles) sb_puts(&b, ",");
            sb_puts(&b, "\n");
        }
        sb_puts(&b, "  ]");
    }
    sb_puts(&b, ",\n");
    sb_puts(&b, "  \"previous_version\": ");
    sb_json_string(&b, j->previous_version);
    sb_puts(&b, ",\n");
    sb_puts(&b, "  \"stage\": ");
    sb_json_string(&b, j->stage);
    sb_puts(&b, ",\n");
    sb_puts(&b, "  \"target_version\": ");
    sb_json_string(&b, j->target_version);
    sb_puts(&b, ",\n");
    sb_puts(&b, "  \"update_id\": ");
    sb_json_string(&b, j->update_id);
    sb_puts(&b, "\n}\n");
    char *path = join_path(work, JOURNAL_NAME);
    FILE *f = fopen(path, "w");
    if (!f) die("cannot write %s", path);
    if (fwrite(b.s, 1, b.len, f) != b.len) die("cannot write %s", path);
    if (fclose(f) != 0) die("cannot write %s", path);
    free(b.s);
    free(path);
}

/* ------------------------------------------------------------------ */
/* JSON helpers for reading the journal (recover)                   */
/* ------------------------------------------------------------------ */

static json_value_t *jobj_get(json_value_t *obj, const char *key)
{
    if (!obj || obj->type != JSON_OBJECT) return NULL;
    for (int i = 0; i < obj->n; i++) {
        if (strcmp(obj->keys[i], key) == 0) return obj->items[i];
    }
    return NULL;
}

static char *jreq_string(json_value_t *obj, const char *key)
{
    json_value_t *v = jobj_get(obj, key);
    if (!v || v->type != JSON_STRING) {
        die("journal: field %s must be a string", key);
    }
    return v->string;
}

static char *jbackup_field(json_value_t *obj)
{
    json_value_t *v = jobj_get(obj, "backup");
    if (!v) return NULL;
    if (v->type == JSON_NULL) return NULL;
    if (v->type != JSON_STRING) {
        die("journal: field backup must be a string or null");
    }
    return v->string;
}

/* ------------------------------------------------------------------ */
/* image verification                                                */
/* ------------------------------------------------------------------ */

static void verify_image_manifest(const char *path, dep_manifest_t *out)
{
    if (!is_file_path(path)) die("image '%s' does not exist", path);
    dep_manifest_t m;
    if (dl_verify_image(path, &m) != 0) {
        die("image %s is not a valid image", path);
    }
    *out = m;
}

/* ------------------------------------------------------------------ */
/* commands                                                         */
/* ------------------------------------------------------------------ */

static int cmd_verify(const char *image)
{
    dep_manifest_t m;
    verify_image_manifest(image, &m);
    printf("axupdate: %s is a valid image (release %s)\n",
           image, m.release);
    dl_manifest_free(&m);
    return 0;
}

static int cmd_check(int nargs, char **args)
{
    for (int i = 0; i < nargs; i++) {
        dep_manifest_t m;
        verify_image_manifest(args[i], &m);
        printf("axupdate: %s: valid image, release %s\n",
               args[i], m.release);
        dl_manifest_free(&m);
    }
    return 0;
}

static int cmd_apply(const char *old_image, const char *new_image,
                     const char *work_arg)
{
    dep_manifest_t old_manifest;
    dep_manifest_t new_manifest;
    verify_image_manifest(old_image, &old_manifest);
    verify_image_manifest(new_image, &new_manifest);

    if (strcmp(old_manifest.architecture, new_manifest.architecture) != 0) {
        die("architecture mismatch: %s vs %s",
            old_manifest.architecture, new_manifest.architecture);
    }
    if (!dl_version_at_least(old_manifest.release,
                             new_manifest.minimum_deploy_version)) {
        die("update %s requires at least %s, installed release is %s",
            new_manifest.release, new_manifest.minimum_deploy_version,
            old_manifest.release);
    }
    if (!dl_version_at_least(new_manifest.release, old_manifest.release)) {
        die("update %s is older than the installed release %s",
            new_manifest.release, old_manifest.release);
    }

    char *work;
    if (work_arg) {
        work = xstrdup(work_arg);
    } else {
        const char *tmpbase = getenv("TMPDIR");
        if (!tmpbase || !*tmpbase) tmpbase = "/tmp";
        char tmpl[4096];
        if (snprintf(tmpl, sizeof(tmpl), "%s/axupdate-XXXXXX", tmpbase)
            >= (int)sizeof(tmpl)) {
            die("temporary directory path is too long");
        }
        if (!mkdtemp(tmpl)) die("cannot create temporary directory");
        work = xstrdup(tmpl);
    }

    char *old_tree = join_path(work, "old");
    char *new_tree = join_path(work, "new");
    mkdir_p(old_tree);
    mkdir_p(new_tree);
    if (dl_extract_image(old_image, old_tree) != 0) {
        die("cannot extract image %s", old_image);
    }
    if (dl_extract_image(new_image, new_tree) != 0) {
        die("cannot extract image %s", new_image);
    }

    strlist_t old_files = {0};
    strlist_t new_files = {0};
    if (scan_tree_files(old_tree, &old_files) != 0) {
        die("cannot scan %s", old_tree);
    }
    if (scan_tree_files(new_tree, &new_files) != 0) {
        die("cannot scan %s", new_tree);
    }
    sl_sort(&old_files);
    sl_sort(&new_files);

    int nentries = 0;
    entry_t *entries = classify(&old_files, &new_files, &nentries);

    /* Version file is replaced by the update version. */
    if (entry_index_of_path(entries, nentries, VERSION_REL) < 0) {
        entry_t *ne =
            xrealloc(entries, sizeof(entry_t) * (size_t)(nentries + 1));
        entries = ne;
        entries[nentries].path = xstrdup(VERSION_REL);
        entries[nentries].action = xstrdup("replace");
        entries[nentries].status = xstrdup("pending");
        entries[nentries].backup = NULL;
        nentries++;
    }
    if (nentries > 1) {
        qsort(entries, (size_t)nentries, sizeof(entry_t), entry_cmp);
    }

    journal_t journal;
    journal.previous_version = xstrdup(old_manifest.release);
    journal.target_version = xstrdup(new_manifest.release);
    journal.update_id = xstrdup(new_manifest.release);
    char *stage = xstrdup("backup");
    journal.stage = stage;
    journal.files = entries;
    journal.nfiles = nentries;

    write_journal(work, &journal);

    /* Stage: backup critical boot components (files scheduled for replace). */
    char *backup_dir = join_path(work, "backup");
    for (int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        if (strcmp(e->action, "replace") != 0) continue;
        if (!list_contains(&old_files, e->path)) continue;
        char *src = join_path(old_tree, e->path);
        char *dst = join_path(backup_dir, e->path);
        ensure_parent_of(dst);
        copy_file(src, dst);
        e->backup = dst;
        free(src);
    }
    for (int i = 0; i < nentries; i++) {
        if (strcmp(entries[i].action, "replace") == 0) {
            free(entries[i].status);
            entries[i].status = xstrdup("done");
        }
    }
    free(backup_dir);
    free(stage);
    stage = xstrdup("apply");
    journal.stage = stage;
    write_journal(work, &journal);

    /* Stage: apply file replacements / removals. */
    for (int i = 0; i < nentries; i++) {
        entry_t *e = &entries[i];
        char *dst = join_path(old_tree, e->path);
        if (strcmp(e->action, "replace") == 0) {
            if (list_contains(&new_files, e->path)) {
                char *src = join_path(new_tree, e->path);
                ensure_parent_of(dst);
                copy_file(src, dst);
                free(src);
            }
        } else if (strcmp(e->action, "remove") == 0) {
            if (path_exists(dst)) remove_path(dst);
        }
        free(dst);
    }
    /* Version file. */
    {
        char *src = join_path(new_tree, VERSION_REL);
        char *dst = join_path(old_tree, VERSION_REL);
        ensure_parent_of(dst);
        copy_file(src, dst);
        free(src);
        free(dst);
    }
    free(stage);
    stage = xstrdup("verify");
    journal.stage = stage;
    write_journal(work, &journal);

    /* Build and verify the resulting image from the updated tree. */
    char *rel = xmalloc(strlen("axiomeOS-") + strlen(new_manifest.release) +
                        strlen(".aximage") + 1);
    sprintf(rel, "axiomeOS-%s.aximage", new_manifest.release);
    char *result = join_path(work, rel);
    free(rel);
    if (dl_build_image(old_tree, result) != 0) {
        die("cannot build image %s", result);
    }
    if (dl_verify_image(result, NULL) != 0) {
        die("image %s is not a valid image", result);
    }
    for (int i = 0; i < nentries; i++) {
        free(entries[i].status);
        entries[i].status = xstrdup("done");
    }
    free(stage);
    stage = xstrdup("done");
    journal.stage = stage;
    write_journal(work, &journal);

    printf("axupdate: applied %s -> %s\n",
           old_manifest.release, new_manifest.release);
    printf("axupdate: result image written to %s\n", result);
    {
        char *jpath = join_path(work, JOURNAL_NAME);
        printf("axupdate: journal written to %s\n", jpath);
        free(jpath);
    }

    /* Cleanup. */
    entries_free(entries, nentries);
    sl_free(&old_files);
    sl_free(&new_files);
    free(old_tree);
    free(new_tree);
    free(work);
    free(result);
    dl_manifest_free(&old_manifest);
    dl_manifest_free(&new_manifest);
    free(stage);
    free(journal.previous_version);
    free(journal.target_version);
    free(journal.update_id);
    return 0;
}

static int cmd_recover(const char *work)
{
    char *jpath = join_path(work, JOURNAL_NAME);
    struct stat st;
    if (stat(jpath, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("axupdate: no journal found in %s\n", work);
        free(jpath);
        return 1;
    }
    size_t len = 0;
    char *text = read_whole_file(jpath, &len);
    json_value_t *root = NULL;
    if (json_parse(text, &root) != 0 || !root || root->type != JSON_OBJECT) {
        die("journal %s is not valid JSON", jpath);
    }
    journal_t j;
    memset(&j, 0, sizeof(j));
    j.previous_version = xstrdup(jreq_string(root, "previous_version"));
    j.target_version = xstrdup(jreq_string(root, "target_version"));
    j.update_id = xstrdup(jreq_string(root, "update_id"));
    {
        json_value_t *stv = jobj_get(root, "stage");
        if (stv && stv->type == JSON_STRING) j.stage = xstrdup(stv->string);
        else j.stage = xstrdup("done");
    }
    json_value_t *fv = jobj_get(root, "files");
    if (!fv || fv->type != JSON_ARRAY) {
        die("journal %s: missing files array", jpath);
    }
    j.files = xmalloc(sizeof(entry_t) * (size_t)(fv->n > 0 ? fv->n : 1));
    j.nfiles = 0;
    for (int i = 0; i < fv->n; i++) {
        json_value_t *it = fv->items[i];
        if (!it || it->type != JSON_OBJECT) {
            die("journal %s: file entry must be an object", jpath);
        }
        entry_t e;
        e.path = xstrdup(jreq_string(it, "path"));
        e.action = xstrdup(jreq_string(it, "action"));
        e.status = xstrdup(jreq_string(it, "status"));
        e.backup = jbackup_field(it);
        if (e.backup) e.backup = xstrdup(e.backup);
        j.files[j.nfiles++] = e;
    }
    json_free(root);
    free(text);

    char *old_tree = join_path(work, "old");
    if (stat(old_tree, &st) != 0 || !S_ISDIR(st.st_mode)) {
        printf("axupdate: recovery needs the extracted old tree in %s\n",
               old_tree);
        free(old_tree);
        free(jpath);
        entries_free(j.files, j.nfiles);
        free(j.previous_version);
        free(j.target_version);
        free(j.update_id);
        free(j.stage);
        return 1;
    }
    for (int i = 0; i < j.nfiles; i++) {
        entry_t *e = &j.files[i];
        if (strcmp(e->status, "done") == 0) continue;
        char *dst = join_path(old_tree, e->path);
        if (strcmp(e->action, "replace") == 0) {
            if (e->backup && is_file_path(e->backup)) {
                ensure_parent_of(dst);
                copy_file(e->backup, dst);
            } else if (path_exists(dst)) {
                remove_path(dst);
            }
        } else if (strcmp(e->action, "remove") == 0) {
            if (path_exists(dst)) remove_path(dst);
        }
        free(dst);
        free(e->status);
        e->status = xstrdup("done");
    }
    free(old_tree);
    free(jpath);
    free(j.stage);
    j.stage = xstrdup("done");
    write_journal(work, &j);
    entries_free(j.files, j.nfiles);
    free(j.previous_version);
    free(j.target_version);
    free(j.update_id);
    free(j.stage);
    printf("axupdate: recovery completed for %s\n", work);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        die("usage: axupdate verify IMAGE | check IMAGE [IMAGE ...] | "
            "apply OLD NEW [--work DIR] | recover --work DIR");
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "verify") == 0) {
        if (argc != 3) die("verify requires exactly one image argument");
        return cmd_verify(argv[2]);
    }
    if (strcmp(cmd, "check") == 0) {
        if (argc < 3) die("check requires at least one image argument");
        return cmd_check(argc - 2, argv + 2);
    }
    if (strcmp(cmd, "apply") == 0) {
        if (argc < 4) die("apply requires OLD_IMAGE and NEW_IMAGE");
        const char *old_image = argv[2];
        const char *new_image = argv[3];
        const char *work = NULL;
        for (int i = 4; i < argc; i++) {
            if (strcmp(argv[i], "--work") == 0) {
                if (i + 1 >= argc) die("--work requires a directory argument");
                work = argv[++i];
            } else if (strncmp(argv[i], "--work=", 7) == 0) {
                work = argv[i] + 7;
            } else {
                die("unexpected argument %s", argv[i]);
            }
        }
        return cmd_apply(old_image, new_image, work);
    }
    if (strcmp(cmd, "recover") == 0) {
        const char *work = NULL;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--work") == 0) {
                if (i + 1 >= argc) die("--work requires a directory argument");
                work = argv[++i];
            } else if (strncmp(argv[i], "--work=", 7) == 0) {
                work = argv[i] + 7;
            } else {
                die("unexpected argument %s", argv[i]);
            }
        }
        if (!work) die("recover requires --work DIR");
        return cmd_recover(work);
    }
    die("unknown command %s", cmd);
    return 1;
}
