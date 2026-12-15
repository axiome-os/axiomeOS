/*
 * mkfs_axfs2 - host-side formatter for the AXFS2 root partition.
 *
 * Writes an AXFS2 volume into a *partition* of an existing disk
 * image (the partition is located at `part_offset_lba` sectors
 * into the file) and populates it from a manifest file, using
 * the AXFS2 core APIs (volume, dir, file, extent tree).
 *
 * Usage:
 *   mkfs_axfs2 <disk.img> <part_offset_lba> <root_manifest.txt>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "volume.h"
#include "inode.h"
#include "dir.h"
#include "file.h"
#include "extent_tree.h"
#include "dir_tree.h"

#define MAX_NODES 256
#define SECTORS_PER_AXFS2_BLOCK (AXFS2_BLOCK_SIZE / 512)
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
   Returns the number of bytes written (excluding the terminator). */
static size_t unescape(const char *src, char *dst, size_t max)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < max; i++)
    {
        if (src[i] == '\\' && src[i + 1] == 'n') { dst[j++] = '\n'; i++; }
        else if (src[i] == '\\' && src[i + 1] == '\\') { dst[j++] = '\\'; i++; }
        else dst[j++] = src[i];
    }
    dst[j] = 0;
    return j;
}

static int find_parent(const char *path)
{
    /* Parent directory = the path up to and including the last '/'.
       A node with no '/' is a direct child of the synthetic root. */
    size_t pl = strlen(path);
    size_t cut = 0;
    for (size_t i = 0; i < pl; i++)
        if (path[i] == '/') cut = i + 1;
    if (cut == 0) return 0;                 /* directly under root */
    size_t n = cut - 1;                     /* strip trailing '/' */
    char pdir[256];
    if (n >= sizeof(pdir)) n = sizeof(pdir) - 1;
    memcpy(pdir, path, n);
    pdir[n] = 0;
    for (int i = 0; i < g_nnodes; i++)
        if (strcmp(g_nodes[i].path, pdir) == 0)
            return i;
    return -1;
}

static int build_tree(const char *manifest_path)
{
    FILE *f = fopen(manifest_path, "r");
    if (!f) { fprintf(stderr, "cannot open manifest %s\n", manifest_path); return -1; }

    /* synthetic root */
    g_nodes[0].path[0] = 0;
    g_nodes[0].name[0] = 0;
    g_nodes[0].is_dir = 1;
    g_nodes[0].uid = 0; g_nodes[0].gid = 0; g_nodes[0].mode = 0755;
    g_nodes[0].has_content = 0; g_nodes[0].content = 0; g_nodes[0].content_len = 0;
    g_nodes[0].parent = -1;
    g_nodes[0].root_block = 0;
    g_nnodes = 1;

    char line[1024];
    int dbg_lines = 0;
    while (fgets(line, sizeof(line), f))
    {
        dbg_lines++;
        /* strip trailing newline / CR */
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        /* skip comments / blank */
        if (line[0] == '#' || line[0] == 0) continue;

        char *tok[8];
        int nt = 0;
        char *p = line;
        while (*p && nt < 8)
        {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            tok[nt++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) { *p = 0; p++; }
        }
        if (nt < 5) continue;   /* need path mode uid gid type */

        if (g_nnodes >= MAX_NODES) { fprintf(stderr, "too many nodes\n"); fclose(f); return -1; }
        struct node *n = &g_nodes[g_nnodes];
        memset(n, 0, sizeof(*n));

        /* canonical path (strip trailing slash) */
        size_t pl = strlen(tok[0]);
        while (pl > 0 && tok[0][pl - 1] == '/') tok[0][--pl] = 0;
        strncpy(n->path, tok[0], sizeof(n->path) - 1);

        /* base name */
        const char *slash = strrchr(n->path, '/');
        const char *base = slash ? slash + 1 : n->path;
        strncpy(n->name, base, sizeof(n->name) - 1);

        n->mode = (uint32_t)parse_octal(tok[1]);
        n->uid  = (uint32_t)atoi(tok[2]);
        n->gid  = (uint32_t)atoi(tok[3]);
        n->is_dir = (tok[4][0] == 'd');

        if (nt >= 6 && strncmp(tok[5], "content:", 8) == 0)
        {
            n->has_content = 1;
            n->content = malloc(4096);
            n->content_len = unescape(tok[5] + 8, n->content, 4096);
        }
        else if (nt >= 6 && strncmp(tok[5], "bin:", 4) == 0)
        {
            /* Embed a host file's bytes verbatim as the node content. */
            const char *host = tok[5] + 4;
            FILE *bf = fopen(host, "rb");
            if (!bf)
            {
                fprintf(stderr, "mkfs: cannot open bin '%s'\n", host);
                fclose(f);
                return -1;
            }
            fseek(bf, 0, SEEK_END);
            long fs = ftell(bf);
            fseek(bf, 0, SEEK_SET);
            if (fs <= 0) {
                fprintf(stderr, "mkfs: empty bin '%s'\n", host);
                fclose(f);
                return -1;
            }
            n->content = malloc((size_t)fs);
            size_t rd = fread(n->content, 1, (size_t)fs, bf);
            fclose(bf);
            n->has_content = 1;
            n->content_len = rd;
        }
        g_nnodes++;
    }
    fclose(f);

    /* resolve parents */
    for (int i = 0; i < g_nnodes; i++)
    {
        if (i > 0)
            g_nodes[i].parent = find_parent(g_nodes[i].path);
    }
    return 0;
}

