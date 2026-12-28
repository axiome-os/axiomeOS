/*
 * html.c — HTML parser and document tree for libaxweb.
 */

#include "html/html.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* node helpers                                                       */
/* ------------------------------------------------------------------ */

static struct axw_node *node_create(enum axw_node_type type)
{
    struct axw_node *n = calloc(1, sizeof(*n));
    if (n)
        n->type = type;
    return n;
}

static void node_append_child(struct axw_node *parent, struct axw_node *child)
{
    if (!parent || !child)
        return;
    child->parent = parent;
    if (!parent->first_child) {
        parent->first_child = child;
        return;
    }
    struct axw_node *c = parent->first_child;
    while (c->next_sibling)
        c = c->next_sibling;
    c->next_sibling = child;
    child->prev_sibling = c;
}

static void node_set_tag(struct axw_node *n, const char *tag)
{
    if (!n || !tag)
        return;
    size_t len = strlen(tag);
    n->tag = malloc(len + 1);
    if (n->tag) {
        memcpy(n->tag, tag, len);
        n->tag[len] = 0;
        for (char *p = n->tag; *p; p++)
            if (*p >= 'A' && *p <= 'Z')
                *p += 32;
    }
}

static void node_set_text(struct axw_node *n, const char *text)
{
    if (!n || !text)
        return;
    size_t len = strlen(text);
    n->text = malloc(len + 1);
    if (n->text)
        memcpy(n->text, text, len + 1);
}

static void node_set_href(struct axw_node *n, const char *href)
{
    if (!n || !href)
        return;
    size_t len = strlen(href);
    n->href = malloc(len + 1);
    if (n->href)
        memcpy(n->href, href, len + 1);
}

/* ------------------------------------------------------------------ */
/* entity decoding                                                    */
/* ------------------------------------------------------------------ */

/* Decode an entity starting at `s` (which points at '&'). Writes the result
   into `out` (capacity `outcap`) and returns the number of source bytes
   consumed (including the '&' and ';'), or 1 if no entity was recognised. */
static int entity_decode(const char *s, char *out, size_t outcap)
{
    static const char *const names[] = {
        "amp;", "&", "lt;", "<", "gt;", ">", "quot;", "\"", "apos;", "'",
        "nbsp;", "\xC2\xA0", "copy;", "\xC2\xA9", "mdash;", "\xE2\x80\x94",
        "ndash;", "\xE2\x80\x93", "hellip;", "\xE2\x80\xA6", "rsquo;", "\xE2\x80\x99",
        "lsquo;", "\xE2\x80\x98", "ldquo;", "\xE2\x80\x9C", "rdquo;", "\xE2\x80\x9D",
        0,
    };
    if (!s || s[0] != '&')
        return 1;
    for (int i = 0; names[i]; i += 2) {
        size_t nlen = strlen(names[i]);
        if (strncmp(s + 1, names[i], nlen) == 0) {
            size_t vlen = strlen(names[i + 1]);
            if (vlen >= outcap)
                vlen = outcap - 1;
            memcpy(out, names[i + 1], vlen);
            out[vlen] = 0;
            return (int)(1 + nlen + 1); /* & + name + ; */
        }
    }
    if (s[1] == '#') {
        int hex = (s[2] == 'x' || s[2] == 'X');
        char *end;
        long cp = strtol(s + 2 + hex, &end, hex ? 16 : 10);
        if (*end == ';' && cp > 0 && cp <= 0x10FFFF) {
            /* encode UTF-8 */
            char seq[6];
            int n = 0;
            if (cp < 0x80) n = 1;
            else if (cp < 0x800) n = 2;
            else if (cp < 0x10000) n = 3;
            else n = 4;
            if ((size_t)n >= outcap)
                n = outcap - 1;
            seq[n] = 0;
            for (int i = n - 1; i > 0; i--, cp >>= 6)
                seq[i] = (char)(0x80 | (cp & 63));
            cp = strtol(s + 2 + hex, &end, hex ? 16 : 10);
            seq[0] = n == 1 ? (char)cp
                            : (char)(0xF0 >> n | cp >> (6 * (n - 1)));
            memcpy(out, seq, n);
            return (int)(end - s + 1);
        }
    }
    out[0] = '&';
    out[1] = 0;
    return 1;
}

static int strncasecmp_c(const char *a, const char *b, size_t n);

/* ------------------------------------------------------------------ */
/* attribute parsing                                                  */
/* ------------------------------------------------------------------ */

