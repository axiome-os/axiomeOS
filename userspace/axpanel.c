/* axpanel — DE panel process: top strip (clock, menu button, +Term)
   and its dropdown menu. A normal axw client with a panel surface:
   the compositor (axdisplay-server) reserves the top 24px, routes
   clicks there to us, hides us while a fullscreen surface is up, and
   forwards the '`' shortcut as AXW_PANEL_TOGGLE_MENU. Spawning apps
   is our job (sys_spawn_cmd), as are reboot/poweroff menu actions. */

#include "axw-protocol.h"
#include "axw-client.h"
#include "axgui.h"
#include "ft_font.h"
#include "libtoml.h"
#include "syscall.h"
#include "poll.h"
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "time.h"
#include <stddef.h>
#include <stdint.h>

#define PANEL_H 24
#define MENU_X 4
#define MENU_W 240
#define MENU_TOP 26

/* Application bundles live under /Applications/<name>.app/.  Each bundle
   contains Info.toml (metadata), an executable, optional Libraries/ and
   Resources/.  axpanel indexes this folder at startup and caches the index. */
#define MAX_APPS 64
#define APP_CACHE "/System/Variable/run/apps.cache"

struct app_entry {
    char name[64];     /* display name from Info.toml [app].name */
    char exec[256];    /* full path to executable: /Applications/foo.app/foo */
    char icon[256];    /* full path to icon (Resources/...), or empty */
    char bundle[256];  /* full path to the .app directory */
};

static struct app_entry g_apps[MAX_APPS];
static int g_napps = 0;

/* Palette (matches the old compositor topbar). */
#define P_BAR    0x0F1722u
#define P_TITLE  0x2B3B55u
#define P_ACCENT 0x5E81ACu
#define P_FG     0xD8DEE9u
#define P_PROMPT 0x88C0D0u
#define P_CLOSE  0xBF616Au
#define P_MENU   0x1E2836u

static struct axw_display *g_disp;
static struct axw_compositor *g_comp;
static struct axw_shm *g_shm;
static struct axw_surface *g_surf;
static struct axw_buffer *g_buf;
static long g_shmid = -1;
static uint32_t g_surf_id;
static struct axgui_fb g_fb;
static struct ft_font *g_font;   /* FreeType UI font (DejaVuSans 16px) */
static int g_running = 1;
static int g_menu_open = 0;
static uint32_t g_prev_btn = 0;
static int g_need_draw = 1;

/* Helper: draw text with FreeType if available, else fall back to the
   Terminus bitmap font. axterm keeps the bitmap path; axpanel uses TTF.
   Text is clipped to the panel's clip rect via the framebuffer. */
static void panel_text(struct axgui_fb *fb, const char *s, int x, int y,
                       uint32_t fg, uint32_t bg)
{
    if (g_font)
        ft_font_draw_text(g_font, fb, s, x, y, fg, bg);
    else
        axgui_text(fb, s, x, y, fg, bg);
}

static int panel_text_width(const char *s)
{
    if (g_font)
        return ft_font_text_width(g_font, s);
    return (int)ax_utf8_width(s) * FONT_WIDTH;
}

static int panel_line_height(void)
{
    if (g_font)
        return ft_font_line_height(g_font);
    return FONT_HEIGHT;
}

static int cache_mtime_match(void)
{
    struct stat st;
    if (stat("/Applications", &st) < 0)
        return 0;
    int fd = open(APP_CACHE, O_RDONLY);
    if (fd < 0)
        return 0;
    char magic[8];
    long long cached_mtime = 0;
    if (read(fd, magic, 8) != 8 || memcmp(magic, "AXAPPS  ", 8) != 0)
    {
        close(fd);
        return 0;
    }
    if (read(fd, &cached_mtime, sizeof(cached_mtime)) != sizeof(cached_mtime))
    {
        close(fd);
        return 0;
    }
    close(fd);
    return cached_mtime == st.st_mtime;
}

