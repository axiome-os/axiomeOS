/* mkfs_axfs2.c - create an AXFS2 volume in a partition of a
 * disk image and populate it from a manifest.
 * Port of tools/mkfs_axfs2.c.
 * Usage: mkfs_axfs2 <disk.img> <part_offset_lba> <manifest>
 */
#include "syscall.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "volume.h"
#include "inode.h"
#include "dir.h"
#include "file.h"
#include "extent_tree.h"
#include "dir_tree.h"

#define MAX_NODES 256
#define SECTOR_SIZE 512
#define SECTORS_PER_AXFS2_BLOCK (AXFS2_BLOCK_SIZE / SECTOR_SIZE)
/* ---- node in the to-be-built tree ---- */
struct node {
    char path[256];      /* canonical path without trailing slash */
    char name[256];
    int is_dir;
    uint32_t uid, gid, mode;
    int has_content;
    char *content;
    size_t content_len;
    int parent;          /* index into nodes[], -1 for root */
    uint64_t root_block; /* dir tree root block (dirs only) */
};

static struct node g_nodes[MAX_NODES];
static int g_nnodes;

static int parse_octal(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '7')
        v = v * 8 + (*s++ - '0');
    return v;
}

/* Copy `src` into `dst` unescaping "\n" -> newline and "\\" -> backslash.
 * Returns the number of bytes written (excluding the terminator). */
static size_t unescape(const char *src, char *dst, size_t max)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < max; i++) {
        if (src[i] == '\\' && src[i + 1] == 'n') {
            dst[j++] = '\n';
            i++;
        } else if (src[i] == '\\' && src[i + 1] == '\\') {
            dst[j++] = '\\';
            i++;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = 0;
    return j;
}

static int find_parent(const char *path)
{
    /* Parent directory = the path up to and including the last '/'.
     * A node with no '/' is a direct child of the synthetic root. */
    size_t pl = strlen(path);
    size_t cut = 0;
    for (size_t i = 0; i < pl; i++)
        if (path[i] == '/')
            cut = i + 1;
    if (cut == 0)
        return 0;                 /* directly under root */
    size_t n = cut - 1;                     /* strip trailing '/' */
    char pdir[256];
    if (n >= sizeof(pdir))
        n = sizeof(pdir) - 1;
    memcpy(pdir, path, n);
    pdir[n] = 0;
    for (int i = 0; i < g_nnodes; i++)
        if (strcmp(g_nodes[i].path, pdir) == 0)
            return i;
    return -1;
}

/* Read a whole file into a NUL-terminated heap buffer.
 * Returns 0 on success, -1 on failure. */
static int read_file(const char *path, uint8_t **out, size_t *out_len)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("mkfs_axfs2: cannot stat %s\n", path);
        return -1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("mkfs_axfs2: cannot open %s\n", path);
        return -1;
    }
    size_t size = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(size + 1);
    if (!buf) {
        printf("mkfs_axfs2: out of memory\n");
        close(fd);
        return -1;
    }
    size_t done = 0;
    while (done < size) {
        long n = read(fd, buf + done, size - done);
        if (n <= 0) {
            printf("mkfs_axfs2: short read on %s\n", path);
            free(buf);
            close(fd);
            return -1;
        }
        done += (size_t)n;
    }
    close(fd);
    buf[size] = '\0';
    *out = buf;
    *out_len = size;
    return 0;
}

