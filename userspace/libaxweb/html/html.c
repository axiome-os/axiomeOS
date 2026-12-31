/*
 * html.c — HTML parser producing a DOM tree (axw_dom_document / axw_dom_node).
 */

#include "html/html.h"

#include "css/css.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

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
    if (!s || s[0] != '&' || outcap == 0)
        return 1;
    for (int i = 0; names[i]; i += 2) {
        size_t nlen = strlen(names[i]);
        if (strncmp(s + 1, names[i], nlen) == 0) {
            size_t vlen = strlen(names[i + 1]);
            if (vlen >= outcap)
                vlen = outcap - 1;
            memcpy(out, names[i + 1], vlen);
            out[vlen] = 0;
            return (int)(1 + nlen); /* '&' + name (name includes ';') */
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
                n = (int)outcap - 1;
            if (n == 1) {
                seq[0] = (char)cp;
            } else if (n == 2) {
                seq[0] = (char)(0xC0 | (cp >> 6));
                seq[1] = (char)(0x80 | (cp & 0x3F));
            } else if (n == 3) {
                seq[0] = (char)(0xE0 | (cp >> 12));
                seq[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                seq[2] = (char)(0x80 | (cp & 0x3F));
            } else if (n == 4) {
                seq[0] = (char)(0xF0 | (cp >> 18));
                seq[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
                seq[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
                seq[3] = (char)(0x80 | (cp & 0x3F));
            }
            seq[n] = 0;
            memcpy(out, seq, (size_t)n + 1);
            return (int)(end - s + 1);
        }
    }
    out[0] = '&';
    out[1] = 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* attribute parsing                                                  */
/* ------------------------------------------------------------------ */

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
                  (*s >= '0' && *s <= '9') || *s == '-' || *s == ':')) {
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

/* Block-level tags that implicitly close an open <p>. */
static int is_blockish_tag(const char *tag)
{
    static const char *const tags[] = {
        "address", "article", "aside", "blockquote", "div", "dl", "fieldset",
        "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hr",
        "main", "nav", "ol", "p", "pre", "section", "table", "ul", NULL
    };
    for (int i = 0; tags[i]; i++)
        if (!strcmp(tags[i], tag))
            return 1;
    return 0;
}

/* Auto-close elements with optional end tags (p, li, option, td/th, tr). */
static void implicit_close(struct axw_dom_node **current,
                           struct axw_dom_node **stack, int *sp,
                           const char *tag)
{
    for (int guard = 0; guard < 8 && *sp > 1; guard++) {
        struct axw_dom_node *cur = *current;
        if (!cur || cur->type != AXW_DOM_ELEMENT || !cur->tag_name)
            break;
        int close = 0;
        if (!strcmp(cur->tag_name, "p") && is_blockish_tag(tag))
            close = 1;
        else if (!strcmp(cur->tag_name, "li") && !strcmp(tag, "li"))
            close = 1;
        else if (!strcmp(cur->tag_name, "option") && !strcmp(tag, "option"))
            close = 1;
        else if ((!strcmp(cur->tag_name, "td") || !strcmp(cur->tag_name, "th")) &&
                 (!strcmp(tag, "td") || !strcmp(tag, "th") || !strcmp(tag, "tr")))
            close = 1;
        else if (!strcmp(cur->tag_name, "tr") && !strcmp(tag, "tr"))
            close = 1;
        if (!close)
            break;
        *current = stack[--(*sp)];
    }
}

struct axw_dom_document *ax_html_parse(const char *html)
{
    if (!html)
        return NULL;
    struct axw_dom_document *doc = axw_dom_document_create();
    if (!doc)
        return NULL;

    /* stack of open elements */
    struct axw_dom_node *stack[64];
    int sp = 0;
    stack[sp++] = doc->root;

    struct axw_dom_node *current = doc->root;
    const char *p = html;
    const char *end = html + strlen(html);

    while (p < end) {
        char c = *p;
        if (c == '<') {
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
                implicit_close(&current, stack, &sp, tag);
                int raw = is_raw_element(tag);
                struct axw_dom_node *elem = axw_dom_node_create(AXW_DOM_ELEMENT, tag);
                if (!elem) break;
                /* Store all attributes from the tag.
                   nameend points just past the tag name, so start there. */
                {
                    char name[64], value[512];
                    const char *ap = nameend;
                    while (ap < tagend) {
                        /* skip whitespace */
                        while (ap < tagend && (*ap == ' ' || *ap == '\t' ||
                                               *ap == '\n' || *ap == '\r'))
                            ap++;
                        if (ap >= tagend)
                            break;
                        /* read attribute name */
                        const char *an = ap;
                        while (ap < tagend && *ap && *ap != ' ' && *ap != '\t' &&
                               *ap != '\n' && *ap != '\r' && *ap != '=' &&
                               *ap != '>')
                            ap++;
                        size_t nlen = (size_t)(ap - an);
                        if (nlen == 0 || nlen >= sizeof(name)) {
                            /* skip one char and try again */
                            ap++;
                            continue;
                        }
                        memcpy(name, an, nlen);
                        name[nlen] = 0;
                        /* lowercase name */
                        for (char *p = name; *p; p++)
                            if (*p >= 'A' && *p <= 'Z') *p += 32;
                        /* skip to value */
                        while (ap < tagend && *ap && *ap != '=' && *ap != '>')
                            ap++;
                        if (ap >= tagend || *ap != '=') {
                            /* boolean attribute without value (e.g. disabled) */
                            axw_dom_set_attribute(elem, name, "");
                            /* advance past delimiter */
                            if (ap < tagend)
                                ap++;
                            continue;
                        }
                        ap++; /* skip '=' */
                        char q = 0;
                        if (ap < tagend && (*ap == '"' || *ap == '\'')) {
                            q = *ap;
                            ap++;
                        }
                        size_t vlen = 0;
                        while (ap < tagend && vlen < sizeof(value) - 1 &&
                               (q ? *ap != q :
                                *ap != ' ' && *ap != '\t' && *ap != '\n' &&
                                *ap != '\r' && *ap != '>')) {
                            if (*ap == '&') {
                                int consumed = entity_decode(ap, value + vlen,
                                                             sizeof(value) - vlen);
                                vlen += strlen(value + vlen);
                                ap += consumed;
                            } else {
                                value[vlen++] = *ap++;
                            }
                        }
                        value[vlen] = 0;
                        axw_dom_set_attribute(elem, name, value);
                        /* Capture inline style for CSS cascade */
                        if (!strcmp(name, "style")) {
                            ax_css_apply_inline_style(elem, value);
                        }
                        if (q) {
                            /* skip closing quote */
                            while (ap < tagend && *ap && *ap != q)
                                ap++;
                            if (ap < tagend)
                                ap++;
                        }
                    }
                }
                axw_dom_append_child(current, elem);

                if (!strcmp(tag, "body"))
                    doc->body = elem;

                if (!strcmp(tag, "head"))
                    doc->head = elem;

                if (!is_void_element(tag)) {
                    /* descend into this element */
                    if (sp < 64) {
                        stack[sp++] = current;
                        current = elem;
                    }
                }
                /* raw elements: skip content until closing tag */
                if (raw) {
                    if (!strcmp(tag, "script")) {
                        /* Capture script content (inline or external src) for execution */
                        char close_tag[80];
                        snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
                        const char *ctag = strstr(tagend, close_tag);
                        if (ctag)
                        {
                            size_t clen = (size_t)(ctag - tagend);
                            elem->script_content = malloc(clen + 1);
                            if (elem->script_content)
                            {
                                memcpy(elem->script_content, tagend, clen);
                                elem->script_content[clen] = 0;
                            }
                        }
                        p = ctag ? ctag + strlen(close_tag) : end;
                        current = (sp > 0) ? stack[sp - 1] : doc->root;
                        sp = (sp > 0) ? sp - 1 : sp;
                        /* Capture external src URL */
                        char srcbuf[1024];
                        if (tag_attr(tagstart, tagend, "src", srcbuf, sizeof(srcbuf)))
                        {
                            elem->script_src = strdup(srcbuf);
                        }
                        continue;
                    }
                    if (!strcmp(tag, "style")) {
                        /* Capture <style> text content and parse CSS rules */
                        char close_tag[80];
                        snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
                        const char *ctag = strstr(tagend, close_tag);
                        if (ctag) {
                            size_t clen = (size_t)(ctag - tagend);
                            char *css_text = malloc(clen + 1);
                            if (css_text) {
                                memcpy(css_text, tagend, clen);
                                css_text[clen] = 0;
                                ax_css_parse_style_element(doc, css_text);
                                free(css_text);
                            }
                        }
                        p = ctag ? ctag + strlen(close_tag) : end;
                        current = (sp > 0) ? stack[sp - 1] : doc->root;
                        sp = (sp > 0) ? sp - 1 : sp;
                        continue;
                    }
                    char close_tag[80];
                    snprintf(close_tag, sizeof(close_tag), "</%s>", tag);
                    const char *ctag = strstr(tagend, close_tag);
                    if (!ctag) break;
                    p = ctag + strlen(close_tag);
                    current = (sp > 0) ? stack[sp - 1] : doc->root;
                    sp = (sp > 0) ? sp - 1 : sp;
                    continue;
                }
                p = tagend;
                continue;
            } else {
                /* closing tag: pop to the matching open element, if any.
                   `current` is the innermost open element; `stack` holds
                   its ancestors with stack[sp-1] being current's parent. */
                if (sp > 1 && current->type == AXW_DOM_ELEMENT && current->tag_name &&
                    !strcmp(current->tag_name, tag)) {
                    current = stack[--sp];
                } else {
                    for (int i = sp - 1; i >= 1; i--) {
                        if (stack[i]->type == AXW_DOM_ELEMENT &&
                            stack[i]->tag_name && !strcmp(stack[i]->tag_name, tag)) {
                            current = stack[i];
                            sp = i;
                            break;
                        }
                    }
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
        if (tlen > 0 && current != doc->root) {
            char *text = malloc(tlen + 1);
            if (text) {
                memcpy(text, start, tlen);
                text[tlen] = 0;
                struct axw_dom_node *tn = axw_dom_node_create(AXW_DOM_TEXT, NULL);
                if (tn) {
                    tn->text = text;
                    axw_dom_append_child(current, tn);
                } else {
                    free(text);
                }
            }
        }
        if (p < end && *p == '&') {
            char dec[8];
            int consumed = entity_decode(p, dec, sizeof(dec));
            struct axw_dom_node *tn = axw_dom_node_create(AXW_DOM_TEXT, NULL);
            if (tn) {
                tn->text = strdup(dec);
                axw_dom_append_child(current, tn);
            }
            p += consumed;
        }
    }

    return doc;
}

void ax_html_free(struct axw_dom_document *doc)
{
    if (!doc)
        return;
    axw_dom_document_free(doc);
}

struct axw_dom_node *ax_html_find_child(struct axw_dom_node *node,
                                        const char *tag)
{
    if (!node)
        return NULL;
    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling)
        if (c->type == AXW_DOM_ELEMENT && c->tag_name && !strcmp(c->tag_name, tag))
            return c;
    return NULL;
}

size_t ax_html_text_content(struct axw_dom_node *node, char *out, size_t cap)
{
    return axw_dom_get_text_content(node, out, cap);
}

int ax_html_is_element(struct axw_dom_node *node, const char *tag)
{
    return node && node->type == AXW_DOM_ELEMENT && node->tag_name &&
           !strcmp(node->tag_name, tag);
}
