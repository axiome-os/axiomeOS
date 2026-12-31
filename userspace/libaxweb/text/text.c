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

static int add_face(struct axw_font *font, const char *path, int size_px)
{
    if (!font || !path || font->n >= AXWEB_FONT_MAX)
        return -1;
    struct aw_font *af = aw_font_load(path, size_px);
    if (!af)
        return -1;
    font->fonts[font->n++] = af;
    if (font->n == 1)
        font->line_height = aw_font_line_height(af);
    return 0;
}

int axw_font_add(struct axw_font *font, const char *path, int size_px)
{
    if (!font || !path || font->n_regular >= AXWEB_FONT_MAX)
        return -1;
    if (add_face(font, path, size_px) != 0)
        return -1;
    font->regular_paths[font->n_regular] = strdup(path);
    if (!font->regular_paths[font->n_regular])
        return -1;
    font->n_regular++;
    if (size_px > 0)
        font->base_size = size_px;
    return 0;
}

int axw_font_add_bold(struct axw_font *font, const char *path, int size_px)
{
    if (!font || !path || font->n_bold >= AXWEB_FONT_MAX)
        return -1;
    font->bold_paths[font->n_bold] = strdup(path);
    if (!font->bold_paths[font->n_bold])
        return -1;
    font->n_bold++;
    if (size_px > 0 && font->base_size == 0)
        font->base_size = size_px;
    return 0;
}

struct axw_font *axw_font_for(struct axw_font *font, int size_px, int bold)
{
    if (!font)
        return NULL;
    if (size_px <= 0)
        size_px = font->base_size ? font->base_size
                                  : (font->line_height ? font->line_height : 16);
    if (bold && font->n_bold == 0)
        bold = 0;
    if (size_px == font->base_size && !bold)
        return font;

    for (struct axw_font *v = font->variants; v; v = v->next_variant)
        if (v->variant_size == size_px && v->variant_bold == bold)
            return v;

    struct axw_font *v = axw_font_create();
    if (!v)
        return font;
    v->variant_size = size_px;
    v->variant_bold = bold;
    v->base_size = size_px;

    if (bold) {
        for (int i = 0; i < font->n_bold; i++)
            add_face(v, font->bold_paths[i], size_px);
    }
    if (v->n == 0) {
        for (int i = 0; i < font->n_regular; i++)
            add_face(v, font->regular_paths[i], size_px);
    }
    if (v->n == 0) {
        axw_font_destroy(v);
        return font;
    }
    v->next_variant = font->variants;
    font->variants = v;
    return v;
}

void axw_font_destroy(struct axw_font *font)
{
    if (!font)
        return;
    struct axw_font *v = font->variants;
    while (v) {
        struct axw_font *next = v->next_variant;
        axw_font_destroy(v);
        v = next;
    }
    for (int i = 0; i < font->n; i++) {
        if (font->fonts[i])
            aw_font_free(font->fonts[i]);
    }
    for (int i = 0; i < font->n_regular; i++)
        free(font->regular_paths[i]);
    for (int i = 0; i < font->n_bold; i++)
        free(font->bold_paths[i]);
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
