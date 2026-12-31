/*
 * dom.c — Document Object Model for libaxweb.
 */

#include "dom/dom.h"
#include "css/css.h"

#include <stdlib.h>
#include <string.h>

static uint64_t g_dom_mutations = 0;

uint64_t axw_dom_mutation_count(void)
{
    return g_dom_mutations;
}

/* ------------------------------------------------------------------ */
/* node helpers                                                       */
/* ------------------------------------------------------------------ */

static void node_release(struct axw_dom_node *node)
{
    if (!node)
        return;

    /* Release the whole subtree first. */
    struct axw_dom_node *child = node->first_child;
    while (child) {
        struct axw_dom_node *next = child->next_sibling;
        child->parent = NULL;
        child->prev_sibling = NULL;
        child->next_sibling = NULL;
        node_release(child);
        child = next;
    }
    node->first_child = NULL;
    node->last_child = NULL;

    free(node->tag_name);
    free(node->text);
    free(node->id);
    free(node->class_name);

    /* Release attributes */
    struct axw_dom_attr *attr = node->attributes;
    while (attr) {
        struct axw_dom_attr *next = attr->next;
        free(attr->name);
        free(attr->value);
        free(attr);
        attr = next;
    }

    free(node->inline_style);
    free(node->script_content);
    free(node->script_src);

    free(node);
}

/* Case-insensitive ASCII string compare for HTML attribute names. */
static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return 0;
        a++; b++;
    }
    return *a == *b;
}

static struct axw_dom_attr *attr_create(const char *name, const char *value)
{
    struct axw_dom_attr *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->name = strdup(name);
    a->value = strdup(value ? value : "");
    if (!a->name || !a->value) {
        free(a->name);
        free(a->value);
        free(a);
        return NULL;
    }
    return a;
}

/* ------------------------------------------------------------------ */
/* document                                                           */
/* ------------------------------------------------------------------ */

struct axw_dom_document *axw_dom_document_create(void)
{
    struct axw_dom_document *doc = calloc(1, sizeof(*doc));
    if (!doc)
        return NULL;
    doc->root = axw_dom_node_create(AXW_DOM_ELEMENT, "html");
    if (!doc->root) {
        free(doc);
        return NULL;
    }
    return doc;
}

void axw_dom_document_free(struct axw_dom_document *doc)
{
    if (!doc)
        return;
    if (doc->root)
        node_release(doc->root);
    free(doc);
}

