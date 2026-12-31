/*
 * axbrowser_linux.c — browser and UI layer for libaxweb on Linux (SDL2).
 *
 * Mirrors userspace/axbrowser/axbrowser.c but uses SDL2 keycodes and Linux
 * font paths. Everything else goes through libaxweb's platform abstraction,
 * so the same source works on both axiomeOS and Linux.
 */

#include "libaxweb.h"
#include "platform/platform.h"
#include "js/js_bindings.h"

#include <SDL2/SDL.h>

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define URLN 512
#define TABS 6
#define HIST 8
#define TOP 66 /* tab strip 30 + toolbar 36 */
#define BODY_CAP (512 * 1024)
#define WIN_W 900
#define WIN_H 700

/* axbrowser colour palette (0x00RRGGBB) */
#define C_PAGE  0x101418u
#define C_STRIP 0x0F1722u
#define C_BAR   0x1E2A3Au
#define C_TAB   0x2B3B55u
#define C_ACC   0x5E81ACu
#define C_FG    0xD8DEE9u
#define C_DIM   0x7B869Cu
#define C_LINK  0x88C0D0u

struct tab {
    char url[URLN];
    char title[64];
    char hist[HIST][URLN];
    int nh;
    struct axw_dom_document *dom;
    struct axw_layout *layout;
    int scroll;
    int need_layout;
    uint64_t dom_mutation;
};

static struct tab tabs[TABS];
static int ntabs, cur;
static struct aw_window *win;
static struct axw_font *font;
static struct axw_paint *paint;
static char addr[URLN];
static int typing, fresh, running = 1, dirty = 1, pending = 1;
static uint32_t prev_btn;

/* JS engine. Its doc+layout track the current tab. */
static struct axw_js_engine *g_js;

static int tab_w(void);

/* ------------------------------------------------------------------ */
/* tab lifecycle                                                      */
/* ------------------------------------------------------------------ */

static void sync_js_tab(void)
{
    if (!g_js)
        return;
    struct tab *t = (cur >= 0 && cur < ntabs) ? &tabs[cur] : NULL;
    struct axw_dom_document *next = t ? t->dom : NULL;
    if (g_js->owns_doc && g_js->doc && g_js->doc != next)
        axw_dom_document_free(g_js->doc);
    g_js->owns_doc = 0;
    g_js->doc = next;
    g_js->layout = t ? t->layout : NULL;
    g_js->scroll_y = t ? t->scroll : 0;
    g_js->view_top = TOP;
    g_js->view_left = AXWEB_LAYOUT_PAD_X;
    if (t && t->url[0]) {
        strncpy(g_js->base_url, t->url, sizeof(g_js->base_url) - 1);
        g_js->base_url[sizeof(g_js->base_url) - 1] = 0;
    } else {
        g_js->base_url[0] = 0;
    }
}

static void tab_free(struct tab *t)
{
    if (!t)
        return;
    if (g_js && t->dom)
        axw_js_forget_document(g_js, t->dom);
    if (t->dom)
        ax_html_free(t->dom);
    if (t->layout)
        ax_layout_free(t->layout);
    t->dom = NULL;
    t->layout = NULL;
}

static int tab_load(struct tab *t)
{
    if (t->dom)
        tab_free(t);
    char body[BODY_CAP];
    ax_css_reset_rules();
    if (ax_net_fetch(t->url, body, sizeof(body)) != 0) {
        char page[256];
        snprintf(page, sizeof(page),
                 "<h1>Can't load this page</h1><p>Check the address, then "
                 "press Ctrl+R to retry.</p>");
        t->dom = ax_html_parse(page);
    } else {
        t->dom = ax_html_parse(body);
    }
    if (!t->dom)
        return -1;

    int w = aw_surface_width(aw_window_surface(win));
    int avail_w = w > 0 ? w : 900;
    struct axw_layout *layout = ax_layout_build(t->dom, font, avail_w);
    if (!layout)
        return -1;
    if (t->layout)
        ax_layout_free(t->layout);
    t->layout = layout;
    t->scroll = 0;
    t->need_layout = 0;
    t->dom_mutation = axw_dom_mutation_count();

    sync_js_tab();
    if (g_js) {
        axw_js_execute_scripts(g_js, t->dom);
        axw_js_fire_load_event(g_js);
    }

    return 0;
}

