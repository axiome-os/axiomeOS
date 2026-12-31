/* axmui.h — axiomeOS native HTML+CSS UI toolkit.
 *
 * A beautiful, declarative, native UI library (no WebKit, no browser engine).
 * HTML describes structure, CSS describes appearance, C describes behaviour —
 * same mental model as the web, but every pixel is rasterized natively into
 * the window SHM framebuffer via axgui primitives and presented through the
 * guixd compositor (axclient/window SHM + pipe).
 *
 * API is Cocoa/GTK-like (views, windows, app) with an imperative C flavour:
 *   axmui_app_t *app = axmui_app_create();
 *   axmui_window_t *win = axmui_window_create(app,"Title",620,420);
 *   axmui_view_t *root = axmui_window_root(win);
 *   // declarative (HTML+CSS):
 *   axmui_window_set_html(win, "<div class='card'><h1>Hi</h1></div>",
 *                              ".card{ background:#1e2a3a; border-radius:12px; padding:16px; }");
 *   // or imperative:
 *   axmui_view_t *btn = axmui_button_create("OK");
 *   axmui_view_on_click(btn, on_ok, NULL);
 *   axmui_view_append(root, btn);
 *   axmui_app_run(app);
 *
 * Declarations only: the implementation lives in axmui.c and is built
 * into the axmui.sl shared module, which every USER_PROG links.
 *
 * Rendering model: pure software raster on the SHM dumb buffer
 * (0x00RRGGBB). Rounded rectangles, borders, text and backgrounds are drawn
 * natively — there is no embedded HTML engine.
 *
 * CSS subset implemented:
 *   selectors: tag, *, .class, #id, compounds (tag#id.a.b), descendant "A B",
 *              child "A > B", comma groups,
 *              pseudo :hover :active :focus :checked :disabled
 *   cascade:   inline style > your sheet > built-in sheet; inside a sheet by
 *              specificity, then source order. color, font-size, font-weight,
 *              text-align and visibility inherit.
 *   properties: display(block/flex/none), flex-direction, justify-content,
 *               align-items, flex/flex-grow, gap, width/height (px/%/auto),
 *               min-/max-width/height, margin, padding (1-4 values; margin
 *               auto centres), background/background-color, color, border,
 *               border-width, border-color, border-radius, font-size,
 *               font-weight, text-align, opacity, visibility
 *   colors: #RGB #RRGGBB rgb() rgba() (alpha 0 = transparent), common names
 *   units: px, %, auto
 *
 * HTML: nested elements, attributes, comments, <!DOCTYPE>, <style>, <br>,
 *       <hr>, entities. Text wraps to the width of its box. There is no
 *       inline flow: text and child elements stack as separate blocks.
 *
 * Layout: border-box; block flow + flexbox (row/column). Integer maths only.
 *         No scrolling: content past the window edge is clipped.
 */

#ifndef AXMUI_H
#define AXMUI_H

#include "../axgui.h"
#include "../libaxw/axw-client.h"
#include "stdlib.h"
#include "string.h"
#include "stdio.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Limits                                                             */
#define AXMUI_MAX_NODES      192
#define AXMUI_MAX_RULES      96
#define AXMUI_MAX_DECLS      16
#define AXMUI_MAX_CHILDREN   32   /* unused: kept for source compatibility */
#define AXMUI_TEXT_CAP       256
#define AXMUI_CLASS_CAP      96
#define AXMUI_ID_CAP         32
#define AXMUI_STYLE_CAP      256
#define AXMUI_TAG_CAP        16

/* ------------------------------------------------------------------ */
/*  Forward types                                                      */
struct axmui_node;
struct axmui_window;
struct axmui_app;
typedef struct axmui_node axmui_view_t;
typedef struct axmui_window axmui_window_t;
typedef struct axmui_app axmui_app_t;

typedef void (*axmui_callback_t)(axmui_view_t *sender, void *userdata);
typedef void (*axmui_key_callback_t)(axmui_view_t *sender, uint32_t keycode, void *userdata);
typedef void (*axmui_draw_fn_t)(struct axgui_fb *fb, axmui_view_t *view, void *ud);
typedef void (*axmui_timer_fn_t)(void *userdata);
typedef int  (*axmui_close_fn_t)(axmui_window_t *win, void *userdata);