static int build_tree(const char *manifest_path)
{
    uint8_t *text = NULL;
    size_t text_len = 0;
    if (read_file(manifest_path, &text, &text_len) != 0)
        return -1;

    /* synthetic root */
    g_nodes[0].path[0] = 0;
    g_nodes[0].name[0] = 0;
    g_nodes[0].is_dir = 1;
    g_nodes[0].uid = 0;
    g_nodes[0].gid = 0;
    g_nodes[0].mode = 0755;
    g_nodes[0].has_content = 0;
    g_nodes[0].content = 0;
    g_nodes[0].content_len = 0;
    g_nodes[0].parent = -1;
    g_nodes[0].root_block = 0;
    g_nnodes = 1;

    /* Parse the manifest text line by line. */
    char *p = (char *)text;
    while (*p) {
        char line[1024];
        size_t len = 0;
        while (*p && *p != '\n') {
            if (len + 1 < sizeof(line))
                line[len++] = *p;
            p++;
        }
        line[len] = '\0';
        while (len > 0 && line[len - 1] == '\r')
            line[--len] = '\0';
        /* skip comments / blank */
        if (line[0] != '\0' && line[0] != '#') {
            char *tok[8];
            int nt = 0;
            char *q = line;
            while (*q && nt < 8) {
                while (*q == ' ' || *q == '\t')
                    q++;
                if (!*q)
                    break;
                tok[nt++] = q;
                while (*q && *q != ' ' && *q != '\t')
                    q++;
                if (*q) {
                    *q = '\0';
                    q++;
                }
            }
            if (nt >= 5) {
                if (g_nnodes >= MAX_NODES) {
                    printf("mkfs_axfs2: too many nodes\n");
                    free(text);
                    return -1;
                }
                struct node *n = &g_nodes[g_nnodes];
                memset(n, 0, sizeof(*n));

                /* canonical path (strip trailing slash) */
                size_t pl = strlen(tok[0]);
                while (pl > 0 && tok[0][pl - 1] == '/')
                    tok[0][--pl] = '\0';
                strncpy(n->path, tok[0], sizeof(n->path) - 1);

                /* base name */
                const char *slash = strrchr(n->path, '/');
                const char *base = slash ? slash + 1 : n->path;
                strncpy(n->name, base, sizeof(n->name) - 1);

                n->mode = (uint32_t)parse_octal(tok[1]);
                n->uid = (uint32_t)atoi(tok[2]);
                n->gid = (uint32_t)atoi(tok[3]);
                n->is_dir = (tok[4][0] == 'd');

                if (nt >= 6 && strncmp(tok[5], "content:", 8) == 0) {
                    n->has_content = 1;
                    n->content = malloc(4096);
                    n->content_len = unescape(tok[5] + 8, n->content, 4096);
                } else if (nt >= 6 &&
                           strncmp(tok[5], "bin:", 4) == 0) {
                    /* Embed a host file's bytes verbatim as
                     * the node content. */
                    const char *host = tok[5] + 4;
                    uint8_t *content = NULL;
                    size_t content_len = 0;
                    if (read_file(host, &content, &content_len) != 0) {
                        free(text);
                        return -1;
                    }
                    if (content_len == 0) {
                        printf("mkfs_axfs2: empty bin '%s'\n", host);
                        free(content);
                        free(text);
                        return -1;
                    }
                    n->content = (char *)content;
                    n->content_len = content_len;
                    n->has_content = 1;
                }
                g_nnodes++;
            }
        }
        if (*p == '\n')
            p++;
    }
    free(text);

    /* resolve parents */
    for (int i = 0; i < g_nnodes; i++) {
        if (i > 0)
            g_nodes[i].parent = find_parent(g_nodes[i].path);
    }
    return 0;
}

/* ---- AXFS2 block I/O over the partition buffer ---- */
/* Block-backed volume storage: reads/writes go straight to the
   target fd at the partition offset. The host tool formats a
   whole-partition RAM image first, but a ~960 MiB partition cannot
   be calloc'd in a 512 MiB guest; formatting in place needs only
   block-sized buffers. Blocks the formatter never writes keep
   their previous device contents (zeros on a fresh target);
   allocatable-block contents are never exposed read-before-write
   (file writes always land whole blocks, holes read as zeros). */
struct fd_disk {
    int fd;
    uint64_t base;       /* byte offset of the partition start */
    uint64_t size;       /* partition size in bytes */
};

