/* axdisplay-server.c — axiome display server (compositor).
   Owns /dev/dri/card0 (DRM master) and /devices/axw0 (protocol server).
   Composites client surfaces onto the scanout and page-flips.
   Single session, GOP backend only. Ports the guixd/axwm desktop shell
   (decorations, top bar, menu, input dispatch, drag/close) onto the axw
   protocol. */

#include "axw-protocol.h"
#include "axgui.h"
#include "ft_font.h"
#include "syscall.h"
#include "drm/drm_ioctl.h"
#include "signal.h"
#include "errno.h"
#include "poll.h"
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "time.h"
#include <stddef.h>
#include <stdint.h>

/* ---- shell geometry (matches old guixd/axwm) ---- */
#define TOPBAR 24
#define TITLEBAR 20
#define FRAME_X 8
#define FRAME_TOP (TITLEBAR + 6)
#define FRAME_BOT 6

#define CURS_W 12
#define CURS_H 12

/* Palette (canonical 0x00RRGGBB, matches old compositors). */
#define D_BG     0x1B2A4Au
#define D_BG2    0x16233Cu
#define D_BAR    0x0F1722u
#define D_WinBG  0x101418u
#define D_Title  0x2B3B55u
#define D_TitleF 0x3D5A80u
#define D_FG     0xD8DEE9u
#define D_Prompt 0x88C0D0u
#define D_Accent 0x5E81ACu
#define D_Close  0xBF616Au
#define D_Menu   0x1E2836u
#define D_Dim    0x4C566Au

/* ---- DRM ioctl wrappers (raw, since we're the server) ---- */

static int drm_fd = -1;

static int drm_ioctl_raw(uint32_t op, void *arg, size_t argsz)
{
    struct drm_cmd cmd;
    cmd.magic = DRM_IOCTL_MAGIC;
    cmd.op = op;
    size_t cp = argsz < sizeof(cmd.args) ? argsz : sizeof(cmd.args);
    __builtin_memcpy(cmd.args, arg, cp);
    long r = write(drm_fd, &cmd, sizeof(cmd));
    if (r != (long)sizeof(cmd))
        return -1;
    __builtin_memcpy(arg, cmd.args, cp);
    return 0;
}

static int drm_get_mode(uint32_t *w, uint32_t *h, uint32_t *pitch, uint32_t *bpp)
{
    uint32_t out[5];
    long r = read(drm_fd, out, sizeof(out));
    if (r != (long)sizeof(out))
        return -1;
    if (w) *w = out[0];
    if (h) *h = out[1];
    if (pitch) *pitch = out[2];
    if (bpp) *bpp = out[3];
    return 0;
}

static int drm_gem_create(uint32_t size, uint32_t *handle)
{
    struct drm_gem_create gc;
    gc.size = size;
    gc.handle = 0;
    gc.pad = 0;
    if (drm_ioctl_raw(DRM_IOCTL_GEM_CREATE, &gc, sizeof(gc)) < 0)
        return -1;
    *handle = gc.handle;
    return 0;
}

/* Frame damage accumulated during render_frame_simple (screen coords),
   presented via DRM_DIRTYFB so the kernel copies only damaged rows
   instead of the whole scanout on every cursor move / keystroke. */
static int g_dmg_valid = 0;
static int32_t g_dmg_x0, g_dmg_y0, g_dmg_x1, g_dmg_y1;

static void dmg_reset(void)
{
    g_dmg_valid = 0;
    g_dmg_x0 = g_dmg_y0 = 0;
    g_dmg_x1 = g_dmg_y1 = 0;
}

static void dmg_add(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0)
        return;
    if (!g_dmg_valid)
    {
        g_dmg_x0 = x;
        g_dmg_y0 = y;
        g_dmg_x1 = x + w;
        g_dmg_y1 = y + h;
        g_dmg_valid = 1;
        return;
    }
    if (x < g_dmg_x0) g_dmg_x0 = x;
    if (y < g_dmg_y0) g_dmg_y0 = y;
    if (x + w > g_dmg_x1) g_dmg_x1 = x + w;
    if (y + h > g_dmg_y1) g_dmg_y1 = y + h;
}

static int drm_dirtyfb(uint32_t fb_id, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct drm_mode_dirtyfb df;
    memset(&df, 0, sizeof(df));
    df.fb_id = fb_id;
    df.x = x;
    df.y = y;
    df.w = w;
    df.h = h;
    return ioctl(drm_fd, DRM_IOCTL_DIRTYFB, &df) < 0 ? -1 : 0;
}

static int drm_page_flip(uint32_t crtc_id, uint32_t fb_id, uint32_t flags)
{
    struct drm_mode_page_flip pf;
    pf.crtc_id = crtc_id;
    pf.fb_id = fb_id;
    pf.flags = flags;
    pf.pad = 0;
    return drm_ioctl_raw(DRM_IOCTL_PAGE_FLIP, &pf, sizeof(pf));
}

/* ---- server state ---- */

static int axw_fd = -1;          /* /devices/axw0 (server side, broadcasts to clients) */
static int g_input_fd = -1;      /* /devices/input0 for cursor polling */
static struct axgui_fb scanout;  /* scanout framebuffer */
static uint32_t scanout_handle = 0;
/* Second scanout buffer: full composites draw into the back buffer and
   flip it in, so a composite preempted mid-frame is never on screen.
   The damage/cursor path always works on the front (last flipped). */
static uint32_t *s_scanout_px[2];
static uint32_t s_scanout_hd[2];
static int s_scanout_front;
static uint32_t scanout_w = 0, scanout_h = 0;
static uint32_t crtc_id = 1;

#define MAX_CLIENTS 16
#define MAX_SURFACES 32
#define MAX_BUFFERS 32

struct client {
    int used;
    uint32_t conn_id;
};

struct surface {
    int used;
    uint32_t id;
    long pid;               /* client that owns this surface, -1 if none */
    int32_t x, y;               /* frame origin */
    uint32_t w, h;              /* content size */
    uint32_t buffer_id;
    int dirty;
    int32_t dirty_x, dirty_y, dirty_w, dirty_h;
    /* Pending frame state: ATTACH/DAMAGE stage a new frame; only COMMIT
       publishes it to the compositor. */
    uint32_t pending_buffer_id;
    int pending_attach;
    int pending_damage;
    int32_t pending_dx, pending_dy, pending_dw, pending_dh;
    /* The compositor sends RELEASE once it has finished reading the
       committed buffer, allowing the client to reuse it safely. */
    int release_pending;
    uint32_t release_buffer_id;
    /* Close-request grace period (ask the app to quit before forcing it). */
    int close_pending;
    long close_deadline_ms;
    int frame_dirty; /* geometry/focus changed: needs full composite */
    char title[48];
    uint32_t z; /* stacking order: higher is on top; bumped on focus */
    int fullscreen; /* decoration-free, covers scanout, hides topbar */
    int panel;      /* DE panel strip surface (axpanel), no decorations */
    int focused;
    int content_valid; /* client painted+damaged since last attach */
    int trans_out;     /* sliding out during a stage transition */
    int dragging;
    int drag_ox, drag_oy;
    int dead;
};

struct buffer {
    int used;
    uint32_t id;
    long shmid;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint8_t *map;   /* shm_attach()'d pointer */
};

static struct client g_clients[MAX_CLIENTS];
static struct surface g_surfaces[MAX_SURFACES];
static struct buffer g_buffers[MAX_BUFFERS];
static uint32_t g_next_surface_id = 1;
static uint32_t g_next_buffer_id = 1;
static uint32_t g_next_z = 1;

/* Server-owned clipboard (shared across clients). */
static char g_clipboard[240];
static int g_clipboard_len = 0;

/* ---- cursor state ---- */
static int32_t g_cursor_x = 0;
static int32_t g_cursor_y = 0;
static uint32_t g_cursor_btn = 0;
static uint32_t g_cursor_save[CURS_W * CURS_H]; /* pixels: must be 32-bit (was uint8_t: restore wrote back only the blue byte) */
static int g_cursor_save_ok = 0;
static int g_cursor_save_x = 0, g_cursor_save_y = 0;

/* ---- shell state ---- */
/* Set when the persistent scanout must be fully repainted (surface
   create/destroy, geometry or focus change). */
static int g_full_render = 1;
static int g_focus_idx = -1;    /* index into g_surfaces */
static int g_drag_idx = -1;     /* index into g_surfaces being dragged */
/* Resize-edge drag state (edges: 1=left 2=right 4=bottom). */
static int g_resize_idx = -1;
static int g_resize_edge = 0;
static int g_resize_start_x, g_resize_start_y;
static int32_t g_resize_orig_x, g_resize_orig_y;
static uint32_t g_resize_orig_w, g_resize_orig_h;
static uint32_t g_resize_sent_w, g_resize_sent_h; /* last CONFIGURE sent */
static int32_t g_resize_cur_x;                     /* desired (drag target) */
static uint32_t g_resize_cur_w, g_resize_cur_h;

/* ---- render flag: set by protocol handlers, cleared after render ---- */
static int g_need_render = 0;

/* Title handed to spawn_client_now, applied only to the surface whose
   owner pid matches the spawned pid (the client may later override it
   via SET_TITLE). Pid matching matters: panel/session spawns interleave
   at boot, and an unmatched pending title landed on whatever surface
   attached next (login windows titled "Terminal"). */
static char g_pending_title[48];
static long g_pending_title_pid = -1;
static struct ft_font *g_font;   /* FreeType UI font (DejaVuSans 16px) */

/* ---- spawn tracking: prevent auto-spawn storm while a process starts up ---- */
static int g_spawn_pending = 0;     /* 1 = a spawn is in flight, awaiting attach */
static long g_spawn_pending_since = 0;
static long g_last_spawn_pid = -1;

/* ---- session state machine: OOBE -> login -> user session -> login ---- */
enum sess_kind { SESS_OOBE = 0, SESS_LOGIN = 1, SESS_USER = 2 };
static int g_sess_kind = SESS_OOBE;
static long g_sess_pid = -1;     /* pid of oobe/login/USER axterm */
static long g_sess_uid = -1;
static long g_sess_gid = -1;
static long g_sess_retry_at = 0;
/* Slot of the previous session child's surface retained on screen
   across a stage transition (freed when the replacement attaches, or
   on entering the desktop). Keeping it avoids compositing the bare
   desktop between OOBE and login. */
static int g_sess_stale_idx = -1;
/* Pid of a login process pre-spawned (in --wait mode) alongside OOBE so
   the OOBE->login transition does not pay full exec latency. */
static long g_preload_pid = -1;
/* Set once the first fullscreen session surface attaches. Before that
   (boot), the compositor presents a solid axmui-background colour
   instead of flashing the bare desktop + panel. */
static int g_session_attached = 0;
/* Set when started with --no-session: skip the OOBE/login bootstrap
   (install-environment mode). The flag is set from the service
   command line, i.e. by the system service config, not by user
   programs. */
static int g_skip_session = 0;
/* DE panel process (axpanel): top strip + menu, separate client. */
static long g_panel_pid = -1;
static long g_panel_retry_at = 0;

/* ---- helper: send an axw event to all clients (server broadcasts) ---- */

/* Returns 0 on success, -1 if the frame could not be delivered. */
static int axw_send_event(uint32_t sender_id, uint16_t opcode,
                           const uint32_t *args, int nargs)
{
    if (axw_fd < 0 || nargs < 0 || nargs > AXW_MAX_ARGS)
        return -1;
    uint8_t buf[AXW_HDR_SIZE + AXW_MAX_ARGS * 4];
    struct axw_msg_hdr *hdr = (struct axw_msg_hdr *)buf;
    hdr->sender_id = sender_id;
    hdr->conn_id = 0;   /* kernel stamps the real conn id */
    hdr->opcode = opcode;
    hdr->size = (uint16_t)(AXW_HDR_SIZE + (uint32_t)nargs * 4u);
    if (nargs > 0)
        __builtin_memcpy(buf + AXW_HDR_SIZE, args, (size_t)nargs * 4u);
    if (write(axw_fd, buf, hdr->size) != (long)hdr->size)
        return -1;
    return 0;
}

static void send_output_events(void)
{
    /* Announce output geometry + mode to all bound clients. */
    uint32_t a[7] = { 0, 0, (int32_t)scanout_w, (int32_t)scanout_h, 0, 0, 0 };
    axw_send_event(AXW_ID_OUTPUT, AXW_OUTPUT_GEOMETRY, a, 7);
    uint32_t m[4] = { 1u, (int32_t)scanout_w, (int32_t)scanout_h, 60000u };
    axw_send_event(AXW_ID_OUTPUT, AXW_OUTPUT_MODE, m, 4);
    axw_send_event(AXW_ID_OUTPUT, AXW_OUTPUT_DONE, 0, 0);
}

/* ---- surface management ---- */

static struct surface *surface_find(uint32_t id)
{
    for (int i = 0; i < MAX_SURFACES; i++)
        if (g_surfaces[i].used && g_surfaces[i].id == id)
            return &g_surfaces[i];
    return 0;
}

