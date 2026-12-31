/*
 * layout.c — geometry of elements for libaxweb.
 */

#include "layout/layout.h"

#include "css/css.h"
#include "dom/dom.h"

#include <stdlib.h>
#include <string.h>

struct layout_ctx {
    struct axw_layout *layout;
    struct axw_font *font;
    int width;            /* usable content width */
    int pen_x, pen_y;     /* current position */
    int line_h;           /* height of the line currently being built */
    int pending_break;    /* flush the current line before next inline */
    struct axw_box *line_first;   /* first box on the current line */
    struct axw_box *line_last;    /* last box on the current line */
};

/* ------------------------------------------------------------------ */
/* box helpers                                                        */
/* ------------------------------------------------------------------ */

static struct axw_box *box_create(struct axw_dom_node *node,
                                  const struct axw_style *style)
{
    struct axw_box *b = calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    b->node = node;
    if (style)
        b->style = *style;
    else
        b->style = ax_css_body_style;
    b->color = b->style.color;
    b->is_link = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
                 !strcmp(node->tag_name, "a");
    b->is_block = b->style.block;
    b->is_hr = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
               !strcmp(node->tag_name, "hr");
    b->is_button = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
                   !strcmp(node->tag_name, "button");
    b->is_textarea = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
                     !strcmp(node->tag_name, "textarea");
    b->is_input = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
                  !strcmp(node->tag_name, "input");
    b->is_select = node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
                   !strcmp(node->tag_name, "select");
    return b;
}

static void box_append(struct axw_box *parent, struct axw_box *child)
{
    if (!parent || !child)
        return;
    child->parent = parent;
    if (!parent->first_child) {
        parent->first_child = child;
    } else {
        struct axw_box *c = parent->first_child;
        while (c->next_sibling)
            c = c->next_sibling;
        c->next_sibling = child;
    }
}

/* Grow `box` and its ancestor chain to include the given rect. */
static void box_expand(struct axw_box *box, int x, int y, int w, int h)
{
    if (!box || w <= 0 || h <= 0)
        return;
    while (box) {
        if (!box->has_bounds) {
            box->x = x;
            box->y = y;
            box->w = w;
            box->h = h;
            box->has_bounds = 1;
        } else {
            int x0 = box->x < x ? box->x : x;
            int y0 = box->y < y ? box->y : y;
            int x1 = box->x + box->w > x + w ? box->x + box->w : x + w;
            int y1 = box->y + box->h > y + h ? box->y + box->h : y + h;
            box->x = x0;
            box->y = y0;
            box->w = x1 - x0;
            box->h = y1 - y0;
        }
        box = box->parent;
    }
}

static void box_set_text(struct axw_box *b, const char *text)
{
    if (!b || !text)
        return;
    size_t len = strlen(text);
    b->text = malloc(len + 1);
    if (b->text)
        memcpy(b->text, text, len + 1);
}

static void box_measure(struct axw_box *b, struct axw_font *base_font)
{
    if (!b || !base_font)
        return;
    struct axw_font *f = axw_font_for(base_font, b->style.font_size_px,
                                      b->style.font_weight_bold);
    if (!f)
        f = base_font;
    b->font = f;
    if (b->text)
        b->w = axw_font_text_width(f, b->text);
    if (b->w <= 0)
        b->w = 0;
    b->h = axw_font_line_height(f);
    if (b->is_hr) {
        b->h = 1;
    }
}

/* ------------------------------------------------------------------ */
/* line flushing                                                      */
/* ------------------------------------------------------------------ */

/* Commit the line currently being built: give every box on it its final y
   (and height), advance the pen, and clear the line buffer. */
