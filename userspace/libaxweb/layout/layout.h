#ifndef AXWEB_LAYOUT_H
#define AXWEB_LAYOUT_H

#include "dom/dom.h"
#include "text/text.h"
#include "css/css.h"

#include <stdint.h>

/* padding inside the content area */
#define AXWEB_LAYOUT_PAD_X 24

/*
 * layout.h — geometry of elements for libaxweb.
 *
 * Walks the DOM tree, applies CSS styles, and produces a tree of positioned
 * boxes (x, y, w, h) with inline text wrapped into lines. Paint then walks
 * this box tree to render.
 */

struct axw_box {
    int x, y;           /* position within the layout's content area */
    int w, h;           /* size */
    struct axw_dom_node *node;       /* owning DOM node */
    struct axw_style style;          /* computed style (owned copy) */
    char *text;           /* laid-out line of text (leaf inline boxes) */
    uint32_t color;       /* resolved text colour */
    int is_link;          /* underline under this box */
    int is_block;         /* block-level box */
    int is_hr;            /* horizontal rule */
    int is_button;        /* button element box */
    int is_textarea;      /* textarea element box */
    int is_input;         /* input element box */
    int is_select;        /* select element box */
    int has_bounds;       /* 1 once x/y/w/h were computed */
    struct axw_font *font; /* font resolved for this box's style */
    struct axw_box *parent;
    struct axw_box *first_child;
    struct axw_box *next_sibling;
};

struct axw_layout {
    struct axw_box *root;   /* synthetic root box */
    int width;              /* available content width */
    int height;             /* total content height */
};

/* Lay out `doc` (a DOM document) within `width` pixels. Returns NULL on
   failure. */
struct axw_layout *ax_layout_build(struct axw_dom_document *doc,
                                   struct axw_font *font,
                                   int width);

/* Free a layout and all its boxes. */
void ax_layout_free(struct axw_layout *layout);

#endif /* AXWEB_LAYOUT_H */
