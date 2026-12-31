/*
 * css.c — styles for libaxweb.
 *
 * Tag-based defaults plus class (.foo), id (#foo) and inline (style="...")
 * declarations. Cascade order (lowest to highest): tag -> class -> id ->
 * inline.
 */

#include "css/css.h"
#include "dom/dom.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* axbrowser colour palette (0x00RRGGBB) */
#define C_FG   0xD8DEE9u
#define C_DIM  0x7B869Cu
#define C_LINK 0x88C0D0u
#define C_ACC  0x5E81ACu

/* ------------------------------------------------------------------ */
/* built-in tag styles                                                */
/* ------------------------------------------------------------------ */

static const struct axw_style s_link_style = {
    .color = C_LINK,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_heading_style = {
    .color = C_FG,
    .font_size_px = 24,
    .font_weight_bold = 1,
    .display = AXW_DISPLAY_BLOCK,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 14,
    .bottom_margin_px = 14,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_para_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_BLOCK,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_list_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_BLOCK,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_button_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE_BLOCK,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 1,
    .padding_px = 4,
    .text_align_center = 0,
};

static const struct axw_style s_form_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_BLOCK,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 10,
    .bottom_margin_px = 10,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_input_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE_BLOCK,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 1,
    .padding_px = 3,
    .text_align_center = 0,
};

static const struct axw_style s_textarea_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE_BLOCK,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 1,
    .padding_px = 3,
    .text_align_center = 0,
};

static const struct axw_style s_select_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE_BLOCK,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 1,
    .padding_px = 2,
    .text_align_center = 0,
};

