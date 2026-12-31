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
   a set_mask (so explicit zero/false values override); styles without a mask
   fall back to the non-zero heuristic. */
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

/* Built-in tag defaults. Applied directly (not via style_merge) so explicit
   values like block=0 / display=inline are honoured; inherited typography
   from the parent stays unless the tag changes it (headings, b/strong). */
static void apply_tag_defaults(struct axw_style *s, const char *t)
{
    if (!strcmp(t, "a")) {
        s->display = AXW_DISPLAY_INLINE;
        s->block = 0;
        s->color = C_LINK;
    } else if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && t[2] == 0) {
        static const int sizes[6] = { 32, 26, 22, 20, 18, 16 };
        int n = t[1] - '0';
        s->display = AXW_DISPLAY_BLOCK;
        s->block = 1;
        s->font_size_px = sizes[n - 1];
        s->font_weight_bold = 1;
        s->heading_level = n;
        s->top_margin_px = 16;
        s->bottom_margin_px = 16;
    } else if (!strcmp(t, "p") || !strcmp(t, "div") || !strcmp(t, "section") ||
               !strcmp(t, "article") || !strcmp(t, "header") || !strcmp(t, "footer") ||
               !strcmp(t, "nav") || !strcmp(t, "main") || !strcmp(t, "blockquote") ||
               !strcmp(t, "ul") || !strcmp(t, "ol") || !strcmp(t, "li") ||
               !strcmp(t, "table") || !strcmp(t, "tr") || !strcmp(t, "pre")) {
        s->display = AXW_DISPLAY_BLOCK;
        s->block = 1;
        s->bottom_margin_px = 14;
    } else if (!strcmp(t, "br") || !strcmp(t, "hr")) {
        s->display = AXW_DISPLAY_BLOCK;
        s->block = 1;
    } else if (!strcmp(t, "button")) {
        s->display = AXW_DISPLAY_INLINE_BLOCK;
        s->block = 0;
        s->border = 1;
        s->padding_px = 4;
    } else if (!strcmp(t, "form") || !strcmp(t, "fieldset")) {
        s->display = AXW_DISPLAY_BLOCK;
        s->block = 1;
        s->top_margin_px = 10;
        s->bottom_margin_px = 10;
    } else if (!strcmp(t, "input")) {
        s->display = AXW_DISPLAY_INLINE_BLOCK;
        s->block = 0;
        s->border = 1;
        s->padding_px = 3;
    } else if (!strcmp(t, "textarea")) {
        s->display = AXW_DISPLAY_INLINE_BLOCK;
        s->block = 0;
        s->border = 1;
        s->padding_px = 3;
    } else if (!strcmp(t, "select")) {
        s->display = AXW_DISPLAY_INLINE_BLOCK;
        s->block = 0;
        s->border = 1;
        s->padding_px = 2;
    } else if (!strcmp(t, "label") || !strcmp(t, "span") || !strcmp(t, "em") ||
               !strcmp(t, "i") || !strcmp(t, "u") || !strcmp(t, "code") ||
               !strcmp(t, "legend")) {
        s->display = AXW_DISPLAY_INLINE;
        s->block = 0;
    } else if (!strcmp(t, "strong") || !strcmp(t, "b")) {
        s->display = AXW_DISPLAY_INLINE;
        s->block = 0;
        s->font_weight_bold = 1;
    } else if (!strcmp(t, "head") || !strcmp(t, "title") || !strcmp(t, "meta") ||
               !strcmp(t, "link") || !strcmp(t, "style") || !strcmp(t, "script") ||
               !strcmp(t, "noscript")) {
        s->display = AXW_DISPLAY_NONE;
        s->block = 0;
    }
}

/* Compute the final style for a node given its parent's style. */
void ax_css_compute_style(struct axw_dom_node *node,
                          const struct axw_style *parent,
                          struct axw_style *out)
{
    if (!out)
        return;
    const struct axw_style *base = parent ? parent : &ax_css_body_style;
    memset(out, 0, sizeof(*out));
    /* Inheritable properties. */
    out->color = base->color;
    out->font_size_px = base->font_size_px;
    out->font_weight_bold = base->font_weight_bold;
    out->text_align_center = base->text_align_center;
    /* Non-inheritable defaults. */
    out->display = AXW_DISPLAY_BLOCK;
    out->block = 1;

    if (!node || node->type != AXW_DOM_ELEMENT || !node->tag_name)
        return;

    /* 1. Built-in tag defaults. */
    apply_tag_defaults(out, node->tag_name);

    /* 2. User tag rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_TAG && sel_matches_tag(node, r->selector))
            style_merge(out, &r->style);
    }

    /* 3. Class rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_CLASS && sel_matches_class(node, r->selector))
            style_merge(out, &r->style);
    }

    /* 4. ID rules */
    for (struct axw_css_rule *r = g_css_rules; r; r = r->next) {
        if (r->type == AXW_SEL_ID && sel_matches_id(node, r->selector))
            style_merge(out, &r->style);
    }

    /* 5. Inline style (highest priority) */
    if (node->inline_style) {
        struct axw_style inline_st;
        memset(&inline_st, 0, sizeof(inline_st));
        if (ax_css_parse_declarations(node->inline_style, &inline_st) == 0)
            style_merge(out, &inline_st);
    }
}

const struct axw_style *ax_css_style_for(struct axw_dom_node *node)
{
    static struct axw_style merged;
    ax_css_compute_style(node, NULL, &merged);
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
