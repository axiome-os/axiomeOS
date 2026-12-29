/*
 * platform_linux.c — Linux backend for libaxweb's platform abstraction.
 *
 * Uses SDL2 for windowing/events, FreeType2 for fonts, and libcurl for HTTP.
 * Pixels are drawn into a software framebuffer and uploaded to an SDL texture
 * each frame, mirroring the axiomeOS SHM/axw approach.
 */

#include "platform/platform.h"

#include <SDL2/SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <curl/curl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

#include <sys/utsname.h>

/* ------------------------------------------------------------------ */
/* types                                                              */
/* ------------------------------------------------------------------ */

struct aw_font {
    FT_Face face;
    int size_px;
};

struct aw_surface {
    int w, h;
    int pitch;
    uint32_t *px;          /* software framebuffer, 0x00RRGGBB */
    int clip_on;
    int clip_x0, clip_y0, clip_x1, clip_y1;
};

struct aw_window {
    SDL_Window *sdl_win;
    SDL_Renderer *sdl_rnd;
    SDL_Texture *sdl_tex;
    struct aw_surface surf;
    struct aw_font *font;  /* not owned here; just a convenience */
};

/* ------------------------------------------------------------------ */
/* globals                                                            */
/* ------------------------------------------------------------------ */

static FT_Library g_ft_lib;
static int g_ft_inited = 0;
static SDL_Event g_sdl_ev;

/* ------------------------------------------------------------------ */
/* surface helpers                                                    */
/* ------------------------------------------------------------------ */

static void surf_fill_rect(struct aw_surface *s, int x0, int y0, int x1, int y1,
                           uint32_t rgb)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->w) x1 = s->w;
    if (y1 > s->h) y1 = s->h;
    if (x0 >= x1 || y0 >= y1)
        return;
    int stride = s->pitch / 4;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            s->px[(size_t)y * stride + (size_t)x] = rgb;
}

/* ------------------------------------------------------------------ */
/* window                                                             */
/* ------------------------------------------------------------------ */

struct aw_window *aw_window_create(const char *title, int w, int h)
{
    fprintf(stderr, "DEBUG: aw_window_create start\n");
    if (!g_ft_inited) {
        if (FT_Init_FreeType(&g_ft_lib) != 0) {
            fprintf(stderr, "DEBUG: FT_Init_FreeType failed\n");
            return NULL;
        }
        g_ft_inited = 1;
    }
    fprintf(stderr, "DEBUG: FT_Init OK\n");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) < 0) {
        fprintf(stderr, "DEBUG: SDL_Init failed: %s\n", SDL_GetError());
        return NULL;
    }
    fprintf(stderr, "DEBUG: SDL_Init OK\n");

    struct aw_window *win = calloc(1, sizeof(*win));
    if (!win) {
        fprintf(stderr, "DEBUG: calloc failed\n");
        return NULL;
    }

    win->sdl_win = SDL_CreateWindow(title,
                                    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    w, h,
                                    SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!win->sdl_win) {
        fprintf(stderr, "DEBUG: SDL_CreateWindow failed: %s\n", SDL_GetError());
        free(win); return NULL;
    }
    fprintf(stderr, "DEBUG: SDL_CreateWindow OK\n");

    win->sdl_rnd = SDL_CreateRenderer(win->sdl_win, -1,
                                      SDL_RENDERER_ACCELERATED |
                                      SDL_RENDERER_PRESENTVSYNC);
    if (!win->sdl_rnd) {
        fprintf(stderr, "DEBUG: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        /* try software renderer */
        win->sdl_rnd = SDL_CreateRenderer(win->sdl_win, -1, SDL_RENDERER_SOFTWARE);
        if (!win->sdl_rnd) {
            fprintf(stderr, "DEBUG: SDL_CreateRenderer(SOFTWARE) failed: %s\n", SDL_GetError());
            SDL_DestroyWindow(win->sdl_win); free(win); return NULL;
        }
    }
    fprintf(stderr, "DEBUG: SDL_CreateRenderer OK\n");

    win->sdl_tex = SDL_CreateTexture(win->sdl_rnd, SDL_PIXELFORMAT_RGBA8888,
                                     SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!win->sdl_tex) {
        fprintf(stderr, "DEBUG: SDL_CreateTexture failed: %s\n", SDL_GetError());
        SDL_DestroyRenderer(win->sdl_rnd);
        SDL_DestroyWindow(win->sdl_win); free(win); return NULL;
    }
    fprintf(stderr, "DEBUG: SDL_CreateTexture OK\n");

    win->surf.w = w;
    win->surf.h = h;
    win->surf.pitch = w * 4;
    win->surf.px = calloc(1, (size_t)w * h * 4);
    if (!win->surf.px) {
        fprintf(stderr, "DEBUG: calloc for surface pixels failed\n");
        SDL_DestroyTexture(win->sdl_tex);
        SDL_DestroyRenderer(win->sdl_rnd);
        SDL_DestroyWindow(win->sdl_win); free(win); return NULL;
    }
    fprintf(stderr, "DEBUG: calloc surface pixels OK\n");
    win->surf.clip_on = 0;

    fprintf(stderr, "DEBUG: aw_window_create returning win=%p\n", (void*)win);
    return win;
}

