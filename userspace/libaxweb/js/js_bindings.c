/*
 * js_bindings.c — QuickJS ↔ libaxweb bridge.
 *
 * Exposes the browser engine to JavaScript:
 *   window, document, Element, Event, fetch, setTimeout/setInterval,
 *   getBoundingClientRect, offsetWidth/Height, etc.
 */

#include "js/js_bindings.h"

#include "dom/dom.h"
#include "html/html.h"
#include "net/net.h"
#include "platform/platform.h"
#include "layout/layout.h"
#include "css/css.h"
#include "paint/paint.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* QuickJS class IDs                                                  */
/* ------------------------------------------------------------------ */

static JSClassID js_dom_element_class_id;
static JSClassID js_dom_node_list_class_id;
static JSClassID js_event_class_id;
static JSClassID js_xhr_class_id;

/* Forward declarations (defined later in the file) */
static JSValue find_handler(struct axw_dom_node *node, const char *type);
static void add_listener(struct axw_dom_node *node, const char *type,
                         JSValue handler);
static void remove_listener(struct axw_dom_node *node, const char *type);

enum {
    JS_DOM_ELEMENT,
    JS_DOM_NODE_LIST,
    JS_DOM_EVENT,
};

/* ------------------------------------------------------------------ */
/* JS object ↔ C DOM node wrapping                                    */
/* ------------------------------------------------------------------ */

/* Finalizer: free the C DOM node when the JS object is collected.
   The DOM document owns the tree, so we only drop the JS-side reference. */
static void js_dom_element_finalizer(JSRuntime *rt, JSValue val)
{
    struct axw_dom_node *node = JS_GetOpaque(val, js_dom_element_class_id);
    if (node) {
        /* Detach from JS side only; the document still owns the node */
        JS_SetOpaque(val, NULL);
    }
}

static JSClassDef js_dom_element_class = {
    "Element",
    .finalizer = js_dom_element_finalizer,
};

static void js_node_list_finalizer(JSRuntime *rt, JSValue val)
{
    struct axw_dom_node **items = JS_GetOpaque(val, js_dom_node_list_class_id);
    if (items) {
        free(items);
        JS_SetOpaque(val, NULL);
    }
}

static JSClassDef js_node_list_class = {
    "NodeList",
    .finalizer = js_node_list_finalizer,
};

static void js_event_finalizer(JSRuntime *rt, JSValue val)
{
    JS_SetOpaque(val, NULL);
}

static JSClassDef js_event_class = {
    "Event",
    .finalizer = js_event_finalizer,
};

/* Forward declaration */
static void js_xhr_finalizer(JSRuntime *rt, JSValue val);

/* Wrap a C DOM node as a JS Element object. The caller retains ownership
   of the C node; the JS object borrows it. */
static JSValue js_wrap_element(JSContext *ctx, struct axw_dom_node *node)
{
    JSValue obj = JS_NewObjectClass(ctx, js_dom_element_class_id);
    if (JS_IsException(obj))
        return obj;
    JS_SetOpaque(obj, node);
    return obj;
}

static struct axw_dom_node *js_get_element(JSContext *ctx, JSValue val)
{
    return JS_GetOpaque(val, js_dom_element_class_id);
}

/* ------------------------------------------------------------------ */
/* DOM element property accessors                                     */
/* ------------------------------------------------------------------ */

static JSValue js_element_get_tag_name(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || !node->tag_name)
        return JS_NewString(ctx, "");
    char upper[64];
    size_t n = strlen(node->tag_name);
    if (n >= sizeof(upper))
        n = sizeof(upper) - 1;
    for (size_t i = 0; i < n; i++) {
        char c = node->tag_name[i];
        upper[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    upper[n] = 0;
    return JS_NewString(ctx, upper);
}

static JSValue js_element_get_id(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || !node->id)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, node->id);
}

static JSValue js_element_set_id(JSContext *ctx, JSValue this_val,
                                 JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "id", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_element_get_class_name(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || !node->class_name)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, node->class_name);
}

static JSValue js_element_set_class_name(JSContext *ctx, JSValue this_val,
                                         JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "class", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.lang — reflects the lang attribute */
static JSValue js_element_get_lang(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    const char *v = axw_dom_get_attribute(node, "lang");
    if (!v)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, v);
}

static JSValue js_element_set_lang(JSContext *ctx, JSValue this_val,
                                   JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "lang", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.children — element-only child list (returned as an array). */
static JSValue js_element_get_children(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    JSValue arr = JS_NewArray(ctx);
    if (!node)
        return arr;
    uint32_t i = 0;
    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling) {
        if (c->type == AXW_DOM_ELEMENT)
            JS_SetPropertyUint32(ctx, arr, i++, js_wrap_element(ctx, c));
    }
    return arr;
}

static void html_buf_append(char *buf, size_t cap, size_t *len,
                            const char *s, size_t slen)
{
    if (*len + slen >= cap)
        slen = cap - 1 - *len;
    if ((int)slen > 0) {
        memcpy(buf + *len, s, slen);
        *len += slen;
    }
    buf[*len] = 0;
}

static void html_buf_append_escaped(char *buf, size_t cap, size_t *len,
                                    const char *s, int attr)
{
    for (; *s; s++) {
        const char *rep = NULL;
        if (*s == '&') rep = "&amp;";
        else if (*s == '<') rep = "&lt;";
        else if (*s == '>') rep = "&gt;";
        else if (attr && *s == '"') rep = "&quot;";
        if (rep) {
            html_buf_append(buf, cap, len, rep, strlen(rep));
        } else {
            html_buf_append(buf, cap, len, s, 1);
        }
    }
}

static void html_serialize_children(struct axw_dom_node *node, char *buf,
                                    size_t cap, size_t *len)
{
    if (!node)
        return;
    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling) {
        if (c->type == AXW_DOM_TEXT) {
            if (c->text)
                html_buf_append_escaped(buf, cap, len, c->text, 0);
            continue;
        }
        if (c->type != AXW_DOM_ELEMENT || !c->tag_name)
            continue;
        html_buf_append(buf, cap, len, "<", 1);
        html_buf_append(buf, cap, len, c->tag_name, strlen(c->tag_name));
        for (struct axw_dom_attr *a = c->attributes; a; a = a->next) {
            html_buf_append(buf, cap, len, " ", 1);
            html_buf_append(buf, cap, len, a->name, strlen(a->name));
            html_buf_append(buf, cap, len, "=\"", 2);
            if (a->value)
                html_buf_append_escaped(buf, cap, len, a->value, 1);
            html_buf_append(buf, cap, len, "\"", 1);
        }
        html_buf_append(buf, cap, len, ">", 1);
        if (!strcmp(c->tag_name, "br") || !strcmp(c->tag_name, "hr") ||
            !strcmp(c->tag_name, "img") || !strcmp(c->tag_name, "input") ||
            !strcmp(c->tag_name, "meta") || !strcmp(c->tag_name, "link"))
            continue;
        html_serialize_children(c, buf, cap, len);
        html_buf_append(buf, cap, len, "</", 2);
        html_buf_append(buf, cap, len, c->tag_name, strlen(c->tag_name));
        html_buf_append(buf, cap, len, ">", 1);
    }
}

static JSValue js_element_get_inner_html(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    char buf[4096];
    buf[0] = 0;
    size_t len = 0;
    html_serialize_children(node, buf, sizeof(buf), &len);
    return JS_NewStringLen(ctx, buf, len);
}

static JSValue js_element_set_inner_html(JSContext *ctx, JSValue this_val,
                                         JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    /* Parse the markup as a fragment and move its nodes into `node`. */
    struct axw_dom_document *frag = ax_html_parse(s);
    JS_FreeCString(ctx, s);
    if (!frag)
        return JS_UNDEFINED;
    axw_dom_clear_children(node);
    struct axw_dom_node *c = frag->root->first_child;
    while (c) {
        struct axw_dom_node *next = c->next_sibling;
        axw_dom_remove_child(frag->root, c);
        axw_dom_append_child(node, c);
        c = next;
    }
    axw_dom_document_free(frag);
    return JS_UNDEFINED;
}

static JSValue js_element_get_text_content(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    char buf[4096];
    size_t n = axw_dom_get_text_content(node, buf, sizeof(buf));
    return JS_NewStringLen(ctx, buf, n);
}

