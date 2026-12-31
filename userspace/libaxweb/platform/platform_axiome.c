/*
 * platform_axiome.c — axiomeOS backend for libaxweb's platform abstraction.
 *
 * Implements aw_* using the axiomeOS display server (axw), shared memory,
 * FreeType (ft_font), BSD sockets, BearSSL/TLS and the libc syscall layer.
 */

#include "platform/platform.h"
#include "net/net.h"

#include "axgui.h"
#include "axw-client.h"
#include "axw-protocol.h"
#include "ft_font.h"

#include "libc/syscall.h"
#include "libc/stdio.h"
#include "libc/poll.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/time.h"

#include "input_abi.h"
#include "wm_abi.h"

#include <stdint.h>

#include "bearssl.h"
#include "bearssl_ssl.h"
#include "bearssl_x509.h"
#include "tls_pem.h"

/* ------------------------------------------------------------------ */
/* state                                                              */
/* ------------------------------------------------------------------ */

struct plat {
    int fd;
    struct axw_display *disp;
    struct axw_registry *reg;
    struct axw_compositor *comp;
    struct axw_shm *shm;
    struct axw_surface *surf;
    struct axw_buffer *buf;
    long shmid;
    uint32_t w, h;
    uint32_t *px;
    uint32_t sid;
    int running;
    uint32_t prev_btn;

    /* the drawable framebuffer (also the aw_surface handle) */
    struct axgui_fb fb;

    /* event queue (single producer = axw callback, single consumer = poll) */
    struct aw_event evq[64];
    int evq_head, evq_tail;
};

static struct plat *g_plat;

/* forward declaration */
static int plat_on_event(struct axw_display *d, uint32_t from, uint16_t op,
                          const uint32_t *a, int n);

/* ------------------------------------------------------------------ */
/* surface helpers                                                    */
/* ------------------------------------------------------------------ */

static int plat_resize(struct plat *p, uint32_t w, uint32_t h)
{
    if (w < 240 || h < 160 || (w == p->w && h == p->h))
        return 0;
    long id = shm_create((size_t)w * h * 4);
    if (id <= 0)
        return -1;
    uint32_t *px = shm_attach(id);
    struct axw_buffer *nb = px ? axw_shm_create_pool(p->shm, id, w, h,
                                                     AXW_FORMAT_XRGB8888) : 0;
    if (!nb) {
        shm_destroy(id);
        return -1;
    }
    struct axw_buffer *old = p->buf;
    long oldid = p->shmid;
    p->buf = nb;
    p->shmid = id;
    p->w = w;
    p->h = h;
    p->px = px;
    p->fb.px = px;
    p->fb.w = w;
    p->fb.h = h;
    p->fb.pitch = w * 4;
    p->fb.clip_on = 0;
    axw_surface_attach(p->surf, nb, 0, 0);
    if (old)
        axw_buffer_destroy(old);
    if (oldid > 0)
        shm_destroy(oldid);
    return 0;
}

static void plat_present(struct plat *p)
{
    axw_surface_damage(p->surf, 0, 0, (int)p->w, (int)p->h);
    axw_surface_commit(p->surf);
}

/* ------------------------------------------------------------------ */
/* window                                                             */
/* ------------------------------------------------------------------ */

struct aw_window *aw_window_create(const char *title, int w, int h)
{
    struct plat *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;

    int fd = axw_connect("/devices/axw0");
    if (fd < 0)
        fd = axw_connect("/Devices/axw0");
    p->fd = fd;
    p->disp = fd < 0 ? NULL : axw_display_create(fd);
    if (!p->disp)
        goto fail;

    p->reg = axw_display_get_registry(p->disp);
    p->comp = p->reg ? axw_registry_bind_compositor(p->reg) : NULL;
    p->shm = p->reg ? axw_registry_bind_shm(p->reg) : NULL;
    p->surf = p->comp && p->shm ? axw_compositor_create_surface(p->comp) : NULL;
    if (!p->surf)
        goto fail;

