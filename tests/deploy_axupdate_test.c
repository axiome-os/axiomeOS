/* Host-side tests for the axupdate commands. */
#define _GNU_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "deploy_stage.h"
#include "deploylib.h"
#include "tar.h"

#ifndef DEPLOY_AXUPDATE_BIN
#define DEPLOY_AXUPDATE_BIN "build/deploy/axupdate"
#endif

static int run_system(const char *cmd)
{
    int rc = system(cmd);
    if (rc < 0) return -1;
    if (!WIFEXITED(rc)) return -1;
    return WEXITSTATUS(rc);
}

#define TEST_TRACK_MAX 512
static char *g_tracked_paths[TEST_TRACK_MAX];
static int g_tracked_count = 0;

static void track_path(char *p)
{
    if (p && g_tracked_count < TEST_TRACK_MAX) {
        g_tracked_paths[g_tracked_count++] = p;
    }
}

static void tracked_free_all(void)
{
    for (int i = 0; i < g_tracked_count; i++) free(g_tracked_paths[i]);
    g_tracked_count = 0;
}

static char *path_join(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *r = (char *)malloc(n);
    if (!r) return NULL;
    snprintf(r, n, "%s/%s", a, b);
    track_path(r);
    return r;
}

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int read_file_to(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    int truncated = (n == cap - 1);
    buf[n] = '\0';
    fclose(f);
    if (truncated) return -1;
    return 0;
}

static int write_file(const char *path, const char *data)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = strlen(data);
    if (n > 0 && fwrite(data, 1, n, f) != n) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) return -1;
    return 0;
}

/* Replace every "\"status\": \"done\"" with
 * "\"status\": \"pending\"" (used to simulate an interrupted update). */
static char *journal_pending_text(const char *text)
{
    const char *from = "\"status\": \"done\"";
    const char *to = "\"status\": \"pending\"";
    size_t tlen = strlen(to);
    size_t n = strlen(text);
    char *out = (char *)malloc(2 * n + tlen + 1);
    if (!out) return NULL;
    char *w = out;
    const char *p = text;
    const char *end = text + n;
    while (p < end) {
        const char *hit = strstr(p, from);
        if (!hit) {
            size_t r = (size_t)(end - p);
            memcpy(w, p, r);
            w += r;
            break;
        }
        size_t pre = (size_t)(hit - p);
        memcpy(w, p, pre);
        w += pre;
        memcpy(w, to, tlen);
        w += tlen;
        p = hit + strlen(from);
    }
    *w = '\0';
    return out;
}

static char *test_base(const char *tag)
{
    /* mkdtemp returns a pointer into tmpl, so tmpl must outlive the call */
    char *tmpl = (char *)malloc(160);
    if (!tmpl) return NULL;
    int n = snprintf(tmpl, 160, "/tmp/opencode/deploy_axupdate_%s_XXXXXX", tag);
    if (n < 0 || (size_t)n >= 160) { free(tmpl); return NULL; }
    char *r = mkdtemp(tmpl);
    track_path(r);
    return r;
}

/* Overwrite the new image's changed files (release 0.2.0 with
 * boot/kernel.elf, boot/axboot.efi replaced and init extended). */
static int stage_new_update(char *new_root)
{
    if (stage_add_file(new_root, "boot/kernel.elf", "kernel-0.2.0") != 0) return -1;
    if (stage_add_file(new_root, "boot/axboot.efi", "axboot-0.2.0") != 0) return -1;
    if (stage_add_file(new_root, "system/Binaries/init", "init-0.2.0\n") != 0) return -1;
    return 0;
}