static struct surface *surface_alloc(uint32_t id, long pid)
{
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        if (!g_surfaces[i].used)
        {
            struct surface *s = &g_surfaces[i];
            memset(s, 0, sizeof(*s));
            s->used = 1;
            s->id = id;
            s->pid = pid;
            s->x = 60 + (i % 4) * 28;
            s->y = TOPBAR + 30 + (i % 4) * 24;
            if (s->x + (int)(FRAME_X * 2) > (int)scanout.w - 8)
                s->x = (int)scanout.w - 8 - (int)(FRAME_X * 2);
            if (s->x < 0) s->x = 0;
            if (s->y + (int)(FRAME_TOP + FRAME_BOT) > (int)scanout.h - 8)
                s->y = (int)scanout.h - 8 - (int)(FRAME_TOP + FRAME_BOT);
            if (s->y < TOPBAR) s->y = TOPBAR;
            snprintf(s->title, sizeof(s->title), "Window");
            s->z = g_next_z++;
            s->frame_dirty = 1;
            return s;
        }
    }
    return 0;
}

static int g_hover_idx = -1; /* surface slot under cursor, for enter/leave */

/* Stage-transition wipe: the retained outgoing fullscreen frame stays on
   screen and the incoming scene is revealed right-to-left over
   TRANS_STEPS frames (frame-stepped, not wall-clock, so the animation
   takes the same number of frames at any host speed). Only the exposed
   band is composited and presented per step. */
#define TRANS_STEPS 6
static int g_trans_idx = -1;
static int g_trans_active = 0;
static int g_trans_step = 0;
/* Scene generation: bumped by anything that changes what the screen
   should show. The wipe records it at start and falls back to a full
   composite if the scene changed while earlier bands were drawn. */
static uint32_t g_scene_gen = 1;
static uint32_t g_trans_gen = 1;
static int g_trans_scene_dirty = 0;
static int g_trans_fs = -1;
static void trans_start(int idx)
{
    if (idx < 0 || idx >= MAX_SURFACES || !g_surfaces[idx].used)
        return;
    g_surfaces[idx].trans_out = 1;
    g_trans_idx = idx;
    g_trans_active = 1;
    g_trans_step = 0;
    g_trans_gen = g_scene_gen;
    g_trans_scene_dirty = 0;
    g_trans_fs = -1;
}

static void surface_free(struct surface *s)
{
    if (!s) return;
    s->used = 0;
    s->dead = 1;
    g_scene_gen++;
    g_full_render = 1; /* underlying pixels must be repainted */
    if (g_focus_idx >= 0 && &g_surfaces[g_focus_idx] == s)
    {
        g_focus_idx = -1;
        sys_set_foreground(0); /* no focused application (§7.2) */
    }
    if (g_drag_idx >= 0 && &g_surfaces[g_drag_idx] == s)
        g_drag_idx = -1;
    if (g_resize_idx >= 0 && &g_surfaces[g_resize_idx] == s)
        g_resize_idx = -1;
    if (g_hover_idx >= 0 && &g_surfaces[g_hover_idx] == s)
        g_hover_idx = -1;
    if (g_trans_idx >= 0 && &g_surfaces[g_trans_idx] == s)
    {
        g_trans_idx = -1;
        g_trans_active = 0;
    }
    if (g_sess_stale_idx >= 0 && &g_surfaces[g_sess_stale_idx] == s)
        g_sess_stale_idx = -1;
}

static void surface_focus(int idx)
{
    if (idx < 0 || idx >= MAX_SURFACES || !g_surfaces[idx].used)
        return;
    /* Already focused: no-op. The motion path used to call this per
       mouse packet, and the unconditional z-bump + g_full_render below
       forced a full composite + full-screen flip for every cursor move
       (the login/OOBE cursor lag; measured 22 full renders for 10
       mouse moves, zero dirty-rect presents). */
    if (idx == g_focus_idx && g_surfaces[idx].focused)
        return;
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        int nf = (i == idx);
        if (g_surfaces[i].used && g_surfaces[i].focused != nf)
            g_surfaces[i].frame_dirty = 1;
        g_surfaces[i].focused = nf;
    }
    g_focus_idx = idx;
    /* Raise on focus: the focused window composites on top and wins
       hit-testing (previously slot index was both, so the rearmost
       window stole clicks from the one drawn over it). */
    g_surfaces[idx].z = g_next_z++;
    g_scene_gen++;
    g_full_render = 1;
    /* Tell the kernel which application is focused (§7.2): its group
       gets doubled weight within its QoS bucket. Best-effort: -EPERM
       when this server has no CAP_SYS_ADMIN. */
    if (g_surfaces[idx].pid > 0)
        sys_set_foreground((int)g_surfaces[idx].pid);
}

static void send_pointer_event(struct surface *target, uint16_t opcode,
                               int32_t x, int32_t y, uint32_t btn)
{
    if (!target) return;
    uint32_t args[3] = { target->id,
                         (uint32_t)((uint32_t)x & 0xFFFFu) |
                         (uint32_t)(((uint32_t)y & 0xFFFFu) << 16),
                         btn };
    axw_send_event(target->id, opcode, args, 3);
}

static int fullscreen_top(void);

static int surface_find_at(int x, int y)
{
    /* A fullscreen surface is modal: it owns every pointer event,
       including over the top strip where the (hidden) panel sits. */
    int fs = fullscreen_top();
    if (fs >= 0)
        return fs;
    int best = -1;
    uint32_t best_z = 0;
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        int bw, bh;
        if (!s->used || s->dead)
            continue;
        if (s->panel || s->fullscreen)
        {
            bw = (int)s->w;
            bh = (int)s->h;
        }
        else
        {
            bw = (int)(s->w + FRAME_X * 2);
            bh = (int)(FRAME_TOP + s->h + FRAME_BOT);
        }
        if (x >= s->x && x < s->x + bw && y >= s->y && y < s->y + bh)
        {
            if (best < 0 || s->z > best_z)
            {
                best = i;
                best_z = s->z;
            }
        }
    }
    return best;
}

/* ---- buffer management ---- */

static struct buffer *buffer_find(uint32_t id)
{
    for (int i = 0; i < MAX_BUFFERS; i++)
        if (g_buffers[i].used && g_buffers[i].id == id)
            return &g_buffers[i];
    return 0;
}

static struct buffer *buffer_alloc(uint32_t id, long shmid,
                                   uint32_t width, uint32_t height,
                                   uint32_t pitch)
{
    (void)pitch;
    for (int i = 0; i < MAX_BUFFERS; i++)
    {
        if (!g_buffers[i].used)
        {
            struct buffer *b = &g_buffers[i];
            memset(b, 0, sizeof(*b));
            b->used = 1;
            b->id = id;
            b->shmid = shmid;
            b->width = width;
            b->height = height;
            b->pitch = width * 4;
            b->map = (uint8_t *)shm_attach(shmid);
            if (!b->map)
            {
                memset(b, 0, sizeof(*b));
                return 0;
            }
            return b;
        }
    }
    return 0;
}

static void buffer_free(struct buffer *b)
{
    if (!b) return;
    /* Detach any surface still pointing at this buffer, then drop the
       server's shm reference (shm_destroy is refcounted in the kernel:
       the client's own mapping keeps the frames alive). */
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        if (!g_surfaces[i].used)
            continue;
        if (g_surfaces[i].buffer_id == b->id)
            g_surfaces[i].buffer_id = 0;
        if (g_surfaces[i].pending_buffer_id == b->id)
        {
            g_surfaces[i].pending_buffer_id = 0;
            g_surfaces[i].pending_attach = 0;
        }
        if (g_surfaces[i].release_buffer_id == b->id)
            g_surfaces[i].release_pending = 0;
    }
    if (b->shmid > 0)
        shm_destroy(b->shmid);
    b->used = 0;
    b->map = 0;
    b->shmid = 0;
}

/* ---- cursor snapshot/restore ---- */
static void cursor_snapshot(struct axgui_fb *fb, int x, int y)
{
    int r, c;
    if (!fb || !fb->px)
        return;
    for (r = 0; r < CURS_H; r++)
    {
        for (c = 0; c < CURS_W; c++)
        {
            int px = x + c, py = y + r;
            if (px < 0 || py < 0 || (uint32_t)px >= fb->w || (uint32_t)py >= fb->h)
                g_cursor_save[(size_t)r * CURS_W + c] = 0;
            else
                g_cursor_save[(size_t)r * CURS_W + c] =
                    fb->px[(size_t)py * (fb->pitch / 4) + (size_t)px];
        }
    }
    g_cursor_save_x = x;
    g_cursor_save_y = y;
    g_cursor_save_ok = 1;
}

static void cursor_restore(struct axgui_fb *fb)
{
    int r, c;
    if (!g_cursor_save_ok || !fb || !fb->px)
        return;
    for (r = 0; r < CURS_H; r++)
    {
        for (c = 0; c < CURS_W; c++)
        {
            int px = g_cursor_save_x + c, py = g_cursor_save_y + r;
            if (px < 0 || py < 0 || (uint32_t)px >= fb->w || (uint32_t)py >= fb->h)
                continue;
            fb->px[(size_t)py * (fb->pitch / 4) + (size_t)px] =
                g_cursor_save[(size_t)r * CURS_W + c];
        }
    }
    g_cursor_save_ok = 0;
}

static void draw_cursor(struct axgui_fb *fb, int x, int y)
{
    axgui_cursor(fb, x, y);
}

/* ---- protocol message reading ---- */

/* Kernel-authenticated sender check: resolve the stamped conn_id to
   its pid (cached; conn ids are unique per open) and require the
   surface-shaped sender_id's pid component to match. */
static int axw_sender_ok(const struct axw_msg_hdr *hdr)
{
    static struct { uint32_t conn; int pid; } cache[16];
    static int ncache;
    if (hdr->conn_id == 0)
        return 0;
    int pid = -1;
    for (int i = 0; i < ncache; i++)
        if (cache[i].conn == hdr->conn_id)
            pid = cache[i].pid;
    if (pid < 0)
    {
        struct axw_conn_pid req;
        req.conn_id = hdr->conn_id;
        req.pid = -1;
        if (ioctl(axw_fd, AXW_IOC_CONN_PID, &req) != 0 || req.pid < 0)
            return 0;
        pid = req.pid;
        if (ncache < 16)
        {
            cache[ncache].conn = hdr->conn_id;
            cache[ncache].pid = pid;
            ncache++;
        }
    }
    return ((hdr->sender_id >> 16) & 0x7FFFu) == (uint32_t)(pid & 0x7FFF);
}

static int axw_read_message(int fd, struct axw_msg_hdr *hdr, uint32_t *args)
{
    uint8_t buf[AXW_HDR_SIZE + AXW_MAX_ARGS * 4];
    long r = read(fd, buf, sizeof(buf));
    if (r <= 0)
        return -1;
    if (r < (long)sizeof(*hdr))
        return -1;
    __builtin_memcpy(hdr, buf, sizeof(*hdr));
    uint16_t total = hdr->size;
    if (r < (long)total)
        return -1;
    int nargs = (total >= AXW_HDR_SIZE) ? (int)(((uint32_t)total - AXW_HDR_SIZE) / 4u) : -1;
    if (nargs > 0)
        __builtin_memcpy(args, buf + AXW_HDR_SIZE, (size_t)nargs * 4u);
    return nargs;
}

/* ---- protocol message handling ---- */

static void handle_get_registry(uint32_t sender_id, const uint32_t *args, int nargs)
{
    (void)sender_id; (void)args; (void)nargs;
    /* Globals are well-known and always available. */
}

static void handle_create_surface(uint32_t sender_id, const uint32_t *args, int nargs)
{
    (void)sender_id;
    if (nargs < 1)
        return;
    uint32_t surface_id = args[0];
    if (surface_find(surface_id))
        return;
    /* Surface is fully created when the client attaches a buffer.
       This avoids orphan surfaces when a client dies before attaching. */
    g_need_render = 1;
}

static void handle_create_pool(uint32_t sender_id, const uint32_t *args, int nargs)
{
    (void)sender_id;
    if (nargs < 5)
        return;
    uint32_t buffer_id = args[0];
    long shmid = (long)args[1];
    uint32_t width = args[2];
    uint32_t height = args[3];
    uint32_t format = args[4];
    (void)format;
    /* A client that died between shm_create and pool creation can
       present a destroyed (or never-created) segment: attaching it
       must fail cleanly here, not fault later in the blitter. */
    if (shmid <= 0 || width == 0 || height == 0 ||
        width > 4096 || height > 4096)
        return;
    /* Validate pool geometry against the REAL segment size: the
       blitter reads pitch*height from our mapping, so a client naming
       a 1-page segment with 4096x4096 dims read neighbouring SHM
       slots. SYS_SHM_STAT is kernel-authenticated segment info. */
    {
        uint64_t seg_pages = 0;
        int seg_owner = -1;
        if (sys_shm_stat((int)shmid, &seg_pages, &seg_owner) != 0)
            return;
        if (seg_pages > (UINT64_MAX / 4096) ||
            seg_pages * 4096 < (uint64_t)width * height * 4u)
            return;
    }
    if (buffer_find(buffer_id))
        return;
    struct buffer *b = buffer_alloc(buffer_id, shmid, width, height, 0);
    if (!b)
        return;
}

