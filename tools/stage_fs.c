/* stage_fs - stage the axiomeOS filesystem from root_manifest.txt into a
 * directory for .aximage builds.
 *
 * Usage:
 *   stage_fs <root_manifest.txt> <stage_dir> <release> <kernel.elf> <axboot.efi>
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define MAX_LINE 1024

/* Parse an octal mode string (e.g. "0755"). Returns the value or -1. */
static int parse_octal(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '7') { v = v * 8 + (*s++ - '0'); }
    return v;
}

/* Copy src into dst, unescaping "\n" -> newline and "\\" -> backslash.
 * Returns the number of bytes written (excluding the terminator). */
static size_t unescape(const char *src, char *dst, size_t max)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < max; i++)
    {
        if (src[i] == '\\' && src[i + 1] == 'n') { dst[j++] = '\n'; i++; }
        else if (src[i] == '\\' && src[i + 1] == '\\') { dst[j++] = '\\'; i++; }
        else dst[j++] = src[i];
    }
    dst[j] = '\0';
    return j;
}

/* Create path and all missing parent directories. Returns 0 on success. */
static int mkdir_p(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf)) return -1;
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; p++)
    {
        if (*p == '/')
        {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* Write len bytes to path. Returns 0 on success. */
static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len > 0 && fwrite(data, 1, len, f) != len) { fclose(f); return -1; }
    if (fclose(f) != 0) return -1;
    return 0;
}

/* Copy src to dst. Returns 0 on success. */
static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    {
        if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return -1; }
    }
    if (ferror(in)) { fclose(in); fclose(out); return -1; }
    if (fclose(in) != 0 || fclose(out) != 0) return -1;
    return 0;
}

/* Build the staged path for a manifest path. The boot/ directory maps to
 * the top-level boot/ of the staging tree; every other manifest path is
 * placed under the system/ container of the .aximage staging tree. */
static int stage_path(const char *rel, char *out, size_t outsz)
{
    if (strcmp(rel, "boot") == 0)
    {
        if (snprintf(out, outsz, "boot") >= (int)outsz) return -1;
        return 0;
    }
    if (snprintf(out, outsz, "system/%s", rel) >= (int)outsz) return -1;
    return 0;
}

/* Create the parent directories of path. Returns 0 on success. */
static int ensure_parents(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n >= sizeof(buf)) return -1;
    memcpy(buf, path, n + 1);
    char *slash = strrchr(buf, '/');
    if (!slash || slash == buf) return 0;
    *slash = '\0';
    return mkdir_p(buf);
}

/* Stage one manifest node (directory or file) into the stage tree.
 * rel is the manifest path (no trailing slash). mode is the octal mode. */
static int stage_node(const char *stage_dir, const char *rel,
                      int is_dir, const char *content, size_t content_len,
                      int mode)
{
    char srel[512];
    char full[512];
    if (stage_path(rel, srel, sizeof(srel)) != 0) return -1;
    if (snprintf(full, sizeof(full), "%s/%s", stage_dir, srel) >= (int)sizeof(full))
        return -1;
    if (ensure_parents(full) != 0) return -1;
    if (is_dir)
    {
        if (mkdir(full, mode) != 0 && errno != EEXIST) return -1;
        if (chmod(full, mode) != 0) return -1;
    }
    else
    {
        if (write_file(full, content, content_len) != 0) return -1;
        if (chmod(full, mode) != 0) return -1;
    }
    return 0;
}

/* Read a bin: source into a malloc'd buffer. Returns 0 on success. */
static int read_bin(const char *src, char **out, size_t *out_len)
{
    FILE *f = fopen(src, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fs = ftell(f);
    if (fs <= 0) { fclose(f); return -1; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return -1; }
    char *buf = malloc((size_t)fs);
    if (!buf) { fclose(f); return -1; }
    size_t rd = fread(buf, 1, (size_t)fs, f);
    fclose(f);
    if (rd != (size_t)fs) { free(buf); return -1; }
    *out = buf;
    *out_len = (size_t)fs;
    return 0;
}

/* Stage all nodes listed in the manifest. */
static int stage_manifest(const char *manifest_path, const char *stage_dir)
{
    FILE *f = fopen(manifest_path, "r");
    if (!f) { fprintf(stderr, "stage_fs: cannot open manifest %s\n", manifest_path); return -1; }
    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f))
    {
        /* strip trailing newline / CR */
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        /* skip comments / blank */
        if (line[0] == '#' || line[0] == '\0') continue;

        /* tokenize like mkfs_axfs2 */
        char *tok[8];
        int nt = 0;
        char *p = line;
        while (*p && nt < 8)
        {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            tok[nt++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) { *p = '\0'; p++; }
        }
        if (nt < 5) continue;

        /* canonical path (strip trailing slash) */
        char rel[512];
        if (strlen(tok[0]) >= sizeof(rel)) { fclose(f); return -1; }
        strcpy(rel, tok[0]);
        size_t pl = strlen(rel);
        while (pl > 0 && rel[pl - 1] == '/') rel[--pl] = '\0';

        int mode = parse_octal(tok[1]);
        int is_dir = (tok[4][0] == 'd');

        if (is_dir)
        {
            if (stage_node(stage_dir, rel, 1, NULL, 0, mode) != 0)
            {
                fprintf(stderr, "stage_fs: cannot stage dir %s\n", rel);
                fclose(f);
                return -1;
            }
            continue;
        }

        /* file: resolve content (content: or bin:) */
        char *content = NULL;
        size_t content_len = 0;
        if (nt < 6)
        {
            fprintf(stderr, "stage_fs: file without content: %s\n", rel);
            fclose(f);
            return -1;
        }
        if (strncmp(tok[5], "content:", 8) == 0)
        {
            const char *src = tok[5] + 8;
            content = malloc(strlen(src) + 1);
            if (!content) { fclose(f); return -1; }
            content_len = unescape(src, content, strlen(src) + 1);
        }
        else if (strncmp(tok[5], "bin:", 4) == 0)
        {
            if (read_bin(tok[5] + 4, &content, &content_len) != 0)
            {
                fprintf(stderr, "stage_fs: cannot read bin '%s'\n", tok[5] + 4);
                fclose(f);
                return -1;
            }
        }
        else
        {
            fprintf(stderr, "stage_fs: unknown file source for %s\n", rel);
            fclose(f);
            return -1;
        }
        if (stage_node(stage_dir, rel, 0, content, content_len, mode) != 0)
        {
            free(content);
            fprintf(stderr, "stage_fs: cannot stage file %s\n", rel);
            fclose(f);
            return -1;
        }
        free(content);
    }
    fclose(f);
    return 0;
}

