#ifndef AXWEB_LIB_AXWEB_H
#define AXWEB_LIB_AXWEB_H

/*
 * libaxweb.h — umbrella header for the libaxweb browser engine.
 *
 * Modules:
 *   platform   — OS abstraction (window, surface, fonts, time, net, events)
 *   net        — resource loading (HTTP/HTTPS)
 *   html       — HTML parser + document tree
 *   css        — tag-based styles
 *   layout     — geometry of elements
 *   text       — fonts and shaping
 *   paint      — render
 */

#include "css/css.h"
#include "html/html.h"
#include "layout/layout.h"
#include "net/net.h"
#include "paint/paint.h"
#include "platform/platform.h"
#include "text/text.h"

#endif /* AXWEB_LIB_AXWEB_H */