static void navigate(const char *ref, int remember)
{
    struct tab *t = &tabs[cur];
    if (!ref || !ref[0] || ref[0] == '#')
        return;
    char next[URLN];
    strncpy(next, ref, URLN - 1);
    next[URLN - 1] = 0;
    next[strcspn(next, "#")] = 0;
    if (remember && t->url[0]) {
        if (t->nh == HIST) {
            memmove(t->hist[0], t->hist[1], (size_t)(HIST - 1) * URLN);
            t->nh--;
        }
        strcpy(t->hist[t->nh++], t->url);
    }
    strcpy(t->url, next);
    typing = 0;
    pending = 1;
    dirty = 1;
    tab_free(t);
}

static void new_tab(void)
{
    if (ntabs >= TABS)
        return;
    cur = ntabs++;
    memset(&tabs[cur], 0, sizeof(tabs[cur]));
    strcpy(tabs[cur].title, "New tab");
    addr[0] = 0;
    typing = 1;
    fresh = 1;
    dirty = 1;
}

static void close_tab(int i)
{
    tab_free(&tabs[i]);
    memmove(&tabs[i], &tabs[i + 1], (size_t)(ntabs - i - 1) * sizeof(tabs[0]));
    ntabs--;
    if (cur > i || cur >= ntabs)
        cur--;
    if (!ntabs)
        cur = 0;
    typing = 0;
    dirty = 1;
    if (!ntabs)
        running = 0;
    sync_js_tab();
}

static void go_back(void)
{
    struct tab *t = &tabs[cur];
    if (t->nh) {
        char next[URLN];
        strcpy(next, t->hist[--t->nh]);
        navigate(next, 0);
    }
}

static void focus_address(void)
{
    strcpy(addr, tabs[cur].url);
    typing = fresh = dirty = 1;
}

/* ------------------------------------------------------------------ */
/* hit testing                                                        */
/* ------------------------------------------------------------------ */

static const char *box_link_href(struct axw_box *box)
{
    if (!box || !box->node)
        return NULL;
    struct axw_dom_node *n = box->node;
    while (n && n->type != AXW_DOM_DOCUMENT) {
        if (n->type == AXW_DOM_ELEMENT && n->tag_name &&
            !strcmp(n->tag_name, "a"))
            return axw_dom_get_attribute(n, "href");
        n = n->parent;
    }
    return NULL;
}

static void box_at_rec(struct axw_box *box, int x, int y, struct axw_box **best);

static struct axw_box *box_at(struct axw_layout *layout, int x, int y)
{
    if (!layout)
        return NULL;
    struct axw_box *best = NULL;
    for (struct axw_box *b = layout->root->first_child; b; b = b->next_sibling)
        box_at_rec(b, x, y, &best);
    return best;
}

static void box_at_rec(struct axw_box *box, int x, int y, struct axw_box **best)
{
    if (!box)
        return;
    int inside = box->text &&
                 x >= box->x && x < box->x + box->w &&
                 y >= box->y && y < box->y + box->h;
    if (inside)
        *best = box;
    for (struct axw_box *c = box->first_child; c; c = c->next_sibling)
        box_at_rec(c, x, y, best);
}

/* ------------------------------------------------------------------ */
/* input                                                              */
/* ------------------------------------------------------------------ */

static void clamp_scroll(struct tab *t)
{
    if (!t || !t->layout)
        return;
    int view_h = aw_surface_height(aw_window_surface(win)) - TOP;
    if (view_h < 1)
        view_h = 1;
    int max = t->layout->height - view_h;
    if (max < 0)
        max = 0;
    if (t->scroll > max)
        t->scroll = max;
    if (t->scroll < 0)
        t->scroll = 0;
}