/* Write metadata/version containing the release. */
static int write_version_file(const char *stage_dir, const char *release)
{
    char path[512];
    char text[256];
    int n = snprintf(path, sizeof(path), "%s/metadata/version", stage_dir);
    if (n < 0 || (size_t)n >= sizeof(path)) return -1;
    n = snprintf(text, sizeof(text), "%s\n", release);
    if (n < 0 || (size_t)n >= sizeof(text)) return -1;
    return write_file(path, text, (size_t)n);
}

/* Write manifest.json (input form; dl_build_image computes checksums). */
static int write_manifest_json(const char *path, const char *release)
{
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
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
        release, release);
    if (n < 0 || (size_t)n >= sizeof(buf)) return -1;
    return write_file(path, buf, (size_t)n);
}

/* Copy the boot files (kernel.elf, axboot.efi) into boot/. */
static int copy_boot_files(const char *stage_dir,
                           const char *kernel_elf, const char *axboot_efi)
{
    char kpath[512];
    char apath[512];
    int n1 = snprintf(kpath, sizeof(kpath), "%s/boot/kernel.elf", stage_dir);
    int n2 = snprintf(apath, sizeof(apath), "%s/boot/axboot.efi", stage_dir);
    if (n1 < 0 || (size_t)n1 >= sizeof(kpath) ||
        n2 < 0 || (size_t)n2 >= sizeof(apath)) return -1;
    if (copy_file(kernel_elf, kpath) != 0) return -1;
    if (copy_file(axboot_efi, apath) != 0) return -1;
    return 0;
}

/* Ensure stage_dir/boot and stage_dir/metadata exist. */
static int make_stage_tops(const char *stage_dir)
{
    char bootdir[512];
    char metadir[512];
    int n1 = snprintf(bootdir, sizeof(bootdir), "%s/boot", stage_dir);
    int n2 = snprintf(metadir, sizeof(metadir), "%s/metadata", stage_dir);
    if (n1 < 0 || (size_t)n1 >= sizeof(bootdir) ||
        n2 < 0 || (size_t)n2 >= sizeof(metadir)) return -1;
    if (mkdir_p(bootdir) != 0) return -1;
    if (mkdir_p(metadir) != 0) return -1;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 6)
    {
        fprintf(stderr, "usage: stage_fs <root_manifest.txt> <stage_dir> "
                        "<release> <kernel.elf> <axboot.efi>\n");
        return 1;
    }
    const char *manifest_path = argv[1];
    const char *stage_dir = argv[2];
    const char *release = argv[3];
    const char *kernel_elf = argv[4];
    const char *axboot_efi = argv[5];

    if (mkdir_p(stage_dir) != 0)
    {
        fprintf(stderr, "stage_fs: cannot create stage dir %s\n", stage_dir);
        return 1;
    }
    if (stage_manifest(manifest_path, stage_dir) != 0) return 1;

    /* system/ top dir (in case the manifest produced no paths under it) */
    {
        char sysdir[512];
        int n = snprintf(sysdir, sizeof(sysdir), "%s/system", stage_dir);
        if (n < 0 || (size_t)n >= sizeof(sysdir)) return 1;
        if (mkdir_p(sysdir) != 0)
        {
            fprintf(stderr, "stage_fs: cannot create %s\n", sysdir);
            return 1;
        }
    }
    if (make_stage_tops(stage_dir) != 0)
    {
        fprintf(stderr, "stage_fs: cannot create boot/ and metadata/\n");
        return 1;
    }
    if (copy_boot_files(stage_dir, kernel_elf, axboot_efi) != 0)
    {
        fprintf(stderr, "stage_fs: cannot copy boot files\n");
        return 1;
    }
    if (write_version_file(stage_dir, release) != 0)
    {
        fprintf(stderr, "stage_fs: cannot write version file\n");
        return 1;
    }
    {
        char mpath[512];
        int n = snprintf(mpath, sizeof(mpath), "%s/manifest.json", stage_dir);
        if (n < 0 || (size_t)n >= sizeof(mpath)) return 1;
        if (write_manifest_json(mpath, release) != 0)
        {
            fprintf(stderr, "stage_fs: cannot write manifest.json\n");
            return 1;
        }
    }
    return 0;
}