static int fd_read(void *ctx, uint64_t block, void *buf, size_t len)
{
    struct fd_disk *d = (struct fd_disk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    if (lseek(d->fd, (long)(d->base + block * AXFS2_BLOCK_SIZE),
              SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = read(d->fd, (char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

static int fd_write(void *ctx, uint64_t block, const void *buf, size_t len)
{
    struct fd_disk *d = (struct fd_disk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    if (lseek(d->fd, (long)(d->base + block * AXFS2_BLOCK_SIZE),
              SEEK_SET) < 0)
        return -1;
    size_t done = 0;
    while (done < len) {
        long n = write(d->fd, (const char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

static int fd_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

/* Create the inode record for node `i` from the manifest
 * (mode/uid/gid, file size = content length). */
static int add_inode_record(struct axfs2_volume *v, int i)
{
    struct node *n = &g_nodes[i];
    struct axfs2_inode in;
    __builtin_memset(&in, 0, sizeof(in));
    in.inode_number = (uint32_t)i;
    in.in_type = n->is_dir ? AXFS2_INODE_DIR : AXFS2_INODE_FILE;
    in.mode = n->mode;
    in.uid = n->uid;
    in.gid = n->gid;
    in.link_count = 1;
    in.size = n->is_dir ? 0 : (uint64_t)n->content_len;
    return axfs2_inode_put(v, (uint32_t)i, &in);
}

/* Populate the volume from the parsed manifest (g_nodes/g_nnodes). */
static int populate_volume(struct axfs2_volume *v)
{
    for (int i = 0; i < g_nnodes; i++)
        if (add_inode_record(v, i) != 0)
            return -1;

    /* Directory tree roots, file extent trees and data blocks. */
    for (int i = 0; i < g_nnodes; i++) {
        struct node *n = &g_nodes[i];
        if (n->is_dir) {
            if (axfs2_dir_init(v, &n->root_block) != 0)
                return -1;
            struct axfs2_inode in;
            if (axfs2_inode_load(v, (uint32_t)i, &in) != 0)
                return -1;
            in.extent_root = n->root_block;
            if (axfs2_inode_put(v, (uint32_t)i, &in) != 0)
                return -1;
        } else {
            struct axfs2_file f;
            if (axfs2_file_open(v, (uint32_t)i, &f) != 0)
                return -1;
            if (f.in.size > 0 && !n->has_content)
                return -1;
            if (f.in.size > 0) {
                if (axfs2_file_init_extent_tree(&f) != 0)
                    return -1;
                uint64_t nblocks = (f.in.size + AXFS2_BLOCK_SIZE - 1) /
                                    AXFS2_BLOCK_SIZE;
                for (uint64_t j = 0; j < nblocks; j++) {
                    uint64_t p = 0;
                    if (axfs2_volume_alloc_block(v, &p) != 0)
                        return -1;
                    uint8_t buf[AXFS2_BLOCK_SIZE];
                    __builtin_memset(buf, 0, sizeof(buf));
                    uint64_t off = j * AXFS2_BLOCK_SIZE;
                    uint64_t len = f.in.size - off;
                    if (len > AXFS2_BLOCK_SIZE)
                        len = AXFS2_BLOCK_SIZE;
                    if (off < n->content_len)
                        __builtin_memcpy(buf, n->content + off,
                                         (size_t)len);
                    if (axfs2_blk_write(v->ops, v->ctx, p, buf,
                                         AXFS2_BLOCK_SIZE) != 0)
                        return -1;
                    if (axfs2_extent_tree_insert(v, f.in.extent_root,
                                                  j, p, 1) != 0)
                        return -1;
                }
                if (axfs2_inode_put(v, (uint32_t)i, &f.in) != 0)
                    return -1;
            }
        }
    }

    /* Insert every non-root node into its parent directory. */
    for (int i = 1; i < g_nnodes; i++) {
        struct node *n = &g_nodes[i];
        int p = n->parent;
        if (p < 0 || g_nodes[p].root_block == 0)
            return -1;
        uint8_t type = n->is_dir ? (uint8_t)AXFS2_INODE_DIR
                                  : (uint8_t)AXFS2_INODE_FILE;
        if (axfs2_dir_insert(v, g_nodes[p].root_block,
                             (const uint8_t *)n->name,
                             (uint16_t)strlen(n->name),
                             (uint32_t)i, type) != 0)
            return -1;
    }
    return 0;
}

/* Recompute the free block counts in the superblock (primary
 * and backup) and the GDT descriptors. */
static int refresh_free_counts(struct axfs2_volume *v)
{
    uint64_t allocated = 0;
    uint8_t bb[AXFS2_BLOCK_SIZE];
    for (uint64_t g = 0; g < v->group_count; g++) {
        if (axfs2_blk_read(v->ops, v->ctx,
                           axfs2_volume_bitmap_block(v, g),
                           bb, AXFS2_BLOCK_SIZE) != 0)
            return -1;
        uint64_t start = g * v->blocks_per_group;
        uint64_t limit = v->total_blocks - start;
        if (limit > v->blocks_per_group)
            limit = v->blocks_per_group;
        for (uint64_t i = 0; i < limit; i++)
            if ((bb[i / 8] >> (i % 8)) & 1u)
                allocated++;
    }
    uint64_t free_blocks = v->total_blocks - allocated;

    uint8_t blk[AXFS2_BLOCK_SIZE];
    for (int copy = 0; copy < 2; copy++) {
        if (axfs2_blk_read(v->ops, v->ctx,
                           (uint64_t)copy, blk, AXFS2_BLOCK_SIZE) != 0)
            return -1;
        struct axfs2_superblock *sb = (struct axfs2_superblock *)blk;
        sb->free_block_count = free_blocks;
        axfs2_superblock_set_checksum(blk);
        if (axfs2_blk_write(v->ops, v->ctx,
                            (uint64_t)copy, blk, AXFS2_BLOCK_SIZE) != 0)
            return -1;
    }

    for (uint64_t g = 0; g < v->group_count; g++) {
        uint64_t off = g * sizeof(struct axfs2_group_desc);
        uint64_t block = v->gdt_block + off / AXFS2_BLOCK_SIZE;
        uint64_t in_off = off % AXFS2_BLOCK_SIZE;
        if (axfs2_blk_read(v->ops, v->ctx, block,
                           blk, AXFS2_BLOCK_SIZE) != 0)
            return -1;
        struct axfs2_group_desc *gd =
            (struct axfs2_group_desc *)(blk + in_off);
        gd->free_block_count = free_blocks;
        axfs2_block_set_checksum(blk);
        if (axfs2_blk_write(v->ops, v->ctx, block,
                            blk, AXFS2_BLOCK_SIZE) != 0)
            return -1;
    }
    return 0;
}

/* Write a whole buffer to fd, retrying on short writes. */

int main(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: %s <disk.img> <part_offset_lba> <manifest>\n",
               argv[0]);
        return 1;
    }
    const char *img_path = argv[1];
    uint64_t part_offset = (uint64_t)strtoull(argv[2], 0, 10);
    const char *manifest = argv[3];

    if (build_tree(manifest) != 0)
        return 1;

    struct stat st;
    if (stat(img_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        printf("mkfs_axfs2: cannot stat %s\n", img_path);
        return 1;
    }
    uint64_t total_sectors = (uint64_t)st.st_size / SECTOR_SIZE;
    if (part_offset >= total_sectors) {
        printf("mkfs_axfs2: partition offset beyond image\n");
        return 1;
    }
    uint64_t part_sectors = total_sectors - part_offset;
    uint64_t part_blocks = part_sectors / SECTORS_PER_AXFS2_BLOCK;
    if (part_blocks < 5) {
        printf("mkfs_axfs2: partition too small\n");
        return 1;
    }

    int fd = open(img_path, O_RDWR);
    if (fd < 0) {
        printf("mkfs_axfs2: cannot open %s\n", img_path);
        return 1;
    }
    struct fd_disk disk = { fd, part_offset * SECTOR_SIZE,
                            part_blocks * AXFS2_BLOCK_SIZE };
    struct axfs2_block_ops ops = { fd_read, fd_write, fd_flush };

    struct axfs2_volume v;
    /* Format with spare inode slots beyond the populated ones:
     * the root volume is mounted read-write, and runtime creates
     * reuse these free slots (axfs2_volume_alloc_inode). */
    if (axfs2_volume_create(&v, &ops, &disk, part_blocks,
                            (uint64_t)g_nnodes + 1024) != 0) {
        printf("mkfs_axfs2: volume create failed\n");
        close(fd);
        return 1;
    }
    if (populate_volume(&v) != 0) {
        printf("mkfs_axfs2: populate failed\n");
        close(fd);
        return 1;
    }
    if (refresh_free_counts(&v) != 0) {
        printf("mkfs_axfs2: refresh failed\n");
        close(fd);
        return 1;
    }
    close(fd);
    printf("mkfs_axfs2: wrote %llu blocks at LBA %llu\n",
           (unsigned long long)part_blocks,
           (unsigned long long)part_offset);
    return 0;
}
