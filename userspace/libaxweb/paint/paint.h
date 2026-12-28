#ifndef AXWEB_PAINT_H
#define AXWEB_PAINT_H

#include "layout/layout.h"
#include "platform/platform.h"
#include "text/text.h"

#include <stdint.h>

/*
 * paint.h — render for libaxweb.
 *
 * Walks a layout's box tree and draws it onto a surface using the platform's
 * 2D primitives and font API.
 */

struct axw_paint {
    struct aw_surface *surf;
    struct axw_font *font;
};

struct axw_paint *axw_paint_create(struct aw_surface *surf, struct axw_font *font);
void axw_paint_destroy(struct axw_paint *paint);

/* Paint the whole layout at (ox, oy) offset. */
void axw_paint_layout(struct axw_paint *paint, struct axw_layout *layout,
                      int ox, int oy);

/* Paint a single box (and its children). */
void axw_paint_box(struct axw_paint *paint, struct axw_box *box, int ox, int oy);

/* Fill helpers exposed so the browser UI can paint chrome (tabs, toolbar). */
void axw_paint_fill(struct axw_paint *paint, int x, int y, int w, int h,
                    uint32_t rgb);
void axw_paint_text(struct axw_paint *paint, const char *text, int x, int y,
                    uint32_t fg);

#endif /* AXWEB_PAINT_H */