static void cache_write(long long mtime)
{
    int fd = open(APP_CACHE, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return;
    char magic[8] = "AXAPPS  ";
    write(fd, magic, 8);
    write(fd, &mtime, sizeof(mtime));
    int count = g_napps;
    write(fd, &count, sizeof(count));
    for (int i = 0; i < g_napps; i++)
    {
        write(fd, g_apps[i].name, sizeof(g_apps[i].name));
        write(fd, g_apps[i].exec, sizeof(g_apps[i].exec));
        write(fd, g_apps[i].icon, sizeof(g_apps[i].icon));
        write(fd, g_apps[i].bundle, sizeof(g_apps[i].bundle));
    }
    close(fd);
}

static void cache_read(void)
{
    int fd = open(APP_CACHE, O_RDONLY);
    if (fd < 0)
        return;
    char magic[8];
    long long cached_mtime = 0;
    if (read(fd, magic, 8) != 8 || memcmp(magic, "AXAPPS  ", 8) != 0)
    {
        close(fd);
        return;
    }
    struct stat st;
    if (stat("/Applications", &st) < 0 || cached_mtime != st.st_mtime)
    {
        close(fd);
        return;
    }
    int count = 0;
    if (read(fd, &count, sizeof(count)) != sizeof(count) || count < 0 || count > MAX_APPS)
    {
        close(fd);
        return;
    }
    g_napps = 0;
    for (int i = 0; i < count && g_napps < MAX_APPS; i++)
    {
        struct app_entry *e = &g_apps[g_napps++];
        read(fd, e->name, sizeof(e->name));
        read(fd, e->exec, sizeof(e->exec));
        read(fd, e->icon, sizeof(e->icon));
        read(fd, e->bundle, sizeof(e->bundle));
    }
    close(fd);
}

static void spawn_app(int index)
{
    if (index < 0 || index >= g_napps)
        return;
    struct app_entry *e = &g_apps[index];
    char *argv[2];
    argv[0] = e->exec;
    argv[1] = 0;
    sys_spawnve(e->exec, argv, 0);
}

static void scan_applications(void)
{
    struct stat st;
    if (stat("/Applications", &st) < 0)
    {
        g_napps = 0;
        return;
    }

    /* Try the cache first. */
    if (cache_mtime_match())
    {
        cache_read();
        if (g_napps > 0)
            return;
    }

    g_napps = 0;
    struct vfs_dirent ents[40];
    int n = readdir("/Applications", ents, 40);
    if (n <= 0)
        return;

    for (int i = 0; i < n && g_napps < MAX_APPS; i++)
    {
        const char *nm = ents[i].name;
        if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0)))
            continue;
        size_t len = strlen(nm);
        if (len < 5 || strcmp(nm + len - 4, ".app") != 0)
            continue;
        if (ents[i].type != DT_DIR)
            continue;

        struct app_entry *e = &g_apps[g_napps];
        snprintf(e->bundle, sizeof(e->bundle), "/Applications/%s", nm);

        /* Parse Info.toml. */
        char infopath[256];
        snprintf(infopath, sizeof(infopath), "%s/Info.toml", e->bundle);
        toml_entry_t toml[TOML_MAX_ENTRIES];
        int tcount = toml_parse_file(infopath, toml, TOML_MAX_ENTRIES);
        if (tcount < 0)
        {
            /* No Info.toml: fall back to using the bundle name as-is. */
            strncpy(e->name, nm, sizeof(e->name) - 1);
            e->name[sizeof(e->name) - 1] = 0;
            /* Strip trailing .app for the display name. */
            char *dot = strrchr(e->name, '.');
            if (dot)
                *dot = 0;
            snprintf(e->exec, sizeof(e->exec), "%s/%s", e->bundle, nm);
            e->exec[sizeof(e->exec) - 1] = 0;
            e->icon[0] = 0;
            g_napps++;
            continue;
        }

        const char *name = toml_get_string(toml, tcount, "app", "name");
        if (name && name[0])
            strncpy(e->name, name, sizeof(e->name) - 1);
        else
        {
            strncpy(e->name, nm, sizeof(e->name) - 1);
            char *dot = strrchr(e->name, '.');
            if (dot)
                *dot = 0;
        }
        e->name[sizeof(e->name) - 1] = 0;

        const char *exec_rel = toml_get_string(toml, tcount, "app", "exec");
        if (exec_rel && exec_rel[0])
            snprintf(e->exec, sizeof(e->exec), "%s/%s", e->bundle, exec_rel);
        else
            snprintf(e->exec, sizeof(e->exec), "%s/%s", e->bundle, nm);
        e->exec[sizeof(e->exec) - 1] = 0;

        const char *icon = toml_get_string(toml, tcount, "app", "icon");
        if (icon && icon[0])
            snprintf(e->icon, sizeof(e->icon), "%s/%s", e->bundle, icon);
        else
            e->icon[0] = 0;
        e->icon[sizeof(e->icon) - 1] = 0;

        /* Load bundled libraries immediately upon startup: touch each one so
           the kernel can resolve them at exec time (they're not in the
           standard /Libraries path). */
        char *lib_paths[TOML_MAX_ARRAY];
        int nlibs = toml_get_string_array(toml, tcount, "libraries", "paths",
                                          lib_paths, TOML_MAX_ARRAY);
        for (int j = 0; j < nlibs; j++)
        {
            char full[512];
            snprintf(full, sizeof(full), "%s/%s", e->bundle, lib_paths[j]);
            int lfd = open(full, O_RDONLY);
            if (lfd >= 0)
                close(lfd);
        }

        g_napps++;
    }

    /* Persist the index so next startup is faster. */
    cache_write(st.st_mtime);
    printf("axpanel: indexed %d applications from /Applications\n", g_napps);
}