static const struct axw_style s_label_style = {
    .color = C_DIM,
    .font_size_px = 14,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_span_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_INLINE,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

static const struct axw_style s_strong_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 1,
    .display = AXW_DISPLAY_INLINE,
    .block = 0,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 0,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

const struct axw_style ax_css_body_style = {
    .color = C_FG,
    .font_size_px = 16,
    .font_weight_bold = 0,
    .display = AXW_DISPLAY_BLOCK,
    .block = 1,
    .heading_level = 0,
    .top_margin_px = 0,
    .bottom_margin_px = 14,
    .border = 0,
    .padding_px = 0,
    .text_align_center = 0,
};

/* ------------------------------------------------------------------ */
/* document-owned rule list                                           */
/* ------------------------------------------------------------------ */

/* Global rule list (single document assumption for now). */
static struct axw_css_rule *g_css_rules = NULL;
static struct axw_css_rule *g_css_rules_tail = NULL;

void ax_css_reset_rules(void)
{
    struct axw_css_rule *r = g_css_rules;
    while (r) {
        struct axw_css_rule *next = r->next;
        free(r->selector);
        free(r);
        r = next;
    }
    g_css_rules = NULL;
    g_css_rules_tail = NULL;
}

void ax_css_add_rule(struct axw_dom_document *doc,
                     enum axw_selector_type type, const char *selector,
                     const struct axw_style *style)
{
    (void)doc;
    if (!selector || !style)
        return;
    struct axw_css_rule *r = calloc(1, sizeof(*r));
    if (!r)
        return;
    r->type = type;
    r->selector = strdup(selector);
    if (!r->selector) {
        free(r);
        return;
    }
    r->style = *style;
    r->next = NULL;
    /* Append so later rules are merged later and win the cascade. */
    if (g_css_rules_tail)
        g_css_rules_tail->next = r;
    else
        g_css_rules = r;
    g_css_rules_tail = r;
}

/* ------------------------------------------------------------------ */
/* selector matching                                                  */
/* ------------------------------------------------------------------ */

static int sel_matches_tag(struct axw_dom_node *node, const char *selector)
{
    if (!node || node->type != AXW_DOM_ELEMENT || !node->tag_name)
        return 0;
    if (selector[0] == '*' && selector[1] == 0)
        return 1;
    return !strcmp(node->tag_name, selector);
}

static int sel_matches_class(struct axw_dom_node *node, const char *selector)
{
    /* selector includes the leading '.', e.g. ".foo" */
    if (!node || node->type != AXW_DOM_ELEMENT || !node->class_name)
        return 0;
    const char *cls = selector + 1; /* skip '.' */
    /* class attribute may contain multiple classes separated by spaces */
    const char *p = node->class_name;
    while (*p) {
        while (*p == ' ') p++;
        const char *start = p;
        while (*p && *p != ' ') p++;
        size_t len = (size_t)(p - start);
        if (len == strlen(cls) && strncmp(start, cls, len) == 0)
            return 1;
    }
    return 0;
}

static int sel_matches_id(struct axw_dom_node *node, const char *selector)
{
    /* selector includes the leading '#', e.g. "#foo" */
    if (!node || node->type != AXW_DOM_ELEMENT || !node->id)
        return 0;
    return !strcmp(node->id, selector + 1);
}

/* Merge `override` into `base`. Styles produced by declaration parsing carry
   a set_mask (so explicit zero/false values override); built-in static styles
   have a zero mask and fall back to the non-zero heuristic. */
static void style_merge(struct axw_style *base, const struct axw_style *override)
{
    if (!base || !override)
        return;
    if (override->set_mask) {
        uint32_t m = override->set_mask;
        if (m & AXW_SSET_COLOR) base->color = override->color;
        if (m & AXW_SSET_BACKGROUND) base->background_color = override->background_color;
        if (m & AXW_SSET_FONT_SIZE) base->font_size_px = override->font_size_px;
        if (m & AXW_SSET_BOLD) base->font_weight_bold = override->font_weight_bold;
        if (m & AXW_SSET_DISPLAY) base->display = override->display;
        if (m & AXW_SSET_BLOCK) base->block = override->block;
        if (m & AXW_SSET_HEADING) base->heading_level = override->heading_level;
        if (m & AXW_SSET_MARGIN_TOP) base->top_margin_px = override->top_margin_px;
        if (m & AXW_SSET_MARGIN_BOT) base->bottom_margin_px = override->bottom_margin_px;
        if (m & AXW_SSET_BORDER) base->border = override->border;
        if (m & AXW_SSET_PADDING) base->padding_px = override->padding_px;
        if (m & AXW_SSET_ALIGN) base->text_align_center = override->text_align_center;
        return;
    }
    if (override->color != 0) base->color = override->color;
    if (override->background_color != 0) base->background_color = override->background_color;
    if (override->font_size_px != 0) base->font_size_px = override->font_size_px;
    if (override->font_weight_bold) base->font_weight_bold = 1;
    if (override->display != AXW_DISPLAY_INLINE) base->display = override->display;
    if (override->block) base->block = 1;
    if (override->heading_level) base->heading_level = override->heading_level;
    if (override->top_margin_px != 0) base->top_margin_px = override->top_margin_px;
    if (override->bottom_margin_px != 0) base->bottom_margin_px = override->bottom_margin_px;
    if (override->border) base->border = 1;
    if (override->padding_px != 0) base->padding_px = override->padding_px;
    if (override->text_align_center) base->text_align_center = 1;
}

/* Compute the final style for a node: tag -> class -> id -> inline. */
const struct axw_style *ax_css_style_for(struct axw_dom_node *node)
{
    static struct axw_style merged; /* per-call result */
    memset(&merged, 0, sizeof(merged));
    merged = ax_css_body_style; /* start from body defaults */

    if (!node || node->type != AXW_DOM_ELEMENT || !node->tag_name)
        return &merged;

    /* 1. Tag selector (built-in or user rule) */
    const char *t = node->tag_name;

    if (!strcmp(t, "a"))
        style_merge(&merged, &s_link_style);
    else if (t[0] == 'h' && t[1] >= '1' && t[1] <= '4' && t[2] == 0)
        style_merge(&merged, &s_heading_style);
    else if (!strcmp(t, "p") || !strcmp(t, "div") || !strcmp(t, "section") ||
             !strcmp(t, "article") || !strcmp(t, "header") || !strcmp(t, "footer") ||
             !strcmp(t, "nav") || !strcmp(t, "main") || !strcmp(t, "blockquote"))
        style_merge(&merged, &s_para_style);
    else if (!strcmp(t, "ul") || !strcmp(t, "ol") || !strcmp(t, "li") ||
             !strcmp(t, "table") || !strcmp(t, "tr"))
        style_merge(&merged, &s_list_style);
    else if (!strcmp(t, "pre"))
        style_merge(&merged, &s_para_style);
    else if (!strcmp(t, "br") || !strcmp(t, "hr"))
        style_merge(&merged, &s_para_style);
    else if (!strcmp(t, "button"))
        style_merge(&merged, &s_button_style);
    else if (!strcmp(t, "form"))
        style_merge(&merged, &s_form_style);
    else if (!strcmp(t, "input"))
        style_merge(&merged, &s_input_style);
    else if (!strcmp(t, "textarea"))
        style_merge(&merged, &s_textarea_style);
    else if (!strcmp(t, "select"))
        style_merge(&merged, &s_select_style);
    else if (!strcmp(t, "label"))
        style_merge(&merged, &s_label_style);
    else if (!strcmp(t, "span") || !strcmp(t, "em") || !strcmp(t, "i") ||
             !strcmp(t, "u") || !strcmp(t, "code"))
        style_merge(&merged, &s_span_style);
    else if (!strcmp(t, "strong") || !strcmp(t, "b"))
        style_merge(&merged, &s_strong_style);
    else if (!strcmp(t, "fieldset"))
        style_merge(&merged, &s_para_style);
    else if (!strcmp(t, "legend"))
        style_merge(&merged, &s_span_style);
    else
        style_merge(&merged, &ax_css_body_style);

    /* 2. User tag rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_TAG && sel_matches_tag(node, r->selector))
            style_merge(&merged, &r->style);
    }

    /* 3. Class rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_CLASS && sel_matches_class(node, r->selector))
            style_merge(&merged, &r->style);
    }

    /* 4. ID rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_ID && sel_matches_id(node, r->selector))
            style_merge(&merged, &r->style);
    }

    /* 5. Inline style (highest priority) */
    if (node->inline_style) {
        struct axw_style inline_st;
        memset(&inline_st, 0, sizeof(inline_st));
        if (ax_css_parse_declarations(node->inline_style, &inline_st) == 0)
            style_merge(&merged, &inline_st);
    }

    return &merged;
}

/* ------------------------------------------------------------------ */
/* declaration parsing (inline style)                                 */
/* ------------------------------------------------------------------ */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex_color(const char *s, uint32_t *out)
{
    /* Accept #RRGGBB or #RGB */
    if (*s == '#') s++;
    size_t len = strlen(s);
    if (len == 3) {
        int r = hex_val(s[0]);
        int g = hex_val(s[1]);
        int b = hex_val(s[2]);
        if (r >= 0 && g >= 0 && b >= 0) {
            *out = ((r * 17) << 16) | ((g * 17) << 8) | (b * 17);
            return 0;
        }
    } else if (len == 6) {
        int r = (hex_val(s[0]) << 4) | hex_val(s[1]);
        int g = (hex_val(s[2]) << 4) | hex_val(s[3]);
        int b = (hex_val(s[4]) << 4) | hex_val(s[5]);
        if (r >= 0 && g >= 0 && b >= 0) {
            *out = (r << 16) | (g << 8) | b;
            return 0;
        }
    }
    return -1;
}

static void skip_ws(const char **p)
{
    while (**p && (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r'))
        (*p)++;
}

static int read_ident(const char **p, char *out, size_t outcap)
{
    size_t n = 0;
    while (**p && **p != ':' && **p != ';' && **p != '}' &&
           **p != ' ' && **p != '\t' && **p != '\n' && **p != '\r') {
        if (n + 1 < outcap)
            out[n++] = (char)tolower((unsigned char)**p);
        (*p)++;
    }
    out[n] = 0;
    return n > 0;
}

static int read_value(const char **p, char *out, size_t outcap)
{
    size_t n = 0;
    while (**p && **p != ';' && **p != '}') {
        if (n + 1 < outcap)
            out[n++] = **p;
        (*p)++;
    }
    out[n] = 0;
    /* trim trailing whitespace */
    while (n > 0 && (out[n-1] == ' ' || out[n-1] == '\t'))
        out[--n] = 0;
    return n > 0;
}

int ax_css_parse_declarations(const char *decl, struct axw_style *style)
{
    if (!decl || !style)
        return -1;
    const char *p = decl;
    while (*p) {
        skip_ws(&p);
        if (*p == 0 || *p == '}')
            break;
        char name[64];
        if (!read_ident(&p, name, sizeof(name)))
            break;
        skip_ws(&p);
        if (*p != ':')
            break;
        p++; /* skip ':' */
        skip_ws(&p);
        char value[128];
        if (!read_value(&p, value, sizeof(value)))
            break;
        skip_ws(&p);
        if (*p == ';')
            p++;

        if (!strcmp(name, "color")) {
            if (parse_hex_color(value, &style->color) == 0) {
                style->set_mask |= AXW_SSET_COLOR;
            } else if (!strcmp(value, "red")) {
                style->color = 0xFF0000u;
                style->set_mask |= AXW_SSET_COLOR;
            } else if (!strcmp(value, "white")) {
                style->color = 0xFFFFFFu;
                style->set_mask |= AXW_SSET_COLOR;
            } else if (!strcmp(value, "black")) {
                style->color = 0x000000u;
                style->set_mask |= AXW_SSET_COLOR;
            }
        } else if (!strcmp(name, "background-color")) {
            if (parse_hex_color(value, &style->background_color) == 0)
                style->set_mask |= AXW_SSET_BACKGROUND;
        } else if (!strcmp(name, "font-size")) {
            /* strip 'px' */
            char *end;
            long sz = strtol(value, &end, 10);
            if (sz > 0) {
                style->font_size_px = (int)sz;
                style->set_mask |= AXW_SSET_FONT_SIZE;
            }
        } else if (!strcmp(name, "font-weight")) {
            if (!strcmp(value, "bold")) {
                style->font_weight_bold = 1;
                style->set_mask |= AXW_SSET_BOLD;
            } else if (!strcmp(value, "normal")) {
                style->font_weight_bold = 0;
                style->set_mask |= AXW_SSET_BOLD;
            }
        } else if (!strcmp(name, "display")) {
            if (!strcmp(value, "block")) {
                style->display = AXW_DISPLAY_BLOCK;
                style->set_mask |= AXW_SSET_DISPLAY;
            } else if (!strcmp(value, "inline")) {
                style->display = AXW_DISPLAY_INLINE;
                style->set_mask |= AXW_SSET_DISPLAY;
            } else if (!strcmp(value, "inline-block")) {
                style->display = AXW_DISPLAY_INLINE_BLOCK;
                style->set_mask |= AXW_SSET_DISPLAY;
            } else if (!strcmp(value, "none")) {
                style->display = AXW_DISPLAY_NONE;
                style->set_mask |= AXW_SSET_DISPLAY;
            }
        } else if (!strcmp(name, "text-align")) {
            if (!strcmp(value, "center")) {
                style->text_align_center = 1;
                style->set_mask |= AXW_SSET_ALIGN;
            } else if (!strcmp(value, "left")) {
                style->text_align_center = 0;
                style->set_mask |= AXW_SSET_ALIGN;
            }
        } else if (!strcmp(name, "border")) {
            if (!strcmp(value, "0") || !strcmp(value, "none")) {
                style->border = 0;
                style->set_mask |= AXW_SSET_BORDER;
            } else {
                style->border = 1;
                style->set_mask |= AXW_SSET_BORDER;
            }
        } else if (!strcmp(name, "padding")) {
            char *end;
            long pad = strtol(value, &end, 10);
            if (pad >= 0) {
                style->padding_px = (int)pad;
                style->set_mask |= AXW_SSET_PADDING;
            }
        } else if (!strcmp(name, "margin-top")) {
            char *end;
            long m = strtol(value, &end, 10);
            if (m >= 0) {
                style->top_margin_px = (int)m;
                style->set_mask |= AXW_SSET_MARGIN_TOP;
            }
        } else if (!strcmp(name, "margin-bottom")) {
            char *end;
            long m = strtol(value, &end, 10);
            if (m >= 0) {
                style->bottom_margin_px = (int)m;
                style->set_mask |= AXW_SSET_MARGIN_BOT;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* <style> element parsing                                            */
/* ------------------------------------------------------------------ */

static int is_selector_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
           c == '#' || c == '*' || c == ':';
}

static void parse_selector(const char **p, char *out, size_t outcap)
{
    size_t n = 0;
    while (**p && is_selector_char(**p) && n + 1 < outcap) {
        out[n++] = **p;
        (*p)++;
    }
    out[n] = 0;
}

static int parse_rule_block(const char **p, struct axw_style *style)
{
    /* expect '{' ... '}' */
    skip_ws(p);
    if (**p != '{')
        return -1;
    (*p)++;
    char decl[512];
    size_t dn = 0;
    while (**p && **p != '}') {
        if (dn < sizeof(decl) - 1)
            decl[dn++] = **p;
        (*p)++;
    }
    decl[dn] = 0;
    if (**p == '}')
        (*p)++;
    return ax_css_parse_declarations(decl, style);
}

void ax_css_parse_style_element(struct axw_dom_document *doc,
                                const char *css_text)
{
    (void)doc;
    if (!css_text)
        return;
    const char *p = css_text;
    while (*p) {
        skip_ws(&p);
        if (*p == 0)
            break;
        char selector[128];
        parse_selector(&p, selector, sizeof(selector));
        skip_ws(&p);
        if (selector[0] == 0)
            break;
        struct axw_style st;
        memset(&st, 0, sizeof(st));
        if (parse_rule_block(&p, &st) == 0) {
            enum axw_selector_type type = AXW_SEL_TAG;
            if (selector[0] == '.')
                type = AXW_SEL_CLASS;
            else if (selector[0] == '#')
                type = AXW_SEL_ID;
            ax_css_add_rule(doc, type, selector, &st);
        }
    }
}

/* ------------------------------------------------------------------ */
/* inline style application                                           */
/* ------------------------------------------------------------------ */

void ax_css_apply_inline_style(struct axw_dom_node *node,
                               const char *style_value)
{
    if (!node || !style_value)
        return;
    free(node->inline_style);
    node->inline_style = strdup(style_value);
}