/* Find attribute `name` within the tag span [p, end). Copies its value
   (entity-decoded) into `out` (cap `outcap`). Returns 1 if found. */
static int tag_attr(const char *p, const char *end, const char *name,
                    char *out, size_t outcap)
{
    out[0] = 0;
    size_t namelen = strlen(name);
    for (; p < end; p++) {
        /* attribute must be preceded by space or be at start after tag name */
        if (p != end && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            continue;
        if (strncasecmp_c(p + 1, name, namelen) != 0)
            continue;
        const char *v = p + 1 + namelen;
        if (*v != '=')
            continue;
        v++;
        char q = 0;
        if (*v == '"' || *v == '\'') {
            q = *v;
            v++;
        }
        size_t n = 0;
        while (v < end && n < outcap - 1 &&
               (q ? *v != q : *v != ' ' && *v != '\t' && *v != '\n' &&
                *v != '\r' && *v != '>')) {
            if (*v == '&') {
                int consumed = entity_decode(v, out + n, outcap - n);
                n += strlen(out + n);
                v += consumed;
            } else {
                out[n++] = *v++;
            }
        }
        out[n] = 0;
        return 1;
    }
    return 0;
}

static int strncasecmp_c(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return (int)((unsigned char)ca - (unsigned char)cb);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* parsing                                                            */
/* ------------------------------------------------------------------ */

/* Void (self-closing) elements that never have children. */
static int is_void_element(const char *tag)
{
    return !strcmp(tag, "br") || !strcmp(tag, "hr") || !strcmp(tag, "img") ||
           !strcmp(tag, "input") || !strcmp(tag, "meta") || !strcmp(tag, "link");
}

/* Elements whose raw content is skipped (not parsed as HTML). */
static int is_raw_element(const char *tag)
{
    return !strcmp(tag, "script") || !strcmp(tag, "style");
}

/* Read a tag name starting at `s` into `tag` (cap `tagcap`), lowercased.
   Returns the pointer just after the name, or NULL on failure. */
static const char *read_tag_name(const char *s, char *tag, size_t tagcap)
{
    size_t n = 0;
    while (*s && ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
                  *s == '-' || *s == ':')) {
        if (n + 1 < tagcap) {
            char c = *s;
            if (c >= 'A' && c <= 'Z') c += 32;
            tag[n++] = c;
        }
        s++;
    }
    tag[n] = 0;
    return n ? s : NULL;
}

/* Advance `p` past the end of the current tag (the matching '>'), handling
   quoted attribute values. Returns NULL if no closing '>' found. */
static const char *skip_to_tag_end(const char *p, const char *end)
{
    int q = 0;
    while (p < end) {
        char c = *p;
        if (q) {
            if (c == q) q = 0;
        } else if (c == '"' || c == '\'') {
            q = c;
        } else if (c == '>') {
            return p + 1;
        }
        p++;
    }
    return NULL;
}

struct axw_document *ax_html_parse(const char *html)
{
    if (!html)
        return NULL;
    struct axw_document *doc = calloc(1, sizeof(*doc));
    if (!doc)
        return NULL;
    struct axw_node *root = node_create(AXW_NODE_DOCUMENT);
    if (!root) { free(doc); return NULL; }
    doc->root = root;

    /* stack of open elements */
    struct axw_node *stack[64];
    int sp = 0;
    stack[sp++] = root;

    struct axw_node *current = root;
    const char *p = html;
    const char *end = html + strlen(html);

    while (p < end) {
        char c = *p;
        if (c == '<') {
            /* flush any pending text into the current element */
            /* (handled below when we hit non-< text) */

            if (p + 1 < end && p[1] == '!') {
                /* comment: <!-- ... --> */
                if (p + 3 < end && p[2] == '-' && p[3] == '-') {
                    const char *close = strstr(p + 4, "-->");
                    if (!close) break; /* unterminated */
                    p = close + 3;
                    continue;
                }
                /* other <!...>: skip to > */
                const char *gt = strchr(p + 1, '>');
                if (!gt) break;
                p = gt + 1;
                continue;
            }
            int closing = (p + 1 < end && p[1] == '/');
            const char *tagstart = p + 1 + (closing ? 1 : 0);
            char tag[64];
            const char *nameend = read_tag_name(tagstart, tag, sizeof(tag));
            if (!nameend) {
                /* not a real tag, treat '<' as text */
                p++;
                continue;
            }
            /* skip attributes */
            const char *tagend = skip_to_tag_end(nameend, end);
            if (!tagend) break; /* unterminated tag */

            if (!closing) {
                /* opening tag */
                int raw = is_raw_element(tag);
                struct axw_node *elem = node_create(AXW_NODE_ELEMENT);
                if (!elem) break;
                node_set_tag(elem, tag);
                if (strcmp(tag, "a") == 0) {
                    char href[512];
                    if (tag_attr(tagstart, tagend, "href", href, sizeof(href)))
                        node_set_href(elem, href);
                }
                node_append_child(current, elem);

                if (!is_void_element(tag)) {
                    /* descend into this element */
                    if (sp < 64) {
                        stack[sp++] = current;
                        current = elem;
                    }
                }
                /* raw elements: skip content until closing tag */
                if (raw) {
                    char close_tag[16];
                    snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
                    const char *ctag = strstr(tagend, close_tag);
                    if (!ctag) break;
                    p = ctag + strlen(close_tag);
                    current = (sp > 0) ? stack[sp - 1] : root;
                    sp = (sp > 0) ? sp - 1 : sp;
                    continue;
                }
                p = tagend;
                continue;
            } else {
                /* closing tag: pop to matching element */
                /* find the nearest open element with this tag */
                while (sp > 1) {
                    struct axw_node *top = stack[sp - 1];
                    if (top->type == AXW_NODE_ELEMENT && top->tag &&
                        !strcmp(top->tag, tag)) {
                        current = top->parent ? top->parent : root;
                        sp--;
                        break;
                    }
                    sp--;
                }
                p = tagend;
                continue;
            }
        }

        /* text content: accumulate until '<' or '&' */
        const char *start = p;
        while (p < end && *p != '<' && *p != '&')
            p++;
        size_t tlen = (size_t)(p - start);
        if (tlen > 0 && current != root) {
            /* collapse whitespace: keep as-is for now; layout handles it */
            char *text = malloc(tlen + 1);
            if (text) {
                memcpy(text, start, tlen);
                text[tlen] = 0;
                struct axw_node *tn = node_create(AXW_NODE_TEXT);
                if (tn) {
                    node_set_text(tn, text);
                    node_append_child(current, tn);
                }
                free(text);
            }
        }
        if (p < end && *p == '&') {
            char dec[8];
            int consumed = entity_decode(p, dec, sizeof(dec));
            struct axw_node *tn = node_create(AXW_NODE_TEXT);
            if (tn) {
                node_set_text(tn, dec);
                node_append_child(current, tn);
            }
            p += consumed;
        }
    }

    return doc;
}

void ax_html_free(struct axw_document *doc)
{
    if (!doc)
        return;
    /* recursively free nodes */
    struct axw_node *n = doc->root->first_child;
    while (n) {
        struct axw_node *next = n->next_sibling;
        /* free subtree */
        struct axw_node *child = n->first_child;
        while (child) {
            struct axw_node *cnext = child->next_sibling;
            free(child->tag);
            free(child->text);
            free(child->href);
            free(child);
            child = cnext;
        }
        free(n->tag);
        free(n->text);
        free(n->href);
        free(n);
        n = next;
    }
    free(doc->root);
    free(doc);
}

struct axw_node *ax_html_find_child(struct axw_node *node, const char *tag)
{
    if (!node)
        return NULL;
    for (struct axw_node *c = node->first_child; c; c = c->next_sibling)
        if (c->type == AXW_NODE_ELEMENT && c->tag && !strcmp(c->tag, tag))
            return c;
    return NULL;
}

size_t ax_html_text_content(struct axw_node *node, char *out, size_t cap)
{
    if (!node || !out || cap == 0)
        return 0;
    size_t written = 0;
    out[0] = 0;
    for (struct axw_node *c = node->first_child; c; c = c->next_sibling) {
        if (c->type == AXW_NODE_TEXT && c->text) {
            size_t len = strlen(c->text);
            if (written + len < cap) {
                memcpy(out + written, c->text, len);
                written += len;
            } else {
                size_t room = cap - 1 - written;
                memcpy(out + written, c->text, room);
                written += room;
                break;
            }
        } else if (c->type == AXW_NODE_ELEMENT) {
            written += ax_html_text_content(c, out + written,
                                            written < cap ? cap - written : 0);
        }
    }
    out[written] = 0;
    return written;
}

int ax_html_is_element(struct axw_node *node, const char *tag)
{
    return node && node->type == AXW_NODE_ELEMENT && node->tag &&
           !strcmp(node->tag, tag);
}