#define AXMUI_MAX_WINDOWS 8
#define AXMUI_MAX_TIMERS  32
#define AXMUI_CLIPBOARD_CAP 240

/* ------------------------------------------------------------------ */
/*  Style                                                              */
enum {
    AXMUI_DISPLAY_BLOCK = 0,
    AXMUI_DISPLAY_FLEX  = 1,
    AXMUI_DISPLAY_NONE  = 2,
};
enum {
    AXMUI_FLEX_ROW = 0,
    AXMUI_FLEX_COL = 1,
};
enum {
    AXMUI_JUSTIFY_START = 0,
    AXMUI_JUSTIFY_CENTER= 1,
    AXMUI_JUSTIFY_END   = 2,
    AXMUI_JUSTIFY_BETWEEN=3,
    AXMUI_JUSTIFY_AROUND =4,
};
enum {
    AXMUI_ALIGN_STRETCH=0,
    AXMUI_ALIGN_START=1,
    AXMUI_ALIGN_CENTER=2,
    AXMUI_ALIGN_END=3,
};
enum {
    AXMUI_TEXT_LEFT=0,
    AXMUI_TEXT_CENTER=1,
    AXMUI_TEXT_RIGHT=2,
};

struct axmui_style {
    int display;
    int flex_dir;
    int justify;
    int align;
    int flex_grow;          /* 0..100, 0 = not flex, >0 weighted */
    int gap;                /* px */

    int width; int width_pct; int width_auto;
    int height; int height_pct; int height_auto;
    int min_w; int max_w;
    int margin[4];  /* top,right,bottom,left */
    int padding[4];
    int border_w;
    uint32_t border_color;
    int radius;
    uint32_t bg;    /* 0x00RRGGBB ; 0xFFFFFFFF = transparent flag */
    uint32_t fg;
    int font_size;  /* px */
    int font_bold;
    int text_align;
    int opacity;    /* 0..100 */
    int visible;    /* 1 visible 0 invisible */
    int min_h; int max_h;   /* -1 = unset */
    int margin_auto_x;      /* centre horizontally */
    int position_abs;       /* position:absolute/fixed */
    int left, top;
    int z_index;
};

/* ------------------------------------------------------------------ */
/*  DOM node                                                           */
struct axmui_node {
    char tag[AXMUI_TAG_CAP];
    char id[AXMUI_ID_CAP];
    char klass[AXMUI_CLASS_CAP];
    char text[AXMUI_TEXT_CAP];          /* element text or text-node content */
    char placeholder[64];
    char value[AXMUI_TEXT_CAP];
    int is_text;
    int input_secure;                   /* 1 for password */
    int cursor;                         /* byte index into value (inputs) */
    int is_checkbox;                    /* input type=checkbox */
    int checked;
    int disabled;

    struct axmui_node *parent;
    struct axmui_node *first_child;
    struct axmui_node *last_child;
    struct axmui_node *next_sibling;
    struct axmui_node *prev_sibling;

    struct axmui_style style;           /* computed */
    char inline_style[AXMUI_STYLE_CAP]; /* raw style="..." */

    /* layout */
    int x, y, w, h;                     /* content box pos/size relative to parent content */
    int abs_x, abs_y;
    int margin[4];
    int padding[4];

    /* state for pseudo */
    int hovered;
    int active;
    int focused;
    int pseudo_hover;
    int pseudo_active;
    int pseudo_focus;

    /* events */
    axmui_callback_t on_click;
    void *on_click_data;
    axmui_callback_t on_input;
    void *on_input_data;
    axmui_callback_t on_change;
    void *on_change_data;

    /* custom draw */
    axmui_draw_fn_t custom_draw;
    void *custom_data;

    struct axmui_window *owner;
    int scroll_x;                       /* horizontal scroll of an input */
};

