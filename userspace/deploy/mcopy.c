/* mcopy.c - copy a file (recursively for directories) into a
 * FAT32 image.
 * Port of mtools mcopy. CLI: mcopy -i <img> <src> ::<dest>.
 */
#include "syscall.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fatimg.h"

#define MAX_PATH 1024
#define MAX_ENTS 64

/* Parse argv: -i <img>, <src>, and a ::<dest> target. */
static int parse_args(int argc, char **argv, const char **img,
                      const char **src, const char **target)
{
    *img = NULL;
    *src = NULL;
    *target = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-i") == 0) {
            if (i + 1 >= argc) {
                printf("mcopy: -i needs an image\n");
                return -1;
            }
            *img = argv[++i];
        } else if (argv[i][0] == ':' && argv[i][1] == ':') {
            *target = argv[i];
        } else if (*src == NULL) {
            *src = argv[i];
        } else {
            printf("mcopy: unexpected argument %s\n", argv[i]);
            return -1;
        }
    }
    if (*img == NULL || *src == NULL || *target == NULL) {
        printf("mcopy: usage: mcopy -i <img> <src> ::<dest>\n");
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
    char buf[MAX_PATH];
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

/* Join two path components with '/'. Returns 0 on success. */
static int join_path(char *out, size_t cap, const char *a,
                     const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la + 1 + lb + 1 > cap)
        return -1;
    size_t i = 0;
    for (; i < la; i++)
        out[i] = a[i];
    out[i++] = '/';
    for (size_t j = 0; j < lb; j++)
        out[i++] = b[j];
    out[i] = '\0';
    return 0;
}

/* Copy a host file into the FAT image at dest (a full path in
 * the image). Missing parent directories are created. */
static int copy_file(fatimg_t *fi, const char *src, const char *dest)
{
    struct stat st;
    if (stat(src, &st) != 0) {
        printf("mcopy: cannot stat %s\n", src);
        return -1;
    }
    uint64_t size = (uint64_t)st.st_size;
    uint8_t *buf = NULL;
    if (size > 0) {
        buf = (uint8_t *)malloc((size_t)size);
        if (!buf) {
            printf("mcopy: out of memory\n");
            return -1;
        }
    }
    int fd = open(src, O_RDONLY);
    if (fd < 0) {
        printf("mcopy: cannot open %s\n", src);
        free(buf);
        return -1;
    }
    uint64_t got = 0;
    while (got < size) {
        long n = read(fd, buf + got, (size_t)(size - got));
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    close(fd);
    if ((uint64_t)got != size) {
        printf("mcopy: short read on %s\n", src);
        free(buf);
        return -1;
    }

    /* Split dest into parent path and base name. */
    char pbuf[MAX_PATH];
    const char *name;
    const char *parent;
    size_t dn = strlen(dest);
    if (dn >= sizeof(pbuf)) {
        free(buf);
        return -1;
    }
    memcpy(pbuf, dest, dn + 1);
    char *slash = strrchr(pbuf, '/');
    if (slash) {
        *slash = '\0';
        parent = pbuf;
        name = slash + 1;
    } else {
        parent = "";
        name = pbuf;
    }
    uint32_t pclus;
    if (ensure_dir(fi, parent, &pclus) != 0) {
        printf("mcopy: cannot create parent of %s\n", dest);
        free(buf);
        return -1;
    }
    uint8_t nm[11];
    fatimg_name_to_8_3(name, nm);
    uint64_t clus_size = (uint64_t)fi->sec_per_clus * FATIMG_SECTOR;
    uint32_t nclus = 0;
    if (size > 0)
        nclus = (uint32_t)((size + clus_size - 1) / clus_size);
    uint32_t first = 0;
    if (nclus > 0 && fatimg_alloc_range(fi, nclus, &first) != 0) {
        printf("mcopy: out of clusters for %s\n", dest);
        free(buf);
        return -1;
    }
    if (nclus > 0 && fatimg_write_data(fi, first, buf, (size_t)size) != 0) {
        printf("mcopy: write failed for %s\n", dest);
        free(buf);
        return -1;
    }
    free(buf);
    int idx = fatimg_dir_find(fi, pclus, (const char *)nm);
    if (idx >= 0) {
        uint8_t e[32];
        if (fatimg_dir_entry(fi, pclus, idx, e) != 0 ||
            (e[11] & 0x10) != 0) {
            printf("mcopy: %s already exists as a directory\n", dest);
            return -1;
        }
        if (fatimg_dir_set(fi, pclus, idx, (const char *)nm, 0x20,
                           first, (uint32_t)size) != 0) {
            printf("mcopy: cannot update entry %s\n", dest);
            return -1;
        }
    } else {
        if (fatimg_dir_create(fi, pclus, (const char *)nm, 0x20, first,
                              (uint32_t)size) < 0) {
            printf("mcopy: cannot create entry %s\n", dest);
            return -1;
        }
    }
    return 0;
}

/* Copy src (host path) into the image at dest (a path in the
 * image). Directories are copied recursively. */
static int copy_path(fatimg_t *fi, const char *src,
                     const char *dest)
{
    struct stat st;
    if (stat(src, &st) != 0) {
        printf("mcopy: cannot stat %s\n", src);
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        uint32_t dclus;
        if (ensure_dir(fi, dest, &dclus) != 0) {
            printf("mcopy: cannot create directory %s\n", dest);
            return -1;
        }
        static struct vfs_dirent ents[MAX_ENTS];
        int n = readdir(src, ents, MAX_ENTS);
        if (n < 0) {
            printf("mcopy: cannot read directory %s\n", src);
            return -1;
        }
        for (int i = 0; i < n; i++) {
            if (strcmp(ents[i].name, ".") == 0 ||
                strcmp(ents[i].name, "..") == 0)
                continue;
            char child_src[MAX_PATH];
            char child_dest[MAX_PATH];
            if (join_path(child_src, sizeof(child_src), src,
                          ents[i].name) != 0 ||
                join_path(child_dest, sizeof(child_dest), dest,
                          ents[i].name) != 0)
                continue;
            if (copy_path(fi, child_src, child_dest) != 0)
                return -1;
        }
    } else {
        return copy_file(fi, src, dest);
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *img = NULL;
    const char *src = NULL;
    const char *target = NULL;
    if (parse_args(argc, argv, &img, &src, &target) != 0)
        return 1;
    fatimg_t fi;
    if (fatimg_open(img, &fi) != 0) {
        printf("mcopy: cannot open FAT image %s\n", img);
        return 1;
    }
    const char *dest = target + 2;
    while (*dest == '/')
        dest++;
    if (copy_path(&fi, src, dest) != 0) {
        fatimg_close(&fi);
        return 1;
    }
    printf("mcopy: copy done\n");
    fatimg_close(&fi);
    return 0;
}