static void surface_send_release(struct surface *s, uint32_t buffer_id)
{
    if (!s || !buffer_id)
        return;
    uint32_t args[2] = { s->id, buffer_id };
    axw_send_event(s->id, AXW_SURFACE_RELEASE, args, 2);
}

/* Clipboard: clients exchange text through the server so copy/paste works
   across processes without one app reading another's input. */
static void handle_set_clipboard(uint32_t sender_id, const uint32_t *args,
                                 int nargs)
{
    if (nargs < 2 || args[0] != sender_id)
        return;
    uint32_t off = args[1];
    if (off == 0)
    {
        g_clipboard_len = 0;
        g_clipboard[0] = 0;
    }
    if (off >= sizeof(g_clipboard) - 1)
        return;
    int nwords = nargs - 2;
    int o = (int)off;
    for (int i = 0; i < nwords; i++)
    {
        uint32_t w = args[2 + i];
        for (int k = 0; k < 4; k++)
        {
            char c = (char)((w >> (8 * k)) & 0xFFu);
            if (!c)
            {
                g_clipboard[o] = 0;
                if (o > g_clipboard_len)
                    g_clipboard_len = o;
                return;
            }
            if (o < (int)sizeof(g_clipboard) - 1)
            {
                g_clipboard[o++] = c;
                g_clipboard[o] = 0;
            }
        }
    }
    g_clipboard_len = o;
}

static void handle_get_clipboard(uint32_t sender_id)
{
    struct surface *s = surface_find(sender_id);
    if (!s)
        return;
    int total = g_clipboard_len;
    int max_chunk = (AXW_MAX_ARGS - 3) * 4;
    int off = 0;
    do {
        uint32_t out[AXW_MAX_ARGS];
        int chunk = total - off;
        if (chunk > max_chunk)
            chunk = max_chunk;
        out[0] = s->id;
        out[1] = (uint32_t)off;
        out[2] = (uint32_t)total;
        int nw = (chunk + 3) / 4;
        for (int i = 0; i < nw; i++)
        {
            uint32_t w = 0;
            for (int k = 0; k < 4; k++)
            {
                int idx = off + i * 4 + k;
                if (idx < total)
                    w |= (uint32_t)(uint8_t)g_clipboard[idx] << (8 * k);
            }
            out[3 + i] = w;
        }
        axw_send_event(s->id, AXW_SURFACE_CLIPBOARD, out, 3 + nw);
        off += chunk;
        if (chunk == 0)
            break;
    } while (off < total);
}

/* Apply the spawn title iff this surface's owner is the spawned pid. */
static void apply_pending_title(struct surface *s)
{
    long hint = (long)((s->id >> 16) & 0x7FFFu);
    if (g_pending_title[0] && g_pending_title_pid == hint && hint > 0)
    {
        strncpy(s->title, g_pending_title, sizeof(s->title) - 1);
        s->title[sizeof(s->title) - 1] = 0;
        g_pending_title[0] = 0;
        g_pending_title_pid = -1;
    }
}

static void handle_attach(uint32_t sender_id, const uint32_t *args, int nargs)
{
    if (nargs < 3)
        return;
    uint32_t surface_id = args[0];
    /* Attach acts on the sender's own surface only (the kernel now
       authenticates sender_id's pid; args[0] is client-controlled). */
    if (surface_id != sender_id)
        return;
    uint32_t buffer_id = args[1];
    uint32_t pos = args[2];
    int32_t x = (int32_t)(pos & 0xFFFFu);
    int32_t y = (int32_t)((pos >> 16) & 0xFFFFu);

    struct surface *s = surface_find(surface_id);
    int created = 0;
    int first_attach;
    g_scene_gen++;
    if (!s)
    {
        /* Create the surface now that a buffer is being attached. */
        s = surface_alloc(surface_id, -1);
        if (!s)
            return;
        created = 1;
        /* Client object ids encode the owner pid ((pid & 0x7FFF) << 16,
           see libaxw axw_connection_create); recover it for liveness
           reaping until the kernel stamps connection identity. */
        {
            long hint = (long)((surface_id >> 16) & 0x7FFFu);
            s->pid = hint > 0 ? hint : -1;
        }
        apply_pending_title(s);
    }
    struct buffer *b = buffer_find(buffer_id);
    if (!b)
        return;
    /* First attach = no buffer was bound before. Surfaces pre-allocated
       by SET_TITLE/SET_FULLSCREEN (axmui declares both before attach)
       have buffer_id 0 here, so the old created-only check never
       auto-focused new windows (typing into a fresh terminal/login did
       nothing until the mouse moved over it). */
    first_attach = (s->buffer_id == 0 && !s->pending_attach);
    /* A retained stale session surface (previous OOBE/login kept on
       screen across the transition) starts sliding out now that its
       replacement attached — no desktop flash, no hard cut. */
    if (first_attach && g_sess_stale_idx >= 0 &&
        g_sess_stale_idx != (int)(s - g_surfaces) &&
        (s->fullscreen || (g_sess_pid > 0 && s->pid == g_sess_pid)))
    {
        int stale_idx = g_sess_stale_idx;
        g_sess_stale_idx = -1;
        trans_start(stale_idx);
    }
    if (first_attach && s->fullscreen)
        g_session_attached = 1;

    /* Stage the buffer; COMMIT publishes it. */
    s->pending_buffer_id = buffer_id;
    s->pending_attach = 1;
    s->pending_damage = 0;
    s->pending_dx = s->pending_dy = 0;
    s->pending_dw = s->pending_dh = 0;
    if (created)
    {
        /* Initial placement only; re-attaches (resize) keep the window
           where the user put it instead of teleporting to (x, y). */
        s->x = x;
        s->y = y;
    }
    /* Keep decorated windows below the topbar so the title bar stays
       accessible. Fullscreen/panel surfaces pin to (0,0) instead:
       clamping them here left a desktop-colored strip at the top of
       fullscreen surfaces and offset their mouse coordinates by 24px. */
    if (!s->fullscreen && !s->panel)
    {
        if (s->y < TOPBAR) s->y = TOPBAR;
        if (s->x < 0) s->x = 0;
        if ((int)(s->x + s->w + FRAME_X * 2) > (int)scanout.w - 8)
            s->x = (int)scanout.w - 8 - (int)(s->w + FRAME_X * 2);
        if (s->x < 0) s->x = 0;
        if ((int)(s->y + FRAME_TOP + s->h + FRAME_BOT) > (int)scanout.h - 8)
            s->y = (int)scanout.h - 8 - (int)(FRAME_TOP + s->h + FRAME_BOT);
        if (s->y < TOPBAR) s->y = TOPBAR;
    }
    s->w = b->width;
    s->h = b->height;
    if (s->fullscreen)
    {
        s->x = 0;
        s->y = 0;
    }
    if (s->panel)
    {
        /* Panel stays pinned to the top strip; raise it so its menu
           dropdown composites over windows below. */
        s->x = 0;
        s->y = 0;
        s->z = g_next_z++;
    }
    if (first_attach && !s->panel)
    {
        /* Focus the newest surface immediately: without this, keyboard
           input goes nowhere until the user first moves/clicks the
           mouse over the window (g_focus_idx starts at -1), which is
           why typing in a just-opened OOBE/login window did nothing.
           The panel is exempt (it registers via SET_PANEL after attach
           and must never steal typing from a real window). */
        surface_focus((int)(s - g_surfaces));
    }
    s->frame_dirty = 1;
    /* Do not composite the fresh buffer yet: it is zeroed until the
       client paints. DAMAGE/COMMIT (which follow the paint) mark the
       content valid; until then only the frame (decorated) or the
       window background shows. Compositing the zeroed buffer here was
       the black flash/bar on every resize step. */
    s->dirty = 0;
    s->dirty_w = 0;
    s->dirty_h = 0;
    /* Keep the previous committed frame visible until the new buffer is
       committed; a fresh surface starts with content_valid = 0. */
    /* A surface just attached: the spawned process is now running. */
    g_spawn_pending = 0;
    g_need_render = 1;
}

static void handle_damage(uint32_t sender_id, const uint32_t *args, int nargs)
{
    if (nargs < 3)
        return;
    if (args[0] != sender_id)
        return;
    uint32_t surface_id = sender_id;
    uint32_t xy = args[1];
    uint32_t wh = args[2];
    int32_t x = (int32_t)(xy & 0xFFFFu);
    int32_t y = (int32_t)((xy >> 16) & 0xFFFFu);
    int32_t w = (int32_t)(wh & 0xFFFFu);
    int32_t h = (int32_t)((wh >> 16) & 0xFFFFu);

    struct surface *s = surface_find(surface_id);
    if (!s)
        return;
    /* Damage is staged until COMMIT, so the compositor never reads a
       frame the client is still painting. */
    if (s->pending_damage && s->pending_dw > 0 && s->pending_dh > 0)
    {
        int32_t x0 = s->pending_dx < x ? s->pending_dx : x;
        int32_t y0 = s->pending_dy < y ? s->pending_dy : y;
        int32_t x1 = s->pending_dx + s->pending_dw;
        int32_t y1 = s->pending_dy + s->pending_dh;
        if (x + w > x1)
            x1 = x + w;
        if (y + h > y1)
            y1 = y + h;
        s->pending_dx = x0;
        s->pending_dy = y0;
        s->pending_dw = x1 - x0;
        s->pending_dh = y1 - y0;
    }
    else
    {
        s->pending_dx = x;
        s->pending_dy = y;
        s->pending_dw = w;
        s->pending_dh = h;
    }
    s->pending_damage = 1;
}

static void surface_queue_release(struct surface *s, uint32_t buffer_id)
{
    if (!s || buffer_id == 0)
        return;
    /* A newer frame supersedes any earlier not-yet-announced release. */
    s->release_pending = 1;
    s->release_buffer_id = buffer_id;
}

static void handle_commit(uint32_t sender_id, const uint32_t *args, int nargs)
{
    if (nargs < 1 || args[0] != sender_id)
        return;
    struct surface *s = surface_find(sender_id);
    if (!s)
        return;
    if (!s->pending_attach && !s->pending_damage)
        return; /* nothing staged: commit is a no-op */
    uint32_t old_buffer = s->buffer_id;
    if (s->pending_attach)
    {
        s->buffer_id = s->pending_buffer_id;
        s->pending_attach = 0;
        s->pending_buffer_id = 0;
        if (old_buffer && old_buffer != s->buffer_id)
            surface_send_release(s, old_buffer);
    }
    s->content_valid = 1;
    s->dirty = 1;
    if (s->pending_damage && s->pending_dw > 0 && s->pending_dh > 0)
    {
        s->dirty_x = s->pending_dx;
        s->dirty_y = s->pending_dy;
        s->dirty_w = s->pending_dw;
        s->dirty_h = s->pending_dh;
    }
    else
    {
        s->dirty_x = 0;
        s->dirty_y = 0;
        s->dirty_w = (int32_t)s->w;
        s->dirty_h = (int32_t)s->h;
    }
    s->pending_damage = 0;
    s->pending_dw = 0;
    s->pending_dh = 0;
    surface_queue_release(s, s->buffer_id);
    g_need_render = 1;
}

static void handle_surface_destroy(uint32_t sender_id)
{
    struct surface *s = surface_find(sender_id);
    if (s && (s->pid == g_sess_pid ||
              (g_preload_pid > 0 && s->pid == g_preload_pid)))
    {
        /* Session child (OOBE/login) destroys its surface during exit
           cleanup, BEFORE poll_session notices the exit. Freeing it
           here made the retained-frame transition impossible (the
           stale search found no surface, and the desktop flashed).
           Retain it as the stale frame instead; the session machine
           slides it out / frees it at the transition. */
        g_sess_stale_idx = (int)(s - g_surfaces);
    }
    else if (s)
        surface_free(s);
    g_need_render = 1;
}

static void handle_set_title(uint32_t sender_id, const uint32_t *args, int nargs)
{
    struct surface *s = surface_find(sender_id);
    int i, o = 0;
    if (nargs < 1)
        return;
    if (!s)
    {
        /* Title may arrive before first attach (axmui declares it right
           after create_surface): allocate now instead of dropping it —
           dropping left axinfo titled "Window". */
        long hint = (long)((sender_id >> 16) & 0x7FFFu);
        s = surface_alloc(sender_id, hint > 0 ? hint : -1);
        if (!s)
            return;
        apply_pending_title(s);
    }
    for (i = 1; i < nargs && o < (int)sizeof(s->title) - 1; i++)
    {
        uint32_t w = args[i];
        int k;
        for (k = 0; k < 4 && o < (int)sizeof(s->title) - 1; k++)
        {
            char c = (char)((w >> (8 * k)) & 0xFFu);
            if (!c)
            {
                s->title[o] = 0;
                s->frame_dirty = 1;
                g_need_render = 1;
                return;
            }
            s->title[o++] = c;
        }
    }
    s->title[o] = 0;
    s->frame_dirty = 1;
    g_need_render = 1;
}