static void flush_line(struct layout_ctx *ctx)
{
    if (!ctx->line_first)
        return;
    int line_y = ctx->pen_y;
    int line_h = ctx->line_h;
    for (struct axw_box *b = ctx->line_first; b; b = b->next_sibling) {
        b->x = b->x; /* already set */
        b->y = line_y;
        b->h = line_h;
        b->has_bounds = 1;
        if (b->text && b->parent)
            box_expand(b->parent, b->x, line_y, b->w, line_h);
    }
    ctx->pen_y += line_h + 4; /* inter-line gap */
    ctx->line_h = 0;

    /* Append flushed text boxes to layout root so they can be painted.
       Text boxes are linked via next_sibling in the line buffer but are
       not attached to any parent box, so they must be grafted onto the
       layout root for paint_box to find them. */
    if (ctx->layout->root->first_child) {
        struct axw_box *last = ctx->layout->root->first_child;
        while (last->next_sibling)
            last = last->next_sibling;
        last->next_sibling = ctx->line_first;
    } else {
        ctx->layout->root->first_child = ctx->line_first;
    }

    ctx->line_first = NULL;
    ctx->line_last = NULL;
    ctx->pen_x = 0;
    ctx->pending_break = 0;
}

/* Add an inline box to the current line, wrapping if needed. */
static void add_inline(struct layout_ctx *ctx, struct axw_box *b)
{
    if (!b)
        return;
    box_measure(b, ctx->font);
    int space = ctx->pen_x > 0 ? 8 : 0; /* inter-word gap */
    int need = ctx->pen_x + space + b->w;

    if (ctx->pen_x > 0 && need > ctx->width) {
        /* wrap to next line */
        flush_line(ctx);
        ctx->pen_x = 0;
        need = b->w;
        space = 0;
    }

    b->x = ctx->pen_x + space;
    b->y = ctx->pen_y; /* provisional; fixed by flush_line */
    if (b->h > ctx->line_h)
        ctx->line_h = b->h;

    /* link into line buffer */
    if (!ctx->line_first)
        ctx->line_first = b;
    if (ctx->line_last)
        ctx->line_last->next_sibling = b;
    ctx->line_last = b;
    b->next_sibling = NULL;

    ctx->pen_x = b->x + b->w;
}

/* Start a new block line: flush pending line and reset pen x. */
static void block_break(struct layout_ctx *ctx, int gap)
{
    flush_line(ctx);
    ctx->pen_y += gap;
    ctx->pen_x = 0;
}

/* ------------------------------------------------------------------ */
/* recursive layout                                                   */
/* ------------------------------------------------------------------ */

