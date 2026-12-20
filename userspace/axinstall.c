/* axinstall - GUI installer (axiomeOS /Binaries/axinstall).
 *
 * Fullscreen axmui window (over the axw protocol via the
 * axdisplay-server compositor). Lists the available block
 * drives with capacity and partition info, lets the user pick
 * a target drive, toggles install configurations (extract
 * the .aximage tar into the root filesystem, copy the source
 * disk to the selected target), and shows install progress.
 */
#include "axw-protocol.h"
#include "axw-client.h"
#include "axgui.h"
#include "axmui/axmui.h"
#include "syscall.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_DRIVES 16
#define MAX_PARTS  8
#define TAR_BLOCK   512
#define TAR_NAME_MAX 100
#define IO_BUF      512

/* ------------------------------------------------------------------ */
/* Drive discovery                                                    */
/* ------------------------------------------------------------------ */

struct part_info {
    unsigned int type;
    unsigned long long start;
    unsigned long long count;
};

struct drive_info {
    char name[32];
    char path[64];
    char line[192];
    unsigned long long capacity;
    int nparts;
    struct part_info parts[MAX_PARTS];
};

static struct drive_info g_drives[MAX_DRIVES];
static int g_ndrives = 0;
static int g_selected = -1;
static int g_extract = 1;
static int g_copy = 1;

static axmui_app_t *g_app;
static axmui_window_t *g_win;

static unsigned long long rd64le(const unsigned char *p)
{
    return (unsigned long long)p[0] | ((unsigned long long)p[1] << 8) |
           ((unsigned long long)p[2] << 16) | ((unsigned long long)p[3] << 24) |
           ((unsigned long long)p[4] << 32) | ((unsigned long long)p[5] << 40) |
           ((unsigned long long)p[6] << 48) | ((unsigned long long)p[7] << 56);
}

static unsigned long long rd32le(const unsigned char *p)
{
    return (unsigned long long)p[0] | ((unsigned long long)p[1] << 8) |
           ((unsigned long long)p[2] << 16) | ((unsigned long long)p[3] << 24);
}

/* MBR partition entry: type at +4, start LBA LE32 at +8, count LE32 at +12. */
static void parse_mbr(const char *s0, struct drive_info *d)
{
    d->nparts = 0;
    for (int i = 0; i < 4 && d->nparts < MAX_PARTS; i++) {
        const unsigned char *pe = (const unsigned char *)s0 + 446 + i * 16;
        if (pe[4] == 0)
            continue;
        struct part_info p;
        p.type = pe[4];
        p.start = rd32le(pe + 8);
        p.count = rd32le(pe + 12);
        d->parts[d->nparts++] = p;
    }
}

/* GPT: header at LBA 1, entry array at entries_lba (LE64 at hdr+72). */
static int parse_gpt(int fd, struct drive_info *d)
{
    char s1[512];
    if (lseek(fd, 512, SEEK_SET) < 0)
        return -1;
    if (read(fd, s1, 512) != 512)
        return -1;
    if (memcmp(s1, "EFI PART", 8) != 0)
        return 0;
    unsigned long long entries_lba = rd64le((const unsigned char *)s1 + 72);
    unsigned int num = (unsigned int)rd32le((const unsigned char *)s1 + 80);
    unsigned int esz = (unsigned int)rd32le((const unsigned char *)s1 + 84);
    if (num == 0 || esz < 128 || esz > 512 || (esz % 512) != 0)
        return 0;
    static char ebuf[65536];
    unsigned long long total = (unsigned long long)num * esz;
    if (lseek(fd, (long)(entries_lba * 512), SEEK_SET) < 0)
        return -1;
    if (read(fd, ebuf, (size_t)total) != (long)total)
        return -1;
    for (unsigned int i = 0; i < num && d->nparts < MAX_PARTS; i++) {
        const unsigned char *e = (const unsigned char *)ebuf + (unsigned long long)i * esz;
        int zero = 1;
        for (int j = 0; j < 16; j++) {
            if (e[j]) { zero = 0; break; }
        }
        if (zero)
            continue;
        unsigned long long start = rd64le(e + 32);
        unsigned long long last = rd64le(e + 40);
        if (last < start)
            continue;
        struct part_info p;
        p.type = 0x83;
        p.start = start;
        p.count = last - start + 1;
        d->parts[d->nparts++] = p;
    }
    return 0;
}