    p->sid = axw_surface_id(p->surf);

    if (plat_resize(p, w, h) != 0)
        goto fail;

    axw_surface_set_title(p->surf, title);
    axw_display_set_event_handler(p->disp, plat_on_event, p);
    g_plat = p;
    p->running = 1;
    return (struct aw_window *)p;

fail:
    aw_window_destroy((struct aw_window *)p);
    return NULL;
}

void aw_window_destroy(struct aw_window *win)
{
    struct plat *p = (struct plat *)win;
    if (!p)
        return;
    if (p->surf)
        axw_surface_destroy(p->surf);
    if (p->buf)
        axw_buffer_destroy(p->buf);
    if (p->shmid > 0)
        shm_destroy(p->shmid);
    if (p->disp)
        axw_display_destroy(p->disp);
    g_plat = NULL;
    free(p);
}

int aw_window_resize(struct aw_window *win, int w, int h)
{
    struct plat *p = (struct plat *)win;
    if (!p)
        return -1;
    return plat_resize(p, (uint32_t)w, (uint32_t)h);
}

int aw_window_present(struct aw_window *win)
{
    struct plat *p = (struct plat *)win;
    if (!p || !p->surf)
        return -1;
    plat_present(p);
    return 0;
}

struct aw_surface *aw_window_surface(struct aw_window *win)
{
    struct plat *p = (struct plat *)win;
    return p ? (struct aw_surface *)&p->fb : NULL;
}

/* ------------------------------------------------------------------ */
/* surface accessors                                                  */
/* ------------------------------------------------------------------ */

int aw_surface_width(struct aw_surface *surf)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    return fb ? (int)fb->w : 0;
}

int aw_surface_height(struct aw_surface *surf)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    return fb ? (int)fb->h : 0;
}

int aw_surface_pitch(struct aw_surface *surf)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    return fb ? (int)fb->pitch : 0;
}

uint32_t *aw_surface_pixels(struct aw_surface *surf)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    return fb ? fb->px : NULL;
}

void aw_surface_fill(struct aw_surface *surf, int x, int y, int w, int h,
                     uint32_t rgb)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    if (fb)
        axgui_fill(fb, x, y, w, h, rgb);
}

void aw_surface_clip(struct aw_surface *surf, int x0, int y0, int x1, int y1)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    if (!fb)
        return;
    fb->clip_on = 1;
    fb->clip_x0 = x0;
    fb->clip_y0 = y0;
    fb->clip_x1 = x1;
    fb->clip_y1 = y1;
}

void aw_surface_clip_off(struct aw_surface *surf)
{
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    if (!fb)
        return;
    fb->clip_on = 0;
}

/* ------------------------------------------------------------------ */
/* fonts                                                              */
/* ------------------------------------------------------------------ */

struct aw_font {
    struct ft_font *ft;
};

struct aw_font *aw_font_load(const char *path, int size_px)
{
    struct ft_font *ft = ft_font_load(path, size_px);
    if (!ft)
        return NULL;
    struct aw_font *f = calloc(1, sizeof(*f));
    if (!f) {
        ft_font_free(ft);
        return NULL;
    }
    f->ft = ft;
    return f;
}

void aw_font_free(struct aw_font *f)
{
    if (!f)
        return;
    if (f->ft)
        ft_font_free(f->ft);
    free(f);
}

void *aw_font_handle(struct aw_font *f)
{
    return f ? f->ft : NULL;
}

int aw_font_text_width(struct aw_font *f, const char *utf8)
{
    if (!f || !f->ft || !utf8)
        return 0;
    return ft_font_text_width(f->ft, utf8);
}

int aw_font_line_height(struct aw_font *f)
{
    if (!f || !f->ft)
        return 0;
    return ft_font_line_height(f->ft);
}

