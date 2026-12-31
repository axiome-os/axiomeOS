#ifndef AXWEB_JS_BINDINGS_H
#define AXWEB_JS_BINDINGS_H

#include <quickjs.h>
#include "platform/platform.h"
#include "dom/dom.h"
#include "layout/layout.h"

/*
 * js_bindings.h — QuickJS ↔ libaxweb bridge.
 *
 * Exposes the browser engine to JavaScript:
 *   window, document, Element, Event, fetch, setTimeout/setInterval,
 *   getBoundingClientRect, offsetWidth/Height, etc.
 *
 * The JS engine owns a JSContext and a DOM document. C functions are
 * exposed as JS callables; JS objects wrap C DOM nodes via JS_GetOpaque.
 */

struct axw_timer {
    int id;
    int64_t due_ms;        /* monotonic ms when the timer fires */
    int delay_ms;          /* original delay (for interval re-arm) */
    int repeated;          /* 1 = setInterval, 0 = setTimeout */
    JSValue callback;      /* JS function object (rooted via the engine) */
    struct axw_timer *next;
};

struct axw_js_engine {
    JSRuntime *rt;
    JSContext *ctx;
    struct aw_window *win;
    struct axw_dom_document *doc;
    struct axw_layout *layout;    /* current tab's layout (for geometry queries) */
    int owns_doc;                 /* 1 if doc was created internally */
    int scroll_y;                 /* current page scroll offset (for hit testing) */
    int view_top;                 /* viewport top/left offsets of page content */
    int view_left;
    char base_url[1024];          /* current page URL, for resolving relative script src */
    int running;
    struct axw_timer *timers;   /* pending timer list */
    int next_timer_id;          /* next timer id to assign */
};

/* Create a JS engine bound to `win` and `doc`. Returns NULL on failure. */
struct axw_js_engine *axw_js_engine_create(struct aw_window *win,
                                           struct axw_dom_document *doc);

/* Destroy the engine and release the QuickJS runtime/context. */
void axw_js_engine_destroy(struct axw_js_engine *engine);

/* Evaluate a JS source string. Returns 0 on success, -1 on exception. */
int axw_js_eval(struct axw_js_engine *engine, const char *source,
                const char *filename);

/* Pump one iteration of the platform event loop and dispatch any JS
   event listeners. Returns 1 if an event was processed, 0 if none,
   -1 on error. */
int axw_js_pump_events(struct axw_js_engine *engine);

/* Register a native "fetch" function on the global object so JS can
   call fetch(url) and receive a Promise. */
int axw_js_register_fetch(struct axw_js_engine *engine);

/* Register timer functions (setTimeout, setInterval, clearTimeout,
   clearInterval) on the global object. */
int axw_js_register_timers(struct axw_js_engine *engine);

/* Dispatch a click event to JS listeners on the element under (x, y).
   Called by the platform front-end after the C-side click handler. */
void axw_js_dispatch_click(struct axw_js_engine *engine, int x, int y);

/* Execute all `<script>` elements in `doc`. Returns number of scripts run. */
int axw_js_execute_scripts(struct axw_js_engine *engine,
                           struct axw_dom_document *doc);

/* Fire DOMContentLoaded and load events on the document.
   Call after tab_load() completes so page initialization JS can run. */
void axw_js_fire_load_event(struct axw_js_engine *engine);

/* Remove all event listeners registered on nodes of `doc` and, if `doc` is
   the engine's current document, detach it from the engine. Call before
   freeing a tab's DOM document. */
void axw_js_forget_document(struct axw_js_engine *engine,
                            struct axw_dom_document *doc);

#endif /* AXWEB_JS_BINDINGS_H */