/* Probe one block device: read sector 0, parse MBR or GPT. */
static int disk_probe(const char *path, struct drive_info *d)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("axinstall: open %s failed\n", path);
        return -1;
    }
    char s0[512];
    long n0 = read(fd, s0, 512);
    if (n0 != 512) {
        printf("axinstall: short read on %s: %ld\n", path, n0);
        close(fd);
        return -1;
    }
    d->nparts = 0;
    if ((unsigned char)s0[510] == 0x55 && (unsigned char)s0[511] == 0xAA) {
        parse_mbr(s0, d);
    } else {
        char s1[512];
        if (lseek(fd, 512, SEEK_SET) < 0) {
            close(fd);
            return -1;
        }
        if (read(fd, s1, 512) != 512) {
            close(fd);
            return -1;
        }
        if (memcmp(s1, "EFI PART", 8) == 0) {
            if (parse_gpt(fd, d) != 0) {
                close(fd);
                return -1;
            }
        }
    }
    close(fd);
    /* Capacity from the partition table when available. */
    unsigned long long cap = 0;
    for (int i = 0; i < d->nparts; i++) {
        unsigned long long end = d->parts[i].start + d->parts[i].count;
        if (end > cap)
            cap = end;
    }
    d->capacity = cap * 512;
    return 0;
}

static void format_drive_line(struct drive_info *d)
{
    char *p = d->line;
    int n;
    if (d->capacity > 0)
        n = snprintf(p, sizeof(d->line), "%s: capacity %llu bytes",
                      d->name, d->capacity);
    else
        n = snprintf(p, sizeof(d->line), "%s: capacity unknown",
                      d->name);
    if (n < 0)
        return;
    for (int i = 0; i < d->nparts && n < (int)sizeof(d->line) - 32; i++) {
        n += snprintf(p + n, sizeof(d->line) - (size_t)n,
                       "; part%d (type %02x, %llu sectors)",
                       i + 1, d->parts[i].type, d->parts[i].count);
    }
}

/* Enumerate /dev and probe each entry as a block device. */
static int gather_drives(void)
{
    struct vfs_dirent ents[64];
    int n = readdir("/dev", ents, 64);
    if (n < 0)
        return -1;
    int count = 0;
    for (int i = 0; i < n; i++) {
        const char *nm = ents[i].name;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
            continue;
        /* Only probe known block device name prefixes; other
         * device nodes (fb0, input0, ...) are not disks and may
         * block on read. */
        if (strncmp(nm, "ide", 3) != 0 && strncmp(nm, "usb", 3) != 0 &&
            strncmp(nm, "nvme", 4) != 0 && strncmp(nm, "sata", 4) != 0)
            continue;
        if (count >= MAX_DRIVES)
            break;
        printf("axinstall: probing %s\n", nm);
        char path[64];
        snprintf(path, sizeof(path), "/dev/%s", nm);
        struct drive_info d;
        memset(&d, 0, sizeof(d));
        if (disk_probe(path, &d) != 0) {
            printf("axinstall: cannot probe %s\n", nm);
            continue;
        }
        snprintf(d.name, sizeof(d.name), "%s", nm);
        snprintf(d.path, sizeof(d.path), "%s", path);
        format_drive_line(&d);
        g_drives[count++] = d;
    }
    g_ndrives = count;
    return count;
}

/* ------------------------------------------------------------------ */
/* UI helpers                                                        */
/* ------------------------------------------------------------------ */

static void set_prog(const char *s)
{
    if (!g_win)
        return;
    axmui_view_t *p = axmui_view_find(axmui_window_root(g_win), "prog");
    if (p)
        axmui_view_set_text(p, s);
    g_win->needs_render = 1;
}

