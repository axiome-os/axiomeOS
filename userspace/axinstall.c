/* axinstall - GUI installer (axiomeOS /Binaries/axinstall).
 *
 * Fullscreen axmui window (over the axw protocol via the
 * axdisplay-server compositor). Lists the available target
 * disks with capacity and partition info, lets the user pick
 * a target drive, and starts the in-OS axdeploy install on
 * it: axdeploy install --image /images/axiomeOS.aximage
 * --target <selected drive> --yes.
 *
 * The install runs in a child process, so the GUI event
 * loop keeps repainting; the click handler returns
 * immediately after the spawn.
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

/* The Start button spawns the in-OS axdeploy install:
 * axdeploy install --image /images/axiomeOS.aximage
 * --target <selected drive> --yes
 * The install runs in a child process; the click handler
 * returns immediately after the spawn. */
static void on_start(axmui_view_t *v, void *ud)
{
    (void)v;
    (void)ud;
    if (g_selected < 0 || g_selected >= g_ndrives) {
        set_prog("select a target disk");
        return;
    }
    char *argv[8];
    argv[0] = "/bin/axdeploy";
    argv[1] = "install";
    argv[2] = "--image";
    argv[3] = "/images/axiomeOS.aximage";
    argv[4] = "--target";
    argv[5] = g_drives[g_selected].path;
    argv[6] = "--yes";
    argv[7] = NULL;
    sys_spawnve(argv[0], argv, 0);
    set_prog("axdeploy install started");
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
    v = axmui_view_find(axmui_window_root(g_win), "start");
    if (v)
        axmui_view_on_click(v, on_start, NULL);

    return axmui_app_run(g_app, argc, argv, "axinstall");
}