static void click(int x, int y)
{
    struct tab *t = &tabs[cur];
    dirty = 1;
    if (y < 30) {
        int tw = tab_w();
        int i = (x - 4) / tw;
        if (i < ntabs) {
            if (x - 4 - i * tw > tw - 26)
                close_tab(i);
            else {
                cur = i;
                typing = 0;
                dirty = 1;
                sync_js_tab();
                if (tabs[cur].url[0] && !tabs[cur].dom)
                    pending = 1;
            }
        } else if (x < ntabs * tw + 36) {
            new_tab();
        }
    } else if (y < TOP) {
        if (x < 40)
            go_back();
        else
            focus_address();
    } else {
        typing = 0;
        int py0 = y - TOP + t->scroll;
        if (t->layout) {
            struct axw_box *hit = box_at(t->layout, x - 24, py0);
            if (hit) {
                const char *href = box_link_href(hit);
                if (href && href[0] && href[0] != '#') {
                    char next[URLN];
                    if (ax_net_join_url(t->url, href, next, sizeof(next)) != 0)
                        return;
                    navigate(next, 1);
                    return;
                }
            }
        }
    }
}

static void key(SDL_Keycode sym, uint16_t mods)
{
    struct tab *t = &tabs[cur];
    dirty = 1;
    int ctrl = (mods & (KMOD_LCTRL | KMOD_RCTRL)) != 0;
    if (ctrl) {
        char k = (char)sym;
        if (k >= 'A' && k <= 'Z') k += 32;
        if (k == 't') new_tab();
        else if (k == 'w') close_tab(cur);
        else if (k == 'l') focus_address();
        else if (k == 'r' && t->url[0]) { pending = 1; tab_free(t); }
    } else if (typing) {
        size_t n = strlen(addr);
        if (sym == SDLK_ESCAPE) typing = 0;
        else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
            if (!addr[0]) return;
            char full[URLN];
            snprintf(full, sizeof(full), "%s%s",
                     strstr(addr, "://") ? "" : "http://", addr);
            navigate(full, 1);
        } else if (sym == SDLK_BACKSPACE) {
            if (n) addr[n - 1] = 0;
            fresh = 0;
        } else if (sym >= SDLK_SPACE && sym <= SDLK_z) {
            if (fresh) n = 0;
            fresh = 0;
            if (n < URLN - 16 && sym < 128) {
                char k = (char)sym;
                if (mods & (KMOD_LSHIFT | KMOD_RSHIFT)) {
                    if (k >= 'a' && k <= 'z') k -= 32;
                    else {
                        static const char shift_map[128] = {
                            [';'] = ':', ['\''] = '"', [','] = '<',
                            ['.'] = '>', ['/'] = '?', ['['] = '{',
                            [']'] = '}', ['\\'] = '|', ['-'] = '_',
                            ['='] = '+', ['0'] = ')', ['9'] = '(',
                            ['8'] = '*', ['7'] = '&', ['6'] = '^',
                            ['5'] = '%', ['4'] = '$', ['3'] = '#',
                            ['2'] = '@', ['1'] = '!', ['`'] = '~',
                        };
                        if (shift_map[(unsigned char)k])
                            k = shift_map[(unsigned char)k];
                    }
                }
                addr[n] = k; addr[n + 1] = 0;
            }
        } else fresh = 0;
    } else if (sym == SDLK_BACKSPACE) {
        go_back();
    } else if (sym == SDLK_UP) {
        t->scroll -= 48;
    } else if (sym == SDLK_DOWN) {
        t->scroll += 48;
    } else if (sym == SDLK_PAGEUP) {
        t->scroll -= (aw_surface_height(aw_window_surface(win)) - TOP - 32);
    } else if (sym == SDLK_PAGEDOWN) {
        t->scroll += (aw_surface_height(aw_window_surface(win)) - TOP - 32);
    } else if (sym == SDLK_HOME) {
        t->scroll = 0;
    } else if (sym == SDLK_END) {
        t->scroll = t->layout ? t->layout->height : 0;
    }
    clamp_scroll(t);
}

/* ------------------------------------------------------------------ */
/* paint                                                              */
/* ------------------------------------------------------------------ */

