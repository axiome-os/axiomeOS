/* ft_font.c — FreeType TrueType rendering for axiomeOS GUI text.
   Used by axpanel, axdisplay-server and axmui widgets. axterm deliberately
   stays on the 8x16 Terminus bitmap font (fixed cell grid). */

#include "ft_font.h"
#include "axgui.h"
#include "utf8.h"
#include <stdlib.h>
#include <string.h>

/* Blend one alpha8 coverage pixel over a 0x00RRGGBB bg pixel, writing fg
   tinted by alpha. alpha==0 -> bg, alpha==255 -> fg. */
static inline uint32_t ft_blend_pixel(uint32_t bg, uint32_t fg,
                                      uint8_t alpha)
{
    if (alpha == 0)
        return bg;
    if (alpha == 255)
        return fg;
    uint32_t r = ((fg >> 16) & 0xFF) * alpha + ((bg >> 16) & 0xFF) * (255 - alpha);
    uint32_t g = ((fg >> 8) & 0xFF) * alpha + ((bg >> 8) & 0xFF) * (255 - alpha);
    uint32_t b = (fg & 0xFF) * alpha + (bg & 0xFF) * (255 - alpha);
    return ((r / 255) << 16) | ((g / 255) << 8) | (b / 255);
}

struct ft_font {
    FT_Library library;
    FT_Face face;
    void *data;     /* font file data, kept alive for the face's lifetime */
    int size_px;
    int lib_owned;  /* 1 if we initialised the library */
};

static FT_Library s_ft_lib;
static int s_ft_lib_refs;

/* Ensure the process-wide FreeType library is initialised. */
static int ft_lib_ensure(void)
{
    if (s_ft_lib_refs > 0)
        return 0;
    if (FT_Init_FreeType(&s_ft_lib) != 0)
        return -1;
    s_ft_lib_refs = 1;
    return 0;
}

static void ft_lib_release(void)
{
    if (s_ft_lib_refs > 0 && --s_ft_lib_refs == 0)
    {
        FT_Done_FreeType(s_ft_lib);
        s_ft_lib = 0;
    }
}

/* Read an entire file into a freshly malloc'd buffer (VFS). The caller must
   free() it. Sets *out_size on success. Returns NULL on failure. */
static uint8_t *read_file(const char *path, size_t *out_size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;

    size_t cap = 4096, len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf)
    {
        close(fd);
        return NULL;
    }

    long n;
    while ((n = read(fd, buf + len, cap - len)) > 0)
    {
        len += (size_t)n;
        if (len == cap)
        {
            uint8_t *nb = (uint8_t *)realloc(buf, cap * 2);
            if (!nb)
            {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = nb;
            cap *= 2;
        }
    }
    close(fd);
    if (n < 0)
    {
        free(buf);
        return NULL;
    }

    *out_size = len;
    return buf;
}

struct ft_font *ft_font_load(const char *path, int size_px)
{
    if (!path || size_px <= 0)
        return (struct ft_font *)0;

    if (ft_lib_ensure() != 0)
        return (struct ft_font *)0;

    /* Read the font file into memory and use FT_New_Memory_Face. The
       freestanding stdlib lacks working fseek/ftell, which FT_New_Face
       needs to probe file size; memory-based loading avoids them entirely.
       The data buffer is kept alive for the face's lifetime. */
    size_t fsize = 0;
    uint8_t *data = read_file(path, &fsize);
    if (!data)
    {
        ft_lib_release();
        return (struct ft_font *)0;
    }

    FT_Face face = (FT_Face)0;
    if (FT_New_Memory_Face(s_ft_lib, data, (FT_Long)fsize, 0, &face) != 0)
    {
        free(data);
        ft_lib_release();
        return (struct ft_font *)0;
    }

    /* size_px is in pixels at 72 dpi; one point == one pixel here. */
    if (FT_Set_Char_Size(face, 0, (FT_F26Dot6)(size_px << 6), 72, 72) != 0)
    {
        FT_Done_Face(face);
        free(data);
        ft_lib_release();
        return (struct ft_font *)0;
    }

    struct ft_font *font = (struct ft_font *)calloc(1, sizeof(*font));
    if (!font)
    {
        FT_Done_Face(face);
        free(data);
        ft_lib_release();
        return (struct ft_font *)0;
    }

    font->library = s_ft_lib;
    font->face = face;
    font->data = data;   /* keep file data alive for the face's lifetime */
    font->size_px = size_px;
    font->lib_owned = 1;
    return font;
}

void ft_font_free(struct ft_font *font)
{
    if (!font)
        return;
    if (font->face)
        FT_Done_Face(font->face);
    if (font->data)
        free(font->data);
    ft_lib_release();
    free(font);
}

/* Draw an already-loaded glyph slot at (x, baseline_y), blending fg/bg by
   coverage. Returns glyph advance in pixels, or -1 on failure. */