int aw_font_draw_text(struct aw_font *f, struct aw_surface *surf,
                      const char *utf8, int x, int y, uint32_t fg)
{
    if (!f || !f->ft || !surf || !utf8)
        return 0;
    struct axgui_fb *fb = (struct axgui_fb *)surf;
    return ft_font_draw_text(f->ft, fb, utf8, x, y, fg, 0);
}

/* ------------------------------------------------------------------ */
/* time                                                               */
/* ------------------------------------------------------------------ */

uint64_t aw_time_now_ms(void)
{
    struct timeval tv;
    if (gettimeofday(&tv, 0) != 0)
        return 0;
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)tv.tv_usec / 1000ULL;
}

void aw_msleep(uint64_t ms)
{
    if (ms == 0) {
        sys_yield();
        return;
    }
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, 0);
}

/* ------------------------------------------------------------------ */
/* event queue                                                        */
/* ------------------------------------------------------------------ */

static void plat_evq_push(struct plat *p, struct aw_event ev)
{
    int next = (p->evq_head + 1) % 64;
    if (next == p->evq_tail)
        return; /* full: drop */
    p->evq[p->evq_head] = ev;
    p->evq_head = next;
}

int aw_event_poll(struct aw_event *ev)
{
    struct plat *p = g_plat;
    if (!p || !ev)
        return -1;
    if (p->evq_head == p->evq_tail)
        return 0;
    *ev = p->evq[p->evq_tail];
    p->evq_tail = (p->evq_tail + 1) % 64;
    return 1;
}

int aw_window_dispatch(struct aw_window *win)
{
    struct plat *p = (struct plat *)win;
    if (!p || !p->disp)
        return -1;
    return axw_dispatch(p->disp);
}

int aw_window_wait(struct aw_window *win, int timeout_ms)
{
    struct plat *p = (struct plat *)win;
    if (!p || p->fd < 0)
        return 0;
    struct pollfd pfd;
    pfd.fd = p->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms);
}

/* axw -> aw_event translation ---------------------------------------- */