struct axw_dom_node *axw_dom_node_create(enum axw_dom_node_type type,
                                         const char *tag_name)
{
    struct axw_dom_node *n = calloc(1, sizeof(*n));
    if (!n)
        return NULL;
    n->type = type;
    if (tag_name) {
        size_t len = strlen(tag_name);
        n->tag_name = malloc(len + 1);
        if (n->tag_name) {
            memcpy(n->tag_name, tag_name, len);
            n->tag_name[len] = 0;
            /* lowercase */
            for (char *p = n->tag_name; *p; p++)
                if (*p >= 'A' && *p <= 'Z')
                    *p += 32;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* tree manipulation                                                  */
/* ------------------------------------------------------------------ */

void axw_dom_append_child(struct axw_dom_node *parent,
                          struct axw_dom_node *child)
{
    if (!parent || !child)
        return;
    /* Reject cycles (appending an ancestor into its own subtree). */
    for (struct axw_dom_node *n = parent; n; n = n->parent)
        if (n == child)
            return;
    g_dom_mutations++;
    /* detach child from any previous parent */
    if (child->parent)
        axw_dom_remove_child(child->parent, child);

    child->parent = parent;
    child->prev_sibling = parent->last_child;
    child->next_sibling = NULL;
    if (parent->last_child)
        parent->last_child->next_sibling = child;
    else
        parent->first_child = child;
    parent->last_child = child;
}

void axw_dom_insert_before(struct axw_dom_node *parent,
                           struct axw_dom_node *child,
                           struct axw_dom_node *ref)
{
    if (!parent || !child)
        return;
    for (struct axw_dom_node *n = parent; n; n = n->parent)
        if (n == child)
            return;
    if (!ref) {
        axw_dom_append_child(parent, child);
        return;
    }
    if (ref == child)
        return;
    g_dom_mutations++;
    if (child->parent)
        axw_dom_remove_child(child->parent, child);

    child->parent = parent;

    child->next_sibling = ref;
    child->prev_sibling = ref->prev_sibling;
    if (ref->prev_sibling)
        ref->prev_sibling->next_sibling = child;
    else
        parent->first_child = child;
    ref->prev_sibling = child;
}

void axw_dom_remove_child(struct axw_dom_node *parent,
                          struct axw_dom_node *child)
{
    if (!parent || !child || child->parent != parent)
        return;
    g_dom_mutations++;

    if (child->prev_sibling)
        child->prev_sibling->next_sibling = child->next_sibling;
    else
        parent->first_child = child->next_sibling;

    if (child->next_sibling)
        child->next_sibling->prev_sibling = child->prev_sibling;
    else
        parent->last_child = child->prev_sibling;

    child->parent = NULL;
    child->prev_sibling = NULL;
    child->next_sibling = NULL;
}

/* ------------------------------------------------------------------ */
/* attributes                                                         */
/* ------------------------------------------------------------------ */

void axw_dom_set_attribute(struct axw_dom_node *node,
                           const char *name, const char *value)
{
    if (!node || !name)
        return;

    int is_id = ci_equal(name, "id");
    int is_class = ci_equal(name, "class");
    int is_style = ci_equal(name, "style");
    g_dom_mutations++;

    /* Find existing attribute */
    struct axw_dom_attr *a = node->attributes;
    struct axw_dom_attr *prev = NULL;
    while (a) {
        if (ci_equal(a->name, name)) {
            free(a->value);
            a->value = strdup(value ? value : "");
            /* Update cached id/class/style */
            if (is_id) {
                free(node->id);
                node->id = strdup(value ? value : "");
            } else if (is_class) {
                free(node->class_name);
                node->class_name = strdup(value ? value : "");
            } else if (is_style) {
                ax_css_apply_inline_style(node, value);
            }
            return;
        }
        prev = a;
        a = a->next;
    }

    /* Create new attribute (stored lowercase). */
    char *lname = strdup(name);
    if (!lname)
        return;
    for (char *p = lname; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;
    struct axw_dom_attr *na = attr_create(lname, value);
    free(lname);
    if (!na)
        return;
    if (prev)
        prev->next = na;
    else
        node->attributes = na;

    if (is_id) {
        free(node->id);
        node->id = strdup(na->value);
    } else if (is_class) {
        free(node->class_name);
        node->class_name = strdup(na->value);
    } else if (is_style) {
        ax_css_apply_inline_style(node, na->value);
    }
}

const char *axw_dom_get_attribute(struct axw_dom_node *node,
                                  const char *name)
{
    if (!node || !name)
        return NULL;
    for (struct axw_dom_attr *a = node->attributes; a; a = a->next) {
        if (ci_equal(a->name, name))
            return a->value;
    }
    return NULL;
}

void axw_dom_remove_attribute(struct axw_dom_node *node,
                              const char *name)
{
    if (!node || !name)
        return;

    int is_id = ci_equal(name, "id");
    int is_class = ci_equal(name, "class");
    int is_style = ci_equal(name, "style");
    g_dom_mutations++;
    struct axw_dom_attr *a = node->attributes;
    struct axw_dom_attr *prev = NULL;
    while (a) {
        if (ci_equal(a->name, name)) {
            if (prev)
                prev->next = a->next;
            else
                node->attributes = a->next;

            if (is_id) {
                free(node->id);
                node->id = NULL;
            } else if (is_class) {
                free(node->class_name);
                node->class_name = NULL;
            } else if (is_style) {
                free(node->inline_style);
                node->inline_style = NULL;
            }

            free(a->name);
            free(a->value);
            free(a);
            return;
        }
        prev = a;
        a = a->next;
    }
}

/* ------------------------------------------------------------------ */
/* queries                                                            */
/* ------------------------------------------------------------------ */

struct axw_dom_node *axw_dom_get_element_by_id(struct axw_dom_node *root,
                                               const char *id)
{
    if (!root || !id)
        return NULL;

    if (root->id && !strcmp(root->id, id))
        return root;

    for (struct axw_dom_node *c = root->first_child; c; c = c->next_sibling) {
        struct axw_dom_node *found = axw_dom_get_element_by_id(c, id);
        if (found)
            return found;
    }
    return NULL;
}

static int tag_matches(const char *tag, const char *pattern)
{
    return tag && pattern && ci_equal(tag, pattern);
}

static int class_contains(const char *class_name, const char *want)
{
    if (!class_name || !want)
        return 0;
    size_t want_len = strlen(want);
    const char *p = class_name;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            p++;
        if ((size_t)(p - start) == want_len &&
            strncmp(start, want, want_len) == 0)
            return 1;
    }
    return 0;
}

int axw_dom_get_elements_by_tag_name(struct axw_dom_node *root,
                                     const char *tag_name,
                                     struct axw_dom_node **out, int max)
{
    if (!root || !tag_name || !out || max <= 0)
        return 0;
    int count = 0;

    if (root->type == AXW_DOM_ELEMENT && tag_matches(root->tag_name, tag_name)) {
        if (count < max) out[count++] = root;
    }

    for (struct axw_dom_node *c = root->first_child; c && count < max;
         c = c->next_sibling) {
        count += axw_dom_get_elements_by_tag_name(c, tag_name, out + count,
                                                  max - count);
    }
    return count;
}

int axw_dom_get_elements_by_class_name(struct axw_dom_node *root,
                                       const char *class_name,
                                       struct axw_dom_node **out, int max)
{
    if (!root || !class_name || !out || max <= 0)
        return 0;
    int count = 0;

    if (root->type == AXW_DOM_ELEMENT && root->class_name &&
        class_contains(root->class_name, class_name)) {
        if (count < max) out[count++] = root;
    }

    for (struct axw_dom_node *c = root->first_child; c && count < max;
         c = c->next_sibling) {
        count += axw_dom_get_elements_by_class_name(c, class_name,
                                                    out + count, max - count);
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* text content                                                       */
/* ------------------------------------------------------------------ */

size_t axw_dom_get_text_content(struct axw_dom_node *node,
                                char *out, size_t out_cap)
{
    if (!node || out_cap == 0) {
        if (out && out_cap > 0) out[0] = 0;
        return 0;
    }

    size_t written = 0;
    if (out) out[0] = 0;

    if (node->type == AXW_DOM_TEXT && node->text) {
        size_t len = strlen(node->text);
        if (written + len < out_cap) {
            if (out) memcpy(out + written, node->text, len);
            written += len;
        } else {
            size_t room = out_cap - 1 - written;
            if (out && room > 0) memcpy(out + written, node->text, room);
            written += room;
            return written;
        }
    }

    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling) {
        size_t more = axw_dom_get_text_content(c,
                                               out ? out + written : NULL,
                                               written < out_cap ? out_cap - written : 0);
        written += more;
        if (written >= out_cap)
            break;
    }

    if (out && written < out_cap)
        out[written] = 0;
    return written;
}

void axw_dom_clear_children(struct axw_dom_node *node)
{
    if (!node)
        return;
    g_dom_mutations++;
    struct axw_dom_node *c = node->first_child;
    while (c) {
        struct axw_dom_node *next = c->next_sibling;
        c->parent = NULL;
        c->prev_sibling = NULL;
        c->next_sibling = NULL;
        node_release(c);
        c = next;
    }
    node->first_child = NULL;
    node->last_child = NULL;
}

void axw_dom_set_text_content(struct axw_dom_node *node,
                              const char *text)
{
    if (!node || !text)
        return;

    /* Remove all existing children */
    axw_dom_clear_children(node);

    /* Add one text node */
    struct axw_dom_node *tn = axw_dom_node_create(AXW_DOM_TEXT, NULL);
    if (!tn)
        return;
    tn->text = strdup(text);
    if (!tn->text) {
        free(tn);
        return;
    }
    axw_dom_append_child(node, tn);
}
