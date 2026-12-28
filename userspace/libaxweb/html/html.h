#ifndef AXWEB_HTML_H
#define AXWEB_HTML_H

#include <stddef.h>

/*
 * html.h — HTML parser and document tree for libaxweb.
 *
 * Tokenizes a fragment of HTML into a DOM tree of elements and text nodes.
 * Intentionally small: it covers the subset the browser needs (tags,
 * attributes, text, entities, comments, void elements) rather than being a
 * fully spec-compliant parser.
 */

enum axw_node_type {
    AXW_NODE_DOCUMENT,   /* synthetic root */
    AXW_NODE_ELEMENT,    /* <tag> ... </tag> */
    AXW_NODE_TEXT,       /* character data */
};

struct axw_node {
    enum axw_node_type type;
    char *tag;            /* element name, lowercased (elements only) */
    char *href;           /* href attribute (<a> only) */
    char *text;           /* text content (text nodes) */
    struct axw_node *parent;
    struct axw_node *first_child;
    struct axw_node *next_sibling;
    struct axw_node *prev_sibling;
};

struct axw_document {
    struct axw_node *root; /* AXW_NODE_DOCUMENT */
};

/* Parse `html` (NUL-terminated) into a document tree. Returns NULL on
   allocation failure. The caller owns the result and must call ax_html_free. */
struct axw_document *ax_html_parse(const char *html);

/* Recursively free a document and all its nodes. */
void ax_html_free(struct axw_document *doc);

/* Helpers ------------------------------------------------------------- */

/* First child of `node` matching `tag` (exact, lowercased), or NULL. */
struct axw_node *ax_html_find_child(struct axw_node *node, const char *tag);

/* Concatenate all descendant text into `out` (cap `cap`, NUL-terminated).
   Returns bytes written (not including NUL). */
size_t ax_html_text_content(struct axw_node *node, char *out, size_t cap);

/* True if `node` is an element whose tag is `tag`. */
int ax_html_is_element(struct axw_node *node, const char *tag);

#endif /* AXWEB_HTML_H */