void aw_window_destroy(struct aw_window *win)
{
    if (!win)
        return;
    if (win->sdl_tex) SDL_DestroyTexture(win->sdl_tex);
    if (win->sdl_rnd) SDL_DestroyRenderer(win->sdl_rnd);
    if (win->sdl_win) SDL_DestroyWindow(win->sdl_win);
    free(win->surf.px);
    free(win);
}

int aw_window_resize(struct aw_window *win, int w, int h)
{
    if (!win || w < 1 || h < 1)
        return -1;
    SDL_DestroyTexture(win->sdl_tex);
    free(win->surf.px);
    win->sdl_tex = SDL_CreateTexture(win->sdl_rnd, SDL_PIXELFORMAT_RGBA8888,
                                     SDL_TEXTUREACCESS_STREAMING, w, h);
    if (!win->sdl_tex)
        return -1;
    win->surf.w = w;
    win->surf.h = h;
    win->surf.pitch = w * 4;
    win->surf.px = calloc(1, (size_t)w * h * 4);
    if (!win->surf.px)
        return -1;
    win->surf.clip_on = 0;
    SDL_SetWindowSize(win->sdl_win, w, h);
    return 0;
}

int aw_window_present(struct aw_window *win)
{
    if (!win)
        return -1;
    SDL_UpdateTexture(win->sdl_tex, NULL, win->surf.px, win->surf.pitch);
    SDL_RenderClear(win->sdl_rnd);
    SDL_RenderCopy(win->sdl_rnd, win->sdl_tex, NULL, NULL);
    SDL_RenderPresent(win->sdl_rnd);
    return 0;
}

struct aw_surface *aw_window_surface(struct aw_window *win)
{
    return win ? &win->surf : NULL;
}

/* ------------------------------------------------------------------ */
/* surface accessors                                                  */
/* ------------------------------------------------------------------ */

int aw_surface_width(struct aw_surface *surf) { return surf ? surf->w : 0; }
int aw_surface_height(struct aw_surface *surf) { return surf ? surf->h : 0; }
int aw_surface_pitch(struct aw_surface *surf) { return surf ? surf->pitch : 0; }
uint32_t *aw_surface_pixels(struct aw_surface *surf) { return surf ? surf->px : NULL; }

void aw_surface_clip(struct aw_surface *surf, int x0, int y0, int x1, int y1)
{
    if (!surf) return;
    surf->clip_on = 1;
    surf->clip_x0 = x0; surf->clip_y0 = y0;
    surf->clip_x1 = x1; surf->clip_y1 = y1;
}

void aw_surface_clip_off(struct aw_surface *surf)
{
    if (!surf) return;
    surf->clip_on = 0;
}

int aw_surface_get_clip(struct aw_surface *surf,
                        int *x0, int *y0, int *x1, int *y1)
{
    if (!surf) return 0;
    if (!surf->clip_on) return 0;
    if (x0) *x0 = surf->clip_x0;
    if (y0) *y0 = surf->clip_y0;
    if (x1) *x1 = surf->clip_x1;
    if (y1) *y1 = surf->clip_y1;
    return 1;
}

void aw_surface_fill(struct aw_surface *surf, int x, int y, int w, int h,
                     uint32_t rgb)
{
    if (!surf)
        return;
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    if (surf->clip_on)
    {
        if (x0 < surf->clip_x0) x0 = surf->clip_x0;
        if (y0 < surf->clip_y0) y0 = surf->clip_y0;
        if (x1 > surf->clip_x1) x1 = surf->clip_x1;
        if (y1 > surf->clip_y1) y1 = surf->clip_y1;
    }
    surf_fill_rect(surf, x0, y0, x1, y1, rgb);
}

/* ------------------------------------------------------------------ */
/* fonts (FreeType2)                                                  */
/* ------------------------------------------------------------------ */

