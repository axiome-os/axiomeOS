/* mmd.c - create a directory in a FAT32 image.
 * Port of mtools mmd. CLI: mmd -i <img> ::<dir>.
 */
#include "syscall.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fatimg.h"

/* Parse argv: -i <img>, then a ::<path> target. */
static int parse_args(int argc, char **argv, const char **img,
                      const char **target)
{
    *img = NULL;
    *target = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0) {
            if (i + 1 >= argc) {
                printf("mmd: -i needs an image\n");
                return -1;
            }
            *img = argv[++i];
        } else if (argv[i][0] == ':' && argv[i][1] == ':') {
            *target = argv[i];
        } else {
            printf("mmd: unexpected argument %s\n", argv[i]);
            return -1;
        }
    }
    if (*img == NULL || *target == NULL) {
        printf("mmd: usage: mmd -i <img> ::<dir>\n");
        return -1;
    }
    return 0;
}

/* Get the first cluster of a directory entry. */
static uint32_t entry_clus(fatimg_t *fi, uint32_t dir_clus, int idx)
{
    uint8_t e[32];
    if (fatimg_dir_entry(fi, dir_clus, idx, e) != 0)
        return 0;
    return (uint32_t)e[26] | ((uint32_t)e[27] << 8);
}

/* Create (or find) the directory at path, creating missing
 * directories along the way. Returns the directory's first
 * cluster via out_clus. */
static int ensure_dir(fatimg_t *fi, const char *path, uint32_t *out_clus)
{
    char buf[1024];
    size_t n = strlen(path);
    if (n >= sizeof(buf))
        return -1;
    memcpy(buf, path, n + 1);
    char *comps[128];
    int ncomp = 0;
    for (char *tok = strtok(buf, "/"); tok;
         tok = strtok(NULL, "/")) {
        if (ncomp < 128)
            comps[ncomp] = tok;
        ncomp++;
    }
    uint32_t cur = fi->root_clus;
    for (int i = 0; i < ncomp && i < 128; i++) {
        uint8_t nm[11];
        fatimg_name_to_8_3(comps[i], nm);
        int idx = fatimg_dir_find(fi, cur, (const char *)nm);
        if (idx < 0) {
            if (fatimg_mkdir(fi, cur, (const char *)nm, &cur) != 0)
                return -1;
        } else {
            uint8_t e[32];
            if (fatimg_dir_entry(fi, cur, idx, e) != 0)
                return -1;
            if ((e[11] & 0x10) == 0)
                return -1;
            cur = entry_clus(fi, cur, idx);
        }
    }
    *out_clus = cur;
    return 0;
}

int main(int argc, char **argv)
{
    const char *img = NULL;
    const char *target = NULL;
    if (parse_args(argc, argv, &img, &target) != 0)
        return 1;
    fatimg_t fi;
    if (fatimg_open(img, &fi) != 0) {
        printf("mmd: cannot open FAT image %s\n", img);
        return 1;
    }
    const char *path = target + 2;
    while (*path == '/')
        path++;
    uint32_t clus;
    if (ensure_dir(&fi, path, &clus) != 0) {
        printf("mmd: cannot create directory %s\n", path);
        fatimg_close(&fi);
        return 1;
    }
    printf("mmd: directory ready, cluster %u\n", (unsigned)clus);
    if (fatimg_close(&fi) != 0) {
        printf("mmd: writing the FAT back failed\n");
        return 1;
    }
    return 0;
}