static JSValue js_element_set_text_content(JSContext *ctx, JSValue this_val,
                                           JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_text_content(node, s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.src getter/setter — reads/writes the src attribute.
   When set on a <script> element, fetches and executes the external script. */
static JSValue js_element_get_src(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    const char *v = axw_dom_get_attribute(node, "src");
    if (!v)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, v);
}

static JSValue js_element_set_src(JSContext *ctx, JSValue this_val,
                                  JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "src", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.disabled — reflects the disabled attribute */
static JSValue js_element_get_disabled(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_FALSE;
    return axw_dom_get_attribute(node, "disabled") ? JS_TRUE : JS_FALSE;
}

static JSValue js_element_set_disabled(JSContext *ctx, JSValue this_val,
                                       JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    if (JS_ToBool(ctx, val)) {
        axw_dom_set_attribute(node, "disabled", "disabled");
    } else {
        axw_dom_remove_attribute(node, "disabled");
    }
    return JS_UNDEFINED;
}

/* element.type — reflects the type attribute */
static JSValue js_element_get_type(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    const char *v = axw_dom_get_attribute(node, "type");
    if (!v)
        return JS_NewString(ctx, "button");
    return JS_NewString(ctx, v);
}

static JSValue js_element_set_type(JSContext *ctx, JSValue this_val,
                                   JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "type", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.value — reflects the value attribute */
static JSValue js_element_get_value(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewString(ctx, "");
    const char *v = axw_dom_get_attribute(node, "value");
    if (!v)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, v);
}

static JSValue js_element_set_value(JSContext *ctx, JSValue this_val,
                                    JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    const char *s = JS_ToCString(ctx, val);
    if (!s)
        return JS_EXCEPTION;
    axw_dom_set_attribute(node, "value", s);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* element.onclick — registers/removes a click event listener */
static JSValue js_element_get_onclick(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NULL;
    JSValue handler = find_handler(node, "click");
    return JS_IsNull(handler) ? JS_NULL : JS_DupValue(ctx, handler);
}

static JSValue js_element_set_onclick(JSContext *ctx, JSValue this_val,
                                      JSValue val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_EXCEPTION;
    remove_listener(node, "click");
    if (!JS_IsUndefined(val) && !JS_IsNull(val) && JS_IsFunction(ctx, val)) {
        add_listener(node, "click", JS_DupValue(ctx, val));
    }
    return JS_UNDEFINED;
}

static JSValue js_element_get_attribute(JSContext *ctx, JSValue this_val,
                                        int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 1)
        return JS_NewString(ctx, "");
    const char *name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_NewString(ctx, "");
    const char *value = axw_dom_get_attribute(node, name);
    JS_FreeCString(ctx, name);
    if (!value)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, value);
}

static JSValue js_element_set_attribute(JSContext *ctx, JSValue this_val,
                                        int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 2)
        return JS_EXCEPTION;
    const char *name = JS_ToCString(ctx, argv[0]);
    const char *value = JS_ToCString(ctx, argv[1]);
    if (!name || !value) {
        JS_FreeCString(ctx, name);
        JS_FreeCString(ctx, value);
        return JS_EXCEPTION;
    }
    axw_dom_set_attribute(node, name, value);
    JS_FreeCString(ctx, name);
    JS_FreeCString(ctx, value);
    return JS_UNDEFINED;
}

static JSValue js_element_remove_attribute(JSContext *ctx, JSValue this_val,
                                           int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 1)
        return JS_EXCEPTION;
    const char *name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    axw_dom_remove_attribute(node, name);
    JS_FreeCString(ctx, name);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* DOM element methods                                                */
/* ------------------------------------------------------------------ */

static JSValue js_element_append_child(JSContext *ctx, JSValue this_val,
                                       int argc, JSValue *argv)
{
    struct axw_dom_node *parent = js_get_element(ctx, this_val);
    if (!parent || argc < 1)
        return JS_EXCEPTION;
    struct axw_dom_node *child = js_get_element(ctx, argv[0]);
    if (!child)
        return JS_EXCEPTION;
    axw_dom_append_child(parent, child);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_element_remove_child(JSContext *ctx, JSValue this_val,
                                       int argc, JSValue *argv)
{
    struct axw_dom_node *parent = js_get_element(ctx, this_val);
    if (!parent || argc < 1)
        return JS_EXCEPTION;
    struct axw_dom_node *child = js_get_element(ctx, argv[0]);
    if (!child)
        return JS_EXCEPTION;
    axw_dom_remove_child(parent, child);
    return JS_UNDEFINED;
}

/* element.prepend(...nodesOrStrings) — insert at the start of the children. */
static JSValue js_element_prepend(JSContext *ctx, JSValue this_val,
                                  int argc, JSValue *argv)
{
    struct axw_dom_node *parent = js_get_element(ctx, this_val);
    if (!parent)
        return JS_EXCEPTION;
    struct axw_dom_node *ref = parent->first_child;
    for (int i = 0; i < argc; i++) {
        struct axw_dom_node *child = js_get_element(ctx, argv[i]);
        if (child) {
            axw_dom_insert_before(parent, child, ref);
            continue;
        }
        if (JS_IsString(argv[i])) {
            const char *s = JS_ToCString(ctx, argv[i]);
            if (!s)
                return JS_EXCEPTION;
            struct axw_dom_node *tn = axw_dom_node_create(AXW_DOM_TEXT, NULL);
            if (tn) {
                tn->text = strdup(s);
                if (tn->text)
                    axw_dom_insert_before(parent, tn, ref);
                else
                    free(tn);
            }
            JS_FreeCString(ctx, s);
        }
    }
    return JS_UNDEFINED;
}

/* element.insertAdjacentHTML(position, text) */
static JSValue js_element_insert_adjacent_html(JSContext *ctx,
                                               JSValue this_val,
                                               int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 2)
        return JS_EXCEPTION;
    const char *pos = JS_ToCString(ctx, argv[0]);
    const char *html = JS_ToCString(ctx, argv[1]);
    if (!pos || !html) {
        JS_FreeCString(ctx, pos);
        JS_FreeCString(ctx, html);
        return JS_EXCEPTION;
    }

    struct axw_dom_node *parent = NULL;
    struct axw_dom_node *before = NULL;
    if (!strcmp(pos, "beforebegin")) {
        parent = node->parent;
        before = node;
    } else if (!strcmp(pos, "afterbegin")) {
        parent = node;
        before = node->first_child;
    } else if (!strcmp(pos, "beforeend")) {
        parent = node;
        before = NULL;
    } else if (!strcmp(pos, "afterend")) {
        parent = node->parent;
        before = node->next_sibling;
    } else {
        JS_FreeCString(ctx, pos);
        JS_FreeCString(ctx, html);
        return JS_ThrowSyntaxError(ctx, "invalid insertAdjacentHTML position");
    }
    JS_FreeCString(ctx, pos);
    if (!parent) {
        JS_FreeCString(ctx, html);
        return JS_UNDEFINED;
    }

    struct axw_dom_document *frag = ax_html_parse(html);
    JS_FreeCString(ctx, html);
    if (!frag)
        return JS_UNDEFINED;
    struct axw_dom_node *c = frag->root->first_child;
    while (c) {
        struct axw_dom_node *next = c->next_sibling;
        axw_dom_remove_child(frag->root, c);
        axw_dom_insert_before(parent, c, before);
        c = next;
    }
    axw_dom_document_free(frag);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* Document methods                                                   */
/* ------------------------------------------------------------------ */

static JSValue js_document_create_element(JSContext *ctx, JSValue this_val,
                                          int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_EXCEPTION;
    const char *tag = JS_ToCString(ctx, argv[0]);
    if (!tag)
        return JS_EXCEPTION;
    struct axw_dom_node *node = axw_dom_node_create(AXW_DOM_ELEMENT, tag);
    JS_FreeCString(ctx, tag);
    if (!node)
        return JS_EXCEPTION;
    /* Detached until the caller inserts it via appendChild(). */
    return js_wrap_element(ctx, node);
}

static JSValue js_document_get_element_by_id(JSContext *ctx, JSValue this_val,
                                             int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_NULL;
    const char *id = JS_ToCString(ctx, argv[0]);
    if (!id)
        return JS_NULL;
    struct axw_dom_node *node = axw_dom_get_element_by_id(engine->doc->root, id);
    JS_FreeCString(ctx, id);
    if (!node)
        return JS_NULL;
    return js_wrap_element(ctx, node);
}

static JSValue js_document_get_elements_by_tag_name(JSContext *ctx,
                                                    JSValue this_val,
                                                    int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_NULL;
    const char *tag = JS_ToCString(ctx, argv[0]);
    if (!tag)
        return JS_NULL;
    struct axw_dom_node *results[64];
    int n = axw_dom_get_elements_by_tag_name(engine->doc->root, tag,
                                             results, 64);
    JS_FreeCString(ctx, tag);

    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < n; i++)
        JS_SetPropertyUint32(ctx, arr, i, js_wrap_element(ctx, results[i]));
    return arr;
}

static JSValue js_document_get_body(JSContext *ctx, JSValue this_val)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || !engine->doc->body)
        return JS_NULL;
    return js_wrap_element(ctx, engine->doc->body);
}

static JSValue js_document_get_document_element(JSContext *ctx, JSValue this_val)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || !engine->doc->root)
        return JS_NULL;
    return js_wrap_element(ctx, engine->doc->root);
}

static JSValue js_document_get_head(JSContext *ctx, JSValue this_val)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || !engine->doc->head)
        return JS_NULL;
    return js_wrap_element(ctx, engine->doc->head);
}

static JSValue js_document_get_ready_state(JSContext *ctx, JSValue this_val)
{
    (void)ctx; (void)this_val;
    return JS_NewString(ctx, "complete");
}

static JSValue js_document_get_elements_by_class_name(JSContext *ctx,
                                                      JSValue this_val,
                                                      int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_NewArray(ctx);
    const char *cls = JS_ToCString(ctx, argv[0]);
    if (!cls)
        return JS_NewArray(ctx);
    struct axw_dom_node *results[64];
    int n = axw_dom_get_elements_by_class_name(engine->doc->root, cls,
                                               results, 64);
    JS_FreeCString(ctx, cls);
    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < n; i++)
        JS_SetPropertyUint32(ctx, arr, i, js_wrap_element(ctx, results[i]));
    return arr;
}

/* ------------------------------------------------------------------ */
/* Simple CSS selector matching                                       */
/* Supports: tag, #id, .class, and simple combos like div#id.class    */
/* ------------------------------------------------------------------ */

