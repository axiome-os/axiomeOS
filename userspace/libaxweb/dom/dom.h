#ifndef AXWEB_DOM_H
#define AXWEB_DOM_H

#include <stddef.h>
#include <stdint.h>

/*
 * dom.h — Document Object Model for libaxweb.
 *
 * A tree of nodes mirroring the parsed HTML document. This is the C-side
 * representation that the QuickJS bindings (js/) expose to JavaScript.
 *
 * The DOM owns its nodes: axw_dom_document_create allocates the root,
 * axw_dom_document_free releases everything recursively.
 */

enum axw_dom_node_type {
    AXW_DOM_ELEMENT,   /* <tag> element */
    AXW_DOM_TEXT,      /* character data */
    AXW_DOM_COMMENT,   /* <!-- comment --> */
    AXW_DOM_DOCUMENT,  /* synthetic root (not part of the rendered tree) */
};

struct axw_dom_attr {
    char *name;
    char *value;
    struct axw_dom_attr *next;
};

struct axw_dom_node {
    enum axw_dom_node_type type;

    /* Element fields */
    char *tag_name;            /* lowercased tag name (elements only) */

    /* Text/comment fields */
    char *text;                /* text content (text/comment nodes only) */

    /* Attributes (elements only) */
    struct axw_dom_attr *attributes;

    /* Tree links */
    struct axw_dom_node *parent;
    struct axw_dom_node *first_child;
    struct axw_dom_node *last_child;
    struct axw_dom_node *next_sibling;
    struct axw_dom_node *prev_sibling;

    /* Cached lookups */
    char *id;                  /* value of id attribute, if any */
    char *class_name;          /* value of class attribute, if any */
    char *inline_style;        /* parsed from style="..." attribute */
    char *script_content;      /* <script> element body, if any (inline) */
    char *script_src;          /* <script src="..."> external URL, if any */
    int script_executed;       /* 1 if this script has been executed */
};

/* Document: owns the root element and provides entry points. */
struct axw_dom_document {
    struct axw_dom_node *root;   /* document element (<html>) */
    struct axw_dom_node *body;   /* <body> element, or NULL */
    struct axw_dom_node *head;   /* <head> element, or NULL */
};

/* ---- construction / destruction -------------------------------------- */

struct axw_dom_document *axw_dom_document_create(void);
void axw_dom_document_free(struct axw_dom_document *doc);

/* Create a node. Caller must attach it to the tree via axw_dom_append_child. */
struct axw_dom_node *axw_dom_node_create(enum axw_dom_node_type type,
                                         const char *tag_name);

/* ---- tree manipulation ----------------------------------------------- */

/* Append `child` as the last child of `parent`. */
void axw_dom_append_child(struct axw_dom_node *parent,
                          struct axw_dom_node *child);

/* Insert `child` before `ref` (sibling of `ref`). `ref` may be NULL to
   append at the end. */
void axw_dom_insert_before(struct axw_dom_node *parent,
                           struct axw_dom_node *child,
                           struct axw_dom_node *ref);

/* Remove `child` from its parent (does not free the child node itself). */
void axw_dom_remove_child(struct axw_dom_node *parent,
                          struct axw_dom_node *child);

/* ---- attributes ------------------------------------------------------ */

/* Set/create an attribute on an element. */
void axw_dom_set_attribute(struct axw_dom_node *node,
                           const char *name, const char *value);

/* Get an attribute value by name. Returns NULL if not found. */
const char *axw_dom_get_attribute(struct axw_dom_node *node,
                                  const char *name);

/* Remove an attribute by name. */
void axw_dom_remove_attribute(struct axw_dom_node *node,
                              const char *name);

/* ---- queries --------------------------------------------------------- */

/* Find first element with matching id, searching descendants of `root`. */
struct axw_dom_node *axw_dom_get_element_by_id(struct axw_dom_node *root,
                                               const char *id);

/* Find all elements with matching tag name (exact, lowercased).
   Results are written into `out` (max `max` entries). Returns count. */
int axw_dom_get_elements_by_tag_name(struct axw_dom_node *root,
                                     const char *tag_name,
                                     struct axw_dom_node **out, int max);

/* Find all elements with matching class name. Returns count. */
int axw_dom_get_elements_by_class_name(struct axw_dom_node *root,
                                       const char *class_name,
                                       struct axw_dom_node **out, int max);

/* ---- text content ---------------------------------------------------- */

/* Get the concatenated text content of all descendant text nodes. */
size_t axw_dom_get_text_content(struct axw_dom_node *node,
                                char *out, size_t out_cap);

/* Remove and free all children of a node. */
void axw_dom_clear_children(struct axw_dom_node *node);

/* Set the text content of a node (replaces all children with one text node). */
void axw_dom_set_text_content(struct axw_dom_node *node,
                              const char *text);

/* Monotonic counter incremented by every DOM mutation. Used by the browser
   to detect that a tab's layout needs rebuilding. */
uint64_t axw_dom_mutation_count(void);

#endif /* AXWEB_DOM_H */