/* Slot index of the panel surface, or -1. */
static int panel_slot(void)
{
    int i;
    for (i = 0; i < MAX_SURFACES; i++)
        if (g_surfaces[i].used && !g_surfaces[i].dead && g_surfaces[i].panel)
            return i;
    return -1;
}

/* Content-area origin: frame offset for decorated windows, surface
   origin for fullscreen/panel (decoration-free) surfaces. */
static void surface_content_origin(struct surface *s, int *ox, int *oy)
{
    if (s->panel || s->fullscreen)
    {
        *ox = s->x;
        *oy = s->y;
    }
    else
    {
        *ox = s->x + FRAME_X;
        *oy = s->y + FRAME_TOP;
    }
}

/* Slot index of the topmost fullscreen surface, or -1. */
static int fullscreen_top(void)
{
    int best = -1;
    uint32_t best_z = 0;
    int i;
    for (i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        if (s->used && !s->dead && s->fullscreen && !s->trans_out &&
            (best < 0 || s->z > best_z))
        {
            best = i;
            best_z = s->z;
        }
    }
    return best;
}

static void handle_set_fullscreen(uint32_t sender_id, const uint32_t *args,
                                  int nargs)
{
    struct surface *s = surface_find(sender_id);
    int on;
    uint32_t cargs[3];
    if (nargs < 2)
        return;
    if (!s)
    {
        /* Clients may request fullscreen before first attach (axmui
           does): allocate now so the surface is never composited in
           its small decorated initial buffer. */
        long hint = (long)((sender_id >> 16) & 0x7FFFu);
        s = surface_alloc(sender_id, hint > 0 ? hint : -1);
        if (!s)
            return;
        apply_pending_title(s);
    }
    on = args[1] != 0;
    s->fullscreen = on;
    g_scene_gen++;
    if (on)
    {
        s->x = 0;
        s->y = 0;
        surface_focus((int)(s - g_surfaces));
    }
    s->frame_dirty = 1;
    g_full_render = 1;
    g_need_render = 1;
    printf("axdisplay: surface %u fullscreen=%d\n", s->id, on);
    cargs[0] = s->id;
    cargs[1] = on ? scanout_w : WM_WIN_W;
    cargs[2] = on ? scanout_h : WM_WIN_H;
    axw_send_event(s->id, AXW_SURFACE_CONFIGURE, cargs, 3);
}

static void handle_set_panel(uint32_t sender_id)
{
    struct surface *s = surface_find(sender_id);
    uint32_t cargs[3];
    if (!s)
        return;
    s->panel = 1;
    g_scene_gen++;
    s->x = 0;
    s->y = 0;
    s->z = g_next_z++;
    /* If the panel grabbed keyboard focus by attaching first (boot
       race with OOBE/login), hand focus to the topmost real window.
       Fix the per-surface focused flags too, not just g_focus_idx:
       title-bar colour reads s->focused, and the panel staying marked
       focused left real windows permanently unfocused-looking. */
    if (g_focus_idx == (int)(s - g_surfaces))
    {
        int best = -1;
        uint32_t best_z = 0;
        int i;
        for (i = 0; i < MAX_SURFACES; i++)
        {
            struct surface *t = &g_surfaces[i];
            if (t->used && !t->dead && !t->panel &&
                (best < 0 || t->z > best_z))
            {
                best = i;
                best_z = t->z;
            }
        }
        s->focused = 0;
        s->frame_dirty = 1;
        g_focus_idx = best;
        if (best >= 0)
        {
            g_surfaces[best].focused = 1;
            g_surfaces[best].frame_dirty = 1;
            g_surfaces[best].z = g_next_z++;
        }
    }
    s->frame_dirty = 1;
    g_full_render = 1;
    g_need_render = 1;
    printf("axdisplay: surface %u is panel\n", s->id);
    cargs[0] = s->id;
    cargs[1] = scanout_w;
    cargs[2] = TOPBAR;
    axw_send_event(s->id, AXW_SURFACE_CONFIGURE, cargs, 3);
}

static void handle_buffer_destroy(uint32_t sender_id)
{
    struct buffer *b = buffer_find(sender_id);
    if (b)
        buffer_free(b);
    g_need_render = 1;
}

/* Reclaim surfaces/buffers whose owner process exited. Runs at most
   once per second. Our own spawned children are reaped via waitpid;
   externally spawned clients are detected through the ps table. The
   pid comes from the object-id hint recorded at attach time; a hint of
   0 (degenerate id) disables reaping for that surface. */
static void reap_dead_clients(void)
{
    static long last_reap = 0;
    long now = (long)time(0);
    struct proc_info ps[64];
    int nps, i;
    if (now == last_reap)
        return;
    last_reap = now;
    nps = sys_ps(ps, 64);
    for (i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        int dead = 0;
        int pid;
        if (!s->used || s->pid <= 0)
            continue;
        /* Retained stale session surface: its owner is gone by design
           (frame held across the transition); do not reap it here. */
        if (i == g_sess_stale_idx)
            continue;
        /* Surface sliding out in a stage transition: freed by the
           transition itself at the final step. */
        if (i == g_trans_idx)
            continue;
        /* The session/panel drivers own reaping their children (they
           need the exit); the generic reaper must not consume it first. */
        if ((long)s->pid == g_sess_pid || (long)s->pid == g_panel_pid)
            continue;
        pid = (int)s->pid;
        {
            int st = 0;
            long q;
            errno = 0;
            q = sys_waitpid_nb(pid, &st);
            if (q == pid)
                dead = 1; /* our child, just reaped */
            else if (q < 0 && nps >= 0)
            {
                int alive = 0;
                int j;
                for (j = 0; j < nps && j < 64; j++)
                    if (ps[j].pid == pid && ps[j].state != PROC_ZOMBIE)
                        alive = 1;
                if (!alive)
                    dead = 1;
            }
        }
        if (dead)
        {
            struct buffer *b = buffer_find(s->buffer_id);
            surface_free(s);
            if (b)
                buffer_free(b);
            g_need_render = 1;
        }
    }
    /* Orphan buffers whose owner vanished before/without attaching. */
    if (nps >= 0)
    {
        for (i = 0; i < MAX_BUFFERS; i++)
        {
            struct buffer *b = &g_buffers[i];
            long hint;
            int alive = 0, j;
            if (!b->used)
                continue;
            hint = (long)((b->id >> 16) & 0x7FFFu);
            if (hint <= 0)
                continue;
            /* The retained stale session surface's buffer must survive
               until its replacement attaches. */
            if (g_sess_stale_idx >= 0 && g_surfaces[g_sess_stale_idx].used &&
                g_surfaces[g_sess_stale_idx].buffer_id == b->id)
                continue;
            if (g_trans_idx >= 0 && g_surfaces[g_trans_idx].used &&
                g_surfaces[g_trans_idx].buffer_id == b->id)
                continue;
            for (j = 0; j < nps && j < 64; j++)
                if (ps[j].pid == (int)hint && ps[j].state != PROC_ZOMBIE)
                    alive = 1;
            if (!alive)
                buffer_free(b);
        }
    }
}

/* ---- rendering ---- */

static void blit_buffer_to_fb(struct axgui_fb *dst, struct buffer *b,
                              int32_t dx, int32_t dy,
                              int32_t sx, int32_t sy,
                              int32_t cw, int32_t ch, int skip_black)
{
    if (!b || !b->map || cw <= 0 || ch <= 0)
        return;
    if (dst->clip_on)
    {
        int32_t x0 = dx < dst->clip_x0 ? dst->clip_x0 : dx;
        int32_t y0 = dy < dst->clip_y0 ? dst->clip_y0 : dy;
        int32_t x1 = dx + cw > dst->clip_x1 ? dst->clip_x1 : dx + cw;
        int32_t y1 = dy + ch > dst->clip_y1 ? dst->clip_y1 : dy + ch;
        if (x0 >= x1 || y0 >= y1)
            return;
        sx += x0 - dx;
        sy += y0 - dy;
        dx = x0;
        dy = y0;
        cw = x1 - x0;
        ch = y1 - y0;
    }
    for (int32_t row = 0; row < ch; row++)
    {
        uint32_t *srow = (uint32_t *)(b->map + (size_t)(sy + row) * b->pitch
                                     + (size_t)sx * 4);
        uint32_t *drow = &dst->px[(size_t)(dy + row) * (dst->pitch / 4) + (size_t)dx];
        if (skip_black)
        {
            /* Panel surfaces: pure-black pixels are (zero-initialised)
               buffer area the panel never painted. Treat them as
               transparent so the menu dropdown does not black out the
               desktop/windows around it. The panel palette never uses
               pure black. */
            for (int32_t col = 0; col < cw; col++)
            {
                uint32_t v = srow[col];
                if (v)
                    drow[col] = v;
            }
        }
        else
        {
            /* Row copy: a scalar 32-bit loop over the scanout mapping
               (often write-combined GEM memory) measured ~90 ns/px;
               memcpy lets the compiler emit wide vector stores. */
            __builtin_memcpy(drow, srow, (size_t)cw * 4);
        }
    }
}

static void composite_surface(struct axgui_fb *dst, struct surface *s)
{
    if (!s->used)
        return;
    if (s->fullscreen || s->panel)
    {
        /* Decoration-free: buffer pixels at surface origin, clipped.
           Until the client damages after attach the buffer is still
           zeroed: skip it (fullscreen shows the axmui clear colour
           instead of a black flash; the panel shows what is beneath). */
        struct buffer *b = buffer_find(s->buffer_id);
        if (b && b->map && s->content_valid)
        {
            int cw = (int)b->width, ch = (int)b->height;
            if (cw > (int)dst->w - s->x) cw = (int)dst->w - s->x;
            if (ch > (int)dst->h - s->y) ch = (int)dst->h - s->y;
            if (cw > 0 && ch > 0)
                blit_buffer_to_fb(dst, b, s->x, s->y, 0, 0, cw, ch,
                                  s->panel);
            s->dirty = 0;
            s->dirty_w = 0;
            s->dirty_h = 0;
        }
        else if (s->fullscreen && !s->content_valid)
        {
            axgui_fill(dst, 0, 0, (int)dst->w, (int)dst->h, D_BAR);
        }
        s->frame_dirty = 0;
        return;
    }

    int cx = s->x;
    int cy = s->y;
    int frame_w = (int)(s->w + FRAME_X * 2);
    int frame_h = (int)(FRAME_TOP + s->h + FRAME_BOT);

    /* Clamp to scanout. Drawing primitives clip negative origins; keep
       the real frame origin so content/dragging off the left edge lines
       up with hit-testing and pointer coordinates. */
    if (cy < 0) { frame_h += cy; cy = 0; }
    if (cx + frame_w > (int)dst->w) frame_w = dst->w - cx;
    if (cy + frame_h > (int)dst->h) frame_h = dst->h - cy;
    if (frame_w <= 0 || frame_h <= 0) return;

    uint32_t tc = s->focused ? D_TitleF : D_Title;

    /* Window background + shadow area. */
    axgui_fill(dst, cx, cy, frame_w, frame_h, D_WinBG);

    /* Title bar. */
    axgui_fill(dst, cx, cy, frame_w, TITLEBAR, tc);

    /* Border. */
    axgui_rect(dst, cx, cy, frame_w, frame_h, D_Accent);

    /* Title text. */
    if (g_font)
        ft_font_draw_text(g_font, dst, s->title, cx + 8, cy + 2, D_FG, tc);
    else
        axgui_text(dst, s->title, cx + 8, cy + 2, D_FG, tc);

    /* Close button. */
    axgui_fill(dst, cx + (int)s->w - TITLEBAR, cy + 3, 14, 14, D_Close);
    if (g_font)
        ft_font_draw_text(g_font, dst, "x",
                          cx + (int)s->w - TITLEBAR + 3, cy + 1, D_FG, D_Close);
    else
        axgui_text(dst, "x", cx + (int)s->w - TITLEBAR + 3, cy + 1, D_FG, D_Close);

    /* Content area. */
    int content_x = cx + FRAME_X;
    int content_y = cy + FRAME_TOP;
    int content_w = (int)s->w;
    int content_h = (int)s->h;

    struct buffer *b = buffer_find(s->buffer_id);
    if (b && b->map && s->content_valid)
    {
        int cw = content_w, ch = content_h;
        int sx = 0, sy = 0;
        if (content_x < 0) { cw += content_x; sx = -content_x; content_x = 0; }
        if (content_y < 0) { ch += content_y; sy = -content_y; content_y = 0; }
        if (content_x + cw > (int)dst->w) cw = dst->w - content_x;
        if (content_y + ch > (int)dst->h) ch = dst->h - content_y;
        /* During a resize the client buffer may still have the old size:
           never read past it. */
        if (cw > (int)b->width - sx) cw = (int)b->width - sx;
        if (ch > (int)b->height - sy) ch = (int)b->height - sy;
        if (cw > 0 && ch > 0)
            blit_buffer_to_fb(dst, b, content_x, content_y, sx, sy, cw, ch, 0);
        s->dirty = 0;
        s->dirty_w = 0;
        s->dirty_h = 0;
    }
    else if (!b || !b->map)
    {
        axgui_fill(dst, content_x, content_y, content_w, content_h, D_WinBG);
    }
    s->frame_dirty = 0;
}