static int selector_match_tag(const char *sel, const char *tag)
{
    size_t n = strlen(sel);
    return tag && n > 0 && strncmp(sel, tag, n) == 0 && tag[n] == 0;
}

static int selector_match_id_part(const char *start, size_t len,
                                  struct axw_dom_node *node)
{
    if (!node || !node->id)
        return 0;
    return strlen(node->id) == len && strncmp(node->id, start, len) == 0;
}

static int selector_match_class_part(const char *start, size_t len,
                                     struct axw_dom_node *node)
{
    if (!node || !node->class_name)
        return 0;
    const char *p = node->class_name;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            p++;
        if ((size_t)(p - s) == len && strncmp(s, start, len) == 0)
            return 1;
    }
    return 0;
}

/* Check if a single simple selector (no combinators) matches a node. */
static int selector_matches(const char *sel, struct axw_dom_node *node)
{
    if (!sel || !sel[0] || !node || node->type != AXW_DOM_ELEMENT)
        return 0;

    /* Parse a sequence of simple selectors: [tag][#id][.class]* */
    const char *p = sel;
    while (*p) {
        if (*p == '#') {
            p++;
            const char *start = p;
            while (*p && *p != '.' && *p != '#') p++;
            if (p == start ||
                !selector_match_id_part(start, (size_t)(p - start), node))
                return 0;
        } else if (*p == '.') {
            p++;
            const char *start = p;
            while (*p && *p != '.' && *p != '#') p++;
            if (p == start ||
                !selector_match_class_part(start, (size_t)(p - start), node))
                return 0;
        } else {
            const char *start = p;
            while (*p && *p != '.' && *p != '#') p++;
            size_t nlen = (size_t)(p - start);
            if (nlen == 0 || nlen >= 64)
                return 0;
            char tagbuf[64];
            memcpy(tagbuf, start, nlen);
            tagbuf[nlen] = 0;
            for (char *q = tagbuf; *q; q++)
                if (*q >= 'A' && *q <= 'Z') *q += 32;
            if (!(tagbuf[0] == '*' && tagbuf[1] == 0) &&
                !selector_match_tag(tagbuf, node->tag_name))
                return 0;
        }
    }
    return 1;
}

/* Collect all descendants matching `sel` into `out` (max `max`). Returns count. */
static int selector_query_all(struct axw_dom_node *root, const char *sel,
                              struct axw_dom_node **out, int max)
{
    if (!root || !sel || !out || max <= 0)
        return 0;
    int count = 0;

    if (root->type == AXW_DOM_ELEMENT && selector_matches(sel, root)) {
        if (count < max) out[count++] = root;
    }

    for (struct axw_dom_node *c = root->first_child; c && count < max;
         c = c->next_sibling) {
        count += selector_query_all(c, sel, out + count, max - count);
    }
    return count;
}

/* querySelector: return first matching descendant, or NULL. */
static struct axw_dom_node *selector_query_first(struct axw_dom_node *root,
                                                  const char *sel)
{
    if (!root || !sel) return NULL;
    if (root->type == AXW_DOM_ELEMENT && selector_matches(sel, root))
        return root;
    for (struct axw_dom_node *c = root->first_child; c; c = c->next_sibling) {
        struct axw_dom_node *found = selector_query_first(c, sel);
        if (found) return found;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* querySelector / querySelectorAll                                   */
/* ------------------------------------------------------------------ */

static JSValue js_document_query_selector(JSContext *ctx, JSValue this_val,
                                          int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_NULL;
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel)
        return JS_NULL;
    struct axw_dom_node *found = selector_query_first(engine->doc->root, sel);
    JS_FreeCString(ctx, sel);
    if (!found)
        return JS_NULL;
    return js_wrap_element(ctx, found);
}

static JSValue js_document_query_selector_all(JSContext *ctx, JSValue this_val,
                                              int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 1)
        return JS_NewArray(ctx);
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel)
        return JS_NewArray(ctx);
    struct axw_dom_node *results[64];
    int n = selector_query_all(engine->doc->root, sel, results, 64);
    JS_FreeCString(ctx, sel);
    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < n; i++)
        JS_SetPropertyUint32(ctx, arr, i, js_wrap_element(ctx, results[i]));
    return arr;
}

static JSValue js_element_query_selector(JSContext *ctx, JSValue this_val,
                                         int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 1)
        return JS_NULL;
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel)
        return JS_NULL;
    struct axw_dom_node *found = selector_query_first(node, sel);
    JS_FreeCString(ctx, sel);
    if (!found)
        return JS_NULL;
    return js_wrap_element(ctx, found);
}

static JSValue js_element_query_selector_all(JSContext *ctx, JSValue this_val,
                                             int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 1)
        return JS_NewArray(ctx);
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel)
        return JS_NewArray(ctx);
    struct axw_dom_node *results[64];
    int n = selector_query_all(node, sel, results, 64);
    JS_FreeCString(ctx, sel);
    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < n; i++)
        JS_SetPropertyUint32(ctx, arr, i, js_wrap_element(ctx, results[i]));
    return arr;
}

/* ------------------------------------------------------------------ */
/* XMLHttpRequest                                                     */
/* ------------------------------------------------------------------ */

struct axw_xhr {
    int ready_state;     /* 0=UNSENT, 1=OPENED, 2=HEADERS_RECEIVED, 3=LOADING, 4=DONE */
    int status;
    char *response_text;
    char *method;
    char *url;
    JSValue onreadystatechange; /* JS function (rooted) */
    struct axw_xhr *next;
};

static struct axw_xhr *g_xhr_list = NULL;

static JSValue js_xhr_create(JSContext *ctx, JSValue this_val,
                             int argc, JSValue *argv)
{
    (void)this_val; (void)argc; (void)argv;
    struct axw_xhr *xhr = calloc(1, sizeof(*xhr));
    if (!xhr)
        return JS_ThrowOutOfMemory(ctx);
    xhr->ready_state = 0;
    xhr->status = 0;
    xhr->response_text = NULL;
    xhr->method = NULL;
    xhr->url = NULL;
    xhr->onreadystatechange = JS_UNDEFINED;
    xhr->next = g_xhr_list;
    g_xhr_list = xhr;

    JSValue obj = JS_NewObjectClass(ctx, js_xhr_class_id);
    if (JS_IsException(obj)) {
        g_xhr_list = xhr->next;
        free(xhr);
        return obj;
    }
    /* Store the xhr pointer as opaque */
    JS_SetOpaque(obj, xhr);
    return obj;
}

static void js_xhr_finalizer(JSRuntime *rt, JSValue val)
{
    struct axw_xhr *xhr = JS_GetOpaque(val, js_xhr_class_id);
    (void)rt;
    if (xhr) {
        /* Unlink from global list */
        struct axw_xhr **pp = &g_xhr_list;
        while (*pp) {
            if (*pp == xhr) {
                *pp = xhr->next;
                break;
            }
            pp = &(*pp)->next;
        }
        free(xhr->response_text);
        free(xhr->method);
        free(xhr->url);
        free(xhr);
    }
}

static JSClassDef js_xhr_class = {
    "XMLHttpRequest",
    .finalizer = js_xhr_finalizer,
};

static JSValue js_xhr_open(JSContext *ctx, JSValue this_val,
                           int argc, JSValue *argv)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr || argc < 2)
        return JS_EXCEPTION;
    const char *method = JS_ToCString(ctx, argv[0]);
    const char *url = JS_ToCString(ctx, argv[1]);
    if (!method || !url) {
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, url);
        return JS_EXCEPTION;
    }
    free(xhr->method);
    free(xhr->url);
    xhr->method = strdup(method);
    xhr->url = strdup(url);
    xhr->ready_state = 1; /* OPENED */
    JS_FreeCString(ctx, method);
    JS_FreeCString(ctx, url);
    return JS_UNDEFINED;
}

static JSValue js_xhr_send(JSContext *ctx, JSValue this_val,
                           int argc, JSValue *argv)
{
    (void)argc; (void)argv;
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr || !xhr->url)
        return JS_EXCEPTION;

    char body[512 * 1024];
    int r = ax_net_fetch(xhr->url, body, sizeof(body));
    xhr->ready_state = 4; /* DONE */
    if (r == 0) {
        xhr->status = 200;
        free(xhr->response_text);
        xhr->response_text = strdup(body);
    } else {
        xhr->status = 0;
        free(xhr->response_text);
        xhr->response_text = strdup("");
    }

    /* Fire onreadystatechange */
    if (!JS_IsUndefined(xhr->onreadystatechange) &&
        JS_IsFunction(ctx, xhr->onreadystatechange)) {
        JSValue args[1] = { JS_UNDEFINED };
        JS_Call(ctx, xhr->onreadystatechange, JS_NULL, 1, args);
    }
    return JS_UNDEFINED;
}

static JSValue js_xhr_get_ready_state(JSContext *ctx, JSValue this_val)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr)
        return JS_NewInt32(ctx, 0);
    return JS_NewInt32(ctx, xhr->ready_state);
}

static JSValue js_xhr_get_status(JSContext *ctx, JSValue this_val)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr)
        return JS_NewInt32(ctx, 0);
    return JS_NewInt32(ctx, xhr->status);
}

static JSValue js_xhr_get_response_text(JSContext *ctx, JSValue this_val)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr || !xhr->response_text)
        return JS_NewString(ctx, "");
    return JS_NewString(ctx, xhr->response_text);
}

