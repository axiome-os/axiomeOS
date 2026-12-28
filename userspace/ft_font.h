#ifndef AX_FT_FONT_H
#define AX_FT_FONT_H

#include <stdint.h>
#include <stddef.h>
#include <ft2build.h>
#include FT_FREETYPE_H

/* Forward declared in axgui.h; needed here for the signature. */
struct axgui_fb;

/* Opaque handle to a loaded TrueType font face. */
struct ft_font;

/* Load a TrueType font from `path` at `size_px` pixels (e.g. 16).
   Returns NULL on failure. */
struct ft_font *ft_font_load(const char *path, int size_px);

/* Release a font. */
void ft_font_free(struct ft_font *font);

/* Draw one codepoint's alpha8 glyph onto fb at (x, y_top), blending fg/bg
   by coverage. y_top is the top of the text line (bitmap-font convention).
   Returns glyph advance in pixels, or -1 on failure. */
int ft_font_draw_glyph(struct ft_font *font, struct axgui_fb *fb,
                       uint32_t cp, int y_top, int x, uint32_t fg,
                       uint32_t bg);

/* Render UTF-8 text onto fb at line top y (bitmap-font convention).
   Returns total advance width in pixels. Text is clipped to the framebuffer
   clip rect (set via fb->clip_on / clip_x0/x1). */
int ft_font_draw_text(struct ft_font *font, struct axgui_fb *fb,
                      const char *s, int x, int y,
                      uint32_t fg, uint32_t bg);

/* Measure UTF-8 text width in pixels. */
int ft_font_text_width(struct ft_font *font, const char *s);

/* Font line height in pixels (for vertical spacing). */
int ft_font_line_height(struct ft_font *font);

/* ---- font fallback -------------------------------------------------------
   Draw/measure text trying each font in `fonts` (priority order, highest
   first) and using the first font that has a glyph for each codepoint. Use
   this to mix emoji/symbol fonts with the basic UI font: put Twemoji first
   so emoji win, then DejaVuSans/Roboto as the low-priority base. */

int ft_font_draw_glyph_fallback(struct ft_font **fonts, int nfonts,
                                struct axgui_fb *fb, uint32_t cp, int y_top, int x,
                                uint32_t fg, uint32_t bg);
int ft_font_draw_text_fallback(struct ft_font **fonts, int nfonts,
                               struct axgui_fb *fb, const char *s, int x, int y,
                               uint32_t fg, uint32_t bg);
int ft_font_text_width_fallback(struct ft_font **fonts, int nfonts,
                                const char *s);
int ft_font_fallback_line_height(struct ft_font **fonts, int nfonts);

#endif /* AX_FT_FONT_H */