/* Blit only the damaged sub-rect of one surface's content (persistent
   scanout path). Falls back to the full content rect when no valid
   damage rect is recorded (e.g. bare commit). */
static void blit_dirty_surface(struct surface *s)
{
    struct buffer *b = buffer_find(s->buffer_id);
    if (!b || !b->map || !s->content_valid)
    {
        s->dirty = 0;
        s->dirty_w = 0;
        s->dirty_h = 0;
        return;
    }
    int32_t dx = 0, dy = 0;
    int32_t dw = (int32_t)s->w, dh = (int32_t)s->h;
    if (s->dirty_w > 0 && s->dirty_h > 0)
    {
        dx = s->dirty_x;
        dy = s->dirty_y;
        dw = s->dirty_w;
        dh = s->dirty_h;
        if (dx < 0) { dw += dx; dx = 0; }
        if (dy < 0) { dh += dy; dy = 0; }
        if (dx + dw > (int32_t)s->w) dw = (int32_t)s->w - dx;
        if (dy + dh > (int32_t)s->h) dh = (int32_t)s->h - dy;
        if (dx + dw > (int32_t)b->width) dw = (int32_t)b->width - dx;
        if (dy + dh > (int32_t)b->height) dh = (int32_t)b->height - dy;
    }
    if (dw > 0 && dh > 0)
    {
        int cox, coy;
        surface_content_origin(s, &cox, &coy);
        int32_t dest_x = cox + dx;
        int32_t dest_y = coy + dy;
        if (dest_x < 0) { dw += dest_x; dx -= dest_x; dest_x = 0; }
        if (dest_y < 0) { dh += dest_y; dy -= dest_y; dest_y = 0; }
        if (dest_x + dw > (int32_t)scanout.w) dw = (int32_t)scanout.w - dest_x;
        if (dest_y + dh > (int32_t)scanout.h) dh = (int32_t)scanout.h - dest_y;
        if (dw > 0 && dh > 0)
        {
            blit_buffer_to_fb(&scanout, b, dest_x, dest_y, dx, dy, dw, dh,
                              s->panel);
            dmg_add(dest_x, dest_y, dw, dh);
        }
    }
    s->dirty = 0;
    s->dirty_w = 0;
    s->dirty_h = 0;
}

/* Push one damaged rect from the GEM buffer to the actual scanout.
   dirtyfb is a real row copy in the kernel, so separate small rects
   (content, cursor) are much cheaper than their bounding box. */
static int present_rect(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0)
        return 0;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int32_t)scanout_w) w = (int32_t)scanout_w - x;
    if (y + h > (int32_t)scanout_h) h = (int32_t)scanout_h - y;
    if (w <= 0 || h <= 0)
        return 0;
    return drm_dirtyfb(scanout.handle, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
}

/* Persistent-scanout frame: repaint dirty surface sub-rects only
   (the panel is a normal surface here). Caller guarantees no
   frame-dirty/overlapped surfaces (see render_frame dispatch). */
static void render_frame_simple(void)
{
    int fs_top = fullscreen_top();
    int old_cx = g_cursor_save_x, old_cy = g_cursor_save_y;
    int had_old_cursor = g_cursor_save_ok;
    dmg_reset();
    cursor_restore(&scanout);
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        if (!s->used || s->dead)
            continue;
        /* Under a fullscreen surface only it is visible: blitting
           hidden surfaces would paint over the fullscreen content.
           Drop their pending damage too: it can never be presented
           until the fullscreen surface goes away (which forces a full
           composite via surface_free), and keeping it made every
           keystroke's damage band the union with the hidden panel
           clock: 124 rows instead of the input's 40. */
        if (fs_top >= 0 && i != fs_top)
        {
            s->dirty = 0;
            s->dirty_w = 0;
            s->dirty_h = 0;
            s->frame_dirty = 0;
            continue;
        }
        if (!s->dirty || s->frame_dirty)
            continue;
        blit_dirty_surface(s);
    }
    /* Content damage, before the cursor joins the picture. */
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int had_content = g_dmg_valid;
    if (had_content)
    {
        x0 = g_dmg_x0; y0 = g_dmg_y0;
        x1 = g_dmg_x1; y1 = g_dmg_y1;
    }
    cursor_snapshot(&scanout, g_cursor_x, g_cursor_y);
    draw_cursor(&scanout, g_cursor_x, g_cursor_y);
    /* Present each rect on its own: the cursor at (0,0) used to union
       with the input rows and turn a 40-row update into 124+ rows of
       scanout copy per keystroke. */
    int failed = 0;
    if (had_content && x1 > x0 && y1 > y0)
        failed |= present_rect(x0, y0, x1 - x0, y1 - y0) < 0;
    if (had_old_cursor)
        failed |= present_rect(old_cx, old_cy, CURS_W, CURS_H) < 0;
    failed |= present_rect(g_cursor_x, g_cursor_y, CURS_W, CURS_H) < 0;
    if (!failed)
    {
        return;
    }
    drm_page_flip(crtc_id, scanout.handle, 0);
}

/* Does the top fullscreen surface cover the whole scanout? */
static int fullscreen_covers(int fs_top)
{
    if (fs_top < 0 || !g_surfaces[fs_top].content_valid)
        return 0;
    struct buffer *fsb = buffer_find(g_surfaces[fs_top].buffer_id);
    return fsb && fsb->map && g_surfaces[fs_top].x <= 0 &&
           g_surfaces[fs_top].y <= 0 &&
           g_surfaces[fs_top].x + (int32_t)fsb->width >= (int32_t)scanout.w &&
           g_surfaces[fs_top].y + (int32_t)fsb->height >= (int32_t)scanout.h;
}

/* Desktop background (or the boot bar). Shared by the full composite
   and the transition wipe bands; respects the paint clip. Before the
   first session surface attaches (boot), present the solid axmui
   background instead of flashing the bare desktop + panel while
   OOBE/login is still loading. */
static void paint_scene_background(int fs_top)
{
    /* An opaque fullscreen surface overwrites every pixel: the clear +
       dots measured ~5 ms of the composite. */
    if (fullscreen_covers(fs_top))
        return;
    if (g_session_attached)
    {
        axgui_fill(&scanout, 0, 0, (int)scanout.w, (int)scanout.h, D_BG);
        for (int y = TOPBAR + 16; y < (int)scanout.h; y += 32)
            for (int x = 16; x < (int)scanout.w; x += 32)
                axgui_px(&scanout, x, y, D_BG2);
    }
    else
    {
        axgui_fill(&scanout, 0, 0, (int)scanout.w, (int)scanout.h, D_BAR);
    }
}

/* Composite the surface stack back-to-front by z (selection pass;
   MAX_SURFACES is small). A fullscreen surface owns the screen:
   composite only it (topbar and other windows hidden). Respects the
   paint clip. */
static void composite_scene(int fs_top)
{
    if (fs_top >= 0)
    {
        composite_surface(&scanout, &g_surfaces[fs_top]);
        /* Hidden surfaces were not composited; clear their frame_dirty
           so they cannot force full composites on every later render
           (see the need_full skip in render_frame). Losing fullscreen
           forces a full composite via surface_free's g_full_render. */
        for (int i = 0; i < MAX_SURFACES; i++)
            g_surfaces[i].frame_dirty = 0;
    }
    else
    {
        uint32_t last_z = 0;
        for (int plotted = 0; plotted < MAX_SURFACES; plotted++)
        {
            int best = -1;
            uint32_t best_z = 0;
            for (int i = 0; i < MAX_SURFACES; i++)
            {
                struct surface *s = &g_surfaces[i];
                if (!s->used || s->dead || s->z <= last_z || s->trans_out)
                    continue;
                /* Panel stays hidden until the first session screen is
                   up (boot: solid background, no topbar flash). */
                if (!g_session_attached && s->panel)
                    continue;
                if (best < 0 || s->z < best_z)
                {
                    best = i;
                    best_z = s->z;
                }
            }
            if (best < 0)
                break;
            composite_surface(&scanout, &g_surfaces[best]);
            last_z = best_z;
        }
    }
}

/* Stage transition: wipe the retained outgoing fullscreen frame away
   right-to-left, one band per frame. Only the exposed band is
   composited and presented, so a step costs a band blit instead of a
   full-screen composite (measured 30 ms + flip each before). */
static void trans_render(void)
{
    int W = (int)scanout.w, H = (int)scanout.h;
    struct surface *old = 0;
    if (g_trans_idx >= 0 && g_surfaces[g_trans_idx].used)
        old = &g_surfaces[g_trans_idx];
    int fs_top = fullscreen_top();
    int sw = old ? (int)old->w : W;
    if (sw <= 0 || sw > W)
        sw = W;
    /* Don't wipe before the incoming fullscreen scene has pixels: the
       retained frame stays up instead of a bar-colored band flash.
       OOBE -> login always has an incoming fullscreen surface; the
       login -> desktop wipe has none and can start immediately. */
    int ready = 1;
    if (g_sess_kind == SESS_LOGIN)
    {
        if (fs_top < 0 || !g_surfaces[fs_top].content_valid)
            ready = 0;
        else
        {
            /* The login surface attaches before the CONFIGURE reply
               resizes it to the scanout: wiping then paints its
               small-window background in the first band. Wait until
               the buffer covers the screen. */
            struct buffer *fsb = buffer_find(g_surfaces[fs_top].buffer_id);
            if (!fsb || fsb->width < scanout.w || fsb->height < scanout.h)
                ready = 0;
        }
    }
    if (!ready)
    {
        /* Keep the cursor responsive while we wait. */
        int wcx = g_cursor_save_x, wcy = g_cursor_save_y;
        int whad = g_cursor_save_ok;
        cursor_restore(&scanout);
        cursor_snapshot(&scanout, g_cursor_x, g_cursor_y);
        draw_cursor(&scanout, g_cursor_x, g_cursor_y);
        if (whad)
            present_rect(wcx, wcy, CURS_W, CURS_H);
        present_rect(g_cursor_x, g_cursor_y, CURS_W, CURS_H);
        return;
    }
    /* While a fullscreen surface owns the screen, only its identity
       matters: bands read its buffer live, so content updates are fine.
       Without one, any structural change can invalidate drawn bands. */
    if (fs_top >= 0)
    {
        if (g_trans_fs < 0)
            g_trans_fs = fs_top;
        else if (fs_top != g_trans_fs)
            g_trans_scene_dirty = 1;
        g_trans_fs = fs_top;
    }
    else if (g_scene_gen != g_trans_gen)
    {
        g_trans_scene_dirty = 1;
    }

    int k = g_trans_step + 1;
    if (k > TRANS_STEPS)
        k = TRANS_STEPS;
    int x0 = W - sw * k / TRANS_STEPS;
    int x1 = W - sw * (k - 1) / TRANS_STEPS;
    if (x0 < 0) x0 = 0;
    if (x1 > W) x1 = W;
    if (x1 <= x0)
        return;

    int old_cx = g_cursor_save_x, old_cy = g_cursor_save_y;
    int had_cursor = g_cursor_save_ok;
    cursor_restore(&scanout);
    scanout.clip_on = 1;
    scanout.clip_x0 = x0;
    scanout.clip_y0 = 0;
    scanout.clip_x1 = x1;
    scanout.clip_y1 = H;
    paint_scene_background(fs_top);
    composite_scene(fs_top);
    scanout.clip_on = 0;
    cursor_snapshot(&scanout, g_cursor_x, g_cursor_y);
    draw_cursor(&scanout, g_cursor_x, g_cursor_y);

    present_rect(x0, 0, x1 - x0, H);
    if (had_cursor)
        present_rect(old_cx, old_cy, CURS_W, CURS_H);
    present_rect(g_cursor_x, g_cursor_y, CURS_W, CURS_H);
    g_trans_step = k;

    if (g_trans_step >= TRANS_STEPS)
    {
        printf("axdisplay: stage transition done\n");
        /* The wipe has covered the whole screen: the old surface can go
           without another full composite, unless something changed
           while earlier bands were drawn (or the wipe was narrower
           than the screen). */
        int need_full = g_trans_scene_dirty || sw < W;
        struct buffer *b = old ? buffer_find(old->buffer_id) : 0;
        if (old)
            surface_free(old);
        if (b)
            buffer_free(b);
        g_trans_active = 0;
        g_trans_idx = -1;
        g_trans_scene_dirty = 0;
        g_full_render = need_full;
        g_need_render = 1;
    }
}

static void flush_surface_releases(void)
{
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        if (!s->used || !s->release_pending)
            continue;
        uint32_t bid = s->release_buffer_id;
        s->release_pending = 0;
        s->release_buffer_id = 0;
        if (bid)
            surface_send_release(s, bid);
    }
}