static JSValue js_xhr_set_onreadystatechange(JSContext *ctx, JSValue this_val,
                                              JSValue val)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr)
        return JS_EXCEPTION;
    JS_FreeValue(ctx, xhr->onreadystatechange);
    xhr->onreadystatechange = JS_DupValue(ctx, val);
    return JS_UNDEFINED;
}

static JSValue js_xhr_get_onreadystatechange(JSContext *ctx, JSValue this_val)
{
    struct axw_xhr *xhr = JS_GetOpaque(this_val, js_xhr_class_id);
    if (!xhr)
        return JS_UNDEFINED;
    return JS_DupValue(ctx, xhr->onreadystatechange);
}

/* ------------------------------------------------------------------ */
/* classList working implementation                                   */
/* ------------------------------------------------------------------ */

static JSValue js_element_class_list_add(JSContext *ctx, JSValueConst this_val,
                                         int argc, JSValueConst *argv,
                                         int magic, JSValue *func_data)
{
    (void)this_val; (void)magic;
    struct axw_dom_node *node = func_data ? js_get_element(ctx, func_data[0]) : NULL;
    if (!node || argc < 1)
        return JS_UNDEFINED;
    const char *cls = JS_ToCString(ctx, argv[0]);
    if (!cls)
        return JS_UNDEFINED;
    const char *cur = axw_dom_get_attribute(node, "class");
    int has = 0;
    if (cur) {
        const char *p = cur;
        while (*p) {
            while (*p == ' ') p++;
            const char *start = p;
            while (*p && *p != ' ') p++;
            size_t len = (size_t)(p - start);
            if (len == strlen(cls) && strncmp(start, cls, len) == 0) {
                has = 1;
                break;
            }
        }
    }
    if (!has) {
        char buf[1024];
        if (cur)
            snprintf(buf, sizeof(buf), "%s %s", cur, cls);
        else
            snprintf(buf, sizeof(buf), "%s", cls);
        axw_dom_set_attribute(node, "class", buf);
    }
    JS_FreeCString(ctx, cls);
    return JS_UNDEFINED;
}

static JSValue js_element_class_list_remove(JSContext *ctx, JSValueConst this_val,
                                            int argc, JSValueConst *argv,
                                            int magic, JSValue *func_data)
{
    (void)this_val; (void)magic;
    struct axw_dom_node *node = func_data ? js_get_element(ctx, func_data[0]) : NULL;
    if (!node || argc < 1)
        return JS_UNDEFINED;
    const char *cls = JS_ToCString(ctx, argv[0]);
    if (!cls)
        return JS_UNDEFINED;
    const char *cur = axw_dom_get_attribute(node, "class");
    if (cur) {
        char buf[1024] = {0};
        int first = 1;
        const char *p = cur;
        while (*p) {
            while (*p == ' ') p++;
            const char *start = p;
            while (*p && *p != ' ') p++;
            size_t len = (size_t)(p - start);
            if (!(len == strlen(cls) && strncmp(start, cls, len) == 0)) {
                if (!first) strncat(buf, " ", sizeof(buf) - strlen(buf) - 1);
                strncat(buf, start, sizeof(buf) - strlen(buf) - 1);
                first = 0;
            }
        }
        axw_dom_set_attribute(node, "class", buf);
    }
    JS_FreeCString(ctx, cls);
    return JS_UNDEFINED;
}

static JSValue js_element_class_list_contains(JSContext *ctx, JSValueConst this_val,
                                              int argc, JSValueConst *argv,
                                              int magic, JSValue *func_data)
{
    (void)this_val; (void)magic;
    struct axw_dom_node *node = func_data ? js_get_element(ctx, func_data[0]) : NULL;
    if (!node || argc < 1)
        return JS_FALSE;
    const char *cls = JS_ToCString(ctx, argv[0]);
    if (!cls)
        return JS_FALSE;
    const char *cur = axw_dom_get_attribute(node, "class");
    int has = 0;
    if (cur) {
        const char *p = cur;
        while (*p) {
            while (*p == ' ') p++;
            const char *start = p;
            while (*p && *p != ' ') p++;
            size_t len = (size_t)(p - start);
            if (len == strlen(cls) && strncmp(start, cls, len) == 0) {
                has = 1;
                break;
            }
        }
    }
    JS_FreeCString(ctx, cls);
    return JS_NewBool(ctx, has);
}

static JSValue js_window_add_event_listener(JSContext *ctx, JSValue this_val,
                                            int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    JSValue handler = argv[1];
    if (!type || !JS_IsFunction(ctx, handler)) {
        JS_FreeCString(ctx, type);
        return JS_EXCEPTION;
    }
    /* Window events are stored on the document root node */
    remove_listener(engine->doc->root, type);
    add_listener(engine->doc->root, type, JS_DupValue(ctx, handler));
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_window_remove_event_listener(JSContext *ctx, JSValue this_val,
                                               int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type)
        return JS_EXCEPTION;
    remove_listener(engine->doc->root, type);
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_window_dispatch_event(JSContext *ctx, JSValue this_val,
                                        int argc, JSValue *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_TRUE;
}

static JSValue js_document_add_event_listener(JSContext *ctx, JSValue this_val,
                                              int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    JSValue handler = argv[1];
    if (!type || !JS_IsFunction(ctx, handler)) {
        JS_FreeCString(ctx, type);
        return JS_EXCEPTION;
    }
    remove_listener(engine->doc->root, type);
    add_listener(engine->doc->root, type, JS_DupValue(ctx, handler));
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_document_remove_event_listener(JSContext *ctx, JSValue this_val,
                                                 int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->doc || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type)
        return JS_EXCEPTION;
    remove_listener(engine->doc->root, type);
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_document_dispatch_event(JSContext *ctx, JSValue this_val,
                                          int argc, JSValue *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_TRUE;
}

/* ------------------------------------------------------------------ */
/* requestAnimationFrame / cancelAnimationFrame                       */
/* ------------------------------------------------------------------ */

static JSValue js_window_request_animation_frame(JSContext *ctx, JSValue this_val,
                                                 int argc, JSValue *argv)
{
    /* Stub: invoke the callback immediately via a timer-like path.
       Return a dummy request id. */
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_NewInt32(ctx, 0);
}

static JSValue js_window_cancel_animation_frame(JSContext *ctx, JSValue this_val,
                                                int argc, JSValue *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* matchMedia                                                         */
/* ------------------------------------------------------------------ */

static JSValue js_window_match_media(JSContext *ctx, JSValue this_val,
                                     int argc, JSValue *argv)
{
    /* Stub: return a MediaQueryList with matches=false */
    (void)argc; (void)argv;
    JSValue mql = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, mql, "matches", JS_FALSE);
    JS_SetPropertyStr(ctx, mql, "media", JS_DupValue(ctx, this_val));
    return mql;
}

/* ------------------------------------------------------------------ */
/* Element classList / scrollIntoView / matches                       */
/* ------------------------------------------------------------------ */

static JSValue js_element_scroll_into_view(JSContext *ctx, JSValue this_val,
                                           int argc, JSValue *argv)
{
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_UNDEFINED;
}

static JSValue js_element_matches(JSContext *ctx, JSValue this_val,
                                  int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 1)
        return JS_FALSE;
    const char *sel = JS_ToCString(ctx, argv[0]);
    if (!sel)
        return JS_FALSE;
    int ok = selector_matches(sel, node);
    JS_FreeCString(ctx, sel);
    return JS_NewBool(ctx, ok);
}

/* element.webkitRequestFullScreen() — no-op stub for fullscreen API */
static JSValue js_element_webkit_request_fullscreen(JSContext *ctx,
                                                    JSValue this_val,
                                                    int argc, JSValue *argv)
{
    (void)argc; (void)argv;
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* Geometry helpers                                                   */
/* ------------------------------------------------------------------ */

static struct axw_box *find_box_rec(struct axw_box *box,
                                    struct axw_dom_node *node);

/* Walk layout boxes to find the box whose DOM node matches `node`. */
static struct axw_box *find_box_for_node(struct axw_layout *layout,
                                         struct axw_dom_node *node)
{
    if (!layout || !node)
        return NULL;
    for (struct axw_box *b = layout->root->first_child; b; b = b->next_sibling) {
        struct axw_box *found = find_box_rec(b, node);
        if (found)
            return found;
    }
    return NULL;
}

static struct axw_box *find_box_rec(struct axw_box *box,
                                    struct axw_dom_node *node)
{
    if (!box)
        return NULL;
    if (box->node == node)
        return box;
    for (struct axw_box *c = box->first_child; c; c = c->next_sibling) {
        struct axw_box *found = find_box_rec(c, node);
        if (found)
            return found;
    }
    return NULL;
}

/* element.getBoundingClientRect() -> {x, y, width, height} */
static JSValue js_element_get_bounding_client_rect(JSContext *ctx,
                                                   JSValue this_val,
                                                   int argc, JSValue *argv)
{
    (void)argc; (void)argv;
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewObject(ctx);
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->layout)
        return JS_NewObject(ctx);

    struct axw_box *box = find_box_for_node(engine->layout, node);
    if (!box)
        return JS_NewObject(ctx);

    JSValue obj = JS_NewObject(ctx);
    int vx = box->x + engine->view_left;
    int vy = box->y + engine->view_top - engine->scroll_y;
    JS_SetPropertyStr(ctx, obj, "x", JS_NewInt32(ctx, vx));
    JS_SetPropertyStr(ctx, obj, "y", JS_NewInt32(ctx, vy));
    JS_SetPropertyStr(ctx, obj, "width", JS_NewInt32(ctx, box->w));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewInt32(ctx, box->h));
    JS_SetPropertyStr(ctx, obj, "left", JS_NewInt32(ctx, vx));
    JS_SetPropertyStr(ctx, obj, "top", JS_NewInt32(ctx, vy));
    JS_SetPropertyStr(ctx, obj, "right", JS_NewInt32(ctx, vx + box->w));
    JS_SetPropertyStr(ctx, obj, "bottom", JS_NewInt32(ctx, vy + box->h));
    return obj;
}

