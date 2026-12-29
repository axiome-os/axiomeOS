#ifndef AXWEB_CSS_H
#define AXWEB_CSS_H

#include "dom/dom.h"

#include <stdint.h>

/*
 * css.h — styles for libaxweb.
 *
 * A minimal, tag-based stylesheet. Each element is assigned a style based on
 * its tag name. This is the boundary where a real CSS parser could be hooked
 * in later without touching layout or paint.
 */

struct axw_style {
    uint32_t color;        /* text colour */
    uint32_t link_color;   /* colour for <a> */
    int font_size_px;      /* font size in pixels (0 = inherit body size) */
    int font_weight_bold;
    int block;             /* 1 = block-level (starts on new line) */
    int heading_level;     /* 1-4 for <h1>..<h4>, 0 otherwise */
    int top_margin_px;
    int bottom_margin_px;
};

/* Return the style to apply to `node` (tag-based). Never returns NULL. */
const struct axw_style *ax_css_style_for(struct axw_dom_node *node);

/* Default body style (used as the base for inheritance). */
extern const struct axw_style ax_css_body_style;

#endif /* AXWEB_CSS_H */