static int tab_w(void)
{
    int w = aw_surface_width(aw_window_surface(win));
    int tw = (w - 40) / ntabs;
    return tw > 190 ? 190 : tw;
}

static void present(void)
{
    struct aw_surface *surf = aw_window_surface(win);
    struct tab *t = &tabs[cur];
    int w = aw_surface_width(surf);
    int h = aw_surface_height(surf);

    aw_surface_fill(surf, 0, 0, w, h, C_PAGE);

    aw_surface_clip(surf, 0, TOP, w, h);
    if (t->layout)
        axw_paint_layout(paint, t->layout, 24, TOP - t->scroll);
    aw_surface_clip_off(surf);

    if (t->layout && t->layout->height > h - TOP) {
        int ch = h - TOP;
        int th = ch * ch / t->layout->height;
        if (th < 20) th = 20;
        int max = t->layout->height - ch;
        if (max < 0) max = 0;
        aw_surface_fill(surf, w - 6, TOP + (ch - th) * t->scroll / max, 4, th,
                        C_ACC);
    }

    aw_surface_fill(surf, 0, 0, w, 30, C_STRIP);
    int tw = tab_w();
    for (int i = 0; i < ntabs; i++) {
        int x = i * tw + 4;
        aw_surface_fill(surf, x, 4, tw - 3, 26, i == cur ? C_BAR : C_TAB);
        if (i == cur)
            aw_surface_fill(surf, x, 4, tw - 3, 2, C_ACC);
        aw_surface_clip(surf, x + 8, 4, x + tw - 26, 30);
        axw_paint_text(paint, tabs[i].title, x + 8, 7,
                       i == cur ? C_FG : C_DIM);
        aw_surface_clip_off(surf);
        axw_paint_text(paint, "×", x + tw - 20, 7, C_DIM);
    }
    axw_paint_text(paint, "+", ntabs * tw + 14, 7, C_FG);

    aw_surface_fill(surf, 0, 30, w, 36, C_BAR);
    axw_paint_text(paint, "‹", 17, 38, tabs[cur].nh ? C_FG : C_DIM);
    int awidth = w - 52;
    aw_surface_fill(surf, 44, 35, awidth, 26, typing ? C_ACC : C_TAB);
    aw_surface_fill(surf, 45, 36, awidth - 2, 24, C_STRIP);
    const char *s = typing ? addr : t->url;
    int off = typing ? axw_font_text_width(font, s) - (awidth - 24) : 0;
    if (off < 0) off = 0;
    aw_surface_clip(surf, 52, 37, 44 + awidth - 6, 63);
    axw_paint_text(paint, s, 52 - off, 39, C_FG);
    aw_surface_clip_off(surf);
    if (typing) {
        int tw2 = axw_font_text_width(font, s);
        aw_surface_fill(surf, 53 - off + tw2, 40, 2, 16, C_LINK);
    }
    if (pending)
        aw_surface_fill(surf, 0, TOP - 2, w / 2, 2, C_LINK);

    aw_window_present(win);
}

/* ------------------------------------------------------------------ */
/* event handling                                                     */
/* ------------------------------------------------------------------ */