/* element.offsetWidth / offsetHeight */
static JSValue js_element_get_offset_width(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewInt32(ctx, 0);
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->layout)
        return JS_NewInt32(ctx, 0);
    struct axw_box *box = find_box_for_node(engine->layout, node);
    return box ? JS_NewInt32(ctx, box->w) : JS_NewInt32(ctx, 0);
}

static JSValue js_element_get_offset_height(JSContext *ctx, JSValue this_val)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node)
        return JS_NewInt32(ctx, 0);
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->layout)
        return JS_NewInt32(ctx, 0);
    struct axw_box *box = find_box_for_node(engine->layout, node);
    return box ? JS_NewInt32(ctx, box->h) : JS_NewInt32(ctx, 0);
}

/* element.classList getter — returns a minimal {add, remove, contains} object */
static JSValue js_element_get_class_list(JSContext *ctx, JSValue this_val)
{
    JSValue cl = JS_NewObject(ctx);
    JSValue data[1] = { this_val };
    JS_SetPropertyStr(ctx, cl, "add",
        JS_NewCFunctionData(ctx, js_element_class_list_add, 1, 0, 1, data));
    JS_SetPropertyStr(ctx, cl, "remove",
        JS_NewCFunctionData(ctx, js_element_class_list_remove, 1, 0, 1, data));
    JS_SetPropertyStr(ctx, cl, "contains",
        JS_NewCFunctionData(ctx, js_element_class_list_contains, 1, 0, 1, data));
    return cl;
}

/* ------------------------------------------------------------------ */
/* Event handling                                                     */
/* ------------------------------------------------------------------ */

/* Event listener stored on a C DOM node. */
struct axw_event_listener {
    char *type;
    JSValue handler;      /* JS function object */
    struct axw_event_listener *next;
};

static void event_listener_free(struct axw_event_listener *l)
{
    if (!l)
        return;
    free(l->type);
    free(l);
}

/* Find a listener by type on a node. */
static struct axw_event_listener *find_listener(struct axw_dom_node *node,
                                                const char *type)
{
    /* We store listeners on the node via a side table keyed by node pointer.
       For simplicity, we keep a global list. */
    return NULL; /* implemented below with a global list */
}

/* Global listener list (node, type, handler) */
struct axw_listener_entry {
    struct axw_dom_node *node;
    char *type;
    JSValue handler;
    struct axw_listener_entry *next;
};

static struct axw_listener_entry *g_listeners = NULL;
static JSContext *g_listener_ctx = NULL;

static void add_listener(struct axw_dom_node *node, const char *type,
                         JSValue handler)
{
    struct axw_listener_entry *e = calloc(1, sizeof(*e));
    if (!e) {
        if (g_listener_ctx)
            JS_FreeValue(g_listener_ctx, handler);
        return;
    }
    e->node = node;
    e->type = strdup(type);
    e->handler = handler;
    e->next = g_listeners;
    g_listeners = e;
}

static void remove_listener(struct axw_dom_node *node, const char *type)
{
    struct axw_listener_entry **pp = &g_listeners;
    while (*pp) {
        if ((*pp)->node == node && !strcmp((*pp)->type, type)) {
            struct axw_listener_entry *e = *pp;
            *pp = e->next;
            if (g_listener_ctx)
                JS_FreeValue(g_listener_ctx, e->handler);
            free(e->type);
            free(e);
            return;
        }
        pp = &(*pp)->next;
    }
}

/* Drop all listeners (freeing their JS references). */
static void clear_all_listeners(void)
{
    struct axw_listener_entry *e = g_listeners;
    g_listeners = NULL;
    while (e) {
        struct axw_listener_entry *next = e->next;
        if (g_listener_ctx)
            JS_FreeValue(g_listener_ctx, e->handler);
        free(e->type);
        free(e);
        e = next;
    }
}

/* Remove listeners attached to `node` or any of its descendants. */
static void remove_listeners_in_tree(struct axw_dom_node *node)
{
    if (!node)
        return;
    /* Remove listeners registered on this exact node. */
    struct axw_listener_entry **pp = &g_listeners;
    while (*pp) {
        if ((*pp)->node == node) {
            struct axw_listener_entry *e = *pp;
            *pp = e->next;
            if (g_listener_ctx)
                JS_FreeValue(g_listener_ctx, e->handler);
            free(e->type);
            free(e);
        } else {
            pp = &(*pp)->next;
        }
    }
    for (struct axw_dom_node *c = node->first_child; c; c = c->next_sibling)
        remove_listeners_in_tree(c);
}

static JSValue find_handler(struct axw_dom_node *node, const char *type)
{
    for (struct axw_listener_entry *e = g_listeners; e; e = e->next) {
        if (e->node == node && !strcmp(e->type, type))
            return e->handler;
    }
    return JS_NULL;
}

/* Log and free any pending JS exception. */
static void js_report_exception(JSContext *ctx)
{
    if (!ctx)
        return;
    JSValue err = JS_GetException(ctx);
    const char *msg = JS_ToCString(ctx, err);
    aw_log("JS error: %s\n", msg ? msg : "unknown");
    JS_FreeCString(ctx, msg);
    JS_FreeValue(ctx, err);
}

/* Invoke a JS handler, ignoring its return value but reporting exceptions. */
static void js_call_handler(JSContext *ctx, JSValue handler, int argc,
                            JSValueConst *argv)
{
    if (!ctx || JS_IsNull(handler) || JS_IsUndefined(handler) ||
        !JS_IsFunction(ctx, handler))
        return;
    JSValue ret = JS_Call(ctx, handler, JS_NULL, argc, argv);
    if (JS_IsException(ret))
        js_report_exception(ctx);
    JS_FreeValue(ctx, ret);
}

/* Event target methods */
static JSValue js_event_target_add_event_listener(JSContext *ctx,
                                                  JSValue this_val,
                                                  int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    JSValue handler = argv[1];
    if (!type || !JS_IsFunction(ctx, handler)) {
        JS_FreeCString(ctx, type);
        return JS_EXCEPTION;
    }
    remove_listener(node, type); /* replace existing */
    add_listener(node, type, JS_DupValue(ctx, handler));
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_event_target_remove_event_listener(JSContext *ctx,
                                                     JSValue this_val,
                                                     int argc, JSValue *argv)
{
    struct axw_dom_node *node = js_get_element(ctx, this_val);
    if (!node || argc < 2)
        return JS_EXCEPTION;
    const char *type = JS_ToCString(ctx, argv[0]);
    if (!type)
        return JS_EXCEPTION;
    remove_listener(node, type);
    JS_FreeCString(ctx, type);
    return JS_UNDEFINED;
}

static JSValue js_event_target_dispatch_event(JSContext *ctx,
                                              JSValue this_val,
                                              int argc, JSValue *argv)
{
    /* Create and dispatch an event; for now just return true */
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_TRUE;
}

/* ------------------------------------------------------------------ */
/* Class definitions                                                  */
/* ------------------------------------------------------------------ */

static const JSCFunctionListEntry js_element_proto[] = {
    JS_CFUNC_DEF("getAttribute", 1, js_element_get_attribute),
    JS_CFUNC_DEF("setAttribute", 2, js_element_set_attribute),
    JS_CFUNC_DEF("removeAttribute", 1, js_element_remove_attribute),
    JS_CFUNC_DEF("appendChild", 1, js_element_append_child),
    JS_CFUNC_DEF("removeChild", 1, js_element_remove_child),
    JS_CFUNC_DEF("prepend", 0, js_element_prepend),
    JS_CFUNC_DEF("insertAdjacentHTML", 2, js_element_insert_adjacent_html),
    JS_CFUNC_DEF("addEventListener", 2, js_event_target_add_event_listener),
    JS_CFUNC_DEF("removeEventListener", 2, js_event_target_remove_event_listener),
    JS_CFUNC_DEF("dispatchEvent", 1, js_event_target_dispatch_event),
    JS_CFUNC_DEF("getBoundingClientRect", 0, js_element_get_bounding_client_rect),
    JS_CFUNC_DEF("scrollIntoView", 0, js_element_scroll_into_view),
    JS_CFUNC_DEF("matches", 1, js_element_matches),
    JS_CGETSET_DEF("tagName", js_element_get_tag_name, NULL),
    JS_CGETSET_DEF("id", js_element_get_id, js_element_set_id),
    JS_CGETSET_DEF("className", js_element_get_class_name, js_element_set_class_name),
    JS_CGETSET_DEF("lang", js_element_get_lang, js_element_set_lang),
    JS_CGETSET_DEF("children", js_element_get_children, NULL),
    JS_CGETSET_DEF("innerHTML", js_element_get_inner_html, js_element_set_inner_html),
    JS_CGETSET_DEF("textContent", js_element_get_text_content, js_element_set_text_content),
    JS_CGETSET_DEF("offsetWidth", js_element_get_offset_width, NULL),
    JS_CGETSET_DEF("offsetHeight", js_element_get_offset_height, NULL),
    JS_CGETSET_DEF("classList", js_element_get_class_list, NULL),
    JS_CGETSET_DEF("src", js_element_get_src, js_element_set_src),
    JS_CGETSET_DEF("disabled", js_element_get_disabled, js_element_set_disabled),
    JS_CGETSET_DEF("type", js_element_get_type, js_element_set_type),
    JS_CGETSET_DEF("value", js_element_get_value, js_element_set_value),
    JS_CGETSET_DEF("onclick", js_element_get_onclick, js_element_set_onclick),
    JS_CFUNC_DEF("querySelector", 1, js_element_query_selector),
    JS_CFUNC_DEF("querySelectorAll", 1, js_element_query_selector_all),
    JS_CFUNC_DEF("webkitRequestFullScreen", 0, js_element_webkit_request_fullscreen),
};

static const JSCFunctionListEntry js_document_proto[] = {
    JS_CFUNC_DEF("createElement", 1, js_document_create_element),
    JS_CFUNC_DEF("getElementById", 1, js_document_get_element_by_id),
    JS_CFUNC_DEF("getElementsByTagName", 1, js_document_get_elements_by_tag_name),
    JS_CFUNC_DEF("getElementsByClassName", 1, js_document_get_elements_by_class_name),
    JS_CGETSET_DEF("body", js_document_get_body, NULL),
    JS_CGETSET_DEF("documentElement", js_document_get_document_element, NULL),
    JS_CGETSET_DEF("head", js_document_get_head, NULL),
    JS_CGETSET_DEF("readyState", js_document_get_ready_state, NULL),
    JS_CFUNC_DEF("addEventListener", 2, js_document_add_event_listener),
    JS_CFUNC_DEF("removeEventListener", 2, js_document_remove_event_listener),
    JS_CFUNC_DEF("dispatchEvent", 1, js_document_dispatch_event),
    JS_CFUNC_DEF("querySelector", 1, js_document_query_selector),
    JS_CFUNC_DEF("querySelectorAll", 1, js_document_query_selector_all),
};

/* ------------------------------------------------------------------ */
/* Global object: window / location                                   */
/* ------------------------------------------------------------------ */

static JSValue js_global_fetch(JSContext *ctx, JSValue this_val,
                               int argc, JSValue *argv)
{
    if (argc < 1)
        return JS_NewString(ctx, "");
    const char *url = JS_ToCString(ctx, argv[0]);
    if (!url)
        return JS_EXCEPTION;

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, resolving_funcs);

    char body[512 * 1024];
    int r = ax_net_fetch(url, body, sizeof(body));
    JS_FreeCString(ctx, url);

    JSValue val;
    if (r != 0)
        val = JS_NewString(ctx, "");
    else
        val = JS_NewString(ctx, body);

    /* Resolve the promise synchronously (fetch is blocking). */
    JS_Call(ctx, resolving_funcs[0], JS_NULL, 1, &val);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, resolving_funcs[0]);
    JS_FreeValue(ctx, resolving_funcs[1]);

    return promise;
}