static void layout_node(struct layout_ctx *ctx, struct axw_dom_node *node,
                        struct axw_box *parent_box,
                        const struct axw_style *parent_style)
{
    if (!node)
        return;

    struct axw_style computed;
    const struct axw_style *style;
    if (node->type == AXW_DOM_TEXT) {
        /* Text inherits its enclosing element's computed style. */
        style = parent_style ? parent_style : &ax_css_body_style;
    } else if (node->type == AXW_DOM_ELEMENT) {
        ax_css_compute_style(node, parent_style, &computed);
        style = &computed;
        /* display: none -> not rendered at all */
        if (style->display == AXW_DISPLAY_NONE)
            return;
    } else {
        return;
    }

    if (node->type == AXW_DOM_TEXT) {
        if (!node->text)
            return;
        /* split text into words and lay out inline */
        const char *s = node->text;
        while (*s) {
            while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
                s++;
            if (!*s)
                break;
            const char *word_start = s;
            while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '\r')
                s++;
            size_t wlen = (size_t)(s - word_start);
            char *word = malloc(wlen + 1);
            if (!word)
                break;
            memcpy(word, word_start, wlen);
            word[wlen] = 0;
            struct axw_box *wb = box_create(node, style);
            if (wb) {
                box_set_text(wb, word);
                wb->color = style->color;
                wb->is_link = node->parent && node->parent->type == AXW_DOM_ELEMENT &&
                              node->parent->tag_name &&
                              !strcmp(node->parent->tag_name, "a");
                wb->parent = parent_box;
                add_inline(ctx, wb);
            }
            free(word);
        }
        return;
    }

    /* element */
    struct axw_box *ebox = box_create(node, style);
    if (!ebox)
        return;
    int s_top = style->top_margin_px;
    int s_bottom = style->bottom_margin_px;
    uint32_t s_color = style->color;
    if (parent_box)
        box_append(parent_box, ebox);
    else
        box_append(ctx->layout->root, ebox);

    if (!strcmp(node->tag_name, "br")) {
        block_break(ctx, 0);
        return;
    }
    if (!strcmp(node->tag_name, "hr")) {
        flush_line(ctx);
        ebox->x = 0;
        ebox->y = ctx->pen_y;
        ebox->w = ctx->width;
        ebox->h = 1;
        ebox->has_bounds = 1;
        ebox->color = 0x2B3B55u; /* C_TAB */
        if (ebox->parent)
            box_expand(ebox->parent, ebox->x, ebox->y, ebox->w, ebox->h);
        ctx->pen_y += 14;
        return;
    }
    if (!strcmp(node->tag_name, "button")) {
        /* Inline button: flush pending line, measure text, position box. */
        flush_line(ctx);

        /* Measure total text width of button's text children */
        int tw = 0;
        for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling) {
            if (c->type == AXW_DOM_TEXT && c->text) {
                int w = axw_font_text_width(ctx->font, c->text);
                if (w > 0) {
                    tw += w + 8; /* inter-word gap */
                }
            }
        }
        if (tw > 8)
            tw -= 8; /* remove trailing gap */
        if (tw < 40)
            tw = 40; /* minimum button width */

        int bh = axw_font_line_height(ctx->font);
        ebox->x = ctx->pen_x;
        ebox->y = ctx->pen_y;
        ebox->w = tw + 20; /* horizontal padding */
        ebox->h = bh + 10; /* vertical padding */
        ebox->has_bounds = 1;
        ebox->color = s_color;
        if (ebox->h > ctx->line_h)
            ctx->line_h = ebox->h;

        ctx->pen_x = ebox->x + ebox->w + 8; /* gap after button */
        /* Button paints its own text; do not recurse into children. */
        return;
    }
    if (!strcmp(node->tag_name, "textarea")) {
        /* Multi-line text area: bordered box showing its text content. */
        flush_line(ctx);
        int tw = 0;
        for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling) {
            if (c->type == AXW_DOM_TEXT && c->text) {
                int w = axw_font_text_width(ctx->font, c->text);
                if (w > 0) tw = w > tw ? w : tw;
            }
        }
        if (tw < 120) tw = 120;
        int bh = axw_font_line_height(ctx->font) * 4; /* 4 lines */
        ebox->x = ctx->pen_x;
        ebox->y = ctx->pen_y;
        ebox->w = tw + 2 * style->padding_px + 4;
        ebox->h = bh + 2 * style->padding_px + 4;
        ebox->has_bounds = 1;
        ebox->color = s_color;
        if (ebox->h > ctx->line_h)
            ctx->line_h = ebox->h;
        ctx->pen_x = ebox->x + ebox->w + 8;
        /* Do not recurse into children; paint renders the text directly. */
        return;
    }
    if (!strcmp(node->tag_name, "input")) {
        /* Inline form control. */
        flush_line(ctx);
        const char *type = axw_dom_get_attribute(node, "type");
        int tw = 60; /* default width */
        if (type && (!strcmp(type, "checkbox") || !strcmp(type, "radio")))
            tw = 16;
        else if (type && (!strcmp(type, "button") || !strcmp(type, "submit")))
            tw = 70;
        int bh = axw_font_line_height(ctx->font);
        ebox->x = ctx->pen_x;
        ebox->y = ctx->pen_y;
        ebox->w = tw + 2 * style->padding_px + 4;
        ebox->h = bh + 2 * style->padding_px + 4;
        ebox->has_bounds = 1;
        ebox->color = s_color;
        if (ebox->h > ctx->line_h)
            ctx->line_h = ebox->h;
        ctx->pen_x = ebox->x + ebox->w + 8;
        return;
    }
    if (!strcmp(node->tag_name, "select")) {
        /* Dropdown: inline box. */
        flush_line(ctx);
        int bh = axw_font_line_height(ctx->font);
        ebox->x = ctx->pen_x;
        ebox->y = ctx->pen_y;
        ebox->w = 100 + 2 * style->padding_px + 4;
        ebox->h = bh + 2 * style->padding_px + 4;
        ebox->has_bounds = 1;
        ebox->color = s_color;
        if (ebox->h > ctx->line_h)
            ctx->line_h = ebox->h;
        ctx->pen_x = ebox->x + ebox->w + 8;
        return;
    }
    if (!strcmp(node->tag_name, "option")) {
        /* Options are rendered inside their select, not individually. */
        return;
    }
    if (!strcmp(node->tag_name, "label") || !strcmp(node->tag_name, "span") ||
        !strcmp(node->tag_name, "strong") || !strcmp(node->tag_name, "em") ||
        !strcmp(node->tag_name, "b") || !strcmp(node->tag_name, "i") ||
        !strcmp(node->tag_name, "u") || !strcmp(node->tag_name, "code") ||
        !strcmp(node->tag_name, "legend")) {
        /* Inline text formatting: recurse into children on the same line. */
        int is_block = style->block;
        if (is_block)
            block_break(ctx, s_top);
        for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling)
            layout_node(ctx, c, ebox, style);
        if (is_block)
            block_break(ctx, s_bottom);
        return;
    }
    if (!strcmp(node->tag_name, "form") || !strcmp(node->tag_name, "fieldset")) {
        /* Block container: recurse into children. */
        int is_block = style->block;
        int start_y = ctx->pen_y;
        if (is_block)
            block_break(ctx, s_top);
        start_y = ctx->pen_y;
        for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling)
            layout_node(ctx, c, ebox, style);
        if (is_block) {
            ebox->x = 0;
            ebox->y = start_y;
            ebox->w = ctx->width;
            ebox->h = ctx->pen_y - start_y;
            if (ebox->h < 0)
                ebox->h = 0;
            ebox->has_bounds = 1;
            block_break(ctx, s_bottom);
        }
        return;
    }

    int is_block = style->block;
    int heading = style->heading_level;
    int start_y = ctx->pen_y;

    if (is_block) {
        block_break(ctx, s_top);
        start_y = ctx->pen_y;
    }

    /* layout children */
    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling)
        layout_node(ctx, c, ebox, style);

    if (is_block) {
        ebox->x = 0;
        ebox->y = start_y;
        ebox->w = ctx->width;
        ebox->h = ctx->pen_y - start_y;
        if (ebox->h < 0)
            ebox->h = 0;
        ebox->has_bounds = 1;
        block_break(ctx, s_bottom);
    }

    if (heading) {
        ebox->color = s_color;
    }
}

