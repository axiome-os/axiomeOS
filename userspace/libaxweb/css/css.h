#ifndef AXWEB_CSS_H
#define AXWEB_CSS_H

#include "dom/dom.h"

#include <stdint.h>

/*
 * css.h — styles for libaxweb.
 *
 * A minimal CSS layer: tag-based defaults plus class (.foo), id (#foo) and
 * inline (style="...") declarations. This is the boundary where a real CSS
 * parser could be hooked in later without touching layout or paint.
 */

/* ---- computed style applied to a box ---------------------------------- */

enum axw_display {
    AXW_DISPLAY_INLINE,      /* flows with text on a line */
    AXW_DISPLAY_BLOCK,       /* starts on a new line, full width */
    AXW_DISPLAY_INLINE_BLOCK,/* inline-sized but block-like */
    AXW_DISPLAY_NONE,        /* not rendered */
};

struct axw_style {
    uint32_t color;              /* text colour */
    uint32_t background_color;   /* box background (0 = transparent) */
    int font_size_px;            /* font size in pixels (0 = inherit) */
    int font_weight_bold;
    enum axw_display display;
    int block;                   /* 1 = block-level (starts on new line) */
    int heading_level;           /* 1-6 for <h1>..<h6>, 0 otherwise */
    int top_margin_px;
    int bottom_margin_px;
    int border;                  /* 1 = draw a border around the box */
    int padding_px;              /* inside padding */
    int text_align_center;       /* 1 = centre text horizontally */
    uint32_t set_mask;           /* properties explicitly set in a declaration */
};

/* Bit flags for axw_style.set_mask. */
#define AXW_SSET_COLOR        (1u << 0)
#define AXW_SSET_BACKGROUND   (1u << 1)
#define AXW_SSET_FONT_SIZE    (1u << 2)
#define AXW_SSET_BOLD         (1u << 3)
#define AXW_SSET_DISPLAY      (1u << 4)
#define AXW_SSET_BLOCK        (1u << 5)
#define AXW_SSET_HEADING      (1u << 6)
#define AXW_SSET_MARGIN_TOP   (1u << 7)
#define AXW_SSET_MARGIN_BOT   (1u << 8)
#define AXW_SSET_BORDER       (1u << 9)
#define AXW_SSET_PADDING      (1u << 10)
#define AXW_SSET_ALIGN        (1u << 11)

/* ---- CSS rule (selector -> style) ------------------------------------- */

enum axw_selector_type {
    AXW_SEL_TAG,      /* matches tag name, e.g. "p" */
    AXW_SEL_CLASS,    /* matches class attribute, e.g. ".foo" */
    AXW_SEL_ID,       /* matches id attribute, e.g. "#foo" */
    AXW_SEL_INLINE,   /* inline style attribute (highest priority) */
};

struct axw_css_rule {
    enum axw_selector_type type;
    char *selector;     /* e.g. "p", ".foo", "#foo" */
    struct axw_style style;
    struct axw_css_rule *next;
};

/* ---- public API ------------------------------------------------------- */

/* Compute the style for `node` given its parent's computed style (NULL for
   a root). Inheritable properties are inherited; built-in tag defaults,
   stylesheet rules (tag -> class -> id) and inline style are applied in
   that order. Never returns NULL. */
void ax_css_compute_style(struct axw_dom_node *node,
                          const struct axw_style *parent,
                          struct axw_style *out);

/* Convenience wrapper: compute style with no parent context. */
const struct axw_style *ax_css_style_for(struct axw_dom_node *node);

/* Default body style (used as the base for inheritance). */
extern const struct axw_style ax_css_body_style;

/* Parse a CSS declaration block like "color: red; font-size: 14px;" into
   `style`. Returns 0 on success. */
int ax_css_parse_declarations(const char *decl, struct axw_style *style);

/* Add a rule to the document's stylesheet. `selector` is copied. */
void ax_css_add_rule(struct axw_dom_document *doc,
                     enum axw_selector_type type, const char *selector,
                     const struct axw_style *style);

/* Free all rules from the global stylesheet (called when a new document is
   parsed so styles do not leak between pages). */
void ax_css_reset_rules(void);

/* Parse a `<style>` element's text content and add its rules to `doc`. */
void ax_css_parse_style_element(struct axw_dom_document *doc,
                                const char *css_text);

/* Apply an inline `style="..."` attribute to a node's computed style. */
void ax_css_apply_inline_style(struct axw_dom_node *node,
                               const char *style_value);

#endif /* AXWEB_CSS_H */