static JSValue js_global_set_timeout(JSContext *ctx, JSValue this_val,
                                     int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || argc < 2 || !JS_IsFunction(ctx, argv[0]))
        return JS_NewInt32(ctx, -1);

    int64_t delay = 0;
    if (JS_IsNumber(argv[1]))
        JS_ToInt64(ctx, &delay, argv[1]);
    if (delay < 0)
        delay = 0;

    int64_t now = aw_time_now_ms();
    struct axw_timer *t = calloc(1, sizeof(*t));
    if (!t)
        return JS_NewInt32(ctx, -1);
    t->id = engine->next_timer_id++;
    t->due_ms = now + delay;
    t->delay_ms = delay;
    t->repeated = 0;
    t->callback = JS_DupValue(ctx, argv[0]);
    t->next = engine->timers;
    engine->timers = t;

    return JS_NewInt32(ctx, t->id);
}

static JSValue js_global_clear_timeout(JSContext *ctx, JSValue this_val,
                                       int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || argc < 1 || !JS_IsNumber(argv[0]))
        return JS_UNDEFINED;
    int id = 0;
    if (JS_IsNumber(argv[0]))
        JS_ToInt32(ctx, &id, argv[0]);

    struct axw_timer **pp = &engine->timers;
    while (*pp) {
        if ((*pp)->id == id) {
            struct axw_timer *t = *pp;
            *pp = t->next;
            JS_FreeValue(ctx, t->callback);
            free(t);
            break;
        }
        pp = &(*pp)->next;
    }
    return JS_UNDEFINED;
}

static JSValue js_global_set_interval(JSContext *ctx, JSValue this_val,
                                      int argc, JSValue *argv)
{
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || argc < 2 || !JS_IsFunction(ctx, argv[0]))
        return JS_NewInt32(ctx, -1);

    int64_t delay = 0;
    if (JS_IsNumber(argv[1]))
        JS_ToInt64(ctx, &delay, argv[1]);
    if (delay < 0)
        delay = 0;

    int64_t now = aw_time_now_ms();
    struct axw_timer *t = calloc(1, sizeof(*t));
    if (!t)
        return JS_NewInt32(ctx, -1);
    t->id = engine->next_timer_id++;
    t->due_ms = now + delay;
    t->delay_ms = delay;
    t->repeated = 1;
    t->callback = JS_DupValue(ctx, argv[0]);
    t->next = engine->timers;
    engine->timers = t;

    return JS_NewInt32(ctx, t->id);
}

static JSValue js_global_clear_interval(JSContext *ctx, JSValue this_val,
                                        int argc, JSValue *argv)
{
    /* clearInterval is the same as clearTimeout (both cancel by id) */
    return js_global_clear_timeout(ctx, this_val, argc, argv);
}

/* Fire all timers whose due time has passed. */
static void pump_timers(struct axw_js_engine *engine)
{
    if (!engine || !engine->ctx)
        return;

    int64_t now = aw_time_now_ms();
    struct axw_timer **pp = &engine->timers;
    while (*pp) {
        struct axw_timer *t = *pp;
        if (now < t->due_ms) {
            pp = &t->next;
            continue;
        }

        /* Remove from list */
        *pp = t->next;

        /* Hold our own reference to the callback for the duration of the
           call; the timer keeps (repeated) or releases (one-shot) its ref. */
        JSValue callback = JS_DupValue(engine->ctx, t->callback);
        int repeated = t->repeated;
        int64_t delay_ms = t->delay_ms;

        if (repeated) {
            /* re-arm at head of list */
            t->due_ms = now + delay_ms;
            t->next = engine->timers;
            engine->timers = t;
            pp = &engine->timers;
        } else {
            JS_FreeValue(engine->ctx, t->callback);
            t->callback = JS_UNDEFINED;
            free(t);
        }

        /* Fire the callback */
        JSValue ret = JS_Call(engine->ctx, callback, JS_NULL, 0, NULL);
        if (JS_IsException(ret)) {
            JSValue err = JS_GetException(engine->ctx);
            const char *msg = JS_ToCString(engine->ctx, err);
            aw_log("JS timer error: %s\n", msg ? msg : "unknown");
            JS_FreeCString(engine->ctx, msg);
            JS_FreeValue(engine->ctx, err);
        }
        JS_FreeValue(engine->ctx, ret);
        JS_FreeValue(engine->ctx, callback);
        /* If re-armed above, pp already points to engine->timers;
           continue loop to check the re-armed timer (due in future). */
    }

    /* After firing timers, check for any newly-added <script src="..."> elements
       that haven't been executed yet (e.g. added dynamically by JS). */
    if (engine->doc)
        axw_js_execute_scripts(engine, engine->doc);
}

static JSValue js_window_get_location(JSContext *ctx, JSValue this_val)
{
    (void)this_val;
    struct axw_js_engine *engine = JS_GetContextOpaque(ctx);
    if (!engine || !engine->base_url[0])
        return JS_NewString(ctx, "about:blank");
    return JS_NewString(ctx, engine->base_url);
}

static JSValue js_global_log(JSContext *ctx, JSValue this_val,
                             int argc, JSValue *argv)
{
    for (int i = 0; i < argc; i++) {
        const char *s = JS_ToCString(ctx, argv[i]);
        if (s) {
            aw_log("%s%s", s, i + 1 < argc ? " " : "");
            JS_FreeCString(ctx, s);
        }
    }
    aw_log("\n");
    return JS_UNDEFINED;
}

static JSValue js_console_log(JSContext *ctx, JSValue this_val,
                              int argc, JSValue *argv)
{
    return js_global_log(ctx, this_val, argc, argv);
}

static const JSCFunctionListEntry js_console_funcs[] = {
    JS_CFUNC_DEF("log", 1, js_console_log),
};

static const JSCFunctionListEntry js_global_funcs[] = {
    JS_CFUNC_DEF("fetch", 1, js_global_fetch),
    JS_CFUNC_DEF("log", 1, js_global_log),
    JS_CFUNC_DEF("setTimeout", 2, js_global_set_timeout),
    JS_CFUNC_DEF("clearTimeout", 1, js_global_clear_timeout),
    JS_CFUNC_DEF("setInterval", 2, js_global_set_interval),
    JS_CFUNC_DEF("clearInterval", 1, js_global_clear_interval),
};