static int plat_on_event(struct axw_display *d, uint32_t from, uint16_t op,
                          const uint32_t *a, int n)
{
    struct plat *p = g_plat;
    (void)d;
    if (!p || from != p->sid)
        return 0;

    struct aw_event ev;
    memset(&ev, 0, sizeof(ev));

    if (op == AXW_SURFACE_CLOSE) {
        ev.type = AW_EV_QUIT;
        plat_evq_push(p, ev);
        p->running = 0;
        return 0;
    }
    if (n < 3)
        return 0;
    if (op == AXW_SURFACE_CONFIGURE) {
        ev.type = AW_EV_RESIZE;
        ev.resize.w = (int)a[1];
        ev.resize.h = (int)a[2];
        plat_evq_push(p, ev);
    } else if (op == AXW_POINTER_BUTTON) {
        ev.type = AW_EV_BUTTON;
        ev.button.x = (int)(a[1] & 0xFFFFu);
        ev.button.y = (int)(a[1] >> 16);
        ev.button.buttons = a[2];
        plat_evq_push(p, ev);
    } else if (op == AXW_POINTER_AXIS) {
        ev.type = AW_EV_SCROLL;
        ev.scroll.dy = (int32_t)a[2];
        plat_evq_push(p, ev);
    } else if (op == AXW_KEYBOARD_KEY && (a[2] & AXW_KEY_FLAG_PRESS)) {
        ev.type = AW_EV_KEY;
        ev.key.key = a[1];
        ev.key.mods = AXW_KEY_MODS(a[2]);
        plat_evq_push(p, ev);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* logging                                                            */
/* ------------------------------------------------------------------ */

void aw_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------ */
/* HTTP (ported from axbrowser.c)                                     */
/* ------------------------------------------------------------------ */

/* ---- URL parsing --------------------------------------------------- */

static int plat_parse_url(const char *url, char *host, size_t hcap,
                          int *port, char *path, size_t pcap, int *use_tls)
{
    const char *p;
    if (strncmp(url, "https://", 8) == 0) {
        *use_tls = 1;
        p = url + 8;
        *port = 443;
    } else if (strncmp(url, "http://", 7) == 0) {
        *use_tls = 0;
        p = url + 7;
        *port = 80;
    } else {
        return -1;
    }
    const char *slash = strpbrk(p, "/?#");
    size_t hlen;
    if (slash) {
        hlen = (size_t)(slash - p);
    } else {
        slash = p + strlen(p);
        hlen = (size_t)(slash - p);
    }
    if (hlen >= hcap)
        return -1;
    memcpy(host, p, hlen);
    host[hlen] = 0;
    char *colon = strchr(host, ':');
    if (colon) {
        *port = atoi(colon + 1);
        *colon = 0;
    }
    if (*slash == 0) {
        path[0] = '/';
        path[1] = 0;
    } else if (*slash != '/') {
        if (snprintf(path, pcap, "/%s", slash) >= (int)pcap)
            return -1;
    } else {
        size_t plen = strlen(slash);
        if (plen >= pcap)
            return -1;
        memcpy(path, slash, plen + 1);
    }
    return 0;
}

/* Case-insensitive prefix test (libc has no strings.h in freestanding). */
static int ci_prefix(const char *line, const char *prefix)
{
    while (*prefix) {
        char a = *line++, b = *prefix++;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b)
            return 0;
    }
    return 1;
}

/* ---- BearSSL TLS glue ---------------------------------------------- */

static int plat_tls_read_cb(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    long n = sock_recv(fd, buf, len);
    if (n <= 0)
        return -1;
    return (int)n;
}

static int plat_tls_write_cb(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    size_t done = 0;
    while (done < len) {
        long w = sock_send(fd, buf + done, len - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    return (int)done;
}

/* Blocking socket/TLS read helpers. For TLS, reads must go through the
   BearSSL stream I/O context so records are decrypted. */
static int conn_read_some(int fd, int tls, br_sslio_context *ioc,
                          void *buf, size_t len)
{
    if (tls)
        return br_sslio_read(ioc, buf, len);
    long n = sock_recv(fd, buf, len);
    return n < 0 ? -1 : (int)n;
}

static int conn_read_byte(int fd, int tls, br_sslio_context *ioc,
                          unsigned char *b)
{
    int n = conn_read_some(fd, tls, ioc, b, 1);
    return n > 0 ? 1 : -1;
}

/* Read one line (without CR/LF) into `line`. Returns length or -1. */
static int conn_read_line(int fd, int tls, br_sslio_context *ioc,
                          char *line, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap) {
        unsigned char c;
        if (conn_read_byte(fd, tls, ioc, &c) <= 0)
            return -1;
        if (c == '\n')
            break;
        line[n++] = (char)c;
    }
    line[n] = 0;
    if (n > 0 && line[n - 1] == '\r')
        line[n - 1] = 0;
    return (int)n;
}

/* ---- fetch (redirects + TLS) --------------------------------------- */

int aw_http_get(const char *url, char *out, size_t cap)
{
    /* BearSSL contexts are static so the large I/O buffer lives in BSS,
       not on the stack. Not re-entrant; fine for a single fetch at a time. */
    static br_ssl_client_context sc;
    static br_x509_minimal_context xc;
    static br_ssl_engine_context *eng = &sc.eng;
    static br_sslio_context ioc;
    static br_x509_trust_anchor *tas;
    static size_t ntas;
    static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];

    char ua[256];
    {
        struct utsname u;
        if (uname(&u) == 0)
            snprintf(ua, sizeof(ua), "axbrowser/1.0 (%s %s; %s)",
                     u.sysname, u.release, u.machine);
        else
            snprintf(ua, sizeof(ua), "axbrowser/1.0");
    }

    char cur[512];
    strncpy(cur, url, sizeof(cur) - 1);
    cur[sizeof(cur) - 1] = 0;

    /* one-byte buffered reader over the TCP socket */
    int reader_fill(void)
    {
        /* inner function not supported in C; do inline below */
        return 0;
    }
    (void)reader_fill;

    for (int hop = 0; hop < 6; hop++) {
        char host[128], path[256], req[512], line[512], loc[512];
        int port, tls, status;
        unsigned int ip = 0;

        if (plat_parse_url(cur, host, sizeof(host), &port, path, sizeof(path), &tls))
            return -1;
        if (dns_resolve(host, &ip))
            return -1;
        int fd = sock_create(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
        sa.sin_addr = ip;
        if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
            sock_close(fd);
            return -1;
        }

        snprintf(req, sizeof(req),
                 "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\n"
                 "Connection: close\r\n\r\n", path, host, ua);

        if (tls) {
            if (!tas)
                tas = tls_get_trust_anchors("/System/Certificates/cacert.pem", &ntas);
            if (!(tas && ntas)) {
                sock_close(fd);
                return -1;
            }
            br_ssl_client_init_full(&sc, &xc, tas, ntas);
            br_ssl_engine_set_buffer(eng, iobuf, sizeof(iobuf), 1);
            if (!br_ssl_client_reset(&sc, host, 0)) {
                sock_close(fd);
                return -1;
            }
            br_sslio_init(&ioc, eng, plat_tls_read_cb, &fd,
                          plat_tls_write_cb, &fd);
            if (!(br_sslio_write_all(&ioc, req, strlen(req)) >= 0 &&
                  br_sslio_flush(&ioc) >= 0)) {
                sock_close(fd);
                return -1;
            }
        } else {
            if (sock_send(fd, req, strlen(req)) != (long)strlen(req)) {
                sock_close(fd);
                return -1;
            }
        }

        /* read status line */
        if (conn_read_line(fd, tls, &ioc, line, sizeof(line)) < 0) {
            sock_close(fd);
            return -1;
        }
        char *sp = strchr(line, ' ');
        status = sp ? atoi(sp + 1) : 0;

        /* read headers */
        loc[0] = 0;
        int plain = 0;
        for (;;) {
            if (conn_read_line(fd, tls, &ioc, line, sizeof(line)) < 0)
                break;
            if (line[0] == 0)
                break;
            char *v = strchr(line, ':');
            if (!v)
                continue;
            for (v++; *v == ' '; v++) {}
            if (ci_prefix(line, "location:")) {
                strncpy(loc, v, sizeof(loc) - 1);
                loc[sizeof(loc) - 1] = 0;
            }
            if (ci_prefix(line, "content-type:") && ci_prefix(v, "text/plain"))
                plain = 1;
        }

        if (status >= 300 && status < 400 && loc[0]) {
            sock_close(fd);
            char nexturl[512];
            if (ax_net_join_url(cur, loc, nexturl, sizeof(nexturl)) != 0)
                return -1;
            strcpy(cur, nexturl);
            continue;
        }

        /* read body */
        size_t nbody = 0;
        for (;;) {
            int n = conn_read_some(fd, tls, &ioc, out + nbody,
                                   cap - 1 - nbody);
            if (n <= 0)
                break;
            nbody += (size_t)n;
            if (nbody >= cap - 1)
                break;
        }
        out[nbody] = 0;
        sock_close(fd);
        (void)plain;
        return 0;
    }
    return -1;
}

int platform_get_user_agent(char *out, size_t cap)
{
    if (!out || cap == 0)
        return -1;
    struct utsname u;
    if (uname(&u) == 0)
        snprintf(out, cap, "axbrowser/1.0 (%s %s; %s)",
                 u.sysname, u.release, u.machine);
    else
        snprintf(out, cap, "axbrowser/1.0");
    return 0;
}