static void handle_event(const struct aw_event *ev)
{
    switch (ev->type) {
    case AW_EV_QUIT:
        running = 0;
        break;
    case AW_EV_RESIZE: {
        aw_window_resize(win, ev->resize.w, ev->resize.h);
        for (int i = 0; i < ntabs; i++)
            tabs[i].need_layout = 1;
        dirty = 1;
        break;
    }
    case AW_EV_BUTTON:
        if ((ev->button.buttons & 1) && !(prev_btn & 1)) {
            click(ev->button.x, ev->button.y);
            if (g_js && tabs[cur].dom && ev->button.y >= TOP) {
                g_js->scroll_y = tabs[cur].scroll;
                axw_js_dispatch_click(g_js, ev->button.x, ev->button.y);
            }
        }
        prev_btn = ev->button.buttons;
        break;
    case AW_EV_SCROLL:
        tabs[cur].scroll -= 48 * ev->scroll.dy;
        clamp_scroll(&tabs[cur]);
        dirty = 1;
        break;
    case AW_EV_KEY:
        key((SDL_Keycode)ev->key.key, (uint16_t)ev->key.mods);
        break;
    case AW_EV_NONE:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* fonts                                                              */
/* ------------------------------------------------------------------ */

static int load_fonts(void)
{
    font = axw_font_create();
    if (!font)
        return 0;
    /* Linux font paths — try common locations */
    static const char *regular[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    static const char *bold[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    };
    int any = 0;
    for (size_t i = 0; i < sizeof(regular) / sizeof(regular[0]); i++) {
        if (axw_font_add(font, regular[i], 16) == 0) {
            printf("axbrowser: loaded font %s (16px)\n", regular[i]);
            any = 1;
            break;
        }
    }
    for (size_t i = 0; i < sizeof(bold) / sizeof(bold[0]); i++)
        axw_font_add_bold(font, bold[i], 16);
    if (!any)
        printf("axbrowser: no fonts loaded\n");
    paint = axw_paint_create(aw_window_surface(win), font);
    return any;
}

static void unload_fonts(void)
{
    if (paint)
        axw_paint_destroy(paint);
    if (font)
        axw_font_destroy(font);
    paint = NULL;
    font = NULL;
}

/* ------------------------------------------------------------------ */
/* main                                                               */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    if (platform_linux_init() != 0) {
        printf("axbrowser: failed to init platform\n");
        return 1;
    }

    win = aw_window_create("AxBrowser", WIN_W, WIN_H);
    if (!win) {
        printf("axbrowser: no window\n");
        platform_linux_cleanup();
        return 1;
    }
    if (!load_fonts()) {
        if (font) { axw_font_destroy(font); font = NULL; }
        if (paint) { axw_paint_destroy(paint); paint = NULL; }
        aw_window_destroy(win);
        platform_linux_cleanup();
        return 1;
    }

    g_js = axw_js_engine_create(win, NULL);
    if (!g_js) {
        if (font) { axw_font_destroy(font); font = NULL; }
        if (paint) { axw_paint_destroy(paint); paint = NULL; }
        aw_window_destroy(win);
        platform_linux_cleanup();
        return 1;
    }

    new_tab();
    const char *start = argc > 1 ? argv[1] : "http://example.com";
    navigate(start, 0);

    while (running) {
        axw_js_pump_events(g_js);
        struct aw_event ev;
        while (running && aw_event_poll(&ev) == 1)
            handle_event(&ev);
        if (!running)
            break;
        if (pending && tabs[cur].url[0]) {
            struct tab *t = &tabs[cur];
            tab_load(t);
            pending = 0;
            dirty = 1;
        } else if (pending) {
            pending = 0;
        }
        {
            struct tab *t = &tabs[cur];
            if (t->dom) {
                uint64_t mc = axw_dom_mutation_count();
                if (t->need_layout || t->dom_mutation != mc) {
                    int w = aw_surface_width(aw_window_surface(win));
                    int avail_w = w > 0 ? w : 900;
                    struct axw_layout *layout = ax_layout_build(t->dom, font, avail_w);
                    if (layout) {
                        if (t->layout)
                            ax_layout_free(t->layout);
                        t->layout = layout;
                        t->need_layout = 0;
                        clamp_scroll(t);
                        if (g_js) {
                            g_js->layout = layout;
                            g_js->scroll_y = t->scroll;
                        }
                        dirty = 1;
                    }
                    t->dom_mutation = mc;
                }
            }
        }
        if (g_js && tabs[cur].dom)
            g_js->scroll_y = tabs[cur].scroll;
        if (dirty) {
            present();
            dirty = 0;
        }
        aw_window_dispatch(win);
        aw_window_wait(win, 5);
    }

    axw_js_engine_destroy(g_js);
    g_js = NULL;
    for (int i = 0; i < ntabs; i++)
        tab_free(&tabs[i]);
    unload_fonts();
    aw_window_destroy(win);
    platform_linux_cleanup();
    return 0;
}