/* Push the current window contents to the display server. The
 * install runs inside the click handler, so the event loop cannot
 * repaint between progress updates; call this to show them. */
static void prog_flush(void)
{
    if (!g_win || !g_win->surf)
        return;
    axmui_window_render(g_win);
}

/* ------------------------------------------------------------------ */
/* Tar extraction (from the .aximage)                                */
/* ------------------------------------------------------------------ */

/* Is this tar member outside the root filesystem? */
static int tar_skip_entry(const char *name)
{
    if (strcmp(name, "boot") == 0)
        return 1;
    if (strncmp(name, "boot/", 5) == 0)
        return 1;
    if (strcmp(name, "metadata") == 0)
        return 1;
    if (strncmp(name, "metadata/", 9) == 0)
        return 1;
    if (strcmp(name, "manifest.json") == 0)
        return 1;
    if (strcmp(name, "system") == 0)
        return 1;
    return 0;
}

/* Map a tar member name to its root path (strip the "system/"
 * container prefix). Returns 0 when the entry is skipped. */
static int tar_dest(const char *name, char *out, size_t outsz)
{
    if (tar_skip_entry(name))
        return 0;
    if (strncmp(name, "system/", 7) != 0)
        return 0;
    size_t len = strlen(name) - 7;
    if (len >= outsz)
        len = outsz - 1;
    memcpy(out, name + 7, len);
    out[len] = 0;
    while (len > 0 && out[len - 1] == '/')
        out[--len] = 0;
    return 1;
}

/* Parse an octal tar header field. */
static unsigned long tar_octal(const char *p, size_t n)
{
    unsigned long v = 0;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c < '0' || c > '7')
            break;
        v = v * 8 + (unsigned long)(c - '0');
    }
    return v;
}

/* Tar file data is padded to a 512-byte block boundary. */
static unsigned long tar_padded(unsigned long size)
{
    return (size + 511) & ~511UL;
}

