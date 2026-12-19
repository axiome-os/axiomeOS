/* Host-side tests for the axinstaller staging tool. */
#define _GNU_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "deploy_stage.h"
#include "deploylib.h"

#ifndef DEPLOY_AXINSTALLER_BIN
#define DEPLOY_AXINSTALLER_BIN "build/deploy/axinstaller"
#endif

static int run_system(const char *cmd)
{
    int rc = system(cmd);
    if (rc < 0) return -1;
    if (!WIFEXITED(rc)) return -1;
    return WEXITSTATUS(rc);
}

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int write_file(const char *path, const char *data)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = strlen(data);
    if (n && fwrite(data, 1, n, f) != n) { fclose(f); return -1; }
    if (fclose(f) != 0) return -1;
    return 0;
}

/* Compare the contents of two files. Returns 1 if equal. */
static int file_equals(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb");
    FILE *fb = fopen(b, "rb");
    if (!fa || !fb) return 0;
    char ba[512], bb[512];
    size_t na = fread(ba, 1, sizeof(ba) - 1, fa);
    size_t nb = fread(bb, 1, sizeof(bb) - 1, fb);
    ba[na] = '\0';
    bb[nb] = '\0';
    int eq = (na == nb) && (memcmp(ba, bb, na) == 0);
    fclose(fa);
    fclose(fb);
    return eq;
}

int main(void)
{
    char tmpl[] = "/tmp/opencode/axinstaller_test_XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL);

    /* Build a valid .aximage from a staging tree. */
    char sroot[512];
    snprintf(sroot, sizeof(sroot), "%s/stage", root);
    CHECK(stage_default(sroot, "0.1.0", NULL) == 0);
    char img[512];
    snprintf(img, sizeof(img), "%s/test.aximage", root);
    CHECK(dl_build_image(sroot, img) == 0);

    /* Fake tool inputs. */
    char axdeploy[512], axupdate[512], boot[512];
    snprintf(axdeploy, sizeof(axdeploy), "%s/axdeploy", root);
    snprintf(axupdate, sizeof(axupdate), "%s/axupdate", root);
    snprintf(boot, sizeof(boot), "%s/boot.img", root);
    CHECK(write_file(axdeploy, "fake axdeploy\n") == 0);
    CHECK(write_file(axupdate, "fake axupdate\n") == 0);
    CHECK(write_file(boot, "fake boot image\n") == 0);

    /* Stage the media tree. */
    char outdir[512];
    snprintf(outdir, sizeof(outdir), "%s/out", root);
    char cmd[4096];
    snprintf(cmd, sizeof(cmd),
             "%s stage --image %s --boot-image %s --axdeploy %s "
             "--axupdate %s --output %s",
             DEPLOY_AXINSTALLER_BIN, img, boot, axdeploy, axupdate, outdir);
    CHECK(run_system(cmd) == 0);

    /* Layout: esp.img, axiomeOS/installer/axdeploy,
     * axiomeOS/images/axiomeOS.aximage, recovery/axupdate. */
    char p[1024];
    snprintf(p, sizeof(p), "%s/esp.img", outdir);
    CHECK(file_exists(p));
    CHECK(file_equals(p, boot));
    snprintf(p, sizeof(p), "%s/axiomeOS/installer/axdeploy", outdir);
    CHECK(file_exists(p));
    CHECK(file_equals(p, axdeploy));
    snprintf(p, sizeof(p), "%s/axiomeOS/images/axiomeOS.aximage", outdir);
    CHECK(file_exists(p));
    CHECK(file_equals(p, img));
    {
        dep_manifest_t m;
        memset(&m, 0, sizeof(m));
        CHECK(dl_verify_image(p, &m) == 0);
        dl_manifest_free(&m);
    }
    snprintf(p, sizeof(p), "%s/recovery/axupdate", outdir);
    CHECK(file_exists(p));
    CHECK(file_equals(p, axupdate));

    /* An invalid image must be rejected. */
    char badimg[512];
    snprintf(badimg, sizeof(badimg), "%s/bad.aximage", root);
    CHECK(write_file(badimg, "not an image\n") == 0);
    char badcmd[4096];
    snprintf(badcmd, sizeof(badcmd),
             "%s stage --image %s --boot-image %s --axdeploy %s "
             "--axupdate %s --output %s",
             DEPLOY_AXINSTALLER_BIN, badimg, boot, axdeploy, axupdate, outdir);
    CHECK(run_system(badcmd) != 0);

    TEST_REPORT("deploy_axinstaller");
}