struct axw_layout *ax_layout_build(struct axw_dom_document *doc,
                                   struct axw_font *font,
                                   int width)
{
    if (!doc || !doc->root || !font || width <= 0)
        return NULL;
    struct axw_layout *layout = calloc(1, sizeof(*layout));
    if (!layout)
        return NULL;
    layout->root = box_create(NULL, &ax_css_body_style);
    if (!layout->root) { free(layout); return NULL; }

    struct layout_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.layout = layout;
    ctx.font = font;
    ctx.width = width - 2 * AXWEB_LAYOUT_PAD_X;
    if (ctx.width < 1)
        ctx.width = 1;
    ctx.pen_x = 0;
    ctx.pen_y = 0;

    for (struct axw_dom_node *c = doc->root->first_child; c; c = c->next_sibling)
        layout_node(&ctx, c, layout->root, &ax_css_body_style);

    flush_line(&ctx);
    layout->width = width;
    layout->height = ctx.pen_y;
    return layout;
}

static void box_free(struct axw_box *box)
{
    if (!box)
        return;
    struct axw_box *c = box->first_child;
    while (c) {
        struct axw_box *next = c->next_sibling;
        box_free(c);
        c = next;
    }
    free(box->text);
    free(box);
}

void ax_layout_free(struct axw_layout *layout)
{
    if (!layout)
        return;
    if (layout->root)
        box_free(layout->root);
    free(layout);
}
