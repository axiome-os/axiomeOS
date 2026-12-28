/*
 * text.c — fonts and shaping for libaxweb (axiomeOS backend via platform).
 */

#include "text/text.h"

#include "axgui.h"
#include "ft_font.h"

#include <stdlib.h>
#include <string.h>

struct axw_font *axw_font_create(void)
{
    struct axw_font *f = calloc(1, sizeof(*f));
    return f;
}

int axw_font_add(struct axw_font *font, const char *path, int size_px)
{
    if (!font || font->n >= AXWEB_FONT_MAX)
        return -1;
    struct aw_font *af = aw_font_load(path, size_px);
    if (!af)
        return -1;
    font->fonts[font->n++] = af;
    if (font->n == 1)
        font->line_height = aw_font_line_height(af);
    return 0;
}

void axw_font_destroy(struct axw_font *font)
{
    if (!font)
        return;
    for (int i = 0; i < font->n; i++) {
        if (font->fonts[i])
            aw_font_free(font->fonts[i]);
    }
    free(font);
}

int axw_font_text_width(struct axw_font *font, const char *utf8)
{
    if (!font || font->n == 0 || !utf8)
        return 0;
    struct ft_font *fts[AXWEB_FONT_MAX];
    int n = 0;
    for (int i = 0; i < font->n; i++)
        fts[n++] = (struct ft_font *)aw_font_handle(font->fonts[i]);
    return ft_font_text_width_fallback(fts, n, utf8);
}

int axw_font_line_height(struct axw_font *font)
{
    if (!font)
        return 0;
    if (font->line_height)
        return font->line_height;
    if (font->n > 0)
        return aw_font_line_height(font->fonts[0]);
    return 16;
}

int axw_font_draw_text(struct axw_font *font, struct aw_surface *surf,
                       const char *utf8, int x, int y, uint32_t fg)
{
    if (!font || font->n == 0 || !surf || !utf8)
        return 0;
    struct ft_font *fts[AXWEB_FONT_MAX];
    int n = 0;
    for (int i = 0; i < font->n; i++)
        fts[n++] = (struct ft_font *)aw_font_handle(font->fonts[i]);
    return ft_font_draw_text_fallback(fts, n, (struct axgui_fb *)surf, utf8,
                                      x, y, fg, 0);
}
