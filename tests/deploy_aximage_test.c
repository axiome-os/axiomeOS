/* Host-side tests for the C .aximage implementation (deploylib). */
#define _GNU_SOURCE
#include "test_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "deploylib.h"
#include "tar.h"
#include "deploy_stage.h"

#ifndef DEPLOY_AXIMAGE_BIN
#define DEPLOY_AXIMAGE_BIN "build/deploy/aximage"
#endif

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

static void make_staging(const char *root)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/boot", root);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/system", root);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/system/Binaries", root);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/metadata", root);
    mkdir(path, 0755);
    const char *manifest =
        "{\n"
        "  \"architecture\": \"x86_64\",\n"
        "  \"boot_mode\": \"uefi\",\n"
        "  \"components\": [\n"
        "    \"bootloader\",\n"
        "    \"kernel\",\n"
        "    \"system\"\n"
        "  ],\n"
        "  \"distribution\": \"axiomeOS\",\n"
        "  \"format_version\": 1,\n"
        "  \"filesystem\": \"axfs2\",\n"
        "  \"minimum_deploy_version\": \"0.1.0\",\n"
        "  \"release\": \"0.1.0\"\n"
        "}\n";
    snprintf(path, sizeof(path), "%s/manifest.json", root);
    write_file(path, manifest, strlen(manifest));
    snprintf(path, sizeof(path), "%s/metadata/version", root);
    write_file(path, "0.1.0\n", 6);
    const char *k = "kernel-0.1.0";
    snprintf(path, sizeof(path), "%s/boot/kernel.elf", root);
    write_file(path, k, strlen(k));
    const char *i = "#!/bin/sh\n";
    snprintf(path, sizeof(path), "%s/system/Binaries/init", root);
    write_file(path, i, strlen(i));
}

static int run_system(const char *cmd)
{
    int rc = system(cmd);
    if (rc < 0) return -1;
    if (!WIFEXITED(rc)) return -1;
    return WEXITSTATUS(rc);
}

int main(void)
{
    CHECK(dl_safe_member_name("boot/x") == 1);
    CHECK(dl_safe_member_name("a/b/c") == 1);
    CHECK(dl_safe_member_name("/abs") == 0);
    CHECK(dl_safe_member_name("a/../b") == 0);
    CHECK(dl_safe_member_name("a//b") == 0);
    CHECK(dl_safe_member_name("") == 0);
    CHECK(dl_version_at_least("0.2.0", "0.1.0") == 1);
    CHECK(dl_version_at_least("0.1.0", "0.2.0") == 0);
    CHECK(dl_version_at_least("0.1.0", "0.1.0") == 1);

    char digest[65];
    dl_sha256_hex((const uint8_t *)"abc", 3, digest);
    CHECK_STR(digest,
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    /* build an image from a staging tree */
    char tmpl[] = "/tmp/opencode/deploy_test_XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL);
    make_staging(root);
    char img[512];
    snprintf(img, sizeof(img), "%s/test.aximage", root);
    CHECK(dl_build_image(root, img) == 0);
    dep_manifest_t m;
    memset(&m, 0, sizeof(m));
    CHECK(dl_verify_image(img, &m) == 0);
    CHECK_STR(m.release, "0.1.0");
    CHECK(m.nchecksums == 3);
    dl_manifest_free(&m);

    /* extract and verify contents */
    char dest[] = "/tmp/opencode/deploy_extract_XXXXXX";
    char *d = mkdtemp(dest);
    CHECK(d != NULL);
    CHECK(dl_extract_image(img, d) == 0);
    char path[512];
    snprintf(path, sizeof(path), "%s/boot/kernel.elf", d);
    uint8_t buf[64];
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        CHECK(n == 12);
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s/metadata/version", d);
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        char v[16];
        size_t n = fread(v, 1, 15, f);
        CHECK(n == 6);
        CHECK_MEM(v, "0.1.0\n", 6);
        fclose(f);
    }

    /* build an image from a stage_default staging tree */
    char sroot[512];
    snprintf(sroot, sizeof(sroot), "%s/stage", root);
    CHECK(stage_default(sroot, "0.1.0", NULL) == 0);
    char simg[512];
    snprintf(simg, sizeof(simg), "%s/stage.aximage", root);
    CHECK(dl_build_image(sroot, simg) == 0);

    /* CLI: build and verify via the aximage binary */
    {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd), "%s build --root %s --output %s",
                 DEPLOY_AXIMAGE_BIN, root, img);
        CHECK(run_system(cmd) == 0);
        snprintf(cmd, sizeof(cmd), "%s verify %s", DEPLOY_AXIMAGE_BIN, img);
        CHECK(run_system(cmd) == 0);
    }

    /* verify must reject a checksum mismatch */
    {
        char bad[512];
        snprintf(bad, sizeof(bad), "%s/bad-checksum.aximage", root);
        tar_t *t = NULL;
        CHECK(tar_read(simg, &t) == 0);
        if (t) {
            tar_entry_t *k = NULL;
            for (int i = 0; i < t->n; i++) {
                if (strcmp(t->entries[i].name, "boot/kernel.elf") == 0) {
                    k = &t->entries[i];
                    break;
                }
            }
            CHECK(k != NULL);
            if (k && k->data) {
                uint8_t *nd = (uint8_t *)realloc(k->data, k->size + 1);
                CHECK(nd != NULL);
                if (nd) {
                    k->data = nd;
                    k->data[k->size] = 'X';
                    k->size++;
                }
            }
            CHECK(tar_write(bad, t) == 0);
            tar_free(t);
        }
        CHECK(dl_verify_image(bad, NULL) != 0);
    }

    /* verify must reject an unsafe member name */
    {
        char bad[512];
        snprintf(bad, sizeof(bad), "%s/bad-unsafe.aximage", root);
        tar_t *t = NULL;
        CHECK(tar_read(simg, &t) == 0);
        if (t) {
            tar_entry_t *e = (tar_entry_t *)calloc(1, sizeof(*e));
            CHECK(e != NULL);
            if (e) {
                e->name = (char *)malloc(16);
                CHECK(e->name != NULL);
                if (e->name) {
                    strcpy(e->name, "../evil");
                    e->data = NULL;
                    e->size = 0;
                    e->is_dir = 0;
                    tar_entry_t *ne = (tar_entry_t *)realloc(t->entries,
                        (size_t)(t->n + 1) * sizeof(t->entries[0]));
                    CHECK(ne != NULL);
                    if (ne) {
                        t->entries = ne;
                        t->entries[t->n++] = *e;
                        free(e);
                    } else {
                        free(e->name);
                        free(e);
                    }
                } else {
                    free(e);
                }
            }
            CHECK(tar_write(bad, t) == 0);
            tar_free(t);
        }
        CHECK(dl_verify_image(bad, NULL) != 0);
    }

    TEST_REPORT("deploy_aximage");
}