/* ---- AXFS2 block I/O over the partition buffer ---- */
struct ramdisk {
    uint8_t *data;
    size_t size;
};

static int ram_read(void *ctx, uint64_t block, void *buf, size_t len)
{
    struct ramdisk *d = (struct ramdisk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    __builtin_memcpy(buf, d->data + block * AXFS2_BLOCK_SIZE, len);
    return 0;
}

static int ram_write(void *ctx, uint64_t block, const void *buf, size_t len)
{
    struct ramdisk *d = (struct ramdisk *)ctx;
    if (block * AXFS2_BLOCK_SIZE + len > d->size)
        return -1;
    __builtin_memcpy(d->data + block * AXFS2_BLOCK_SIZE, buf, len);
    return 0;
}

static int ram_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

/* Create the inode record for node `i` from the manifest
   (mode/uid/gid, file size = content length). */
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
   and backup) and the GDT descriptors. */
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

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: %s <disk.img> <part_offset_lba> <manifest>\n",
                argv[0]);
        return 1;
    }
    const char *img_path = argv[1];
    uint64_t part_offset = (uint64_t)strtoull(argv[2], 0, 10);
    const char *manifest = argv[3];

    if (build_tree(manifest) != 0)
        return 1;

    FILE *f = fopen(img_path, "rb+");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", img_path);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "seek failed\n");
        fclose(f);
        return 1;
    }
    long fsize = ftell(f);
    if (fsize < 0) {
        fprintf(stderr, "cannot stat %s\n", img_path);
        fclose(f);
        return 1;
    }
    long total_sectors = fsize / 512;
    long part_sectors = total_sectors - (long)part_offset;
    if (part_sectors <= 0) {
        fprintf(stderr, "partition offset beyond image\n");
        fclose(f);
        return 1;
    }
    uint64_t part_blocks = (uint64_t)part_sectors / SECTORS_PER_AXFS2_BLOCK;
    if (part_blocks < 5) {
        fprintf(stderr, "partition too small\n");
        fclose(f);
        return 1;
    }

    uint8_t *img = calloc((size_t)part_blocks, AXFS2_BLOCK_SIZE);
    if (!img) {
        fprintf(stderr, "out of memory\n");
        fclose(f);
        return 1;
    }
    struct ramdisk disk = { img, (size_t)part_blocks * AXFS2_BLOCK_SIZE };
    struct axfs2_block_ops ops = { ram_read, ram_write, ram_flush };

    struct axfs2_volume v;
    /* Format with spare inode slots beyond the populated ones:
       the root volume is mounted read-write, and runtime creates
       reuse these free slots (axfs2_volume_alloc_inode). */
    if (axfs2_volume_create(&v, &ops, &disk, part_blocks,
                            (uint64_t)g_nnodes + 1024) != 0) {
        fprintf(stderr, "mkfs_axfs2: volume create failed\n");
        return 1;
    }
    if (populate_volume(&v) != 0) {
        fprintf(stderr, "mkfs_axfs2: populate failed\n");
        return 1;
    }
    if (refresh_free_counts(&v) != 0) {
        fprintf(stderr, "mkfs_axfs2: refresh failed\n");
        return 1;
    }

    if (fseek(f, (long)(part_offset * 512), SEEK_SET) != 0) {
        fprintf(stderr, "seek failed\n");
        fclose(f);
        return 1;
    }
    if (fwrite(img, 1, (size_t)part_blocks * AXFS2_BLOCK_SIZE, f) !=
        (size_t)part_blocks * AXFS2_BLOCK_SIZE) {
        fprintf(stderr, "write failed\n");
        fclose(f);
        return 1;
    }
    fclose(f);
    return 0;
}