static int menu_height(void)
{
    int rows = 5 + g_napps;
    return MENU_TOP + 8 + rows * panel_line_height() + 4;
}

/* Spawn a terminal as the session user (from /var/run/gui-session
   written by axlogin), optionally running `initial` via -c. */
static void spawn_terminal(const char *initial)
{
    long uid = -1, gid = -1;
    int fd = open("/var/run/gui-session", 0);
    if (fd >= 0)
    {
        char buf[64];
        long r = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (r > 0)
        {
            char *end;
            buf[r] = 0;
            uid = strtol(buf, &end, 10);
            if (end != buf)
                gid = strtol(end, &end, 10);
            if (uid < 0)
            {
                uid = -1;
                gid = -1;
            }
        }
    }
    /* argv-vector spawn (no string splitting): the -c payload stays
       a single argument however many spaces it contains, and a
       crafted session value cannot inject extra axterm flags. */
    {
        char uidbuf[24], gidbuf[24];
        char *argv[8];
        int argc = 0;
        argv[argc++] = "/bin/axterm";
        if (uid >= 0)
        {
            snprintf(uidbuf, sizeof(uidbuf), "%ld", uid);
            snprintf(gidbuf, sizeof(gidbuf), "%ld", gid);
            argv[argc++] = "--user";
            argv[argc++] = uidbuf;
            argv[argc++] = gidbuf;
        }
        if (initial && initial[0])
        {
            argv[argc++] = "-c";
            argv[argc++] = (char *)initial;
        }
        argv[argc] = 0;
        sys_spawnve("/bin/axterm", argv, 0);
    }
}

static void spawn_prog(const char *prog)
{
    char path[128];
    if (prog[0] == '/')
        snprintf(path, sizeof(path), "%s", prog);
    else
        snprintf(path, sizeof(path), "/bin/%s", prog);
    char *argv[2];
    argv[0] = path;
    argv[1] = 0;
    sys_spawnve(path, argv, 0);
}

static void panel_paint(void);

/* Reallocate the panel buffer to w x h and re-attach. */
static void panel_resize(int w, int h)
{
    long new_shmid;
    uint8_t *map;
    struct axw_buffer *new_buf;
    struct axw_buffer *old_buf;
    long old_shmid;
    if (w < 200 || h < PANEL_H)
        return;
    if ((uint32_t)w == g_fb.w && (uint32_t)h == g_fb.h)
        return;
    new_shmid = shm_create((size_t)w * (size_t)h * 4u);
    if (new_shmid <= 0)
        return;
    map = (uint8_t *)shm_attach(new_shmid);
    if (!map)
    {
        shm_destroy(new_shmid);
        return;
    }
    new_buf = axw_shm_create_pool(g_shm, new_shmid, (uint32_t)w,
                                  (uint32_t)h, AXW_FORMAT_XRGB8888);
    if (!new_buf)
    {
        shm_destroy(new_shmid);
        return;
    }
    old_buf = g_buf;
    old_shmid = g_shmid;
    g_buf = new_buf;
    g_shmid = new_shmid;
    g_fb.w = (uint32_t)w;
    g_fb.h = (uint32_t)h;
    g_fb.pitch = (uint32_t)w * 4u;
    g_fb.size = (uint64_t)w * (uint64_t)h * 4u;
    g_fb.px = (uint32_t *)map;
    g_fb.handle = new_buf->id;
    /* Paint BEFORE attaching so opening the menu never composites the
       zeroed buffer. */
    panel_paint();
    axw_surface_attach(g_surf, new_buf, 0, 0);
    axw_surface_damage(g_surf, 0, 0, w, h);
    axw_surface_commit(g_surf);
    if (old_buf)
        axw_buffer_destroy(old_buf);
    if (old_shmid > 0)
        shm_destroy(old_shmid);
    g_need_draw = 0;
}