/* ------------------------------------------------------------------ */
/*  CSS sheet                                                          */
struct axmui_decl {
    char prop[32];
    char val[64];
};
struct axmui_rule {
    char selector[96];
    struct axmui_decl decls[AXMUI_MAX_DECLS];
    int ndecls;
    int pseudo; /* bitmask of pseudo classes used by the selector */
    int weight; /* cascade order: origin, then specificity */
};
struct axmui_sheet {
    struct axmui_rule rules[AXMUI_MAX_RULES];
    int nrules;
};

/* ------------------------------------------------------------------ */
/*  Window / App                                                        */
struct axmui_window {
    struct axmui_app *app;
    struct axw_display *disp;
    struct axw_compositor *comp;
    struct axw_shm *shm;
    struct axw_surface *surf;
    struct axw_buffer *buf;
    long shmid;
    uint8_t *buf_map;
    uint32_t surf_id;
    axmui_view_t *root;
    struct axmui_sheet sheet;
    axmui_view_t *focused;  /* input */
    axmui_view_t *hovered;
    axmui_view_t *active;
    int needs_layout;
    int needs_render;
    int closed; /* compositor asked us to exit (AXW_SURFACE_CLOSE) */
    int want_fullscreen; /* request fullscreen at attach / on change */
    char title[48];
    /* Close request callback: return 0 to keep the window open (e.g. show
       a "save changes?" prompt), non-zero to allow the close. */
    axmui_close_fn_t on_close;
    void *on_close_data;
    /* Vertical scroll offset in content pixels. */
    int scroll_y;
    int content_height;
    /* Mirror of the server-owned clipboard for this window. */
    char clipboard[AXMUI_CLIPBOARD_CAP];
    /* pool: simple bump allocator for nodes (no per-node malloc churn) */
    struct axmui_node pool[AXMUI_MAX_NODES];
    int pool_used;
    /* raw storage for window */
    struct axgui_fb fb;
    /* last committed frame + private paint buffer, for damage diffing
       (lazy, w*h*4 each) */
    uint32_t *shadow;
    uint32_t *render_buf;
    /* Pending incremental repaint rect (window-local). paint_clip=0
       means the next paint must cover the whole window; when set, only
       this rect is repainted and published. Events that change one
       widget accumulate their rects here so a hover or keystroke costs
       that widget, not a full-window repaint. */
    int paint_clip;
    int clip_x, clip_y, clip_w, clip_h;
    /* window-level key handler for keys not consumed by the focused view;
       receives the keycode so apps can act on specific keys (Esc) only */
    axmui_key_callback_t on_key;
    void *on_key_data;

    int req_w, req_h;          /* size passed to axmui_window_create */
    int ua_nrules;             /* built-in rules at the front of sheet */
    axmui_view_t *free_nodes;  /* destroyed nodes, ready for reuse */
    unsigned generation;       /* bumped when set_html replaces the tree */
    uint32_t layout_sig;       /* detects geometry changes between paints */
    int kbd_focus;             /* focus moved by keyboard: show the ring */
    uint32_t prev_btn;         /* previous mouse button mask for edge detection */
};

struct axmui_timer {
    int used;
    int id;
    uint64_t due_us;
    uint64_t interval_us;
    int repeat;
    axmui_timer_fn_t cb;
    void *userdata;
};

struct axmui_app {
    axmui_window_t *win;
    axmui_window_t *windows[AXMUI_MAX_WINDOWS];
    int nwindows;
    int running;
    struct axmui_timer timers[AXMUI_MAX_TIMERS];
    int next_timer_id;
};