static void render_frame(void)
{
    int fs_top = fullscreen_top();
    if (g_trans_active)
    {
        trans_render();
        flush_surface_releases();
        return;
    }
    if (!g_full_render)
    {
        /* Fullscreen surfaces take the simple path too (damage blits
           at their origin, others skipped): forcing full composite +
           full flip per mouse move was the login/OOBE cursor lag. */
        int need_full = 0;
        for (int i = 0; i < MAX_SURFACES && !need_full; i++)
        {
            struct surface *s = &g_surfaces[i];
            if (!s->used || s->dead)
                continue;
            /* Surfaces hidden under a fullscreen surface must not force
               full composites: the fs-only composite branch never
               cleared their frame_dirty (the panel's, set at attach),
               so every render while login/OOBE was up went full —
               full-screen composite + flip per mouse move. When the
               fullscreen surface goes away, surface_free sets
               g_full_render, forcing one full composite that redraws
               everything underneath anyway. */
            if (fs_top >= 0 && i != fs_top)
                continue;
            if (s->frame_dirty)
            {
                need_full = 1;
                break;
            }
            if (!s->dirty)
                continue;
            /* A dirty surface overlapped by a higher one cannot use
               the clipped path (z-order would break). Use each
               surface's real rect (panel/fullscreen are decoration-free;
               inflating them by frame sizes made the panel's 1s clock
               damage "overlap" every window and force full composites). */
            int fx = s->x, fy = s->y;
            int fw = (s->panel || s->fullscreen) ? (int)s->w
                                                 : (int)s->w + FRAME_X * 2;
            int fh = (s->panel || s->fullscreen)
                         ? (int)s->h
                         : FRAME_TOP + (int)s->h + FRAME_BOT;
            for (int j = 0; j < MAX_SURFACES; j++)
            {
                struct surface *t = &g_surfaces[j];
                if (!t->used || t->dead || t->z <= s->z)
                    continue;
                /* Under a fullscreen surface everything else is hidden:
                   an overlap with a hidden surface cannot break z-order
                   (the panel is above the OOBE/login surface, and this
                   check was forcing a full composite on every keystroke). */
                if (fs_top >= 0 && j != fs_top)
                    continue;
                int tx = t->x, ty = t->y;
                int tw = (t->panel || t->fullscreen)
                             ? (int)t->w
                             : (int)t->w + FRAME_X * 2;
                int th = (t->panel || t->fullscreen)
                             ? (int)t->h
                             : FRAME_TOP + (int)t->h + FRAME_BOT;
                if (fx < tx + tw && tx < fx + fw &&
                    fy < ty + th && ty < fy + fh)
                {
                    need_full = 1;
                    break;
                }
            }
        }
        if (!need_full)
        {
            render_frame_simple();
            flush_surface_releases();
            return;
        }
    }
    /* Full composite: draw into the back buffer and flip it in, so the
       half-composited frame is never scanned out. */
    if (s_scanout_px[1])
    {
        int back = 1 - s_scanout_front;
        scanout.px = s_scanout_px[back];
        scanout.handle = s_scanout_hd[back];
    }
    else
    {
        cursor_restore(&scanout);
    }

    /* Clear + composite the scene (shared with the transition bands). */
    paint_scene_background(fs_top);
    composite_scene(fs_top);

    /* Draw cursor. */
    cursor_snapshot(&scanout, g_cursor_x, g_cursor_y);
    draw_cursor(&scanout, g_cursor_x, g_cursor_y);

    /* Present via DRM page flip (the buffer just drawn, then it becomes
       the front for the damage/cursor path). */
    drm_page_flip(crtc_id, scanout.handle, 0);
    if (s_scanout_px[1])
        s_scanout_front = 1 - s_scanout_front;
    g_full_render = 0;
    flush_surface_releases();
}

/* ---- client spawning ---- */

static long g_last_spawn = 0;
static int g_spawn_fails = 0;

/* Explicit user action - always allowed. */
static int spawn_client_now(const char *title, const char *prog,
                            const char *initial, long uid, long gid)
{
    int r;
    long pid;
    /* Pre-auth (OOBE/login on screen) only the login/setup programs may
       run: a menu terminal here would bypass authentication entirely. */
    if (g_sess_kind == SESS_OOBE || g_sess_kind == SESS_LOGIN)
    {
        if (strcmp(prog, "axlogin") != 0 && strcmp(prog, "axoobe") != 0 &&
            strcmp(prog, "axpanel") != 0)
            return 0;
    }
    /* argv-vector spawn: prog/initial are requester-controlled
       strings; building a command line for sys_spawn_cmd split them
       on spaces (flag injection via initial, truncated -c payloads).
       /bin/ prefix: bare names make the search log a failed read of
       "/<prog>" before finding /Binaries/<prog> (extra latency). */
    {
        char path[256];
        if (prog[0] == '/')
            r = snprintf(path, sizeof(path), "%s", prog);
        else
            r = snprintf(path, sizeof(path), "/bin/%s", prog);
        if (r < 0 || (size_t)r >= sizeof(path))
            return 0;
        char uidbuf[24], gidbuf[24];
        char *argv[8];
        int argc = 0;
        argv[argc++] = path;
        if (uid >= 0 && gid >= 0 && strcmp(prog, "axterm") == 0)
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
        pid = sys_spawnve(path, argv, 0);
    }
    if (pid < 0)
    {
        g_spawn_fails++;
        return 0;
    }
    g_last_spawn_pid = pid;
    g_spawn_fails = 0;
    g_last_spawn = (long)time(0);
    g_spawn_pending = 1;
    g_spawn_pending_since = g_last_spawn;
    if (title && title[0])
    {
        strncpy(g_pending_title, title, sizeof(g_pending_title) - 1);
        g_pending_title[sizeof(g_pending_title) - 1] = 0;
        g_pending_title_pid = pid;
    }
    return 1;
}

/* Auto-spawn (empty desktop) - rate limited to avoid spam storms. */
static int spawn_client_auto(const char *title, const char *prog,
                             const char *initial, long uid, long gid)
{
    (void)uid; (void)gid;
    long now = (long)time(0);
    /* Don't auto-spawn while a previous spawn is still starting up. */
    if (g_spawn_pending)
    {
        /* If pending for too long (>10s), give up and allow re-spawn. */
        if (now - g_spawn_pending_since > 10)
        {
            g_spawn_pending = 0;
        }
        else
        {
            return 0;
        }
    }
    if (now - g_last_spawn < 1)
        return 0;
    return spawn_client_now(title, prog, initial, uid, gid);
}

/* ---- session helpers ---- */