static void panel_paint(void)
{
    long now = (long)time(0);
    char clock[32];
    int hh, mm, ss, row = 0, i;
    if (!g_fb.px)
        return;
    axgui_fill(&g_fb, 0, 0, (int)g_fb.w, PANEL_H, P_BAR);
    axgui_fill(&g_fb, 4, 3, 92, 18, g_menu_open ? P_ACCENT : P_TITLE);
    panel_text(&g_fb, "axiome", 12, 4, P_FG, g_menu_open ? P_ACCENT : P_TITLE);
    if (now < 0) now = 0;
    ss = (int)((now % 60 + 60) % 60);
    mm = (int)(((now / 60) % 60 + 60) % 60);
    hh = (int)(((now / 3600) % 24 + 24) % 24);
    snprintf(clock, sizeof(clock), "%02d:%02d:%02d UTC", hh, mm, ss);
    panel_text(&g_fb, clock,
               (int)g_fb.w / 2 - panel_text_width(clock) / 2, 4, P_FG, P_BAR);
    axgui_fill(&g_fb, (int)g_fb.w - 120, 3, 56, 18, P_TITLE);
    panel_text(&g_fb, "+Term", (int)g_fb.w - 112, 4, P_FG, P_TITLE);

    if (g_menu_open && (int)g_fb.h > PANEL_H)
    {
        int mh = (int)g_fb.h - MENU_TOP;
        axgui_fill(&g_fb, MENU_X, MENU_TOP, MENU_W, mh, P_MENU);
        axgui_rect(&g_fb, MENU_X, MENU_TOP, MENU_W, mh, P_ACCENT);
        panel_text(&g_fb, "+ New terminal", 12, MENU_TOP + 4 + row++ * panel_line_height(),
                   P_PROMPT, P_MENU);
        panel_text(&g_fb, "= System info", 12, MENU_TOP + 4 + row++ * panel_line_height(),
                   P_FG, P_MENU);
        panel_text(&g_fb, "R Restart", 12, MENU_TOP + 4 + row++ * panel_line_height(),
                   P_PROMPT, P_MENU);
        panel_text(&g_fb, "P Power off", 12, MENU_TOP + 4 + row++ * panel_line_height(),
                   P_CLOSE, P_MENU);
        panel_text(&g_fb, "L Log out", 12, MENU_TOP + 4 + row++ * panel_line_height(),
                   P_PROMPT, P_MENU);
        for (i = 0; i < g_napps; i++)
        {
            char entry[80];
            snprintf(entry, sizeof(entry), "  %s", g_apps[i].name);
            panel_text(&g_fb, entry, 12, MENU_TOP + 4 + row++ * panel_line_height(),
                       P_FG, P_MENU);
        }
    }
}

static void panel_draw(void)
{
    panel_paint();
    axw_surface_damage(g_surf, 0, 0, (int)g_fb.w, (int)g_fb.h);
    axw_surface_commit(g_surf);
    g_need_draw = 0;
}

static void panel_set_menu(int open)
{
    int w = (int)g_fb.w;
    if (open == g_menu_open)
        return;
    g_menu_open = open;
    panel_resize(w, open ? menu_height() : PANEL_H);
    g_need_draw = 1;
}

static void panel_click(int x, int y)
{
    int w = (int)g_fb.w;
    if (y < PANEL_H)
    {
        if (x >= 4 && x < 96)
        {
            panel_set_menu(!g_menu_open);
            return;
        }
        if (x >= w - 120 && x < w - 64)
        {
            panel_set_menu(0);
            spawn_terminal(0);
            return;
        }
        return;
    }
    if (g_menu_open && x >= MENU_X && x < MENU_X + MENU_W)
    {
        int lh = panel_line_height();
        int idx = (y - MENU_TOP - 4) / lh;
        int row = 0;
        if (idx == row++)
        {
            panel_set_menu(0);
            spawn_terminal(0);
            return;
        }
        if (idx == row++)
        {
            panel_set_menu(0);
            spawn_prog("axinfo");
            return;
        }
        if (idx == row++)
        {
            panel_set_menu(0);
            sys_reboot();
            return;
        }
        if (idx == row++)
        {
            panel_set_menu(0);
            sys_poweroff();
            return;
        }
        if (idx == row++)
        {
            panel_set_menu(0);
            axw_panel_logout(g_surf);
            return;
        }
        for (int i = 0; i < g_napps; i++)
        {
            if (idx == row++)
            {
                panel_set_menu(0);
                spawn_app(i);
                return;
            }
        }
    }
}

