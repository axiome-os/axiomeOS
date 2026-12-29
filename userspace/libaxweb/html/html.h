#ifndef AXWEB_HTML_H
#define AXWEB_HTML_H

#include "dom/dom.h"

#include <stddef.h>

/*
 * html.h — HTML parser for libaxweb.
 *
 * Tokenizes a fragment of HTML into a DOM tree (axw_dom_document /
 * axw_dom_node) of elements and text nodes. Intentionally small: it covers
 * the subset the browser needs (tags, attributes, text, entities, comments,
 * void elements) rather than being a fully spec-compliant parser.
 */

/* Parse `html` (NUL-terminated) into a DOM document. Returns NULL on
   allocation failure. The caller owns the result and must call ax_html_free. */
struct axw_dom_document *ax_html_parse(const char *html);

/* Recursively free a document and all its DOM nodes. */
void ax_html_free(struct axw_dom_document *doc);

/* Helpers ------------------------------------------------------------- */

/* First child of `node` matching `tag` (exact, lowercased), or NULL. */
struct axw_dom_node *ax_html_find_child(struct axw_dom_node *node,
                                        const char *tag);

/* Concatenate all descendant text into `out` (cap `cap`, NUL-terminated).
   Returns bytes written (not including NUL). */
size_t ax_html_text_content(struct axw_dom_node *node, char *out, size_t cap);

/* True if `node` is an element whose tag is `tag`. */
int ax_html_is_element(struct axw_dom_node *node, const char *tag);

#endif /* AXWEB_HTML_H */