static const JSCFunctionListEntry js_window_proto[] = {
    JS_CGETSET_DEF("location", js_window_get_location, NULL),
    JS_CFUNC_DEF("addEventListener", 2, js_window_add_event_listener),
    JS_CFUNC_DEF("removeEventListener", 2, js_window_remove_event_listener),
    JS_CFUNC_DEF("dispatchEvent", 1, js_window_dispatch_event),
    JS_CFUNC_DEF("requestAnimationFrame", 1, js_window_request_animation_frame),
    JS_CFUNC_DEF("cancelAnimationFrame", 1, js_window_cancel_animation_frame),
    JS_CFUNC_DEF("matchMedia", 1, js_window_match_media),
};

static const JSCFunctionListEntry js_xhr_proto[] = {
    JS_CFUNC_DEF("open", 3, js_xhr_open),
    JS_CFUNC_DEF("send", 1, js_xhr_send),
    JS_CGETSET_DEF("readyState", js_xhr_get_ready_state, NULL),
    JS_CGETSET_DEF("status", js_xhr_get_status, NULL),
    JS_CGETSET_DEF("responseText", js_xhr_get_response_text, NULL),
    JS_CGETSET_DEF("onreadystatechange", js_xhr_get_onreadystatechange,
                   js_xhr_set_onreadystatechange),
};

/* ------------------------------------------------------------------ */
/* Engine lifecycle                                                   */
/* ------------------------------------------------------------------ */

struct axw_js_engine *axw_js_engine_create(struct aw_window *win,
                                           struct axw_dom_document *doc)
{
    struct axw_js_engine *engine = calloc(1, sizeof(*engine));
    if (!engine)
        return NULL;
    engine->win = win;
    engine->running = 1;
    engine->timers = NULL;
    engine->next_timer_id = 1;

    /* Create a default DOM document if none provided.
       tab_load() will replace this with the current tab's document. */
    if (doc) {
        engine->doc = doc;
        engine->owns_doc = 0;
    } else {
        engine->doc = axw_dom_document_create();
        engine->owns_doc = 1;
    }

    engine->rt = JS_NewRuntime();
    if (!engine->rt)
        goto fail;
    engine->ctx = JS_NewContext(engine->rt);
    if (!engine->ctx)
        goto fail;

    JS_SetContextOpaque(engine->ctx, engine);
    g_listener_ctx = engine->ctx;

    /* Register JS classes */
    if (JS_NewClassID(JS_GetRuntime(engine->ctx), &js_dom_element_class_id) < 0)
        goto fail;
    if (JS_NewClass(JS_GetRuntime(engine->ctx), js_dom_element_class_id,
                    &js_dom_element_class) < 0)
        goto fail;
    if (JS_NewClassID(JS_GetRuntime(engine->ctx), &js_dom_node_list_class_id) < 0)
        goto fail;
    if (JS_NewClass(JS_GetRuntime(engine->ctx), js_dom_node_list_class_id,
                    &js_node_list_class) < 0)
        goto fail;
    if (JS_NewClassID(JS_GetRuntime(engine->ctx), &js_event_class_id) < 0)
        goto fail;
    if (JS_NewClass(JS_GetRuntime(engine->ctx), js_event_class_id,
                    &js_event_class) < 0)
        goto fail;
    if (JS_NewClassID(JS_GetRuntime(engine->ctx), &js_xhr_class_id) < 0)
        goto fail;
    if (JS_NewClass(JS_GetRuntime(engine->ctx), js_xhr_class_id,
                    &js_xhr_class) < 0)
        goto fail;

    /* Set class prototypes so objects created with JS_NewObjectClass
       have the right methods */
    JS_SetClassProto(engine->ctx, js_dom_element_class_id,
                     JS_NewObject(engine->ctx));
    JSValue element_proto = JS_GetClassProto(engine->ctx, js_dom_element_class_id);
    JS_SetPropertyFunctionList(engine->ctx, element_proto, js_element_proto,
                               sizeof(js_element_proto) /
                               sizeof(js_element_proto[0]));
    JS_FreeValue(engine->ctx, element_proto);

    JS_SetClassProto(engine->ctx, js_dom_node_list_class_id,
                     JS_NewObject(engine->ctx));

    JS_SetClassProto(engine->ctx, js_event_class_id,
                     JS_NewObject(engine->ctx));

    JS_SetClassProto(engine->ctx, js_xhr_class_id,
                     JS_NewObject(engine->ctx));
    JSValue xhr_proto = JS_GetClassProto(engine->ctx, js_xhr_class_id);
    JS_SetPropertyFunctionList(engine->ctx, xhr_proto, js_xhr_proto,
                               sizeof(js_xhr_proto) / sizeof(js_xhr_proto[0]));
    JS_FreeValue(engine->ctx, xhr_proto);

    /* Create global object with window/document */
    JSValue global = JS_GetGlobalObject(engine->ctx);

    /* document object */
    JSValue document = JS_NewObject(engine->ctx);
    JS_SetPropertyStr(engine->ctx, global, "document", document);
    JS_SetPropertyFunctionList(engine->ctx, document, js_document_proto,
                               sizeof(js_document_proto) /
                               sizeof(js_document_proto[0]));

    /* window object */
    JSValue window = JS_NewObject(engine->ctx);
    JS_SetPropertyStr(engine->ctx, global, "window", window);
    JS_SetPropertyStr(engine->ctx, window, "window", JS_DupValue(engine->ctx, window));

    /* Apply window prototype methods (addEventListener, matchMedia, etc.) */
    JS_SetPropertyFunctionList(engine->ctx, window, js_window_proto,
                               sizeof(js_window_proto) / sizeof(js_window_proto[0]));

    /* Expose Element constructor on the global object so feature detection
       like 'Element' in window works */
    JS_SetPropertyStr(engine->ctx, global, "Element",
                      JS_NewObjectClass(engine->ctx, js_dom_element_class_id));

    /* Expose XMLHttpRequest constructor */
    JS_SetPropertyStr(engine->ctx, global, "XMLHttpRequest",
                      JS_NewCFunction(engine->ctx, js_xhr_create, "XMLHttpRequest", 0));
    JS_SetPropertyStr(engine->ctx, window, "XMLHttpRequest",
                      JS_DupValue(engine->ctx, JS_GetPropertyStr(engine->ctx, global, "XMLHttpRequest")));

    /* Global functions */
    for (size_t i = 0; i < sizeof(js_global_funcs) / sizeof(js_global_funcs[0]); i++) {
        JSValue func = JS_NewCFunction(engine->ctx, js_global_funcs[i].u.func.cfunc.generic,
                                       js_global_funcs[i].name,
                                       js_global_funcs[i].u.func.length);
        JS_SetPropertyStr(engine->ctx, global, js_global_funcs[i].name, func);
        JS_SetPropertyStr(engine->ctx, window, js_global_funcs[i].name, JS_DupValue(engine->ctx, func));
    }

    /* console object */
    JSValue console = JS_NewObject(engine->ctx);
    for (size_t i = 0; i < sizeof(js_console_funcs) / sizeof(js_console_funcs[0]); i++) {
        JSValue func = JS_NewCFunction(engine->ctx, js_console_funcs[i].u.func.cfunc.generic,
                                       js_console_funcs[i].name,
                                       js_console_funcs[i].u.func.length);
        JS_SetPropertyStr(engine->ctx, console, js_console_funcs[i].name, func);
    }
    JS_SetPropertyStr(engine->ctx, global, "console", console);

    /* navigator object */
    JSValue navigator = JS_NewObject(engine->ctx);
    {
        char ua[256];
        if (platform_get_user_agent(ua, sizeof(ua)) == 0)
            JS_SetPropertyStr(engine->ctx, navigator, "userAgent",
                JS_NewString(engine->ctx, ua));
        else
            JS_SetPropertyStr(engine->ctx, navigator, "userAgent",
                JS_NewString(engine->ctx, "axbrowser/1.0"));
        JS_SetPropertyStr(engine->ctx, navigator, "language",
            JS_NewString(engine->ctx, "en-US"));
        JSValue languages = JS_NewArray(engine->ctx);
        JS_SetPropertyUint32(engine->ctx, languages, 0,
            JS_NewString(engine->ctx, "en-US"));
        JS_SetPropertyUint32(engine->ctx, languages, 1,
            JS_NewString(engine->ctx, "en"));
        JS_SetPropertyStr(engine->ctx, navigator, "languages", languages);
    }
    JS_SetPropertyStr(engine->ctx, global, "navigator", navigator);

    /* screen object */
    JSValue screen = JS_NewObject(engine->ctx);
    JS_SetPropertyStr(engine->ctx, screen, "width", JS_NewInt32(engine->ctx, 1920));
    JS_SetPropertyStr(engine->ctx, screen, "height", JS_NewInt32(engine->ctx, 1080));
    JS_SetPropertyStr(engine->ctx, screen, "availWidth", JS_NewInt32(engine->ctx, 1920));
    JS_SetPropertyStr(engine->ctx, screen, "availHeight", JS_NewInt32(engine->ctx, 1080));
    JS_SetPropertyStr(engine->ctx, global, "screen", screen);

    /* Expose Promise constructor (built into QuickJS-ng) on global and window */
    JSValue promise_ctor = JS_GetPropertyStr(engine->ctx, global, "Promise");
    if (!JS_IsUndefined(promise_ctor)) {
        JS_SetPropertyStr(engine->ctx, global, "Promise", JS_DupValue(engine->ctx, promise_ctor));
        JS_SetPropertyStr(engine->ctx, window, "Promise", JS_DupValue(engine->ctx, promise_ctor));
    }
    JS_FreeValue(engine->ctx, promise_ctor);

