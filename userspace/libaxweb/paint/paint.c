/*
 * paint.c — render for libaxweb (axiomeOS backend via platform).
 */

#include "paint/paint.h"

#include "platform/platform.h"

#include <stdlib.h>
#include <string.h>

/* axbrowser colour palette (0x00RRGGBB) */
#define C_PAGE  0x101418u
#define C_STRIP 0x0F1722u
#define C_BAR   0x1E2A3Au
#define C_TAB   0x2B3B55u
#define C_ACC   0x5E81ACu

struct axw_paint *axw_paint_create(struct aw_surface *surf, struct axw_font *font)
{
    struct axw_paint *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->surf = surf;
    p->font = font;
    return p;
}

void axw_paint_destroy(struct axw_paint *paint)
{
    free(paint);
}

void axw_paint_fill(struct axw_paint *paint, int x, int y, int w, int h,
                    uint32_t rgb)
{
    if (!paint || !paint->surf)
        return;
    aw_surface_fill(paint->surf, x, y, w, h, rgb);
}

void axw_paint_text(struct axw_paint *paint, const char *text, int x, int y,
                    uint32_t fg)
{
    if (!paint || !paint->surf || !paint->font || !text)
        return;
    axw_font_draw_text(paint->font, paint->surf, text, x, y, fg);
}

static void paint_box(struct axw_paint *paint, struct axw_box *box, int ox,
                      int oy)
{
    if (!paint || !box)
        return;

    int x = ox + box->x;
    int y = oy + box->y;

    if (box->is_hr) {
        aw_surface_fill(paint->surf, x, y, box->w, box->h, box->color);
    } else if (box->is_button) {
        /* Draw button: filled rect + border + text */
        uint32_t bg = 0x2B3B55u;   /* button background */
        uint32_t bd = 0x5E81ACu;   /* button border */
        aw_surface_fill(paint->surf, x, y, box->w, box->h, bg);
        /* border: top + left */
        aw_surface_fill(paint->surf, x, y, box->w, 2, bd);
        aw_surface_fill(paint->surf, x, y, 2, box->h, bd);
        /* border: bottom + right */
        aw_surface_fill(paint->surf, x, y + box->h - 2, box->w, 2, bd);
        aw_surface_fill(paint->surf, x + box->w - 2, y, 2, box->h, bd);
        /* button text centered */
        if (box->node) {
            char txt[256];
            size_t n = axw_dom_get_text_content(box->node, txt, sizeof(txt));
            if (n > 0 && n < sizeof(txt)) {
                txt[n] = 0;
                int tw = axw_font_text_width(paint->font, txt);
                int th = axw_font_line_height(paint->font);
                int tx = x + (box->w - tw) / 2;
                int ty = y + (box->h - th) / 2;
                axw_font_draw_text(paint->font, paint->surf, txt, tx, ty, 0xD8DEE9u);
            }
        }
    } else if (box->text) {
        uint32_t fg = box->is_link ? 0x88C0D0u : box->color;
        axw_font_draw_text(paint->font, paint->surf, box->text, x, y, fg);
        if (box->is_link) {
            /* underline */
            aw_surface_fill(paint->surf, x, y + axw_font_line_height(paint->font) - 2,
                            box->w, 1, 0x5E81ACu);
        }
    }

    for (struct axw_box *c = box->first_child; c; c = c->next_sibling)
        paint_box(paint, c, ox, oy);
}

void axw_paint_layout(struct axw_paint *paint, struct axw_layout *layout,
                      int ox, int oy)
{
    if (!paint || !layout || !layout->root)
        return;
    for (struct axw_box *c = layout->root->first_child; c; c = c->next_sibling)
        paint_box(paint, c, ox, oy);
}

void axw_paint_box(struct axw_paint *paint, struct axw_box *box, int ox,
                   int oy)
{
    paint_box(paint, box, ox, oy);
}