static int read_full(int fd, void *buf, size_t len)
{
    char *p = (char *)buf;
    size_t got = 0;
    while (got < len) {
        long n = read(fd, p + got, len - got);
        if (n <= 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

/* Create path and any missing parent directories. */
static void mkdir_parents(const char *path)
{
    char buf[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(buf))
        return;
    memcpy(buf, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (buf[i] == '/') {
            buf[i] = 0;
            mkdir(buf, 0755);
            buf[i] = '/';
        }
    }
}

/* Skip count bytes from the tar stream. */
static void skip_bytes(int t, unsigned long count)
{
    char buf[IO_BUF];
    while (count > 0) {
        size_t want = count > sizeof(buf) ? sizeof(buf) : (size_t)count;
        long n = read(t, buf, want);
        if (n <= 0)
            break;
        count -= (unsigned long)n;
    }
}

static int g_files_done = 0;

/* Extract the .aximage (tar) into the current root filesystem. */
static int install_image(void)
{
    int t = open("/images/axiomeOS.aximage", O_RDONLY);
    if (t < 0) {
        printf("axinstall: cannot open images/axiomeOS.aximage\n");
        return -1;
    }
    char hdr[TAR_BLOCK];
    char buf[32768];
    int rc = 0;
    for (;;) {
        if (read_full(t, hdr, TAR_BLOCK) != 0)
            break;
        int zero = 1;
        for (int i = 0; i < TAR_BLOCK; i++) {
            if (hdr[i] != 0) {
                zero = 0;
                break;
            }
        }
        if (zero)
            break;
        char name[128];
        size_t nl = 0;
        while (nl < TAR_NAME_MAX && hdr[nl] != 0 && nl + 1 < sizeof(name)) {
            name[nl] = hdr[nl];
            nl++;
        }
        name[nl] = 0;
        unsigned long size = tar_octal(hdr + 124, 12);
        char type = hdr[156];
        unsigned long mode = tar_octal(hdr + 100, 8);
        if (tar_skip_entry(name)) {
            skip_bytes(t, tar_padded(size));
            continue;
        }
        char dest[512];
        if (!tar_dest(name, dest, sizeof(dest)))
            continue;
        if (type == '5') {
            mkdir_parents(dest);
            mkdir(dest, 0755);
        } else if (type == '0' || type == 0) {
            mkdir_parents(dest);
            int d = open(dest, O_CREAT | O_WRONLY);
            if (d < 0) {
                printf("axinstall: cannot create %s\n", dest);
                rc = -1;
                continue;
            }
            unsigned long left = size;
            while (left > 0) {
                size_t want = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
                long n = read(t, buf, want);
                if (n <= 0)
                    break;
                long w = write(d, buf, n);
                if (w != n) {
                    rc = -1;
                    break;
                }
                left -= (unsigned long)n;
            }
            close(d);
            skip_bytes(t, tar_padded(size) - size);
            if (chmod(dest, (int)mode) != 0)
                rc = -1;
            g_files_done++;
            {
                char pbuf[64];
                snprintf(pbuf, sizeof(pbuf), "extracted %d files", g_files_done);
                set_prog(pbuf);
                prog_flush();
            }
        }
    }
    close(t);
    return rc;
}

/* Copy the source disk (/dev/ide0) to the target drive, with
 * progress updates in the GUI. */
static int copy_disk(const char *target, unsigned long long total)
{
    int src = open("/dev/ide0", O_RDONLY);
    if (src < 0) {
        printf("axinstall: cannot open /dev/ide0\n");
        return -1;
    }
    int tgt = open(target, O_WRONLY);
    if (tgt < 0) {
        printf("axinstall: cannot open target %s (is it attached?)\n",
               target);
        close(src);
        return -1;
    }
    char buf[32768];
    unsigned long long done = 0;
    int chunk = 0;
    for (;;) {
        long n = read(src, buf, sizeof(buf));
        if (n <= 0)
            break;
        long w = write(tgt, buf, n);
        if (w != n) {
            printf("axinstall: short write to %s\n", target);
            break;
        }
        done += (unsigned long long)n;
        if (g_win) {
            char line[96];
            if (total > 0)
                snprintf(line, sizeof(line), "copying %llu / %llu bytes",
                         done, total);
            else
                snprintf(line, sizeof(line), "copying %llu bytes", done);
            set_prog(line);
            chunk++;
            if (chunk % 64 == 0)
                prog_flush();
        }
    }
    printf("axinstall: copied %llu bytes to %s\n", done, target);
    if (g_win)
        set_prog("copy complete");
    close(src);
    close(tgt);
    return 0;
}

/* Capacity of the source disk (/dev/ide0), from the drive list. */
static unsigned long long source_capacity(void)
{
    for (int i = 0; i < g_ndrives; i++) {
        if (strcmp(g_drives[i].name, "ide0") == 0)
            return g_drives[i].capacity;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Install driver                                                    */
/* ------------------------------------------------------------------ */

static void do_install(void)
{
    set_prog("starting install...");
    prog_flush();
    if (g_win)
        g_win->needs_render = 1;
    if (g_extract) {
        if (install_image() == 0)
            set_prog("image installed");
        else
            set_prog("image install failed");
        prog_flush();
    }
    if (g_copy) {
        const char *target = (g_selected >= 0 && g_selected < g_ndrives)
            ? g_drives[g_selected].path
            : "/dev/ide1";
        unsigned long long total = source_capacity();
        if (copy_disk(target, total) == 0)
            set_prog("disk copied");
        else
            set_prog("copy failed");
        prog_flush();
    }
    set_prog("install complete");
    prog_flush();
}

/* ------------------------------------------------------------------ */
/* View callbacks                                                    */
/* ------------------------------------------------------------------ */

static void on_drive_click(axmui_view_t *v, void *ud)
{
    (void)v;
    int i = (int)(intptr_t)ud;
    for (int k = 0; k < g_ndrives; k++) {
        char id[16];
        snprintf(id, sizeof(id), "drv%d", k);
        axmui_view_t *dv = axmui_view_find(axmui_window_root(g_win), id);
        if (dv)
            dv->checked = (k == i);
    }
    g_selected = i;
}

static void on_cfg_click(axmui_view_t *v, void *ud)
{
    (void)ud;
    if (!v)
        return;
    if (strcmp(v->id, "cfg_extract") == 0)
        g_extract = v->checked;
    else if (strcmp(v->id, "cfg_copy") == 0)
        g_copy = v->checked;
}

static void on_start(axmui_view_t *v, void *ud)
{
    (void)v;
    (void)ud;
    do_install();
}

/* ------------------------------------------------------------------ */
/* HTML construction                                                 */
/* ------------------------------------------------------------------ */

static void build_html(char *out, size_t outsz)
{
    size_t off = 0;
    off += snprintf(out + off, outsz - off, "<div class='window'>");
    off += snprintf(out + off, outsz - off, "  <h1>axiomeOS installer</h1>");
    off += snprintf(out + off, outsz - off, "  <div class='card'>");
    for (int i = 0; i < g_ndrives; i++) {
        off += snprintf(out + off, outsz - off, "    <div class='drive'>");
        off += snprintf(out + off, outsz - off,
                         "      <input type='checkbox' id='drv%d' />", i);
        off += snprintf(out + off, outsz - off,
                         "      <p id='drvinfo%d'>%s</p>", i, g_drives[i].line);
        off += snprintf(out + off, outsz - off, "    </div>");
    }
    off += snprintf(out + off, outsz - off, "  </div>");
    off += snprintf(out + off, outsz - off, "  <div class='card'>");
    off += snprintf(out + off, outsz - off,
                     "    <input type='checkbox' id='cfg_extract' checked='checked' />");
    off += snprintf(out + off, outsz - off,
                     "    <input type='checkbox' id='cfg_copy' checked='checked' />");
    off += snprintf(out + off, outsz - off,
                     "    <button id='start' class='btn-primary'>Start install</button>");
    off += snprintf(out + off, outsz - off, "    <p id='prog'>idle</p>");
    off += snprintf(out + off, outsz - off, "  </div>");
    off += snprintf(out + off, outsz - off, "</div>");
}

/* ------------------------------------------------------------------ */
/* main                                                              */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    if (gather_drives() < 0) {
        printf("axinstall: cannot enumerate /dev\n");
        return 1;
    }
    printf("axinstall: found %d block drives\n", g_ndrives);
    for (int i = 0; i < g_ndrives; i++)
        printf("axinstall: %s\n", g_drives[i].line);

    char html[2048];
    build_html(html, sizeof(html));
    const char *css =
        " .window{ padding:20px; gap:16px; }"
        " h1{ color:#E2E8F0; font-weight:bold; font-size:16; }"
        " .card{ padding:16px; gap:8px; }"
        " .drive{ display:flex; gap:8px; align-items:center; }"
        " p{ color:#94A3B8; font-size:13; }";

    g_app = axmui_app_create();
    if (!g_app)
        return 1;
    g_win = axmui_window_create(g_app, "Installer", 620, 420);
    if (!g_win) {
        axmui_app_destroy(g_app);
        return 1;
    }
    axmui_window_set_fullscreen(g_win, 1);
    axmui_window_set_html(g_win, html, css);

    /* Wire drive checkboxes (exclusive selection). */
    for (int i = 0; i < g_ndrives; i++) {
        char id[16];
        snprintf(id, sizeof(id), "drv%d", i);
        axmui_view_t *v = axmui_view_find(axmui_window_root(g_win), id);
        if (v)
            axmui_view_on_click(v, on_drive_click, (void *)(intptr_t)i);
    }
    axmui_view_t *v;
    v = axmui_view_find(axmui_window_root(g_win), "cfg_extract");
    if (v)
        axmui_view_on_click(v, on_cfg_click, NULL);
    v = axmui_view_find(axmui_window_root(g_win), "cfg_copy");
    if (v)
        axmui_view_on_click(v, on_cfg_click, NULL);
    v = axmui_view_find(axmui_window_root(g_win), "start");
    if (v)
        axmui_view_on_click(v, on_start, NULL);

    return axmui_app_run(g_app, argc, argv, "axinstall");
}
