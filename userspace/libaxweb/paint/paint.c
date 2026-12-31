/*
 * paint.c — render for libaxweb (axiomeOS backend via platform).
 */

#include "paint/paint.h"

#include "css/css.h"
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

/* Draw a border around a box. */
static void paint_border(struct axw_paint *paint, int x, int y, int w, int h,
                         uint32_t bd)
{
    if (!paint || !paint->surf)
        return;
    aw_surface_fill(paint->surf, x, y, w, 2, bd);       /* top */
    aw_surface_fill(paint->surf, x, y, 2, h, bd);       /* left */
    aw_surface_fill(paint->surf, x, y + h - 2, w, 2, bd); /* bottom */
    aw_surface_fill(paint->surf, x + w - 2, y, 2, h, bd); /* right */
}

static struct axw_font *box_font(struct axw_paint *paint, struct axw_box *box)
{
    if (box && box->font)
        return box->font;
    if (!paint || !paint->font)
        return NULL;
    return axw_font_for(paint->font, box ? box->style.font_size_px : 0,
                        box ? box->style.font_weight_bold : 0);
}

static void paint_box(struct axw_paint *paint, struct axw_box *box, int ox,
                      int oy)
{
    if (!paint || !box)
        return;

    int x = ox + box->x;
    int y = oy + box->y;
    struct axw_font *font = box_font(paint, box);

    if (box->is_hr) {
        aw_surface_fill(paint->surf, x, y, box->w, box->h, box->color);
    } else if (box->is_button || box->is_textarea || box->is_input ||
               box->is_select) {
        /* Form control: filled rect + border + text */
        uint32_t bg = box->style.background_color ? box->style.background_color
                                                   : 0x2B3B55u;
        uint32_t bd = 0x5E81ACu;
        aw_surface_fill(paint->surf, x, y, box->w, box->h, bg);
        if (box->style.border)
            paint_border(paint, x, y, box->w, box->h, bd);

        if (box->node) {
            char txt[256];
            size_t n = axw_dom_get_text_content(box->node, txt, sizeof(txt));
            if (font && n > 0 && n < sizeof(txt)) {
                txt[n] = 0;
                int tw = axw_font_text_width(font, txt);
                int th = axw_font_line_height(font);
                int tx, ty;
                if (box->style.text_align_center) {
                    tx = x + (box->w - tw) / 2;
                } else {
                    tx = x + box->style.padding_px;
                }
                ty = y + (box->h - th) / 2;
                axw_font_draw_text(font, paint->surf, txt, tx, ty, 0xD8DEE9u);
            }
        }
        /* Checkbox/radio indicator */
        const char *type = box->node ? axw_dom_get_attribute(box->node, "type") : NULL;
        if (type && (!strcmp(type, "checkbox") || !strcmp(type, "radio"))) {
            int cs = box->h - 8; /* checkbox size */
            int cx = x + 4;
            int cy = y + (box->h - cs) / 2;
            aw_surface_fill(paint->surf, cx, cy, cs, cs, bd);
            const char *checked = axw_dom_get_attribute(box->node, "checked");
            if (checked && checked[0]) {
                aw_surface_fill(paint->surf, cx + 2, cy + 2, cs - 4, cs - 4, 0xD8DEE9u);
            }
        }
    } else if (box->text) {
        /* Fill background if set */
        if (box->style.background_color != 0) {
            aw_surface_fill(paint->surf, x, y, box->w, box->h,
                            box->style.background_color);
        }
        if (box->style.border)
            paint_border(paint, x, y, box->w, box->h, 0x5E81ACu);

        uint32_t fg = box->is_link ? 0x88C0D0u : box->color;
        int tx = x;
        if (!font)
            return;
        if (box->style.text_align_center && box->w > 0) {
            int tw = axw_font_text_width(font, box->text);
            tx = x + (box->w - tw) / 2;
        } else if (box->style.padding_px > 0) {
            tx = x + box->style.padding_px;
        }
        axw_font_draw_text(font, paint->surf, box->text, tx, y, fg);
        if (box->is_link) {
            aw_surface_fill(paint->surf, tx,
                            y + axw_font_line_height(font) - 2,
                            axw_font_text_width(font, box->text), 1,
                            0x5E81ACu);
        }
    } else if (box->has_bounds) {
        /* Background / border for element boxes without their own text. */
        if (box->style.background_color != 0)
            aw_surface_fill(paint->surf, x, y, box->w, box->h,
                            box->style.background_color);
        if (box->style.border)
            paint_border(paint, x, y, box->w, box->h, 0x5E81ACu);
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