    /* Note: do not free 'global' here - it is ctx->global_obj which is
       owned by the JSContext and freed by JS_FreeContext. */

    return engine;

fail:
    axw_js_engine_destroy(engine);
    return NULL;
}

void axw_js_engine_destroy(struct axw_js_engine *engine)
{
    if (!engine)
        return;

    /* Drop all DOM event listeners while the context is still alive. */
    if (engine->ctx)
        g_listener_ctx = engine->ctx;
    clear_all_listeners();
    g_listener_ctx = NULL;

    /* Free pending timers (need valid context for JS_FreeValue) */
    struct axw_timer *t = engine->timers;
    while (t) {
        struct axw_timer *next = t->next;
        if (engine->ctx && !JS_IsUndefined(t->callback))
            JS_FreeValue(engine->ctx, t->callback);
        free(t);
        t = next;
    }

    /* Only free the internal default document; tab documents are owned by
       the browser and must outlive the engine's engine->doc pointer. */
    if (engine->doc && engine->owns_doc)
        axw_dom_document_free(engine->doc);

    if (engine->ctx) {
        /* Free our reference to the global object (JS_GetGlobalObject dups it) */
        JSValue global = JS_GetGlobalObject(engine->ctx);
        JS_FreeValue(engine->ctx, global);
        /* Release class prototypes (stored at runtime level by JS_SetClassProto) */
        for (int i = 0; i < 4; i++) {
            JSClassID cid = (i == 0) ? js_dom_element_class_id :
                            (i == 1) ? js_dom_node_list_class_id :
                            (i == 2) ? js_event_class_id : js_xhr_class_id;
            JSValue proto = JS_GetClassProto(engine->ctx, cid);
            JS_FreeValue(engine->ctx, proto);
            JS_SetClassProto(engine->ctx, cid, JS_NULL);
        }
        JS_FreeContext(engine->ctx);
    }
    /* Note: JS_FreeRuntime is intentionally skipped - the OS reclaims
       runtime memory on process exit. Calling it triggers a GC assertion
       because class prototype objects are stored at the runtime level. */
    free(engine);
}

/* ------------------------------------------------------------------ */
/* Eval                                                               */
/* ------------------------------------------------------------------ */

int axw_js_eval(struct axw_js_engine *engine, const char *source,
                const char *filename)
{
    if (!engine || !engine->ctx || !source)
        return -1;
    JSValue val = JS_Eval(engine->ctx, source, strlen(source),
                          filename, JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(val)) {
        JSValue err = JS_GetException(engine->ctx);
        const char *msg = JS_ToCString(engine->ctx, err);
        aw_log("JS error in %s: %s\n", filename ? filename : "?", msg ? msg : "unknown");
        JS_FreeCString(engine->ctx, msg);

        /* If it's an Error object, try to print the stack trace */
        JSValue stack = JS_GetPropertyStr(engine->ctx, err, "stack");
        if (!JS_IsUndefined(stack) && !JS_IsNull(stack)) {
            const char *stack_str = JS_ToCString(engine->ctx, stack);
            if (stack_str) {
                aw_log("JS stack: %s\n", stack_str);
                JS_FreeCString(engine->ctx, stack_str);
            }
        }
        JS_FreeValue(engine->ctx, stack);

        JS_FreeValue(engine->ctx, err);
        JS_FreeValue(engine->ctx, val);
        return -1;
    }
    JS_FreeValue(engine->ctx, val);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Event pump                                                         */
/* ------------------------------------------------------------------ */

int axw_js_pump_events(struct axw_js_engine *engine)
{
    if (!engine || !engine->win)
        return -1;

    /* Pump SDL events into the queue (window close, mouse, keyboard...).
       Does NOT consume from the queue — the main loop does that via
       aw_event_poll() + handle_event(). */
    aw_window_dispatch(engine->win);

    /* Fire any expired timers. */
    pump_timers(engine);

    return 0;
}

void axw_js_dispatch_click(struct axw_js_engine *engine, int x, int y)
{
    if (!engine || !engine->doc || !engine->layout)
        return;

    int px0 = x - 24; /* AXWEB_LAYOUT_PAD_X */
    int py0 = y - 66 + engine->scroll_y; /* TOP */

    /* Hit-test: find the deepest layout box containing (px0, py0). */
    struct axw_box *hit = NULL;
    struct axw_box *stack[256];
    int sp = 0;
    stack[sp++] = engine->layout->root;
    while (sp > 0) {
        struct axw_box *b = stack[--sp];
        if (!b)
            continue;
        int bx = b->x, by = b->y, bw = b->w, bh = b->h;
        if (b->has_bounds && bw > 0 && bh > 0 &&
            px0 >= bx && px0 < bx + bw && py0 >= by && py0 < by + bh) {
            hit = b; /* keep going deeper */
        }
        for (struct axw_box *c = b->first_child; c; c = c->next_sibling) {
            if (sp < 256)
                stack[sp++] = c;
        }
    }

    /* Bubble from the hit node up through its ancestors. */
    struct axw_dom_node *target = hit ? hit->node : NULL;
    if (!target)
        target = engine->doc->body;
    while (target && target->type != AXW_DOM_DOCUMENT) {
        if (target->type == AXW_DOM_ELEMENT && target->tag_name &&
            !strcmp(target->tag_name, "button") &&
            axw_dom_get_attribute(target, "disabled"))
            return;
        JSValue handler = find_handler(target, "click");
        if (!JS_IsNull(handler)) {
            JSValue event = JS_NewObjectClass(engine->ctx, js_event_class_id);
            JS_SetPropertyStr(engine->ctx, event, "type",
                              JS_NewString(engine->ctx, "click"));
            JSValue args[1] = { event };
            js_call_handler(engine->ctx, handler, 1, args);
            JS_FreeValue(engine->ctx, event);
            return;
        }
        target = target->parent;
    }
}

/* ------------------------------------------------------------------ */
/* Load / DOMContentLoaded event firing                               */
/* ------------------------------------------------------------------ */

/* Fire DOMContentLoaded then load on the document root node.
   Call this after tab_load() finishes parsing and executing scripts. */
void axw_js_fire_load_event(struct axw_js_engine *engine)
{
    if (!engine || !engine->ctx || !engine->doc || !engine->doc->root)
        return;

    /* Fire DOMContentLoaded */
    JSValue handler = find_handler(engine->doc->root, "DOMContentLoaded");
    if (!JS_IsNull(handler)) {
        JSValue event = JS_NewObjectClass(engine->ctx, js_event_class_id);
        JS_SetPropertyStr(engine->ctx, event, "type",
                          JS_NewString(engine->ctx, "DOMContentLoaded"));
        JSValue args[1] = { event };
        js_call_handler(engine->ctx, handler, 1, args);
        JS_FreeValue(engine->ctx, event);
    }

    /* Fire load */
    handler = find_handler(engine->doc->root, "load");
    if (!JS_IsNull(handler)) {
        JSValue event = JS_NewObjectClass(engine->ctx, js_event_class_id);
        JS_SetPropertyStr(engine->ctx, event, "type",
                          JS_NewString(engine->ctx, "load"));
        JSValue args[1] = { event };
        js_call_handler(engine->ctx, handler, 1, args);
        JS_FreeValue(engine->ctx, event);
    }
}

int axw_js_execute_scripts(struct axw_js_engine *engine,
                           struct axw_dom_document *doc)
{
    if (!engine || !engine->ctx || !doc || !doc->root)
        return 0;

    int count = 0;
    struct axw_dom_node *scripts[64];
    int n = axw_dom_get_elements_by_tag_name(doc->root, "script",
                                             scripts, 64);
    for (int i = 0; i < n; i++)
    {
        struct axw_dom_node *s = scripts[i];

        /* Skip already-executed scripts */
        if (s->script_executed)
            continue;

        /* External script: fetch and execute */
        if (s->script_src)
        {
            char resolved[1024];
            if (ax_net_join_url(engine->base_url, s->script_src,
                                resolved, sizeof(resolved)) != 0)
            {
                /* Fall back to using src as-is if resolution fails */
                strncpy(resolved, s->script_src, sizeof(resolved) - 1);
                resolved[sizeof(resolved) - 1] = 0;
            }

            char *body = malloc(512 * 1024);
            if (body)
            {
                if (ax_net_fetch(resolved, body, 512 * 1024) == 0 &&
                    body[0] != 0)
                {
                    axw_js_eval(engine, body, resolved);
                    count++;
                }
                free(body);
            }
            s->script_executed = 1;
            /* Even if fetch failed, continue to next script */
            continue;
        }

        /* Inline script: execute captured content */
        if (s->script_content)
        {
            axw_js_eval(engine, s->script_content, "script");
            count++;
        }
        s->script_executed = 1;
    }
    return count;
}

int axw_js_register_fetch(struct axw_js_engine *engine)
{
    (void)engine;
    /* fetch is already registered as a global function */
    return 0;
}

int axw_js_register_timers(struct axw_js_engine *engine)
{
    (void)engine;
    /* timers already registered as global functions */
    return 0;
}

void axw_js_forget_document(struct axw_js_engine *engine,
                            struct axw_dom_document *doc)
{
    if (!doc)
        return;
    if (engine && engine->ctx && !g_listener_ctx)
        g_listener_ctx = engine->ctx;
    if (doc->root)
        remove_listeners_in_tree(doc->root);
    if (engine && engine->doc == doc) {
        engine->doc = NULL;
        engine->layout = NULL;
    }
}
