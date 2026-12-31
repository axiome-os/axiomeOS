/*
 * text_linux.c — fonts and shaping for libaxweb (Linux/FreeType2 backend).
 *
 * Replaces axiome's text.c on Linux. Uses FreeType2 directly via the
 * platform's aw_font_* abstraction. Supports a simple priority-ordered
 * fallback list: the first font that has a glyph for a codepoint wins.
 */

#include "text/text.h"

#include "platform/platform.h"

#include <ft2build.h>
#include FT_FREETYPE_H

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

static FT_Face font_face(struct axw_font *font, int idx)
{
    if (!font || idx < 0 || idx >= font->n || !font->fonts[idx])
        return NULL;
    return (FT_Face)aw_font_handle(font->fonts[idx]);
}

/* Draw one codepoint with fallback. Returns the winning font's advance. */
static int draw_glyph_fallback(struct axw_font *font, struct aw_surface *surf,
                               uint32_t cp, int y_top, int x, uint32_t fg)
{
    if (!font || !surf)
        return -1;
    int stride = aw_surface_pitch(surf) / 4;
    uint32_t *pixels = aw_surface_pixels(surf);
    int sw = aw_surface_width(surf);
    int sh = aw_surface_height(surf);

    int clip_on, cx0, cy0, cx1, cy1;
    clip_on = aw_surface_get_clip(surf, &cx0, &cy0, &cx1, &cy1);

    for (int i = 0; i < font->n; i++)
    {
        FT_Face face = font_face(font, i);
        if (!face) continue;
        FT_UInt gi = FT_Get_Char_Index(face, cp);
        if (!gi)
            continue;
        if (FT_Load_Glyph(face, gi,
                          FT_LOAD_COLOR | FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
            continue;
        FT_Bitmap *bm = &face->glyph->bitmap;
        int gx = face->glyph->bitmap_left;
        uint8_t fr = (fg >> 16) & 0xFF, fg_ = (fg >> 8) & 0xFF, fb = fg & 0xFF;
        for (int row = 0; row < (int)bm->rows; row++)
        {
            int py = y_top + row;
            if (py < 0 || py >= sh) continue;
            for (int col = 0; col < (int)bm->width; col++)
            {
                int px = x + gx + col;
                if (px < 0 || px >= sw) continue;
                if (clip_on &&
                    (px < cx0 || py < cy0 || px >= cx1 || py >= cy1))
                    continue;
                uint8_t alpha = bm->buffer[(size_t)row * bm->pitch + (size_t)col];
                if (!alpha) continue;
                uint32_t *dst = &pixels[(size_t)py * stride + (size_t)px];
                uint32_t cur = *dst;
                uint32_t cr = (cur >> 16) & 0xFF, cg = (cur >> 8) & 0xFF, cb = cur & 0xFF;
                uint32_t nr = (fr * alpha + cr * (255 - alpha)) / 255;
                uint32_t ng = (fg_ * alpha + cg * (255 - alpha)) / 255;
                uint32_t nb = (fb * alpha + cb * (255 - alpha)) / 255;
                *dst = (nr << 16) | (ng << 8) | nb;
            }
        }
        return (int)((face->glyph->advance.x + 32) >> 6);
    }
    return -1;
}

/* Measure UTF-8 text width with per-codepoint font fallback. */
int axw_font_text_width(struct axw_font *font, const char *utf8)
{
    if (!font || font->n == 0 || !utf8)
        return 0;
    int total = 0;
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p)
    {
        uint32_t cp = 0;
        uint8_t b = *p;
        if (b < 0x80) { cp = b; p++; }
        else if ((b & 0xE0) == 0xC0) { if (!p[1]) { p++; continue; } cp = (b & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((b & 0xF0) == 0xE0) { if (!p[1] || !p[2]) { p++; continue; } cp = (b & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
        else if ((b & 0xF8) == 0xF0) { if (!p[1] || !p[2] || !p[3]) { p++; continue; } cp = (b & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4; }
        else { p++; continue; }
        int adv = 0;
        for (int i = 0; i < font->n; i++)
        {
            FT_Face face = font_face(font, i);
            if (!face) continue;
            FT_UInt gi = FT_Get_Char_Index(face, cp);
            if (!gi) continue;
            if (FT_Load_Glyph(face, gi, FT_LOAD_NO_BITMAP) != 0) continue;
            adv = (int)((face->glyph->advance.x + 32) >> 6);
            break;
        }
        if (!adv)
            adv = 8;
        total += adv;
    }
    return total;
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
    int cx = x;
    int lineh = axw_font_line_height(font);
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p)
    {
        uint32_t cp = 0;
        uint8_t b = *p;
        if (b < 0x80) { cp = b; p++; }
        else if ((b & 0xE0) == 0xC0) { if (!p[1]) { p++; continue; } cp = (b & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((b & 0xF0) == 0xE0) { if (!p[1] || !p[2]) { p++; continue; } cp = (b & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
        else if ((b & 0xF8) == 0xF0) { if (!p[1] || !p[2] || !p[3]) { p++; continue; } cp = (b & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4; }
        else { p++; continue; }
        if (cp == '\n') { cx = x; y += lineh; continue; }
        int drawn = draw_glyph_fallback(font, surf, cp, y, cx, fg);
        if (drawn < 0)
            drawn = 8;
        cx += drawn;
    }
    return cx - x;
}