struct aw_font *aw_font_load(const char *path, int size_px)
{
    if (!g_ft_inited)
        return NULL;
    FT_Face face;
    if (FT_New_Face(g_ft_lib, path, 0, &face) != 0)
        return NULL;
    if (FT_Set_Pixel_Sizes(face, 0, size_px) != 0)
    {
        FT_Done_Face(face);
        return NULL;
    }
    struct aw_font *f = calloc(1, sizeof(*f));
    if (!f) { FT_Done_Face(face); return NULL; }
    f->face = face;
    f->size_px = size_px;
    return f;
}

void aw_font_free(struct aw_font *f)
{
    if (!f) return;
    if (f->face) FT_Done_Face(f->face);
    free(f);
}

void *aw_font_handle(struct aw_font *f)
{
    return f ? (void *)f->face : NULL;
}

int aw_font_text_width(struct aw_font *f, const char *utf8)
{
    if (!f || !f->face || !utf8)
        return 0;
    int adv = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p)
    {
        uint32_t cp = 0;
        /* Simple UTF-8 decode */
        uint8_t b = *p;
        if (b < 0x80) { cp = b; p++; }
        else if ((b & 0xE0) == 0xC0) { cp = (b & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((b & 0xF0) == 0xE0) { cp = (b & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
        else if ((b & 0xF8) == 0xF0) { cp = (b & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4; }
        else { p++; continue; }
        FT_UInt gi = FT_Get_Char_Index(f->face, cp);
        if (!gi) continue;
        if (FT_Load_Glyph(f->face, gi, FT_LOAD_NO_BITMAP) != 0) continue;
        adv += (int)((f->face->glyph->advance.x + 32) >> 6);
    }
    return adv;
}

int aw_font_line_height(struct aw_font *f)
{
    if (!f || !f->face || !f->face->size)
        return f ? f->size_px : 16;
    return (int)(f->face->size->metrics.height >> 6);
}

int aw_font_draw_text(struct aw_font *f, struct aw_surface *surf,
                      const char *utf8, int x, int y, uint32_t fg)
{
    if (!f || !f->face || !surf || !utf8)
        return 0;
    int stride = surf->pitch / 4;
    int cx = x;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p)
    {
        uint32_t cp = 0;
        uint8_t b = *p;
        if (b < 0x80) { cp = b; p++; }
        else if ((b & 0xE0) == 0xC0) { cp = (b & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((b & 0xF0) == 0xE0) { cp = (b & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
        else if ((b & 0xF8) == 0xF0) { cp = (b & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4; }
        else { p++; continue; }

        FT_UInt gi = FT_Get_Char_Index(f->face, cp);
        if (!gi) { cx += f->size_px / 2; continue; }
        if (FT_Load_Glyph(f->face, gi, FT_LOAD_COLOR | FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
        { cx += f->size_px / 2; continue; }

        FT_Bitmap *bm = &f->face->glyph->bitmap;
        int gx = f->face->glyph->bitmap_left;
        uint8_t fr = (fg >> 16) & 0xFF, fg_ = (fg >> 8) & 0xFF, fb = fg & 0xFF;

        for (int row = 0; row < bm->rows; row++)
        {
            int py = y + row;
            if (py < 0 || py >= surf->h) continue;
            for (int col = 0; col < bm->width; col++)
            {
                int px = cx + gx + col;
                if (px < 0 || px >= surf->w) continue;
                if (surf->clip_on &&
                    (px < surf->clip_x0 || py < surf->clip_y0 ||
                     px >= surf->clip_x1 || py >= surf->clip_y1))
                    continue;
                uint8_t alpha = bm->buffer[(size_t)row * bm->pitch + (size_t)col];
                if (!alpha) continue;
                uint32_t *dst = &surf->px[(size_t)py * stride + (size_t)px];
                uint32_t cur = *dst;
                uint32_t cr = (cur >> 16) & 0xFF, cg = (cur >> 8) & 0xFF, cb = cur & 0xFF;
                uint32_t nr = (fr * alpha + cr * (255 - alpha)) / 255;
                uint32_t ng = (fg_ * alpha + cg * (255 - alpha)) / 255;
                uint32_t nb = (fb * alpha + cb * (255 - alpha)) / 255;
                *dst = (nr << 16) | (ng << 8) | nb;
            }
        }
        cx += (int)((f->face->glyph->advance.x + 32) >> 6);
    }
    return cx - x;
}

/* ------------------------------------------------------------------ */
/* time                                                               */
/* ------------------------------------------------------------------ */

uint64_t aw_time_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

void aw_msleep(uint64_t ms)
{
    SDL_Delay((uint32_t)ms);
}

/* ------------------------------------------------------------------ */
/* event queue                                                        */
/* ------------------------------------------------------------------ */

#define EVQ_SIZE 64

struct plat_state {
    struct aw_event evq[EVQ_SIZE];
    int head, tail;
    int running;
};

static struct plat_state *g_plat = NULL;

static void evq_push(struct plat_state *ps, struct aw_event ev)
{
    int next = (ps->head + 1) % EVQ_SIZE;
    if (next == ps->tail)
        return;
    ps->evq[ps->head] = ev;
    ps->head = next;
}

int aw_event_poll(struct aw_event *ev)
{
    struct plat_state *ps = g_plat;
    if (!ps || !ev) return -1;
    if (ps->head == ps->tail) return 0;
    *ev = ps->evq[ps->tail];
    ps->tail = (ps->tail + 1) % EVQ_SIZE;
    return 1;
}

int aw_window_dispatch(struct aw_window *win)
{
    struct plat_state *ps = g_plat;
    if (!ps) return -1;
    while (SDL_PollEvent(&g_sdl_ev))
    {
        switch (g_sdl_ev.type)
        {
        case SDL_QUIT:
        {
            struct aw_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = AW_EV_QUIT;
            evq_push(ps, ev);
            ps->running = 0;
            break;
        }
        case SDL_WINDOWEVENT:
            if (g_sdl_ev.window.event == SDL_WINDOWEVENT_RESIZED)
            {
                struct aw_event ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = AW_EV_RESIZE;
                ev.resize.w = g_sdl_ev.window.data1;
                ev.resize.h = g_sdl_ev.window.data2;
                evq_push(ps, ev);
            }
            break;
        case SDL_MOUSEBUTTONDOWN:
        {
            struct aw_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = AW_EV_BUTTON;
            ev.button.x = g_sdl_ev.button.x;
            ev.button.y = g_sdl_ev.button.y;
            ev.button.buttons = (g_sdl_ev.button.button == SDL_BUTTON_LEFT) ? 1 : 0;
            evq_push(ps, ev);
            break;
        }
        case SDL_MOUSEBUTTONUP:
        {
            struct aw_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = AW_EV_BUTTON;
            ev.button.x = g_sdl_ev.button.x;
            ev.button.y = g_sdl_ev.button.y;
            ev.button.buttons = 0;
            evq_push(ps, ev);
            break;
        }
        case SDL_MOUSEWHEEL:
        {
            struct aw_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = AW_EV_SCROLL;
            ev.scroll.dy = g_sdl_ev.wheel.y;
            evq_push(ps, ev);
            break;
        }
        case SDL_KEYDOWN:
        {
            struct aw_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = AW_EV_KEY;
            ev.key.key = g_sdl_ev.key.keysym.sym;
            ev.key.mods = g_sdl_ev.key.keysym.mod;
            evq_push(ps, ev);
            break;
        }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* HTTP (libcurl)                                                     */
/* ------------------------------------------------------------------ */

struct curl_buf {
    char *data;
    size_t len, cap;
};

static size_t curl_write_cb(void *ptr, size_t size, size_t nmemb, void *userp)
{
    struct curl_buf *cb = userp;
    size_t total = size * nmemb;
    if (cb->len + total + 1 > cb->cap)
        return 0;
    memcpy(cb->data + cb->len, ptr, total);
    cb->len += total;
    cb->data[cb->len] = 0;
    return total;
}

int aw_http_get(const char *url, char *out, size_t cap)
{
    if (!url || !out || cap == 0) return -1;
    CURL *curl = curl_easy_init();
    if (!curl) return -1;
    struct curl_buf cb;
    cb.data = out;
    cb.len = 0;
    cb.cap = cap;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &cb);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    {
        char ua[256];
        if (platform_get_user_agent(ua, sizeof(ua)) == 0)
            curl_easy_setopt(curl, CURLOPT_USERAGENT, ua);
        else
            curl_easy_setopt(curl, CURLOPT_USERAGENT, "axbrowser/1.0");
    }
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    CURLcode rc = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */
/* ------------------------------------------------------------------ */

void aw_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fflush(stdout);
}

int platform_linux_init(void)
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0)
        return -1;
    g_plat = calloc(1, sizeof(*g_plat));
    if (!g_plat) { curl_global_cleanup(); return -1; }
    return 0;
}

void platform_linux_cleanup(void)
{
    if (g_plat) free(g_plat);
    g_plat = NULL;
    if (g_ft_inited && g_ft_lib) FT_Done_FreeType(g_ft_lib);
    g_ft_inited = 0;
    curl_global_cleanup();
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
        snprintf(out, cap, "axbrowser/1.0 (Linux)");
    return 0;
}