static int ft_font_draw_loaded(struct ft_font *font, struct axgui_fb *fb,
                               FT_GlyphSlot slot, int baseline_y, int x,
                               uint32_t fg, uint32_t bg)
{
    (void)font; (void)bg;   /* existing pixel serves as background via blend */
    if (!slot || !fb || !fb->px)
        return -1;

    if (slot->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY ||
        !slot->bitmap.buffer)
        return -1;

    int bw = (int)slot->bitmap.width;
    int bh = (int)slot->bitmap.rows;
    int bx = (int)slot->bitmap_left;
    int by = (int)slot->bitmap_top;

    /* Baseline alignment: all glyphs sit on the same baseline. bitmap_top is
       the distance from the baseline to the top of the bitmap, so the
       bitmap's first row is at baseline_y - by. Capital letters and
       descenders (p, q, y, etc.) share one flat baseline. */
    int gy0 = baseline_y - by;
    int stride = (int)(fb->pitch / 4);
    int clip_on = fb->clip_on;
    int cx0 = clip_on ? fb->clip_x0 : 0;
    int cy0 = clip_on ? fb->clip_y0 : 0;
    int cx1 = clip_on ? fb->clip_x1 : (int)fb->w;
    int cy1 = clip_on ? fb->clip_y1 : (int)fb->h;

    for (int row = 0; row < bh; row++)
    {
        int py = gy0 + row;
        if (py < cy0 || py >= cy1)
            continue;
        const uint8_t *src = slot->bitmap.buffer + (size_t)row * (size_t)bw;
        for (int col = 0; col < bw; col++)
        {
            uint8_t alpha = src[col];
            if (alpha == 0)
                continue;
            int px = x + bx + col;
            if (px < cx0 || px >= cx1)
                continue;
            uint32_t *dst = &fb->px[(size_t)py * (size_t)stride + (size_t)px];
            *dst = ft_blend_pixel(*dst, fg, alpha);
        }
    }

    /* Round advance to nearest pixel instead of truncating. */
    return (int)((slot->advance.x + 32) >> 6);
}

int ft_font_draw_glyph(struct ft_font *font, struct axgui_fb *fb,
                       uint32_t cp, int baseline_y, int x, uint32_t fg,
                       uint32_t bg)
{
    if (!font || !font->face || !fb || !fb->px)
        return -1;

    if (FT_Load_Char(font->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
        return -1;

    return ft_font_draw_loaded(font, fb, font->face->glyph, baseline_y, x,
                               fg, bg);
}

int ft_font_draw_text(struct ft_font *font, struct axgui_fb *fb,
                      const char *s, int x, int y, uint32_t fg, uint32_t bg,
                      int max_width)
{
    if (!font || !fb || !s)
        return 0;
    int cx = x;
    /* Common baseline for every glyph in this line: ascender pixels below
       the line top. This keeps capitals and descenders on one flat line. */
    int baseline_y = y + font->face->size->metrics.ascender / 64;
    const uint8_t *p = (const uint8_t *)s;
    const uint8_t *end = p;
    while (*end)
        end++;
    while (p < end)
    {
        const uint8_t *q = p;
        uint32_t cp = ax_utf8_next(&p, end);
        if (p == q)
        {
            p = q + 1;
            cp = (uint32_t)'?';
        }
        if (cp == '\n')
        {
            cx = x;
            y += ft_font_line_height(font);
            baseline_y = y + font->face->size->metrics.ascender / 64;
            continue;
        }

        /* Load once with bitmap: check actual ink width against max_width
           BEFORE drawing, so an overflowing glyph is skipped entirely
           (no truncation like "setu" instead of "setup"). */
        FT_UInt glyph_index = FT_Get_Char_Index(font->face, cp);
        if (!glyph_index)
            glyph_index = FT_Get_Char_Index(font->face, '?');
        if (FT_Load_Char(font->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
            continue;

        FT_GlyphSlot slot = font->face->glyph;
        int adv = (int)((slot->advance.x + 32) >> 6);

        /* Check ink width: does this glyph's bitmap fit within max_width?
           Use the actual ink right edge (cx + bitmap_left + bitmap_width),
           not the advance, so we don't skip glyphs whose ink fits even
           when the advance is wide. Prevents truncation like "setu"
           instead of "setup". */
        int ink_right_edge = cx + slot->bitmap_left + (int)slot->bitmap.width;
        if (max_width >= 0 && ink_right_edge > x + max_width)
            break;

        int drawn = ft_font_draw_loaded(font, fb, slot, baseline_y, cx, fg, bg);
        if (drawn < 0)
            drawn = adv;
        cx += drawn;
    }
    return cx - x;
}

int ft_font_text_width(struct ft_font *font, const char *s)
{
    if (!font || !s)
        return 0;
    int total = 0;
    const uint8_t *p = (const uint8_t *)s;
    const uint8_t *end = p;
    while (*end)
        end++;
    while (p < end)
    {
        const uint8_t *q = p;
        uint32_t cp = ax_utf8_next(&p, end);
        if (p == q)
        {
            p = q + 1;
            cp = (uint32_t)'?';
        }
        if (cp == '\n')
            continue;
        FT_UInt glyph_index = FT_Get_Char_Index(font->face, cp);
        if (!glyph_index)
            glyph_index = FT_Get_Char_Index(font->face, '?');
        if (FT_Load_Glyph(font->face, glyph_index, FT_LOAD_NO_BITMAP) != 0)
            total += font->size_px / 2;
        else
            total += (int)(font->face->glyph->advance.x >> 6);
    }
    return total;
}

int ft_font_line_height(struct ft_font *font)
{
    if (!font || !font->face)
        return font ? font->size_px : 16;
    return (int)(font->face->size->metrics.height >> 6);
}
