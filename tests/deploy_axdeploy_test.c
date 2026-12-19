/* Host-side tests for the axdeploy install command. */
#define _GNU_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "deploy_stage.h"
#include "deploylib.h"
#include "gpt.h"

#ifndef DEPLOY_AXDEPLOY_BIN
#define DEPLOY_AXDEPLOY_BIN "build/deploy/axdeploy"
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

static int str_ci_eq(const char *a, const char *b)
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

static int extract_partition_file(const char *target, uint64_t first_lba,
                                  uint64_t last_lba, const char *out_path)
{
    FILE *f = fopen(target, "rb");
    if (!f) return -1;
    size_t bytes = (size_t)((last_lba - first_lba + 1) * GPT_SECTOR);
    uint8_t *buf = (uint8_t *)malloc(bytes > 0 ? bytes : 1);
    if (!buf) { fclose(f); return -1; }
    if (fseek(f, (long)(first_lba * GPT_SECTOR), SEEK_SET) != 0 ||
        fread(buf, 1, bytes, f) != bytes) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);
    FILE *o = fopen(out_path, "wb");
    if (!o) { free(buf); return -1; }
    int ok = (bytes == 0) || (fwrite(buf, 1, bytes, o) == bytes);
    if (fclose(o) != 0) ok = 0;
    free(buf);
    return ok ? 0 : -1;
}

static void t_axdeploy_install(char *base)
{
    char cmd[1024];

    /* list-disks */
    snprintf(cmd, sizeof(cmd), "%s list-disks", DEPLOY_AXDEPLOY_BIN);
    CHECK(run_system(cmd) == 0);

    /* build an image from a staging tree */
    char *root = path_join(base, "root");
    CHECK(stage_default(root, "0.1.0", NULL) == 0);
    char *image = path_join(base, "image.aximage");
    CHECK(dl_build_image(root, image) == 0);
    snprintf(cmd, sizeof(cmd), "%s verify %s", DEPLOY_AXDEPLOY_BIN, image);
    CHECK(run_system(cmd) == 0);

    /* install */
    char *target = path_join(base, "disk.img");
    snprintf(cmd, sizeof(cmd),
             "%s install --image %s --target %s --yes --mkfs-axfs2 build/kernel/mkfs_axfs2",
             DEPLOY_AXDEPLOY_BIN, image, target);
    CHECK(run_system(cmd) == 0);

    /* inspect the resulting GPT */
    gpt_table_t g;
    memset(&g, 0, sizeof(g));
    CHECK(gpt_read(target, &g) == 0);
    CHECK(g.npartitions == 2);
    if (g.npartitions == 2) {
        CHECK(str_ci_eq(g.partitions[0].type,
                        "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"));
        CHECK(g.partitions[0].first_lba == 2048);
        CHECK(g.partitions[0].last_lba == 131071);
        CHECK(str_ci_eq(g.partitions[1].type,
                        "7c3a9f1b-2d4e-4f5a-9b6c-8d7e6f5a4b3c"));
        CHECK(g.partitions[1].first_lba == 131072);
    }

    /* extract the ESP partition and inspect it with mdir */
    if (g.npartitions == 2) {
        uint64_t esp_first = g.partitions[0].first_lba;
        uint64_t esp_last = g.partitions[0].last_lba;
        uint64_t sys_first = g.partitions[1].first_lba;
        char *esp_path = path_join(base, "esp.img");
        CHECK(esp_path != NULL);
        if (esp_path) {
            CHECK(extract_partition_file(target, esp_first, esp_last,
                                          esp_path) == 0);
            static const char *const dirs[] = {"/", "/axiomeOS", "/EFI/BOOT"};
            static const char *const needles[] = {"kernel", "axboot",
                                                   "BOOTX64"};
            for (int i = 0; i < 3; i++) {
                char outpath[512];
                snprintf(outpath, sizeof(outpath), "%s/mdir%d.txt", base, i);
                snprintf(cmd, sizeof(cmd), "mdir -i %s %s > %s 2>&1",
                         esp_path, dirs[i], outpath);
                CHECK(run_system(cmd) == 0);
                char buf[512];
                CHECK(read_file_to(outpath, buf, sizeof(buf)) == 0);
                CHECK(strstr(buf, needles[i]) != NULL);
            }
        }
        /* the system partition starts with the axfs2 magic */
        FILE *f = fopen(target, "rb");
        CHECK(f != NULL);
        if (f) {
            uint8_t magic[8];
            CHECK(fseek(f, (long)(sys_first * GPT_SECTOR), SEEK_SET) == 0);
            CHECK(fread(magic, 1, 8, f) == 8);
            CHECK(memcmp(magic, "AXFS2", 5) == 0);
            fclose(f);
        }
    }
    gpt_free(&g);

    /* inspect the target */
    snprintf(cmd, sizeof(cmd), "%s inspect %s", DEPLOY_AXDEPLOY_BIN, target);
    CHECK(run_system(cmd) == 0);
}

/* Check that cmd is available: either a path containing a slash, or a
 * name found in PATH. */
static int tool_available(const char *cmd)
{
    if (!cmd || !*cmd) return 0;
    if (strchr(cmd, '/')) return access(cmd, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/bin:/usr/bin";
    char buf[512];
    const char *p = path;
    while (*p) {
        const char *q = strchr(p, ':');
        size_t n = q ? (size_t)(q - p) : strlen(p);
        if (n + 1 + strlen(cmd) + 1 > sizeof(buf)) break;
        snprintf(buf, sizeof(buf), "%.*s/%s", (int)n, p, cmd);
        if (access(buf, X_OK) == 0) return 1;
        if (!q) break;
        p = q + 1;
    }
    return 0;
}

int main(void)
{
    if (!tool_available("mkfs.vfat") || !tool_available("mcopy") ||
        !tool_available("mmd") ||
        access("build/kernel/mkfs_axfs2", X_OK) != 0) {
        printf("SKIP install\n");
        return 0;
    }
    char tmpl[] = "/tmp/opencode/deploy_axdeploy_XXXXXX";
    char *base = mkdtemp(tmpl);
    CHECK(base != NULL);
    if (base) {
        t_axdeploy_install(base);
    }
    tracked_free_all();
    TEST_REPORT("deploy_axdeploy");
}
