/* deploy_stage.h - shared staging-tree helpers for the deploy host tests.
 *
 * Creates a staging tree (manifest.json, metadata/version, default
 * files) that can be turned into a .aximage with dl_build_image.
 */
#ifndef DEPLOY_STAGE_H
#define DEPLOY_STAGE_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Create path and all missing parent directories. Returns 0 on success. */
static int stage_mkdir_p(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return -1;
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* Write a NUL-terminated string to path. Returns 0 on success. */
static int stage_write_file(const char *path, const char *data)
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

/* Render the manifest as json.dumps(indent=2, sort_keys=True) + "\n".
 * Writes at most outsz bytes including the NUL. Returns 0 on success. */
static int stage_manifest_text(char *out, size_t outsz,
                               const char *release, const char *minimum)
{
    if (!out || outsz == 0 || !release || !*release || !minimum || !*minimum)
        return -1;
    int n = snprintf(out, outsz,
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
        "  \"minimum_deploy_version\": \"%s\",\n"
        "  \"release\": \"%s\"\n"
        "}\n",
        minimum, release);
    if (n < 0 || (size_t)n >= outsz) return -1;
    return 0;
}

/* Add one file under root (create parent dirs as needed).
 * data is a NUL-terminated C string. Returns 0 on success. */
static int stage_add_file(const char *root, const char *rel, const char *data)
{
    if (!root || !rel || !data || !*rel || !*data) return -1;
    char relbuf[512];
    if (strlen(rel) >= sizeof(relbuf)) return -1;
    strcpy(relbuf, rel);
    for (char *p = relbuf; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            char dir[512];
            if (snprintf(dir, sizeof(dir), "%s/%s", root, relbuf) >= (int)sizeof(dir))
                return -1;
            if (stage_mkdir_p(dir) != 0) return -1;
            *p = '/';
        }
    }
    char path[512];
    if (snprintf(path, sizeof(path), "%s/%s", root, rel) >= (int)sizeof(path))
        return -1;
    return stage_write_file(path, data);
}

/* Create a staging tree at root with the default files.
 * minimum defaults to release. Returns 0 on success. */
static int stage_default(const char *root, const char *release,
                         const char *minimum)
{
    if (!root || !release || !*release) return -1;
    if (!minimum || !*minimum) minimum = release;
    if (stage_mkdir_p(root) != 0) return -1;

    /* manifest.json */
    {
        char json[1024];
        if (stage_manifest_text(json, sizeof(json), release, minimum) != 0)
            return -1;
        char path[512];
        if (snprintf(path, sizeof(path), "%s/manifest.json", root) >= (int)sizeof(path))
            return -1;
        if (stage_write_file(path, json) != 0) return -1;
    }

    /* metadata/version */
    {
        char dir[512];
        if (snprintf(dir, sizeof(dir), "%s/metadata", root) >= (int)sizeof(dir))
            return -1;
        if (stage_mkdir_p(dir) != 0) return -1;
        char path[512];
        if (snprintf(path, sizeof(path), "%s/metadata/version", root) >= (int)sizeof(path))
            return -1;
        char vtext[128];
        int n = snprintf(vtext, sizeof(vtext), "%s\n", release);
        if (n < 0 || (size_t)n >= sizeof(vtext)) return -1;
        if (stage_write_file(path, vtext) != 0) return -1;
    }

    /* default files (real axiomeOS paths from root_manifest.txt) */
    char kernel[128];
    char axboot[128];
    char conf[128];
    char klog[128];
    int n1 = snprintf(kernel, sizeof(kernel), "kernel-%s", release);
    int n2 = snprintf(axboot, sizeof(axboot), "axboot-%s", release);
    int n3 = snprintf(conf, sizeof(conf), "key=%s\n", release);
    int n4 = snprintf(klog, sizeof(klog), "kernel log\n");
    if (n1 < 0 || (size_t)n1 >= sizeof(kernel) ||
        n2 < 0 || (size_t)n2 >= sizeof(axboot) ||
        n3 < 0 || (size_t)n3 >= sizeof(conf) ||
        n4 < 0 || (size_t)n4 >= sizeof(klog)) return -1;
    if (stage_add_file(root, "boot/kernel.elf", kernel) != 0) return -1;
    if (stage_add_file(root, "boot/axboot.efi", axboot) != 0) return -1;
    if (stage_add_file(root, "system/System/Configuration/axiome-init.conf", conf) != 0) return -1;
    if (stage_add_file(root, "system/System/Variable/log/kernel.log", klog) != 0) return -1;
    if (stage_add_file(root, "system/Binaries/init", "init\n") != 0) return -1;
    return 0;
}

#endif /* DEPLOY_STAGE_H */