static int panel_event_handler(struct axw_display *d, uint32_t sender_id,
                               uint16_t opcode, const uint32_t *args, int nargs)
{
    (void)d;
    if (!g_surf || sender_id != g_surf_id)
        return 0;
    if (opcode == AXW_SURFACE_CLOSE)
    {
        g_running = 0;
        return 0;
    }
    if (opcode == AXW_SURFACE_CONFIGURE && nargs >= 3)
    {
        panel_resize((int)args[1], (int)args[2]);
        return 0;
    }
    if (opcode == AXW_PANEL_TOGGLE_MENU)
    {
        panel_set_menu(!g_menu_open);
        return 0;
    }
    if (opcode == AXW_PANEL_CLOSE_MENU)
    {
        panel_set_menu(0);
        return 0;
    }
    if (opcode == AXW_POINTER_BUTTON && nargs >= 3)
    {
        int x = (int)(args[1] & 0xFFFFu);
        int y = (int)((args[1] >> 16) & 0xFFFFu);
        uint32_t btn = args[2];
        uint32_t pressed = btn & ~g_prev_btn;
        g_prev_btn = btn;
        if (pressed & AXINPUT_BTN_LEFT)
            panel_click(x, y);
        return 0;
    }
    if (opcode == AXW_POINTER_MOTION && nargs >= 3)
        g_prev_btn = args[2];
    return 0;
}

int main(int argc, char **argv)
{
    int fd;
    struct axw_registry *reg;
    long last_clock = -1;
    (void)argc; (void)argv;
    printf("axpanel: starting DE panel\n");

    fd = axw_connect("/devices/axw0");
    if (fd < 0)
        fd = axw_connect("/Devices/axw0");
    if (fd < 0)
    {
        printf("axpanel: cannot connect to /devices/axw0\n");
        return 1;
    }
    g_disp = axw_display_create(fd);
    if (!g_disp)
        return 1;
    axw_display_set_event_handler(g_disp, panel_event_handler, NULL);
    reg = axw_display_get_registry(g_disp);
    if (!reg)
        return 1;
    g_comp = axw_registry_bind_compositor(reg);
    g_shm = axw_registry_bind_shm(reg);
    if (!g_comp || !g_shm)
        return 1;

    g_shmid = shm_create((size_t)640 * PANEL_H * 4u);
    if (g_shmid <= 0)
        return 1;
    g_buf = axw_shm_create_pool(g_shm, g_shmid, 640, PANEL_H,
                                AXW_FORMAT_XRGB8888);
    if (!g_buf)
        return 1;
    memset(&g_fb, 0, sizeof(g_fb));
    g_fb.fd = -1;
    g_fb.w = 640;
    g_fb.h = PANEL_H;
    g_fb.pitch = 640 * 4u;
    g_fb.px = (uint32_t *)shm_attach(g_shmid);
    if (!g_fb.px)
        return 1;
    g_fb.handle = g_buf->id;
    g_fb.size = (uint64_t)640 * PANEL_H * 4u;

    g_surf = axw_compositor_create_surface(g_comp);
    if (!g_surf)
        return 1;
    axw_surface_attach(g_surf, g_buf, 0, 0);
    axw_surface_set_title(g_surf, "Panel");
    axw_surface_set_panel(g_surf);
    g_surf_id = axw_surface_id(g_surf);

    /* Load the FreeType UI font; fall back to bitmap if unavailable. */
    g_font = ft_font_load("/System/Fonts/DejaVuSans.ttf", 16);
    if (!g_font)
        printf("axpanel: FreeType font load failed, using bitmap fallback\n");
    else
        printf("axpanel: FreeType font loaded\n");

    scan_applications();
    printf("axpanel: panel surface %u registered\n", g_surf_id);

    while (g_running)
    {
        long now;
        axw_dispatch(g_disp);
        now = (long)time(0);
        if (now != last_clock)
        {
            last_clock = now;
            g_need_draw = 1;
        }
        if (g_need_draw)
            panel_draw();
        {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            poll(&pfd, 1, 250);
        }
    }

    if (g_font)
        ft_font_free(g_font);
    if (g_surf)
        axw_surface_destroy(g_surf);
    if (g_buf)
        axw_buffer_destroy(g_buf);
    shm_destroy(g_shmid);
    axw_display_destroy(g_disp);
    return 0;
}