static void t_apply_preserves_user_data(void)
{
    char *base = test_base("preserve");
    CHECK(base != NULL);
    if (!base) return;
    char *old_root = path_join(base, "old");
    CHECK(stage_default(old_root, "0.1.0", NULL) == 0);
    char *old_img = path_join(base, "old.aximage");
    CHECK(dl_build_image(old_root, old_img) == 0);
    char *new_root = path_join(base, "new");
    CHECK(stage_default(new_root, "0.2.0", "0.1.0") == 0);
    CHECK(stage_new_update(new_root) == 0);
    char *new_img = path_join(base, "new.aximage");
    CHECK(dl_build_image(new_root, new_img) == 0);

    char *work = path_join(base, "work");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "%s apply %s %s --work %s",
             DEPLOY_AXUPDATE_BIN, old_img, new_img, work);
    CHECK(run_system(cmd) == 0);

    char *result = path_join(work, "axiomeOS-0.2.0.aximage");
    CHECK(file_exists(result));
    char *jpath = path_join(work, "update.journal");
    CHECK(file_exists(jpath));
    CHECK(is_dir(path_join(work, "backup")));

    /* extract the result image and check file contents */
    char *xdir = path_join(work, "xdir");
    CHECK(mkdir(xdir, 0755) == 0);
    CHECK(dl_extract_image(result, xdir) == 0);
    char *p = path_join(xdir, "boot/kernel.elf");
    char buf[256];
    CHECK(read_file_to(p, buf, sizeof(buf)) == 0);
    CHECK_STR(buf, "kernel-0.2.0");
    p = path_join(xdir, "boot/axboot.efi");
    CHECK(read_file_to(p, buf, sizeof(buf)) == 0);
    CHECK_STR(buf, "axboot-0.2.0");
    p = path_join(xdir, "system/Binaries/init");
    CHECK(read_file_to(p, buf, sizeof(buf)) == 0);
    CHECK_STR(buf, "init-0.2.0\n");
    /* System/Configuration and System/Variable are preserved from the
     * old image (they are not replaced by the update). */
    p = path_join(xdir, "system/System/Configuration/axiome-init.conf");
    CHECK(read_file_to(p, buf, sizeof(buf)) == 0);
    CHECK_STR(buf, "key=0.1.0\n");
    p = path_join(xdir, "system/System/Variable/log/kernel.log");
    CHECK(read_file_to(p, buf, sizeof(buf)) == 0);
    CHECK_STR(buf, "kernel log\n");
    /* journal */
    char jbuf[4096];
    CHECK(read_file_to(jpath, jbuf, sizeof(jbuf)) == 0);
    CHECK(strstr(jbuf, "\"target_version\": \"0.2.0\"") != NULL);
    CHECK(strstr(jbuf, "\"stage\": \"done\"") != NULL);
}

static void t_apply_removes_missing_files(void)
{
    char *base = test_base("removes");
    CHECK(base != NULL);
    if (!base) return;
    char *old_root = path_join(base, "old");
    CHECK(stage_default(old_root, "0.1.0", NULL) == 0);
    CHECK(stage_add_file(old_root, "system/System/Extensions/hello.kxt", "extra") == 0);
    char *old_img = path_join(base, "old.aximage");
    CHECK(dl_build_image(old_root, old_img) == 0);
    char *new_root = path_join(base, "new");
    CHECK(stage_default(new_root, "0.2.0", "0.1.0") == 0);
    char *new_img = path_join(base, "new.aximage");
    CHECK(dl_build_image(new_root, new_img) == 0);

    char *work = path_join(base, "work");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "%s apply %s %s --work %s",
             DEPLOY_AXUPDATE_BIN, old_img, new_img, work);
    CHECK(run_system(cmd) == 0);

    char *result = path_join(work, "axiomeOS-0.2.0.aximage");
    CHECK(file_exists(result));
    tar_t *t = NULL;
    CHECK(tar_read(result, &t) == 0);
    int found = 0;
    if (t) {
        for (int i = 0; i < t->n; i++) {
            if (strcmp(t->entries[i].name, "system/System/Extensions/hello.kxt") == 0) {
                found = 1;
                break;
            }
        }
        tar_free(t);
    }
    CHECK(found == 0);

    char *jpath = path_join(work, "update.journal");
    char buf[4096];
    CHECK(read_file_to(jpath, buf, sizeof(buf)) == 0);
    CHECK(strstr(buf, "system/System/Extensions/hello.kxt") != NULL);
    CHECK(strstr(buf, "\"action\": \"remove\"") != NULL);
}

/* Patch the minimum_deploy_version in the manifest.json tar member of
 * img (from -> to) and write the result to out_path. */
