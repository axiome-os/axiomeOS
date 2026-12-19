/* axinstaller - stage an installation media tree from a .aximage.
 *
 * Usage:
 *   axinstaller stage --image PATH --boot-image PATH \
 *       --axdeploy PATH --axupdate PATH --output DIR
 *
 * The staged tree contains:
 *   esp.img                        (copy of the UEFI boot image)
 *   axiomeOS/installer/axdeploy    (deployment CLI)
 *   axiomeOS/images/axiomeOS.aximage (copy of the .aximage)
 *   recovery/axupdate             (update CLI)
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "deploylib.h"

static void usage(void)
{
    printf("usage: axinstaller stage --image PATH --boot-image PATH "
           "--axdeploy PATH --axupdate PATH --output DIR\n");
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

/* Join dir and name with '/'. Returns 0 on success. */
static int join_path(const char *dir, const char *name,
                      char *out, size_t outsz)
{
    int n = snprintf(out, outsz, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= outsz) return -1;
    return 0;
}

/* Stage the installation media tree.
 * image: the .aximage to embed (verified first).
 * boot_image: the UEFI boot image (e.g. the boot FAT image).
 * axdeploy / axupdate: host CLI binaries to embed.
 * output: staging directory for the media tree. */
static int stage_media(const char *image, const char *boot_image,
                       const char *axdeploy, const char *axupdate,
                       const char *output)
{
    if (dl_verify_image(image, NULL) != 0)
    {
        fprintf(stderr, "axinstaller: %s is not a valid .aximage\n", image);
        return -1;
    }
    if (mkdir_p(output) != 0)
    {
        fprintf(stderr, "axinstaller: cannot create %s\n", output);
        return -1;
    }
    char dir_installer[512], dir_images[512], dir_recovery[512];
    char out_esp[512], out_axdeploy[512], out_image[512], out_axupdate[512];
    if (join_path(output, "axiomeOS/installer", dir_installer,
                   sizeof(dir_installer)) != 0 ||
        join_path(output, "axiomeOS/images", dir_images,
                   sizeof(dir_images)) != 0 ||
        join_path(output, "recovery", dir_recovery,
                   sizeof(dir_recovery)) != 0)
    {
        return -1;
    }
    if (mkdir_p(dir_installer) != 0 || mkdir_p(dir_images) != 0 ||
        mkdir_p(dir_recovery) != 0)
    {
        fprintf(stderr, "axinstaller: cannot create media directories under %s\n",
                output);
        return -1;
    }
    if (join_path(output, "esp.img", out_esp, sizeof(out_esp)) != 0 ||
        join_path(dir_installer, "axdeploy", out_axdeploy,
                   sizeof(out_axdeploy)) != 0 ||
        join_path(dir_images, "axiomeOS.aximage", out_image,
                   sizeof(out_image)) != 0 ||
        join_path(dir_recovery, "axupdate", out_axupdate,
                   sizeof(out_axupdate)) != 0)
    {
        return -1;
    }
    if (copy_file(boot_image, out_esp) != 0)
    {
        fprintf(stderr, "axinstaller: cannot copy boot image %s\n", boot_image);
        return -1;
    }
    if (copy_file(axdeploy, out_axdeploy) != 0)
    {
        fprintf(stderr, "axinstaller: cannot copy %s\n", axdeploy);
        return -1;
    }
    if (copy_file(image, out_image) != 0)
    {
        fprintf(stderr, "axinstaller: cannot copy %s\n", image);
        return -1;
    }
    if (copy_file(axupdate, out_axupdate) != 0)
    {
        fprintf(stderr, "axinstaller: cannot copy %s\n", axupdate);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "stage") != 0) { usage(); return 1; }
    const char *image = NULL;
    const char *boot_image = NULL;
    const char *axdeploy = NULL;
    const char *axupdate = NULL;
    const char *output = NULL;
    for (int i = 2; i < argc; i++)
    {
        if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) image = argv[++i];
        else if (strcmp(argv[i], "--boot-image") == 0 && i + 1 < argc) boot_image = argv[++i];
        else if (strcmp(argv[i], "--axdeploy") == 0 && i + 1 < argc) axdeploy = argv[++i];
        else if (strcmp(argv[i], "--axupdate") == 0 && i + 1 < argc) axupdate = argv[++i];
        else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) output = argv[++i];
        else { usage(); return 1; }
    }
    if (!image || !boot_image || !axdeploy || !axupdate || !output)
    {
        usage();
        return 1;
    }
    if (stage_media(image, boot_image, axdeploy, axupdate, output) != 0)
    {
        fprintf(stderr, "axinstaller: staging failed\n");
        return 1;
    }
    printf("axinstaller: staged media tree in %s\n", output);
    return 0;
}