/* True when /etc/passwd holds a "user" or "admin" account. */
static int has_regular_user(void)
{
    static char text[8193];
    int fd = open("/etc/passwd", 0);
    size_t got = 0;
    long r;
    char *line;
    if (fd < 0)
        return 0;
    while (got + 1 < sizeof(text))
    {
        r = read(fd, text + got, sizeof(text) - 1 - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    text[got] = 0;
    line = text;
    while (*line)
    {
        char *nl = line;
        char *f[7];
        int nf = 0;
        char *p = line;
        while (*nl && *nl != '\n') nl++;
        if (*nl) *nl++ = 0;
        while (*p && nf < 7)
        {
            f[nf++] = p;
            while (*p && *p != ':') p++;
            if (*p) *p++ = 0;
        }
        if (nf >= 7 && f[4][0] &&
            (strcmp(f[4], "user") == 0 || strcmp(f[4], "admin") == 0))
            return 1;
        line = nl;
    }
    return 0;
}

/* Read "uid gid" written by axlogin after a successful authenticate. */
static int read_session_file(long *uid, long *gid)
{
    char buf[64];
    int fd = open("/var/run/gui-session", 0);
    long r;
    char *end;
    long u, g;
    if (fd < 0)
        return 0;
    r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0)
        return 0;
    buf[r] = 0;
    u = strtol(buf, &end, 10);
    if (end == buf)
        return 0;
    while (*end == ' ' || *end == '\t')
        end++;
    g = strtol(end, &end, 10);
    if (u < 0)
        return 0;
    if (g < 0)
        g = u;
    *uid = u;
    *gid = g;
    return 1;
}

/* Respawn the DE panel process if it exited. */
static void poll_panel(void)
{
    if (g_skip_session)
        return;
    long now = (long)time(0);
    if (g_panel_pid > 0)
    {
        int st = 0;
        long q = sys_waitpid_nb((int)g_panel_pid, &st);
        if (q == g_panel_pid)
        {
            g_panel_pid = -1;
            g_panel_retry_at = now + 1;
        }
        return;
    }
    if (now >= g_panel_retry_at)
    {
        if (spawn_client_now("Panel", "axpanel", 0, -1, -1))
            g_panel_pid = g_last_spawn_pid;
        else
            g_panel_retry_at = now + 2;
    }
}

/* Free a session child's surface+buffer by owner pid. */
static void sess_free_surface(long pid)
{
    int i;
    for (i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        if (s->used && s->pid == pid)
        {
            struct buffer *b = buffer_find(s->buffer_id);
            surface_free(s);
            if (b)
                buffer_free(b);
            g_need_render = 1;
        }
    }
}

/* Retain a departing session child's surface on screen (its last frame
   remains composited) until the replacement stage attaches. Freeing it
   immediately composited the bare desktop between OOBE and login. */
static void sess_retain_stale(long pid)
{
    int i;
    g_sess_stale_idx = -1;
    for (i = 0; i < MAX_SURFACES; i++)
    {
        if (g_surfaces[i].used && g_surfaces[i].pid == pid)
        {
            g_sess_stale_idx = i;
            break;
        }
    }
}

/* Start the slide-out transition for a departing session child's
   surface (login -> desktop). No surface means it died pre-attach. */
static void sess_start_transition(long pid)
{
    int i;
    for (i = 0; i < MAX_SURFACES; i++)
    {
        if (g_surfaces[i].used && g_surfaces[i].pid == pid)
        {
            trans_start(i);
            return;
        }
    }
}

/* Panel "Log out": desktop session ends, login respawns. The desktop
   stays up until the login surface attaches fullscreen over it. */
static void handle_panel_logout(uint32_t sender_id)
{
    struct surface *s = surface_find(sender_id);
    uint32_t margs[1];
    if (!s || !s->panel || g_sess_kind != SESS_USER)
        return;
    g_sess_kind = SESS_LOGIN;
    g_sess_uid = -1;
    g_sess_gid = -1;
    g_sess_retry_at = (long)time(0);
    margs[0] = s->id;
    axw_send_event(s->id, AXW_PANEL_CLOSE_MENU, margs, 1);
    printf("axdisplay: panel logout -> login\n");
}

/* Drive OOBE -> login -> user session -> login. Called every frame;
   only acts on transitions (process exit or retry time reached). */
static void poll_session(void)
{
    if (g_skip_session)
        return;
    long now = (long)time(0);
    if (g_sess_pid > 0)
    {
        int st = 0;
        long q = sys_waitpid_nb((int)g_sess_pid, &st);
        int kind;
        if (q != g_sess_pid)
            return;
        kind = g_sess_kind;
        {
            long old_pid = g_sess_pid;
            g_sess_pid = -1;
            g_spawn_pending = 0;
            if (kind == SESS_OOBE)
            {
                /* Keep the setup frame on screen and start wiping it out
                   right away: the transition path owns rendering from
                   here, so the incoming login surface cannot force a
                   full composite that blanks the retained frame first.
                   The wipe waits for the login content internally. */
                sess_retain_stale(old_pid);
                if (g_sess_stale_idx >= 0)
                {
                    trans_start(g_sess_stale_idx);
                    g_sess_stale_idx = -1;
                }
                g_sess_kind = SESS_LOGIN;
                g_sess_retry_at = now;
            }
            else if (kind == SESS_LOGIN)
            {
                long uid, gid;
                if (st == 0 && read_session_file(&uid, &gid))
                {
                    g_sess_uid = uid;
                    g_sess_gid = gid;
                    /* Desktop session: deliberately NO auto-started
                       terminal. The login surface slides out over the
                       appearing desktop, and the panel launches
                       terminals as the session user. Closing a terminal
                       therefore stays on the desktop instead of bouncing
                       back to login. */
                    g_sess_kind = SESS_USER;
                    sess_start_transition(old_pid);
                }
                else
                {
                    sess_retain_stale(old_pid);
                    g_sess_retry_at = now; /* respawn login immediately */
                }
            }
            else /* SESS_USER has no session process; defensive only */
            {
                sess_free_surface(old_pid);
                g_sess_uid = -1;
                g_sess_gid = -1;
                g_sess_kind = SESS_LOGIN;
                g_sess_retry_at = now;
            }
        }
        return;
    }
    if ((g_sess_kind == SESS_OOBE || g_sess_kind == SESS_LOGIN) &&
        now >= g_sess_retry_at)
    {
        if (g_sess_kind == SESS_OOBE && !has_regular_user())
        {
            if (spawn_client_now("First-boot setup", "axoobe", 0, -1, -1))
            {
                g_sess_pid = g_last_spawn_pid;
                /* Preload the login process alongside OOBE (--wait mode:
                   exec cost paid up front, attaches on the stage file),
                   so the OOBE->login transition is near-instant. */
                if (g_preload_pid < 0 &&
                    spawn_client_now("Login", "axlogin", "--wait", -1, -1))
                    g_preload_pid = g_last_spawn_pid;
            }
            else
                g_sess_retry_at = now + 2;
            return;
        }
        g_sess_kind = SESS_LOGIN;
        if (g_preload_pid > 0)
        {
            int st = 0;
            long q;
            errno = 0;
            q = sys_waitpid_nb((int)g_preload_pid, &st);
            if (q != g_preload_pid && !(q < 0 && errno == ECHILD))
            {
                /* Still running: signal it to attach and adopt it. */
                int fd = open("/var/run/gui-stage", O_WRONLY | O_CREAT | O_TRUNC);
                if (fd >= 0)
                {
                    long wr = write(fd, "login\n", 6);
                    (void)wr;
                    close(fd);
                }
                g_sess_pid = g_preload_pid;
                g_preload_pid = -1;
                return;
            }
            g_preload_pid = -1; /* died or reaped: spawn fresh below */
        }
        if (spawn_client_now("Login", "axlogin", 0, -1, -1))
            g_sess_pid = g_last_spawn_pid;
        else
            g_sess_retry_at = now + 2;
    }
}

/* Force-close windows whose client ignored the close request. */
static void poll_closing(void)
{
    long now_ms = (long)(axgui_now_us() / 1000ULL);
    for (int i = 0; i < MAX_SURFACES; i++)
    {
        struct surface *s = &g_surfaces[i];
        if (!s->used || !s->close_pending)
            continue;
        if (now_ms < s->close_deadline_ms)
            continue;
        if (s->pid > 0)
            kill((int)s->pid, SIGKILL);
        struct buffer *b = buffer_find(s->buffer_id);
        struct buffer *pb = s->pending_buffer_id ?
            buffer_find(s->pending_buffer_id) : 0;
        surface_free(s);
        if (b)
            buffer_free(b);
        if (pb && pb != b)
            buffer_free(pb);
        g_need_render = 1;
    }
}

/* ---- click handling ---- */

static int handle_click(int x, int y, long now)
{
    (void)now;
    (void)x; (void)y;
    {
        /* Fullscreen (login/OOBE) is modal: every click goes to it,
           no decorations, menu, drag or resize handling. */
        int fs = fullscreen_top();
        if (fs >= 0)
        {
            surface_focus(fs);
            return 1;
        }
    }
    {
        /* The panel (axpanel process) owns the top strip: clicks on it
           go to the panel client (focus only here, no drag/resize).
           Clicks anywhere else dismiss its menu. */
        int psi = panel_slot();
        int si0 = surface_find_at(x, y);
        if (si0 >= 0 && g_surfaces[si0].panel)
        {
            /* Panel clicks never take keyboard focus (it has no text
               input; stealing focus here stranded typing in the
               window below until the next click). */
            return 1;
        }
        if (psi >= 0)
        {
            uint32_t margs[1] = { g_surfaces[psi].id };
            axw_send_event(g_surfaces[psi].id, AXW_PANEL_CLOSE_MENU, margs, 1);
        }
        if (y >= 0 && y < TOPBAR)
            return 1; /* strip reserved for the panel */
    }
    int si = surface_find_at(x, y);
    if (si < 0)
        return 0;
    struct surface *s = &g_surfaces[si];
    if (!s->used)
        return 0;

    surface_focus(si);

    int xbtn = (x >= s->x + (int)s->w - TITLEBAR &&
                x < s->x + (int)s->w - 4 &&
                y >= s->y + 3 && y < s->y + TITLEBAR - 3);
    if (xbtn)
    {
        /* Ask the client to close; give it a grace period to prompt
           "save changes?".  A hung app is force-terminated after the
           timeout instead of lingering invisibly. */
        if (!s->close_pending)
        {
            uint32_t args[1] = { s->id };
            axw_send_event(s->id, AXW_SURFACE_CLOSE, args, 1);
            s->close_pending = 1;
            s->close_deadline_ms = (long)(axgui_now_us() / 1000ULL) + 5000;
        }
        return 1;
    }

    /* Resize edges: left/right frame strips and the bottom strip win
       over the titlebar-drag zone. */
    {
        int frame_w = (int)(s->w + FRAME_X * 2);
        int edge = 0;
        if (x < s->x + FRAME_X)
            edge |= 1;
        else if (x >= s->x + frame_w - FRAME_X)
            edge |= 2;
        if (y >= s->y + FRAME_TOP + (int)s->h)
            edge |= 4;
        if (edge)
        {
            g_resize_idx = si;
            g_resize_edge = edge;
            g_resize_start_x = x;
            g_resize_start_y = y;
            g_resize_orig_x = s->x;
            g_resize_orig_y = s->y;
            g_resize_orig_w = s->w;
            g_resize_orig_h = s->h;
            {
                /* "Sent" tracks the CLIENT BUFFER size (what a CONFIGURE
                   would change), which mid-preview differs from s->w/h. */
                struct buffer *rb = buffer_find(s->buffer_id);
                g_resize_sent_w = rb ? rb->width : s->w;
                g_resize_sent_h = rb ? rb->height : s->h;
            }
            g_resize_cur_x = s->x;
            g_resize_cur_w = s->w;
            g_resize_cur_h = s->h;
            return 1;
        }
    }

    if (y >= s->y && y < s->y + TITLEBAR)
    {
        s->dragging = 1;
        s->drag_ox = x - s->x;
        s->drag_oy = y - s->y;
        g_drag_idx = si;
    }
    return 1;
}

/* ---- main loop ---- */

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--no-session") == 0)
            g_skip_session = 1;
    }

    printf("axdisplay: starting display server\n");

    /* Open DRM device. */
    drm_fd = open("/dev/dri/card0", 2);
    if (drm_fd < 0)
        drm_fd = open("/devices/dri0", 2);
    if (drm_fd < 0)
    {
        printf("axdisplay: cannot open DRM device\n");
        return 1;
    }

    /* Become DRM master. */
    {
        struct drm_cmd cmd;
        cmd.magic = DRM_IOCTL_MAGIC;
        cmd.op = DRM_IOCTL_SET_MASTER;
        cmd.args[0] = 0; cmd.args[1] = 0; cmd.args[2] = 0;
        cmd.args[3] = 0; cmd.args[4] = 0; cmd.args[5] = 0;
        write(drm_fd, &cmd, sizeof(cmd));
    }

    /* Get scanout mode. */
    if (drm_get_mode(&scanout_w, &scanout_h, 0, 0) < 0)
    {
        scanout_w = 640;
        scanout_h = 480;
    }
    printf("axdisplay: scanout %ux%u\n", scanout_w, scanout_h);

    /* Create scanout GEM buffer. */
    uint32_t gem_size = scanout_w * scanout_h * 4;
    if (drm_gem_create(gem_size, &scanout_handle) < 0)
    {
        printf("axdisplay: GEM create failed\n");
        return 1;
    }

    /* Map scanout buffer via GEM_MMAP ioctl + mmap. */
    {
        struct drm_gem_mmap mm;
        mm.handle = scanout_handle;
        mm.offset = 0;
        mm.size = 0;
        if (ioctl(drm_fd, DRM_IOCTL_GEM_MMAP, &mm) < 0)
        {
            printf("axdisplay: GEM_MMAP ioctl failed\n");
            return 1;
        }
        void *map_hint = (void *)0x200000000000ULL;
        long mr = ax_syscall6(SYS_MMAP, (long)drm_fd,
                          (long)mm.offset,
                          (long)map_hint, (long)mm.size, 0, 0);
        if (mr != 0)
        {
            printf("axdisplay: mmap failed\n");
            return 1;
        }
        scanout.fd = drm_fd;
        scanout.w = scanout_w;
        scanout.h = scanout_h;
        scanout.pitch = scanout_w * 4;
        scanout.handle = scanout_handle;
        scanout.size = gem_size;
        scanout.px = (uint32_t *)map_hint;
    }

    /* Second scanout buffer for double-buffered full composites. */
    s_scanout_px[0] = scanout.px;
    s_scanout_hd[0] = scanout.handle;
    s_scanout_px[1] = 0;
    s_scanout_hd[1] = 0;
    s_scanout_front = 0;
    {
        uint32_t h2 = 0;
        if (drm_gem_create(gem_size, &h2) == 0)
        {
            struct drm_gem_mmap mm;
            mm.handle = h2;
            mm.offset = 0;
            mm.size = 0;
            if (ioctl(drm_fd, DRM_IOCTL_GEM_MMAP, &mm) == 0)
            {
                void *hint2 = (void *)0x300000000000ULL;
                if (ax_syscall6(SYS_MMAP, (long)drm_fd, (long)mm.offset,
                                (long)hint2, (long)mm.size, 0, 0) == 0)
                {
                    s_scanout_px[1] = (uint32_t *)hint2;
                    s_scanout_hd[1] = h2;
                }
            }
        }
    }

    /* Open axw protocol device (becomes server since first opener). */
    axw_fd = open("/devices/axw0", 2);
    if (axw_fd < 0)
        axw_fd = open("/Devices/axw0", 2);
    if (axw_fd < 0)
    {
        printf("axdisplay: cannot open /devices/axw0\n");
        return 1;
    }
    fcntl(axw_fd, 4 /* F_SETFL */, 04000 /* O_NONBLOCK */);
    printf("axdisplay: protocol server up on /devices/axw0\n");

    /* Grab input. */
    g_input_fd = axgui_input_open();
    if (g_input_fd >= 0)
    {
        axgui_grab(g_input_fd, 1);
        axgui_poll(g_input_fd, 0, 0);
    }

    /* Announce output to clients. */
    send_output_events();

    /* Start the session (OOBE/login via poll_session) and the DE
       panel (poll_panel spawns axpanel on the first frame). */
    printf("axdisplay: session + panel starting\n");

    /* The compositor is what the user is waiting on: ask for Interactive
       QoS (§7.3). Best effort - permitted only to the privileged display
       stack (SYSTEM role), harmless EPERM otherwise. */
    {
        int qm = sys_setqos_max((int)sys_getpid(), AX_QOS_INTERACTIVE);
        int qs = sys_setqos(AX_QOS_INTERACTIVE);
        printf("axdisplay: qos ceiling=%d set=%d\n", qm, qs);
    }

    uint64_t avg_us = AXGUI_TARGET_60_US;
    uint64_t frame_id = 0;

    /* Load the FreeType UI font; fall back to bitmap if unavailable. */
    g_font = ft_font_load("/System/Fonts/DejaVuSans.ttf", 16);
    if (!g_font)
        printf("axdisplay: FreeType font load failed, using bitmap fallback\n");
    else
        printf("axdisplay: FreeType font loaded\n");

    for (;;)
    {
        uint64_t frame_start_us = axgui_now_us();
        long now = (long)time(0);
        int state_changed = 0;
        int mouse_moved = 0;

        /* Drain all pending axw protocol messages. */
        for (;;)
        {
            struct axw_msg_hdr hdr;
            uint32_t args[AXW_MAX_ARGS];
            int nargs = axw_read_message(axw_fd, &hdr, args);
            if (nargs < 0)
                break;
            state_changed = 1;

            if (hdr.sender_id == AXW_ID_DISPLAY)
            {
                if (hdr.opcode == AXW_DISPLAY_GET_REGISTRY)
                    handle_get_registry(hdr.sender_id, args, nargs);
                else if (hdr.opcode == AXW_DISPLAY_TERMINATE)
                {
                    /* Client disconnect: nothing to clean (no per-client state). */
                }
            }
            else if (hdr.sender_id == AXW_ID_COMPOSITOR)
            {
                if (hdr.opcode == AXW_COMPOSITOR_CREATE_SURFACE)
                    handle_create_surface(hdr.sender_id, args, nargs);
            }
            else if (hdr.sender_id == AXW_ID_SHM)
            {
                if (hdr.opcode == AXW_SHM_CREATE_POOL)
                    handle_create_pool(hdr.sender_id, args, nargs);
            }
            else if (hdr.sender_id & 0x80000000u)
            {
                /* Other server globals - ignore. */
            }
            else if (axw_sender_ok(&hdr))
            {
                switch (hdr.opcode)
                {
                    case AXW_SURFACE_ATTACH:
                        handle_attach(hdr.sender_id, args, nargs);
                        break;
                    case AXW_SURFACE_DAMAGE:
                        handle_damage(hdr.sender_id, args, nargs);
                        break;
                    case AXW_SURFACE_COMMIT:
                        handle_commit(hdr.sender_id, args, nargs);
                        break;
                    case AXW_SURFACE_DESTROY:
                        handle_surface_destroy(hdr.sender_id);
                        break;
                    case AXW_SURFACE_SET_TITLE:
                        handle_set_title(hdr.sender_id, args, nargs);
                        break;
                    case AXW_BUFFER_DESTROY:
                        handle_buffer_destroy(hdr.sender_id);
                        break;
                    case AXW_SURFACE_SET_FULLSCREEN:
                        handle_set_fullscreen(hdr.sender_id, args, nargs);
                        break;
                    case AXW_SURFACE_SET_PANEL:
                        handle_set_panel(hdr.sender_id);
                        break;
                    case AXW_PANEL_LOGOUT:
                        handle_panel_logout(hdr.sender_id);
                        break;
                    case AXW_SURFACE_SET_CLIPBOARD:
                        handle_set_clipboard(hdr.sender_id, args, nargs);
                        break;
                    case AXW_SURFACE_GET_CLIPBOARD:
                        handle_get_clipboard(hdr.sender_id);
                        break;
                    case AXW_SURFACE_CLOSE_CANCEL:
                    {
                        struct surface *cs = surface_find(hdr.sender_id);
                        if (cs)
                            cs->close_pending = 0;
                        break;
                    }
                    default:
                        break;
                }
            }
        }

        /* Poll input. */
        {
            struct axinput_event ev[64];
            int n = axgui_poll(g_input_fd, ev, 64);
            if (n > 0)
            for (int i = 0; i < n; i++)
            {
                if (ev[i].type == AXINPUT_TYPE_MOUSE)
                {
                    int nx = g_cursor_x + ev[i].dx;
                    int ny = g_cursor_y + ev[i].dy;
                    if (nx < 0) nx = 0;
                    if (ny < 0) ny = 0;
                    if ((uint32_t)nx >= scanout.w) nx = (int)scanout.w - 1;
                    if ((uint32_t)ny >= scanout.h) ny = (int)scanout.h - 1;
                    if (nx != g_cursor_x || ny != g_cursor_y)
                        mouse_moved = 1;
                    g_cursor_x = nx;
                    g_cursor_y = ny;

                    /* Wheel bits are transient steps, not held buttons:
                       keep them out of the button-transition state. */
                    uint32_t new_btn = ev[i].code & 0x07u;
                    uint32_t pressed = new_btn & ~g_cursor_btn;
                    uint32_t released = ~new_btn & g_cursor_btn;
                    g_cursor_btn = new_btn;

                    /* Hit-test surface under cursor for input dispatch. */
                    int hit_si = surface_find_at(g_cursor_x, g_cursor_y);
                    struct surface *hit = (hit_si >= 0) ? &g_surfaces[hit_si] : 0;

                    /* Pointer enter/leave transitions (hover clearing in
                       clients depends on LEAVE; without it a window keeps
                       its :hover state after the cursor moves off it). */
                    if (hit_si != g_hover_idx)
                    {
                        if (g_hover_idx >= 0 && g_hover_idx < MAX_SURFACES &&
                            g_surfaces[g_hover_idx].used)
                        {
                            struct surface *old = &g_surfaces[g_hover_idx];
                            int cox, coy;
                            surface_content_origin(old, &cox, &coy);
                            send_pointer_event(old, AXW_POINTER_LEAVE,
                                               g_cursor_x - cox,
                                               g_cursor_y - coy, g_cursor_btn);
                        }
                        if (hit)
                        {
                            int cox, coy;
                            surface_content_origin(hit, &cox, &coy);
                            send_pointer_event(hit, AXW_POINTER_ENTER,
                                               g_cursor_x - cox,
                                               g_cursor_y - coy, g_cursor_btn);
                        }
                        g_hover_idx = hit_si;
                        /* Hovering must not raise or focus a window: clicks
                           focus explicitly in handle_click. */
                    }

                    /* Surface-local coords (subtract frame offset). */
                    int32_t lx = 0, ly = 0;
                    if (hit)
                    {
                        {
                            int cox, coy;
                            surface_content_origin(hit, &cox, &coy);
                            lx = g_cursor_x - cox;
                            ly = g_cursor_y - coy;
                        }
                        /* No focus change on plain motion (see the
                           enter-transition focus above); the panel
                           strip in particular must never steal
                           keyboard focus from the window below. */
                    }

                    /* Wheel step -> AXW_POINTER_AXIS (+1 = up/back). */
                    if (hit && (ev[i].code &
                                (AXINPUT_BTN_WHEEL_UP | AXINPUT_BTN_WHEEL_DOWN)))
                    {
                        int32_t steps = (ev[i].code & AXINPUT_BTN_WHEEL_UP) ? 1 : -1;
                        send_pointer_event(hit, AXW_POINTER_AXIS, lx, ly,
                                           (uint32_t)steps);
                    }

                    if (pressed || released || mouse_moved)
                    {
                        if (hit)
                        {
                            if (pressed || released)
                            {
                                send_pointer_event(hit, AXW_POINTER_BUTTON,
                                                   lx, ly, new_btn);
                            }
                            else if (mouse_moved)
                            {
                                send_pointer_event(hit, AXW_POINTER_MOTION,
                                                   lx, ly, new_btn);
                            }
                        }
                    }

                    if ((pressed & AXINPUT_BTN_LEFT) != 0)
                    {
                        state_changed = 1;
                        if (handle_click(g_cursor_x, g_cursor_y, now))
                            state_changed = 1;
                    }

                    if (ev[i].code & AXINPUT_BTN_LEFT)
                    {
                        state_changed = 1;
                        if (g_resize_idx >= 0 && g_resize_idx < MAX_SURFACES)
                        {
                            struct surface *w = &g_surfaces[g_resize_idx];
                            if (w->used)
                            {
                                int dx = g_cursor_x - g_resize_start_x;
                                int dy = g_cursor_y - g_resize_start_y;
                                int32_t nw = (int32_t)g_resize_orig_w;
                                int32_t nh = (int32_t)g_resize_orig_h;
                                int32_t nx = g_resize_orig_x;
                                if (g_resize_edge & 2)
                                    nw += dx;
                                if (g_resize_edge & 1)
                                {
                                    nw -= dx;
                                    nx += dx;
                                }
                                if (g_resize_edge & 4)
                                    nh += dy;
                                if (nw < (int32_t)WM_SHM_MIN_W)
                                {
                                    if (g_resize_edge & 1)
                                        nx -= ((int32_t)WM_SHM_MIN_W - nw);
                                    nw = (int32_t)WM_SHM_MIN_W;
                                }
                                if (nh < (int32_t)WM_SHM_MIN_H)
                                    nh = (int32_t)WM_SHM_MIN_H;
                                if (nw > (int32_t)scanout.w)
                                    nw = (int32_t)scanout.w;
                                if (nh > (int32_t)scanout.h)
                                    nh = (int32_t)scanout.h;
                                if (nx < 0)
                                    nx = 0;
                                g_resize_cur_x = nx;
                                g_resize_cur_w = (uint32_t)nw;
                                g_resize_cur_h = (uint32_t)nh;
                                /* Live preview only: move the FRAME to the
                                   drag target (composite clips the still-old
                                   buffer inside it, the grown body shows
                                   window background), but do NOT realloc the
                                   client mid-drag. Sending CONFIGURE at
                                   every 16px step made clients
                                   shm_create+zero+attach per step and the
                                   server composited each fresh zeroed
                                   buffer before the client painted it —
                                   the blinking/black-bar height resize.
                                   One final CONFIGURE goes out on release. */
                                w->w = (uint32_t)nw;
                                w->h = (uint32_t)nh;
                                w->x = nx;
                                w->frame_dirty = 1;
                                g_need_render = 1;
                            }
                        }
                        else if (g_drag_idx >= 0 && g_drag_idx < MAX_SURFACES)
                        {
                            struct surface *w = &g_surfaces[g_drag_idx];
                            if (w->used && w->dragging)
                            {
                                w->x = g_cursor_x - w->drag_ox;
                                w->y = g_cursor_y - w->drag_oy;
                                if (w->y < TOPBAR) w->y = TOPBAR;
                                if (w->x < -((int)(w->w + FRAME_X * 2) - 60))
                                    w->x = -((int)(w->w + FRAME_X * 2) - 60);
                                if (w->x > (int)scanout.w - 40)
                                    w->x = (int)scanout.w - 40;
                                if (w->y > (int)scanout.h - 40)
                                    w->y = (int)scanout.h - 40;
                                w->frame_dirty = 1;
                                g_need_render = 1;
                            }
                        }
                    }
                    else if (g_drag_idx >= 0 && g_drag_idx < MAX_SURFACES)
                    {
                        struct surface *w = &g_surfaces[g_drag_idx];
                        if (w->used && w->dragging)
                        {
                            w->dragging = 0;
                            g_drag_idx = -1;
                        }
                    }
                    if (!(g_cursor_btn & AXINPUT_BTN_LEFT) && g_resize_idx >= 0)
                    {
                        struct surface *w = &g_surfaces[g_resize_idx];
                        if (w->used &&
                            (g_resize_cur_w != g_resize_sent_w ||
                             g_resize_cur_h != g_resize_sent_h))
                        {
                            /* Frame geometry is already at the release
                               target (live preview); tell the client to
                               realloc its buffer exactly once. Dragging
                               back to the start size sends nothing, so the
                               client never reflows at intermediate sizes. */
                            uint32_t cargs[3] = { w->id, g_resize_cur_w,
                                                  g_resize_cur_h };
                            w->frame_dirty = 1;
                            g_need_render = 1;
                            axw_send_event(w->id, AXW_SURFACE_CONFIGURE, cargs, 3);
                            g_resize_sent_w = g_resize_cur_w;
                            g_resize_sent_h = g_resize_cur_h;
                        }
                        g_resize_idx = -1;
                    }
                }
                else if (ev[i].type == AXINPUT_TYPE_KEY)
                {
                    uint32_t kc = ev[i].code;
                    int pressed = (ev[i].flags & AXINPUT_FLAG_RELEASE) == 0;
                    uint32_t keyarg2 = (ev[i].mods & 0xFFu) |
                                       (pressed ? AXW_KEY_FLAG_PRESS : 0u);
                    if (kc >= AXINPUT_KEY_LCTRL && kc <= AXINPUT_KEY_META)
                    {
                        /* Modifier transition: notify focused client of
                           the new modifier snapshot, consume the key. */
                        if (g_focus_idx >= 0 && g_focus_idx < MAX_SURFACES)
                        {
                            struct surface *f = &g_surfaces[g_focus_idx];
                            if (f->used && !f->dead)
                            {
                                uint32_t margs[2] = { f->id, ev[i].mods };
                                axw_send_event(f->id, AXW_KEYBOARD_MODIFIERS, margs, 2);
                            }
                        }
                    }
                    else if (pressed && kc == '`' &&
                             !(ev[i].mods & (AXINPUT_MOD_CTRL | AXINPUT_MOD_ALT)))
                    {
                        /* Menu toggle lives in axpanel now: ask it. */
                        int psi = panel_slot();
                        if (psi >= 0)
                        {
                            uint32_t margs[1] = { g_surfaces[psi].id };
                            axw_send_event(g_surfaces[psi].id,
                                           AXW_PANEL_TOGGLE_MENU, margs, 1);
                            state_changed = 1;
                        }
                    }
                    else if (g_focus_idx >= 0 && g_focus_idx < MAX_SURFACES)
                    {
                        struct surface *f = &g_surfaces[g_focus_idx];
                        if (f->used && !f->dead)
                        {
                            uint32_t args[3] = { f->id, kc, keyarg2 };
                            /* Send from the surface id so clients can match
                               the event to their surface (args[0] == surf_id). */
                            axw_send_event(f->id, AXW_KEYBOARD_KEY, args, 3);
                        }
                    }
                }
            }
        }

        /* Reap surfaces/buffers of exited client processes. */
        reap_dead_clients();
        /* Advance OOBE -> login -> user session transitions. */
        poll_session();
        poll_panel();
        poll_closing();

        /* Clock tick. */
        {
            static long last_clock = -1;
            if (now != last_clock)
            {
                last_clock = now;
                state_changed = 1;
            }
        }

        /* Render / present / cursor-only. */
        if (state_changed || mouse_moved || g_need_render || g_trans_active)
        {
            render_frame();
            g_need_render = 0;
        }


        /* Adaptive pacing. */
        {
            uint64_t now_us = axgui_now_us();
            uint64_t elapsed_us = 0;
            uint64_t target_us;
            long remain_us;
            int active = state_changed || mouse_moved || g_trans_active;
            if (now_us > frame_start_us)
                elapsed_us = now_us - frame_start_us;
            avg_us = (avg_us * 7 + elapsed_us) / 8;
            if (avg_us < 1000)
                avg_us = elapsed_us;
            target_us = axgui_auto_target_us(0, active, avg_us);
            frame_id++;
            if (elapsed_us >= target_us)
            {
                sys_yield();
            }
            else
            {
                struct pollfd pfds[2];
                int nf = 0;
                remain_us = (long)(target_us - elapsed_us);
                if (!active && remain_us > 50000)
                    remain_us = 50000;
                int timeout_ms = (int)((remain_us + 999) / 1000);
                if (timeout_ms < 1)
                    timeout_ms = 1;
                if (axw_fd >= 0)
                {
                    pfds[nf].fd = axw_fd;
                    pfds[nf].events = POLLIN;
                    pfds[nf].revents = 0;
                    nf++;
                }
                if (g_input_fd >= 0)
                {
                    pfds[nf].fd = g_input_fd;
                    pfds[nf].events = POLLIN;
                    pfds[nf].revents = 0;
                    nf++;
                }
                if (nf)
                    poll(pfds, (unsigned long)nf, timeout_ms);
                else
                    axgui_sleep_us(remain_us);
            }
        }
    }

    for (;;)
        sys_yield();
    return 0;
}