static int patch_manifest_minimum(const char *img, const char *from,
                                  const char *to, const char *out_path)
{
    tar_t *t = NULL;
    if (tar_read(img, &t) != 0) return -1;
    tar_entry_t *mf = NULL;
    for (int i = 0; i < t->n; i++) {
        if (strcmp(t->entries[i].name, "manifest.json") == 0) {
            mf = &t->entries[i];
            break;
        }
    }
    if (!mf || mf->data == NULL || mf->size == 0) {
        tar_free(t);
        return -1;
    }
    char *text = (char *)malloc(mf->size + 1);
    if (!text) { tar_free(t); return -1; }
    memcpy(text, mf->data, mf->size);
    text[mf->size] = '\0';
    char pat[128];
    char rep[128];
    if (snprintf(pat, sizeof(pat),
                 "\"minimum_deploy_version\": \"%s\"", from) >= (int)sizeof(pat) ||
        snprintf(rep, sizeof(rep),
                 "\"minimum_deploy_version\": \"%s\"", to) >= (int)sizeof(rep)) {
        free(text);
        tar_free(t);
        return -1;
    }
    char *hit = strstr(text, pat);
    if (!hit) { free(text); tar_free(t); return -1; }
    if (strlen(rep) > strlen(pat)) { free(text); tar_free(t); return -1; }
    *hit = '\0';
    strcpy(hit, rep);
    free(mf->data);
    mf->data = (uint8_t *)text;
    mf->size = strlen(text);
    if (tar_write(out_path, t) != 0) {
        tar_free(t);
        return -1;
    }
    tar_free(t);
    return 0;
}

static void t_apply_rejects_old_release(void)
{
    char *base = test_base("reject");
    CHECK(base != NULL);
    if (!base) return;
    char *old_root = path_join(base, "old");
    CHECK(stage_default(old_root, "0.1.0", NULL) == 0);
    char *old_img = path_join(base, "old.aximage");
    CHECK(dl_build_image(old_root, old_img) == 0);
    char *new_root = path_join(base, "new");
    CHECK(stage_default(new_root, "0.2.0", "0.1.0") == 0);
    char *new_img = path_join(base, "new.aximage");
    CHECK(dl_build_image(new_root, new_img) == 0);

    /* patch the update manifest so its minimum exceeds the installed
     * release, then re-tar the image with the patched manifest. */
    char *bad_img = path_join(base, "bad.aximage");
    CHECK(bad_img != NULL);
    if (bad_img) {
        CHECK(patch_manifest_minimum(new_img, "0.1.0", "9.9.9", bad_img) == 0);
    }

    char *work = path_join(base, "work");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "%s apply %s %s --work %s",
             DEPLOY_AXUPDATE_BIN, old_img, bad_img, work);
    CHECK(run_system(cmd) != 0);
}

static void t_recover(void)
{
    char *base = test_base("recover");
    CHECK(base != NULL);
    if (!base) return;
    char *old_root = path_join(base, "old");
    CHECK(stage_default(old_root, "0.1.0", NULL) == 0);
    char *old_img = path_join(base, "old.aximage");
    CHECK(dl_build_image(old_root, old_img) == 0);
    char *new_root = path_join(base, "new");
    CHECK(stage_default(new_root, "0.2.0", "0.1.0") == 0);
    CHECK(stage_new_update(new_root) == 0);
    char *new_img = path_join(base, "new.aximage");
    CHECK(dl_build_image(new_root, new_img) == 0);

    char *work = path_join(base, "work");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "%s apply %s %s --work %s",
             DEPLOY_AXUPDATE_BIN, old_img, new_img, work);
    CHECK(run_system(cmd) == 0);

    /* simulate an interrupted update: mark applied files pending again */
    char *jpath = path_join(work, "update.journal");
    char buf[4096];
    CHECK(read_file_to(jpath, buf, sizeof(buf)) == 0);
    char *jnew = journal_pending_text(buf);
    CHECK(jnew != NULL);
    CHECK(write_file(jpath, jnew) == 0);
    free(jnew);

    /* drop the new content from the old tree */
    char *olddir = path_join(work, "old");
    char *kernelpath = path_join(olddir, "boot/kernel.elf");
    CHECK(remove(kernelpath) == 0);

    snprintf(cmd, sizeof(cmd), "%s recover --work %s",
             DEPLOY_AXUPDATE_BIN, work);
    CHECK(run_system(cmd) == 0);

    /* the backed-up previous version must be restored */
    char kbuf[256];
    CHECK(read_file_to(kernelpath, kbuf, sizeof(kbuf)) == 0);
    CHECK_STR(kbuf, "kernel-0.1.0");
    CHECK(read_file_to(jpath, buf, sizeof(buf)) == 0);
    CHECK(strstr(buf, "\"stage\": \"done\"") != NULL);
}

int main(void)
{
    t_apply_preserves_user_data();
    t_apply_removes_missing_files();
    t_apply_rejects_old_release();
    t_recover();
    tracked_free_all();
    TEST_REPORT("deploy_axupdate");
}