/* ================================================================== */
/*  API (public)                                                       */
/* ================================================================== */
axmui_view_t *axmui_view_create(axmui_window_t *win, const char *tag, const char *klass);
axmui_view_t *axmui_label_create(axmui_window_t *win, const char *text);
axmui_view_t *axmui_button_create(axmui_window_t *win, const char *title);
axmui_view_t *axmui_input_create(axmui_window_t *win, const char *placeholder, int secure);
axmui_view_t *axmui_container_create(axmui_window_t *win, const char *klass);
void axmui_view_append(axmui_view_t *parent, axmui_view_t *child);
void axmui_view_remove(axmui_view_t *parent, axmui_view_t *child);
axmui_view_t *axmui_view_find(axmui_view_t *root, const char *id);
void axmui_view_set_text(axmui_view_t *v, const char *text);
void axmui_view_set_attr(axmui_view_t *v, const char *name, const char *value);
void axmui_view_set_style(axmui_view_t *v, const char *prop, const char *value);
void axmui_view_set_class(axmui_view_t *v, const char *cls);
void axmui_view_set_id(axmui_view_t *v, const char *id);
void axmui_view_on_click(axmui_view_t *v, axmui_callback_t cb, void *ud);
void axmui_view_on_input(axmui_view_t *v, axmui_callback_t cb, void *ud);
void axmui_view_on_change(axmui_view_t *v, axmui_callback_t cb, void *ud); /* Enter in input, checkbox toggle */
void axmui_view_destroy(axmui_view_t *v);   /* remove subtree and recycle its nodes */
void axmui_view_set_checked(axmui_view_t *v, int checked);
int  axmui_view_is_checked(axmui_view_t *v);
void axmui_view_set_disabled(axmui_view_t *v, int disabled);
void axmui_view_focus(axmui_view_t *v);
void axmui_view_set_draw(axmui_view_t *v, axmui_draw_fn_t fn, void *ud);
const char *axmui_view_get_value(axmui_view_t *v);
const char *axmui_view_get_text(axmui_view_t *v);
axmui_window_t *axmui_window_create(axmui_app_t *app, const char *title, int w, int h);
void axmui_window_set_html(axmui_window_t *win, const char *html, const char *css);
axmui_view_t *axmui_window_root(axmui_window_t *win);
void axmui_window_set_fullscreen(axmui_window_t *win, int on);
void axmui_window_on_key(axmui_window_t *win, axmui_key_callback_t cb, void *ud);
void axmui_window_on_close(axmui_window_t *win, axmui_close_fn_t cb, void *ud);
void axmui_window_paint(axmui_window_t *win);

/* Scrolling: content taller than the window scrolls with wheel/clipboard
   APIs.  scroll_y is clamped to [0, content_height - viewport]. */
void axmui_window_scroll(axmui_window_t *win, int dy);
void axmui_window_set_scroll(axmui_window_t *win, int y);
int  axmui_window_get_scroll(axmui_window_t *win);
int  axmui_window_content_height(axmui_window_t *win);

/* Popup overlay: a positioned child subtree rendered above the window
   content.  Returned view can be destroyed with axmui_popup_close(). */
axmui_view_t *axmui_popup_create(axmui_window_t *win, const char *html,
                                 const char *css, int x, int y, int w, int h);
void axmui_popup_close(axmui_view_t *popup);

/* Timers fire from the app event loop; repeat=0 is one-shot.  Returns a
   timer id for axmui_timer_cancel(), or -1 on failure. */
int  axmui_timer_create(axmui_window_t *win, unsigned interval_ms, int repeat,
                        axmui_timer_fn_t cb, void *userdata);
void axmui_timer_cancel(axmui_window_t *win, int id);

/* Server-owned cross-process clipboard. */
void axmui_window_set_clipboard(axmui_window_t *win, const char *text);
const char *axmui_window_get_clipboard(axmui_window_t *win);

/* Resize the window buffer (also called on AXW_SURFACE_CONFIGURE). */
int axmui_window_resize(axmui_window_t *win, int w, int h);

axmui_window_t *axmui_app_window(axmui_app_t *app, int index);
int axmui_app_window_count(axmui_app_t *app);
int axmui_window_attach_axw(axmui_window_t *win,
                             struct axw_display *disp,
                             struct axw_compositor *comp,
                             struct axw_shm *shm,
                             int w, int h);
void axmui_window_render(axmui_window_t *win);
/* Request a full repaint. The setters above do this themselves; call it after
   writing node fields directly or when custom-draw data changes. */
void axmui_window_invalidate(axmui_window_t *win);
void axmui_app_quit(axmui_app_t *a);
axmui_app_t *axmui_app_create(void);
void axmui_app_destroy(axmui_app_t *a);
int axmui_app_run(axmui_app_t *app, int argc, char **argv, const char *prog);
#endif /* AXMUI_H */
