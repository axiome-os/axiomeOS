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

/* Ensure the process-wide FreeType library is initialised.  Every
   successful call takes a reference; ft_lib_release drops one.  A failed
   font load calls ft_lib_release(), so this must not leave the library
   with a single shared reference held by all existing faces. */
static int ft_lib_ensure(void)
{
    if (s_ft_lib_refs > 0) {
        s_ft_lib_refs++;
        return 0;
    }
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

    /* For bitmap-only fonts (CBDT/CBLC strikes), FT_Set_Char_Size may
       succeed but leave face->size NULL if the requested size doesn't
       match any available strike. Guard against that. */
    if (!face->size)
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

/* Draw an already-loaded glyph slot at (x, y_top), blending fg/bg by
   coverage. y_top is the top of the text line (bitmap-font convention).
   Returns glyph advance in pixels, or -1 on failure. */
static int ft_font_draw_loaded(struct ft_font *font, struct axgui_fb *fb,
                               FT_GlyphSlot slot, int y_top, int x,
                               uint32_t fg, uint32_t bg)
{
    (void)bg;   /* existing pixel serves as background via blend */
    if (!slot || !fb || !fb->px || !font || !font->face || !font->face->size)
        return -1;

    if (!slot->bitmap.buffer || slot->bitmap.width == 0 || slot->bitmap.rows == 0)
        return -1;

    int bw = (int)slot->bitmap.width;
    int bh = (int)slot->bitmap.rows;
    int bx = (int)slot->bitmap_left;
    int by = (int)slot->bitmap_top;

    /* Validate pitch: FreeType guarantees pitch >= width * bpp for
       rendered bitmaps, but guard against negative or zero pitch
       (corrupt slot) and absurdly large glyphs. */
    int pitch = (int)slot->bitmap.pitch;
    if (pitch <= 0)
        return -1;
    size_t bpp = (slot->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) ? 4 : 1;
    if ((size_t)pitch < (size_t)bw * bpp)
        return -1;
    /* Cap glyph size to 256x256 to avoid huge bitmap strikes
       (e.g. 109x109 or 128x128 CBDT strikes) blowing up memory. */
    if (bw > 256 || bh > 256)
        return -1;

    /* Compute baseline from the top of the line box using the font's
       ascender, then offset upward by this glyph's bitmap_top (by).
       This keeps capitals and descenders on one flat baseline across
       different glyph shapes. */
    int ascender = (int)(font->face->size->metrics.ascender >> 6);
    int baseline = y_top + ascender;
    int gy0 = baseline - by;
    int stride = (int)(fb->pitch / 4);
    int clip_on = fb->clip_on;
    int cx0 = clip_on ? fb->clip_x0 : 0;
    int cy0 = clip_on ? fb->clip_y0 : 0;
    int cx1 = clip_on ? fb->clip_x1 : (int)fb->w;
    int cy1 = clip_on ? fb->clip_y1 : (int)fb->h;

    if (slot->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY)
    {
        /* 1 byte per pixel, alpha coverage. */
        int pitch = (int)slot->bitmap.pitch;
        for (int row = 0; row < bh; row++)
        {
            int py = gy0 + row;
            if (py < cy0 || py >= cy1)
                continue;
            const uint8_t *src = slot->bitmap.buffer + (size_t)row * (size_t)pitch;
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
    }
    else if (slot->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA)
    {
        /* 4 bytes per pixel (B,G,R,A), premultiplied alpha. */
        int pitch = (int)slot->bitmap.pitch;
        for (int row = 0; row < bh; row++)
        {
            int py = gy0 + row;
            if (py < cy0 || py >= cy1)
                continue;
            const uint8_t *src = slot->bitmap.buffer + (size_t)row * (size_t)pitch;
            for (int col = 0; col < bw; col++)
            {
                uint8_t b = src[col * 4];
                uint8_t g = src[col * 4 + 1];
                uint8_t r = src[col * 4 + 2];
                uint8_t a = src[col * 4 + 3];
                if (a == 0)
                    continue;
                int px = x + bx + col;
                if (px < cx0 || px >= cx1)
                    continue;
                uint32_t *dst = &fb->px[(size_t)py * (size_t)stride + (size_t)px];
                uint32_t color = (r << 16) | (g << 8) | b;
                *dst = ft_blend_pixel(*dst, color, a);
            }
        }
    }
    else
    {
        return -1;   /* unsupported pixel mode (monochrome, LCD, etc.) */
    }

    /* Round advance to nearest pixel instead of truncating. */
    return (int)((slot->advance.x + 32) >> 6);
}

int ft_font_draw_glyph(struct ft_font *font, struct axgui_fb *fb,
                       uint32_t cp, int y_top, int x, uint32_t fg,
                       uint32_t bg)
{
    if (!font || !font->face || !fb || !fb->px)
        return -1;

    if (FT_Load_Char(font->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
        return -1;

    return ft_font_draw_loaded(font, fb, font->face->glyph, y_top, x,
                               fg, bg);
}

int ft_font_draw_text(struct ft_font *font, struct axgui_fb *fb,
                      const char *s, int x, int y,
                      uint32_t fg, uint32_t bg)
{
    if (!font || !fb || !s)
        return 0;
    int cx = x;
    /* y is the top of the text line (bitmap-font convention). All glyphs
       start at y; descenders extend below. */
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
            continue;
        }

        if (FT_Load_Char(font->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
            continue;

        int drawn = ft_font_draw_loaded(font, fb, font->face->glyph, y, cx,
                                        fg, bg);
        if (drawn < 0)
            drawn = font->size_px / 2;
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
            total += (int)((font->face->glyph->advance.x + 32) >> 6);
    }
    return total;
}

int ft_font_line_height(struct ft_font *font)
{
    if (!font || !font->face || !font->face->size)
        return font ? font->size_px : 16;
    return (int)(font->face->size->metrics.height >> 6);
}

/* ---- font fallback: try each font in priority order; the first font that
   has a glyph for the codepoint wins. Higher-priority fonts (e.g. Twemoji)
   come first so their glyphs take precedence over the basic UI fonts. ---- */

/* Draw one codepoint with fallback. Returns the winning font's advance in
   pixels, or -1 if no font has a glyph for `cp`. */
int ft_font_draw_glyph_fallback(struct ft_font **fonts, int nfonts,
                                struct axgui_fb *fb, uint32_t cp, int y_top, int x,
                                uint32_t fg, uint32_t bg)
{
    for (int i = 0; i < nfonts; i++)
    {
        struct ft_font *font = fonts[i];
        if (!font || !font->face)
            continue;
        FT_UInt gi = FT_Get_Char_Index(font->face, cp);
        if (!gi)
            continue;       /* this font cannot render cp */
        if (FT_Load_Glyph(font->face, gi,
                          FT_LOAD_COLOR | FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0)
            continue;
        if (ft_font_draw_loaded(font, fb, font->face->glyph, y_top, x,
                                fg, bg) >= 0)
            return (int)((font->face->glyph->advance.x + 32) >> 6);
        /* this font has the glyph but couldn't draw it; try the next font */
    }
    return -1;
}

/* Measure UTF-8 text width with per-codepoint font fallback. */
int ft_font_text_width_fallback(struct ft_font **fonts, int nfonts,
                                const char *s)
{
    if (!fonts || nfonts <= 0 || !s)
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
        int advance = 0;
        for (int i = 0; i < nfonts; i++)
        {
            struct ft_font *font = fonts[i];
            if (!font || !font->face)
                continue;
            FT_UInt gi = FT_Get_Char_Index(font->face, cp);
            if (!gi)
                continue;
            if (FT_Load_Glyph(font->face, gi, FT_LOAD_NO_BITMAP) != 0)
                continue;
            advance = (int)((font->face->glyph->advance.x + 32) >> 6);
            break;          /* first font with a glyph wins */
        }
        if (!advance)
            advance = fonts[0] ? fonts[0]->size_px / 2 : 8;
        total += advance;
    }
    return total;
}

/* Render UTF-8 text with per-codepoint font fallback. Returns total advance. */
int ft_font_draw_text_fallback(struct ft_font **fonts, int nfonts,
                               struct axgui_fb *fb, const char *s, int x, int y,
                               uint32_t fg, uint32_t bg)
{
    if (!fb || !s || !fonts || nfonts <= 0)
        return 0;
    int cx = x;
    int lineh = ft_font_fallback_line_height(fonts, nfonts);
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
            y += lineh;
            continue;
        }
        int drawn = ft_font_draw_glyph_fallback(fonts, nfonts, fb, cp, y, cx,
                                                fg, bg);
        if (drawn < 0)
            drawn = fonts[0] ? fonts[0]->size_px / 2 : 8;
        cx += drawn;
    }
    return cx - x;
}

/* Maximum line height across a fallback list, so lines stay tall enough for
   the tallest font (e.g. emoji sitting beside the UI font). */
int ft_font_fallback_line_height(struct ft_font **fonts, int nfonts)
{
    if (!fonts || nfonts <= 0)
        return 16;
    int h = 0;
    for (int i = 0; i < nfonts; i++)
    {
        struct ft_font *font = fonts[i];
        if (!font || !font->face)
            continue;
        int lh = ft_font_line_height(font);
        if (lh > h)
            h = lh;
    }
    return h ? h : 16;
}
