#ifndef AXWEB_TEXT_H
#define AXWEB_TEXT_H

#include "platform/platform.h"

/*
 * text.h — fonts and shaping for libaxweb.
 *
 * Wraps the platform's single-font API and provides a font fallback list:
 * draw/measure text trying each font in priority order, using the first font
 * that has a glyph for each codepoint (emoji fonts first, base UI font last).
 */

#define AXWEB_FONT_MAX 8

struct axw_font {
    struct aw_font *fonts[AXWEB_FONT_MAX];
    int n;
    int line_height; /* computed from the highest-priority loaded font */
};

struct axw_font *axw_font_create(void);

/* Load a font into the fallback list (appended, lower priority). Returns 0
   on success, -1 if the font could not be loaded or the list is full. */
int axw_font_add(struct axw_font *font, const char *path, int size_px);

void axw_font_destroy(struct axw_font *font);

/* Measure UTF-8 text width in pixels using the fallback list. */
int axw_font_text_width(struct axw_font *font, const char *utf8);

/* Font line height in pixels. */
int axw_font_line_height(struct axw_font *font);

/* Draw UTF-8 text at line-top (x, y) in colour `fg`, clipped to the surface
   clip rect. Returns the advance x. */
int axw_font_draw_text(struct axw_font *font, struct aw_surface *surf,
                       const char *utf8, int x, int y, uint32_t fg);

#endif /* AXWEB_TEXT_H */
