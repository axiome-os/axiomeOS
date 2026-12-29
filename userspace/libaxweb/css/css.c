/*
 * css.c — tag-based stylesheet for libaxweb.
 *
 * Colours mirror the original axbrowser palette. Layout/margin values are
 * chosen to reproduce the look of the old monolithic layout().
 */

#include "css/css.h"
#include "dom/dom.h"

#include <string.h>

/* axbrowser colour palette (0x00RRGGBB) */
#define C_FG   0xD8DEE9u
#define C_DIM  0x7B869Cu
#define C_LINK 0x88C0D0u
#define C_ACC  0x5E81ACu

static const struct axw_style s_link_style = {
    .color = C_LINK,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
};

static const struct axw_style s_heading_style = {
    .color = C_FG,
    .font_size_px = 24,
    .font_weight_bold = 1,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 14,
    .bottom_margin_px = 14,
};

static const struct axw_style s_para_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
};

static const struct axw_style s_list_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
};

static const struct axw_style s_button_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
};

const struct axw_style ax_css_body_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
};

const struct axw_style *ax_css_style_for(struct axw_dom_node *node)
{
    if (!node || node->type != AXW_DOM_ELEMENT || !node->tag_name)
        return &ax_css_body_style;

    const char *t = node->tag_name;

    /* <a> is always a link, inline */
    if (!strcmp(t, "a"))
        return &s_link_style;

    /* headings */
    if (t[0] == 'h' && t[1] >= '1' && t[1] <= '4' && t[2] == 0)
        return &s_heading_style;

    /* paragraphs / block containers */
    if (!strcmp(t, "p") || !strcmp(t, "div") || !strcmp(t, "section") ||
        !strcmp(t, "article") || !strcmp(t, "header") || !strcmp(t, "footer") ||
        !strcmp(t, "nav") || !strcmp(t, "main") || !strcmp(t, "blockquote"))
        return &s_para_style;

    /* lists */
    if (!strcmp(t, "ul") || !strcmp(t, "ol") || !strcmp(t, "li") ||
        !strcmp(t, "table") || !strcmp(t, "tr"))
        return &s_list_style;

    if (!strcmp(t, "pre"))
        return &s_para_style;

    if (!strcmp(t, "br") || !strcmp(t, "hr"))
        return &s_para_style;

    if (!strcmp(t, "button"))
        return &s_button_style;

    return &ax_css_body_style;
}
