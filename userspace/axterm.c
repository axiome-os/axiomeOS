/* axterm — terminal emulator for axiomeOS (/Binaries/axterm).
   Connects to /devices/axw0, creates an axw surface + shm buffer via axmui,
   spawns /bin/sh, renders VT100 output directly into the surface buffer,
   and commits to the compositor.

   axterm is only a terminal emulator: it spawns /bin/sh on a PTY slave
   (raw+ISIG) for stdin/stdout/stderr, forwards keystrokes to the master, parses the shell's
   output as a VT100-compatible byte stream, and renders the resulting screen.
   There is no command interpreter here; `exit`, `hello`, pipelines and shell
   builtins all belong to /bin/sh. */

#include "axw-protocol.h"
#include "axw-client.h"
#include "pty_abi.h"
#include "axgui.h"
#include "wm_abi.h"
#include "axmui/axmui.h"
#include "errno.h"
#include "poll.h"
#include "signal.h"
#include "stdio.h"
#include "string.h"
#include "stdlib.h"
#include "time.h"
#include <stddef.h>
#include <stdint.h>

#define TERM_MAX_COLS 256
#define TERM_MAX_ROWS 64
#define TERM_HIST_LINES 512 /* scrollback ring lines retained */
#define TERM_OUT_CHUNK 512
#define AXTERM_MAX_FD 32 /* must match kernel MAX_FD (kernel/vfs.h) */

#define AXTERM_W WM_WIN_W
#define AXTERM_H WM_WIN_H

/* Palette (canonical 0x00RRGGBB). */
#define C_BG      0x101418u
#define C_BAR     0x1E2836u
#define C_FG      0xD8DEE9u
#define C_ACCENT  0x5E81ACu

/* Cell attributes (SGR). fg/bg are palette indices 0..254, 255 = default. */
#define TERM_ATTR_BOLD      0x01u
#define TERM_ATTR_DIM       0x02u
#define TERM_ATTR_UNDERLINE 0x04u
#define TERM_ATTR_REVERSE   0x08u
#define TERM_ATTR_BLINK     0x10u
#define TERM_COL_DEFAULT    255u

struct term_cell {
    uint32_t ch;   /* codepoint (ASCII or a decoded UTF-8 codepoint) */
    uint8_t attr;
    uint8_t fg;
    uint8_t bg;
};

struct term_state {
    int cols;
    int rows;
    int cx;
    int cy;
    int saved_cx;
    int saved_cy;
    int esc; /* 0=text, 1=after ESC, 2=CSI, 3=OSC, 4=charset, 5=OSC ESC */
    int nparams;
    int params[8];
    int private_mode; /* CSI '?' prefix seen for current sequence */
    uint8_t cur_fg;
    uint8_t cur_bg;
    uint8_t cur_attr;
    int cursor_visible;
    int in_alt;
    int scroll_top;
    int scroll_bottom;
    int dirty_first; /* first changed row since last render, -1 = none */
    int dirty_last;
    /* Incremental UTF-8 decoder state for the text stream. A multibyte
       sequence can be split across term_feed() calls, so the lead byte and
       collected continuation bytes live here. */
    uint8_t u8_need;   /* continuation bytes still expected */
    uint32_t u8_val;   /* working accumulator */
    int u8_got;        /* continuation bytes collected this sequence */
    struct term_cell cells[TERM_MAX_ROWS][TERM_MAX_COLS];
    struct term_cell alt[TERM_MAX_ROWS][TERM_MAX_COLS];
    int alt_saved_cx, alt_saved_cy;
    /* Scrollback: scrolled-off lines in a ring; scroll_off counts
       lines the view is backed up from the live bottom (0 = live). */
    struct term_cell hist[TERM_HIST_LINES][TERM_MAX_COLS];
    int hist_head;  /* next ring slot to write */
    int hist_count; /* lines currently retained (<= TERM_HIST_LINES) */
    int scroll_off;
};

static struct term_cell term_blank_cell(const struct term_state *t)
{
    struct term_cell c;
    c.ch = ' ';
    c.attr = 0;
    c.fg = TERM_COL_DEFAULT;
    c.bg = t ? t->cur_bg : TERM_COL_DEFAULT;
    return c;
}

static void term_mark(struct term_state *t, int row)
{
    if (row < 0 || row >= t->rows)
        return;
    if (t->dirty_first < 0 || row < t->dirty_first)
        t->dirty_first = row;
    if (row > t->dirty_last)
        t->dirty_last = row;
}

static void term_mark_all(struct term_state *t)
{
    t->dirty_first = 0;
    t->dirty_last = t->rows - 1;
}

struct shell_session {
    long pid;
    int master;     /* PTY master: write keys, read output (same fd) */
    int slave;      /* PTY slave path index, or -1 after parent close */
};

/* Global terminal state (accessed by axw event handler). */
static struct term_state g_term;

/* ---- terminal core ---- */

static void term_clamp_cursor(struct term_state *t)
{
    if (t->cx < 0)
        t->cx = 0;
    if (t->cy < 0)
        t->cy = 0;
    if (t->cx >= t->cols)
        t->cx = t->cols - 1;
    if (t->cy >= t->rows)
        t->cy = t->rows - 1;
}

static void term_clear(struct term_state *t)
{
    int r, c;
    struct term_cell blank = term_blank_cell(t);
    for (r = 0; r < t->rows; r++)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = blank;
    t->cx = 0;
    t->cy = 0;
    t->saved_cx = 0;
    t->saved_cy = 0;
    t->esc = 0;
    t->nparams = 0;
    term_mark_all(t);
}

static void term_init(struct term_state *t, int cols, int rows)
{
    int r, c;
    if (cols < 8)
        cols = 8;
    if (rows < 4)
        rows = 4;
    if (cols > TERM_MAX_COLS)
        cols = TERM_MAX_COLS;
    if (rows > TERM_MAX_ROWS)
        rows = TERM_MAX_ROWS;
    t->cols = cols;
    t->rows = rows;
    t->hist_head = 0;
    t->hist_count = 0;
    t->scroll_off = 0;
    t->cur_fg = TERM_COL_DEFAULT;
    t->cur_bg = TERM_COL_DEFAULT;
    t->cur_attr = 0;
    t->cursor_visible = 1;
    t->in_alt = 0;
    t->scroll_top = 0;
    t->scroll_bottom = rows - 1;
    t->private_mode = 0;
    for (r = 0; r < TERM_MAX_ROWS; r++)
        for (c = 0; c < TERM_MAX_COLS; c++)
        {
            t->cells[r][c] = term_blank_cell(t);
            t->alt[r][c] = term_blank_cell(t);
        }
    term_clear(t);
}

static void term_scroll(struct term_state *t)
{
    int r, c;
    int top = t->scroll_top;
    int bottom = t->scroll_bottom;
    struct term_cell blank = term_blank_cell(t);
    if (bottom - top < 1)
        return;
    if (top == 0)
    {
        /* Full-screen scroll: top line enters scrollback. */
        for (c = 0; c < t->cols; c++)
            t->hist[t->hist_head][c] = t->cells[0][c];
        t->hist_head = (t->hist_head + 1) % TERM_HIST_LINES;
        if (t->hist_count < TERM_HIST_LINES)
            t->hist_count++;
        if (t->scroll_off > 0)
        {
            /* Keep the view anchored to the same absolute lines. */
            t->scroll_off++;
            if (t->scroll_off > t->hist_count)
                t->scroll_off = t->hist_count;
        }
    }
    for (r = top; r < bottom; r++)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = t->cells[r + 1][c];
    for (c = 0; c < t->cols; c++)
        t->cells[bottom][c] = blank;
    term_mark_all(t);
}

static void term_line_feed(struct term_state *t)
{
    t->cy++;
    if (t->cy > t->scroll_bottom)
    {
        term_scroll(t);
        t->cy = t->scroll_bottom;
    }
    if (t->cy >= t->rows)
        t->cy = t->rows - 1;
}

static void term_put(struct term_state *t, uint32_t ch)
{
    if (t->cy < 0 || t->cy >= t->rows)
        term_clamp_cursor(t);
    if (t->cx < 0 || t->cx >= t->cols)
        term_clamp_cursor(t);
    t->cells[t->cy][t->cx].ch = ch;
    t->cells[t->cy][t->cx].attr = t->cur_attr;
    t->cells[t->cy][t->cx].fg = t->cur_fg;
    t->cells[t->cy][t->cx].bg = t->cur_bg;
    term_mark(t, t->cy);
    t->cx++;
    if (t->cx >= t->cols)
    {
        t->cx = 0;
        term_line_feed(t);
    }
}

static int term_param(struct term_state *t, int idx, int def)
{
    if (idx < 0 || idx >= t->nparams)
        return def;
    if (t->params[idx] == 0)
        return def;
    return t->params[idx];
}

static void term_erase_line(struct term_state *t, int mode)
{
    int c;
    struct term_cell blank = term_blank_cell(t);
    term_clamp_cursor(t);
    if (mode == 2)
    {
        for (c = 0; c < t->cols; c++)
            t->cells[t->cy][c] = blank;
    }
    else if (mode == 1)
    {
        for (c = 0; c <= t->cx; c++)
            t->cells[t->cy][c] = blank;
    }
    else
    {
        for (c = t->cx; c < t->cols; c++)
            t->cells[t->cy][c] = blank;
    }
    term_mark(t, t->cy);
}

static void term_erase_display(struct term_state *t, int mode)
{
    int r, c;
    struct term_cell blank = term_blank_cell(t);
    if (mode == 2 || mode == 3)
    {
        term_clear(t);
        return;
    }
    term_clamp_cursor(t);
    if (mode == 1)
    {
        for (r = 0; r < t->cy; r++)
            for (c = 0; c < t->cols; c++)
                t->cells[r][c] = blank;
        for (c = 0; c <= t->cx; c++)
            t->cells[t->cy][c] = blank;
    }
    else
    {
        for (c = t->cx; c < t->cols; c++)
            t->cells[t->cy][c] = blank;
        for (r = t->cy + 1; r < t->rows; r++)
            for (c = 0; c < t->cols; c++)
                t->cells[r][c] = blank;
    }
    term_mark_all(t);
}

/* Insert n blank lines at the cursor row, within the scroll region. */
static void term_insert_lines(struct term_state *t, int n)
{
    int r, c;
    struct term_cell blank = term_blank_cell(t);
    int top = t->scroll_top, bottom = t->scroll_bottom;
    if (t->cy < top || t->cy > bottom || n <= 0)
        return;
    if (n > bottom - t->cy + 1)
        n = bottom - t->cy + 1;
    for (r = bottom; r >= t->cy + n; r--)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = t->cells[r - n][c];
    for (r = t->cy; r < t->cy + n; r++)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = blank;
    term_mark_all(t);
}

/* Delete n lines at the cursor row, within the scroll region. */
static void term_delete_lines(struct term_state *t, int n)
{
    int r, c;
    struct term_cell blank = term_blank_cell(t);
    int top = t->scroll_top, bottom = t->scroll_bottom;
    if (t->cy < top || t->cy > bottom || n <= 0)
        return;
    if (n > bottom - t->cy + 1)
        n = bottom - t->cy + 1;
    for (r = t->cy; r + n <= bottom; r++)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = t->cells[r + n][c];
    for (r = bottom - n + 1; r <= bottom; r++)
        for (c = 0; c < t->cols; c++)
            t->cells[r][c] = blank;
    term_mark_all(t);
}

/* Enter (enter=1) or leave the alternate screen, swapping buffers. */
static void term_alt_screen(struct term_state *t, int enter)
{
    if (enter == t->in_alt)
        return;
    if (enter)
    {
        memcpy(t->alt, t->cells, sizeof(t->cells));
        t->alt_saved_cx = t->cx;
        t->alt_saved_cy = t->cy;
        term_clear(t);
        t->in_alt = 1;
    }
    else
    {
        struct term_cell blank = term_blank_cell(t);
        int r, c;
        memcpy(t->cells, t->alt, sizeof(t->cells));
        for (r = 0; r < TERM_MAX_ROWS; r++)
            for (c = 0; c < TERM_MAX_COLS; c++)
                t->alt[r][c] = blank;
        t->in_alt = 0;
        t->cx = t->alt_saved_cx;
        t->cy = t->alt_saved_cy;
        term_clamp_cursor(t);
        term_mark_all(t);
    }
}

static void term_handle_csi(struct term_state *t, char final)
{
    int n, row, col, i;
    switch (final)
    {
    case 'A':
        n = term_param(t, 0, 1);
        t->cy -= n;
        term_clamp_cursor(t);
        break;
    case 'B':
    case 'e':
        n = term_param(t, 0, 1);
        t->cy += n;
        term_clamp_cursor(t);
        break;
    case 'C':
    case 'a':
        n = term_param(t, 0, 1);
        t->cx += n;
        term_clamp_cursor(t);
        break;
    case 'D':
        n = term_param(t, 0, 1);
        t->cx -= n;
        term_clamp_cursor(t);
        break;
    case 'E':
        n = term_param(t, 0, 1);
        t->cx = 0;
        t->cy += n;
        term_clamp_cursor(t);
        break;
    case 'F':
        n = term_param(t, 0, 1);
        t->cx = 0;
        t->cy -= n;
        term_clamp_cursor(t);
        break;
    case 'G':
    case '`':
        col = term_param(t, 0, 1);
        t->cx = col - 1;
        term_clamp_cursor(t);
        break;
    case 'd':
        row = term_param(t, 0, 1);
        t->cy = row - 1;
        term_clamp_cursor(t);
        break;
    case 'H':
    case 'f':
        row = term_param(t, 0, 1);
        col = term_param(t, 1, 1);
        t->cy = row - 1;
        t->cx = col - 1;
        term_clamp_cursor(t);
        break;
    case 'J':
        n = t->nparams > 0 ? t->params[0] : 0;
        term_erase_display(t, n);
        break;
    case 'K':
        n = t->nparams > 0 ? t->params[0] : 0;
        term_erase_line(t, n);
        break;
    case 'm':
    {
        /* SGR: colors (16/256), attributes. Truecolor quantizes to the
           256-color cube. */
        int i;
        if (t->nparams == 0)
        {
            t->cur_fg = TERM_COL_DEFAULT;
            t->cur_bg = TERM_COL_DEFAULT;
            t->cur_attr = 0;
            break;
        }
        for (i = 0; i < t->nparams; i++)
        {
            int p = t->params[i];
            switch (p)
            {
            case 0:
                t->cur_fg = TERM_COL_DEFAULT;
                t->cur_bg = TERM_COL_DEFAULT;
                t->cur_attr = 0;
                break;
            case 1: t->cur_attr |= TERM_ATTR_BOLD; break;
            case 2: t->cur_attr |= TERM_ATTR_DIM; break;
            case 4: t->cur_attr |= TERM_ATTR_UNDERLINE; break;
            case 5: t->cur_attr |= TERM_ATTR_BLINK; break;
            case 7: t->cur_attr |= TERM_ATTR_REVERSE; break;
            case 22: t->cur_attr &= ~(TERM_ATTR_BOLD | TERM_ATTR_DIM); break;
            case 24: t->cur_attr &= ~TERM_ATTR_UNDERLINE; break;
            case 25: t->cur_attr &= ~TERM_ATTR_BLINK; break;
            case 27: t->cur_attr &= ~TERM_ATTR_REVERSE; break;
            case 38:
            case 48:
            {
                int is_fg = (p == 38);
                if (i + 1 < t->nparams && t->params[i + 1] == 5 &&
                    i + 2 < t->nparams)
                {
                    uint8_t v = (uint8_t)t->params[i + 2];
                    if (is_fg) t->cur_fg = v; else t->cur_bg = v;
                    i += 2;
                }
                else if (i + 1 < t->nparams && t->params[i + 1] == 2 &&
                         i + 4 < t->nparams)
                {
                    int r = t->params[i + 2], g = t->params[i + 3], b = t->params[i + 4];
                    int qr = (r * 5 + 127) / 255, qg = (g * 5 + 127) / 255, qb = (b * 5 + 127) / 255;
                    uint8_t v = (uint8_t)(16 + 36 * qr + 6 * qg + qb);
                    if (is_fg) t->cur_fg = v; else t->cur_bg = v;
                    i += 4;
                }
                break;
            }
            case 39: t->cur_fg = TERM_COL_DEFAULT; break;
            case 49: t->cur_bg = TERM_COL_DEFAULT; break;
            default:
                if (p >= 30 && p <= 37) t->cur_fg = (uint8_t)(p - 30);
                else if (p >= 40 && p <= 47) t->cur_bg = (uint8_t)(p - 40);
                else if (p >= 90 && p <= 97) t->cur_fg = (uint8_t)(p - 90 + 8);
                else if (p >= 100 && p <= 107) t->cur_bg = (uint8_t)(p - 100 + 8);
                break;
            }
        }
        break;
    }
    case 'h':
    case 'l':
    {
        /* DEC private modes: alt screen (47/1047/1049), cursor (25). */
        int enter = (final == 'h');
        int i;
        for (i = 0; i < t->nparams; i++)
        {
            int p = t->params[i];
            if (t->private_mode && (p == 47 || p == 1047 || p == 1049))
                term_alt_screen(t, enter);
            else if (t->private_mode && p == 25)
                t->cursor_visible = enter;
        }
        break;
    }
    case 'r':
    {
        /* Scroll region (DECSTBM): top;bottom within screen. */
        int top = term_param(t, 0, 1) - 1;
        int bottom = term_param(t, 1, t->rows) - 1;
        if (top < 0) top = 0;
        if (bottom >= t->rows) bottom = t->rows - 1;
        if (bottom > top)
        {
            t->scroll_top = top;
            t->scroll_bottom = bottom;
        }
        else
        {
            t->scroll_top = 0;
            t->scroll_bottom = t->rows - 1;
        }
        t->cx = 0;
        t->cy = t->scroll_top;
        break;
    }
    case '@': /* ICH: insert blank cells at cursor */
    {
        int nn = term_param(t, 0, 1);
        int c;
        struct term_cell blank = term_blank_cell(t);
        term_clamp_cursor(t);
        if (nn > t->cols - t->cx) nn = t->cols - t->cx;
        for (c = t->cols - 1; c >= t->cx + nn; c--)
            t->cells[t->cy][c] = t->cells[t->cy][c - nn];
        for (c = t->cx; c < t->cx + nn; c++)
            t->cells[t->cy][c] = blank;
        term_mark(t, t->cy);
        break;
    }
    case 'P': /* DCH: delete cells at cursor */
    {
        int nn = term_param(t, 0, 1);
        int c;
        struct term_cell blank = term_blank_cell(t);
        term_clamp_cursor(t);
        if (nn > t->cols - t->cx) nn = t->cols - t->cx;
        for (c = t->cx; c + nn < t->cols; c++)
            t->cells[t->cy][c] = t->cells[t->cy][c + nn];
        for (c = t->cols - nn; c < t->cols; c++)
            t->cells[t->cy][c] = blank;
        term_mark(t, t->cy);
        break;
    }
    case 'L': /* IL */
        term_insert_lines(t, term_param(t, 0, 1));
        break;
    case 'M': /* DL (CSI; ESC M is reverse-index, handled elsewhere) */
        term_delete_lines(t, term_param(t, 0, 1));
        break;
    case 'X': /* ECH: erase cells from cursor */
    {
        int nn = term_param(t, 0, 1);
        int c;
        struct term_cell blank = term_blank_cell(t);
        term_clamp_cursor(t);
        if (nn > t->cols - t->cx) nn = t->cols - t->cx;
        for (c = t->cx; c < t->cx + nn; c++)
            t->cells[t->cy][c] = blank;
        term_mark(t, t->cy);
        break;
    }
    case 's':
        t->saved_cx = t->cx;
        t->saved_cy = t->cy;
        break;
    case 'u':
        t->cx = t->saved_cx;
        t->cy = t->saved_cy;
        term_clamp_cursor(t);
        break;
    case 'S':
        n = term_param(t, 0, 1);
        for (i = 0; i < n; i++)
            term_scroll(t);
        break;
    case 'T': /* SD: scroll region down */
        n = term_param(t, 0, 1);
        {
            int saved_cy = t->cy;
            t->cy = t->scroll_top;
            term_insert_lines(t, n);
            t->cy = saved_cy;
        }
        break;
    default:
        break;
    }
}

/* Feed one byte of normal (non-escape) text. Decodes UTF-8 incrementally so
   a multibyte sequence split across term_feed() calls still assembles into a
   single codepoint, which is emitted via term_put(). Control characters act
   immediately and reset the decoder. */
static void term_feed_text_byte(struct term_state *t, uint8_t b)
{
    /* Control characters act immediately and reset any pending UTF-8
       sequence. */
    if (b < 0x20 || b == 0x7F)
    {
        if (b == '\b')
        {
            if (t->cx > 0)
                t->cx--;
        }
        else if (b == '\t')
        {
            t->cx = (t->cx + 8) & ~7;
            if (t->cx >= t->cols)
            {
                t->cx = 0;
                term_line_feed(t);
            }
        }
        else if (b == '\n')
        {
            t->cx = 0;
            term_line_feed(t);
        }
        else if (b == '\r')
        {
            t->cx = 0;
        }
        else if (b == '\v' || b == '\f')
        {
            term_line_feed(t);
        }
        /* \a (0x07) and NUL (0x00): nothing. DEL (0x7F): ignored. */
        t->u8_need = 0;
        t->u8_got = 0;
        t->u8_val = 0;
        return;
    }

    /* Printable / high byte: UTF-8 decode. */
    if (t->u8_need == 0)
    {
        if (b < 0x80)
        {
            term_put(t, (uint32_t)b);   /* ASCII, one cell */
            return;
        }
        if (b >= 0xC2 && b <= 0xDF)
        {
            t->u8_need = 1;
            t->u8_val = b & 0x1F;
            t->u8_got = 0;
            return;
        }
        if (b >= 0xE0 && b <= 0xEF)
        {
            t->u8_need = 2;
            t->u8_val = b & 0x0F;
            t->u8_got = 0;
            return;
        }
        if (b >= 0xF0 && b <= 0xF4)
        {
            t->u8_need = 3;
            t->u8_val = b & 0x07;
            t->u8_got = 0;
            return;
        }
        /* Invalid lead byte or stray continuation: replacement char. */
        term_put(t, (uint32_t)'?');
        return;
    }

    /* Inside a multibyte sequence: a continuation byte is required. */
    if (b < 0x80 || b > 0xBF)
    {
        /* Incomplete/aborted sequence: replacement char, then reprocess
           this byte as a fresh lead. */
        term_put(t, (uint32_t)'?');
        t->u8_need = 0;
        t->u8_got = 0;
        t->u8_val = 0;
        term_feed_text_byte(t, b);
        return;
    }

    t->u8_val = (t->u8_val << 6) | (uint32_t)(b & 0x3F);
    t->u8_got++;
    if (t->u8_got < t->u8_need)
        return; /* awaiting more continuation bytes */

    uint32_t cp = t->u8_val;
    int need = t->u8_need;
    t->u8_need = 0;
    t->u8_got = 0;
    t->u8_val = 0;
    if (need == 1 && cp < 0x80)
        cp = (uint32_t)'?';              /* overlong 2-byte */
    else if (need == 2 && cp < 0x800)
        cp = (uint32_t)'?';              /* overlong 3-byte */
    else if (need == 3 && cp < 0x10000)
        cp = (uint32_t)'?';              /* overlong 4-byte */
    if (cp > 0x10FFFF)
        cp = (uint32_t)'?';
    if ((cp & 0xFFFF) >= 0xD800 && (cp & 0xFFFF) <= 0xDFFF)
        cp = (uint32_t)'?';              /* UTF-16 surrogate */
    term_put(t, cp);
}

static void term_feed(struct term_state *t, const char *buf, size_t len)
{
    size_t i;
    if (!t || !buf)
        return;
    for (i = 0; i < len; i++)
    {
        unsigned char b = (unsigned char)buf[i];
        if (t->esc == 0)
        {
            if (b == 27)
            {
                t->esc = 1;
                t->u8_need = 0;
                t->u8_got = 0;
                t->u8_val = 0;
            }
            else
            {
                term_feed_text_byte(t, b);
            }
        }
        else if (t->esc == 1)
        {
            if (b == '[')
            {
                t->esc = 2;
                t->nparams = 0;
                t->params[0] = 0;
                t->private_mode = 0;
            }
            else if (b == ']')
            {
                t->esc = 3;
            }
            else if (b == '(' || b == ')')
            {
                t->esc = 4;
            }
            else if (b == '7')
            {
                t->saved_cx = t->cx;
                t->saved_cy = t->cy;
                t->esc = 0;
            }
            else if (b == '8')
            {
                t->cx = t->saved_cx;
                t->cy = t->saved_cy;
                term_clamp_cursor(t);
                t->esc = 0;
            }
            else if (b == 'M') /* reverse index */
            {
                if (t->cy > t->scroll_top)
                {
                    t->cy--;
                }
                else if (t->cy == t->scroll_top)
                {
                    term_insert_lines(t, 1);
                }
                t->esc = 0;
            }
            else if (b == 'c') /* RIS: full reset */
            {
                term_clear(t);
                t->cur_fg = TERM_COL_DEFAULT;
                t->cur_bg = TERM_COL_DEFAULT;
                t->cur_attr = 0;
                t->cursor_visible = 1;
                t->in_alt = 0;
                t->scroll_top = 0;
                t->scroll_bottom = t->rows - 1;
                t->esc = 0;
            }
            else
            {
                t->esc = 0;
            }
        }
        else if (t->esc == 2)
        {
            if (b >= '0' && b <= '9')
            {
                if (t->nparams == 0)
                {
                    t->nparams = 1;
                    t->params[0] = 0;
                }
                t->params[t->nparams - 1] =
                    t->params[t->nparams - 1] * 10 + (int)(b - '0');
                if (t->params[t->nparams - 1] > 9999)
                    t->params[t->nparams - 1] = 9999;
            }
            else if (b == ';')
            {
                if (t->nparams == 0)
                {
                    t->nparams = 1;
                    t->params[0] = 0;
                }
                if (t->nparams < 8)
                {
                    t->params[t->nparams] = 0;
                    t->nparams++;
                }
            }
            else if (b == '?')
            {
                t->private_mode = 1;
            }
            else if (b == ' ' || b == '"' || b == '\'' || b == '$')
            {
            }
            else if (b >= '@' && b <= '~')
            {
                term_handle_csi(t, (char)b);
                t->esc = 0;
            }
            else
            {
                t->esc = 0;
            }
        }
        else if (t->esc == 3)
        {
            if (b == '\a')
                t->esc = 0;
            else if (b == 27)
                t->esc = 5;
        }
        else if (t->esc == 4)
        {
            t->esc = 0;
        }
        else if (t->esc == 5)
        {
            if (b == '\\')
                t->esc = 0;
            else if (b == 27)
                t->esc = 5;
            else
                t->esc = 3;
        }
        else
        {
            t->esc = 0;
        }
    }
}

static void term_status(struct term_state *t, const char *s)
{
    if (!s)
        return;
    term_feed(t, s, strlen(s));
    term_feed(t, "\n", 1);
}

/* Absolute line lookup over history+live buffer (0 = oldest retained). */
static const struct term_cell *term_line_at(struct term_state *t, int absln)
{
    if (absln < t->hist_count)
    {
        int slot = t->hist_head - t->hist_count + absln;
        slot %= TERM_HIST_LINES;
        if (slot < 0)
            slot += TERM_HIST_LINES;
        return t->hist[slot];
    }
    int r = absln - t->hist_count;
    if (r < 0)
        r = 0;
    if (r > t->rows - 1)
        r = t->rows - 1;
    return t->cells[r];
}

/* Move the view by delta lines (+ = toward older lines). */
static void term_view_scroll(struct term_state *t, int delta)
{
    int noff = t->scroll_off + delta;
    if (noff < 0)
        noff = 0;
    if (noff > t->hist_count)
        noff = t->hist_count;
    if (noff == t->scroll_off)
        return;
    t->scroll_off = noff;
    term_mark_all(t);
}

/* ---- resize reflow: preserve all text across cols/rows changes ---- */

#define TERM_REFLOW_LINES (TERM_HIST_LINES + TERM_MAX_ROWS)
static struct term_cell g_reflow_buf[TERM_REFLOW_LINES][TERM_MAX_COLS];
static int g_reflow_lens[TERM_REFLOW_LINES];

static int term_cell_is_blank(const struct term_cell *c)
{
    return c->ch == ' ' && c->attr == 0;
}

static void term_row_blank(struct term_cell *row, const struct term_state *t)
{
    struct term_cell blank = term_blank_cell(t);
    int c;
    for (c = 0; c < TERM_MAX_COLS; c++)
        row[c] = blank;
}

/* Rewrap history+visible content into a new_cols x new_rows grid.
   The old placeholder logic blanked every cell at cols >= old_cols on
   grow (erasing the right-hand part of all text after a shrink+grow
   cycle) and made wrapped tails vanish on shrink (drawn/scrolled only
   within the new cols). Here every physical line is treated as a
   logical line (wrapped continuations keep their break, but NO
   character is lost), trailing blanks are trimmed, and lines rewrap to
   the new width: overflow wraps onto following lines, shrinking the
   height pushes top lines into scrollback, growing pulls rows back
   from the top of the visible area only. */
static void term_reflow(struct term_state *t, int new_cols, int new_rows)
{
    int old_cols = t->cols;
    int total_in, i, r, c, e;
    int emitted_total = 0, visible_count, hist_count_new, drop, visible_start;
    int cursor_logical, cursor_off = 0, cursor_e = -1, cursor_col = 0;
    struct term_cell blank = term_blank_cell(t);

    if (new_cols == old_cols && new_rows == t->rows)
        return;
    if (new_cols < 1) new_cols = 1;
    if (new_rows < 1) new_rows = 1;

    total_in = t->hist_count + t->rows;
    if (total_in > TERM_REFLOW_LINES)
        total_in = TERM_REFLOW_LINES;

    /* Snapshot input physical lines (history oldest->newest, then visible). */
    for (i = 0; i < total_in; i++)
    {
        const struct term_cell *src;
        int len;
        term_row_blank(g_reflow_buf[i], t);
        if (i < t->hist_count)
        {
            int slot = t->hist_head - t->hist_count + i;
            slot %= TERM_HIST_LINES;
            if (slot < 0)
                slot += TERM_HIST_LINES;
            src = t->hist[slot];
        }
        else
        {
            src = t->cells[i - t->hist_count];
        }
        for (c = 0; c < old_cols && c < TERM_MAX_COLS; c++)
            g_reflow_buf[i][c] = src[c];
        len = old_cols;
        while (len > 0 && term_cell_is_blank(&g_reflow_buf[i][len - 1]))
            len--;
        g_reflow_lens[i] = len;
    }

    /* Cursor: track its logical line + column offset through the rewrap. */
    cursor_logical = t->hist_count + t->cy;
    if (cursor_logical < 0) cursor_logical = 0;
    if (cursor_logical >= total_in) cursor_logical = total_in - 1;
    cursor_off = t->cx;
    if (cursor_off < 0) cursor_off = 0;
    if (cursor_off >= old_cols) cursor_off = old_cols - 1;
    if (g_reflow_lens[cursor_logical] < cursor_off + 1 &&
        cursor_off + 1 <= old_cols)
        g_reflow_lens[cursor_logical] = cursor_off + 1;

    /* Count emitted physical lines after rewrapping to new_cols. */
    for (i = 0; i < total_in; i++)
    {
        int len = g_reflow_lens[i];
        emitted_total += (len == 0) ? 1 : (len + new_cols - 1) / new_cols;
    }
    visible_count = emitted_total < new_rows ? emitted_total : new_rows;
    hist_count_new = emitted_total - visible_count;
    drop = 0;
    if (hist_count_new > TERM_HIST_LINES)
    {
        drop = hist_count_new - TERM_HIST_LINES;
        hist_count_new = TERM_HIST_LINES;
    }
    visible_start = emitted_total - visible_count;

    /* Reset destinations. */
    t->hist_head = 0;
    t->hist_count = 0;
    for (r = 0; r < TERM_MAX_ROWS; r++)
        term_row_blank(t->cells[r], t);

    /* Emit rewrapped lines: oldest dropped, then history ring, then the
       visible window (top-anchored: growing height leaves new blank
       rows below the prompt instead of shifting content down). */
    e = 0;
    for (i = 0; i < total_in; i++)
    {
        int len = g_reflow_lens[i];
        int segs = (len == 0) ? 1 : (len + new_cols - 1) / new_cols;
        int s;
        for (s = 0; s < segs; s++, e++)
        {
            struct term_cell *dst;
            int seg_start = s * new_cols;
            int seg_len = len - seg_start;
            if (seg_len > new_cols) seg_len = new_cols;
            if (seg_len < 0) seg_len = 0;
            if (i == cursor_logical)
            {
                int coff = cursor_off - seg_start;
                if (coff >= 0 && coff < new_cols)
                {
                    cursor_e = e;
                    cursor_col = coff;
                }
            }
            if (e < drop)
                continue; /* oldest history beyond the ring capacity */
            if (e < drop + hist_count_new)
            {
                dst = t->hist[t->hist_head];
                term_row_blank(dst, t);
                t->hist_head = (t->hist_head + 1) % TERM_HIST_LINES;
                t->hist_count++;
            }
            else
            {
                int vrow = e - visible_start;
                if (vrow < 0 || vrow >= new_rows)
                    continue;
                dst = t->cells[vrow];
            }
            for (c = 0; c < seg_len; c++)
                dst[c] = g_reflow_buf[i][seg_start + c];
        }
    }

    t->cols = new_cols;
    t->rows = new_rows;
    t->scroll_top = 0;
    t->scroll_bottom = new_rows - 1;
    t->scroll_off = 0;
    if (cursor_e >= 0)
    {
        int cy = cursor_e - visible_start;
        if (cy < 0) cy = 0;
        if (cy > new_rows - 1) cy = new_rows - 1;
        t->cy = cy;
        t->cx = cursor_col;
    }
    term_clamp_cursor(t);
    /* Alternate-screen saved content is discarded on resize (clients
       redraw on SIGWINCH); never let stale-width cells resurface. */
    for (r = 0; r < TERM_MAX_ROWS; r++)
        for (c = 0; c < TERM_MAX_COLS; c++)
            t->alt[r][c] = blank;
    term_mark_all(t);
}

/* Resolve a palette index (0..15, 16..231 cube, 232..255 gray,
   255 = default) to canonical 0x00RRGGBB. */
static uint32_t term_color_resolve(uint8_t idx, int is_fg)
{
    static const uint32_t pal16[16] = {
        0x000000u, 0x800000u, 0x008000u, 0x808000u,
        0x000080u, 0x800080u, 0x008080u, 0xC0C0C0u,
        0x808080u, 0xFF0000u, 0x00FF00u, 0xFFFF00u,
        0x0000FFu, 0xFF00FFu, 0x00FFFFu, 0xFFFFFFu
    };
    if (idx >= TERM_COL_DEFAULT)
        return is_fg ? C_FG : C_BG;
    if (idx < 16)
        return pal16[idx];
    if (idx < 232)
    {
        int n = idx - 16;
        int r = n / 36, g = (n / 6) % 6, b = n % 6;
        uint32_t cr = r ? (uint32_t)(55 + 40 * r) : 0;
        uint32_t cg = g ? (uint32_t)(55 + 40 * g) : 0;
        uint32_t cb = b ? (uint32_t)(55 + 40 * b) : 0;
        return (cr << 16) | (cg << 8) | cb;
    }
    {
        uint32_t v = (uint32_t)(8 + 10 * (idx - 232));
        return (v << 16) | (v << 8) | v;
    }
}

static uint32_t term_shade(uint32_t rgb, int pct)
{
    uint32_t r = (rgb >> 16) & 0xFFu, g = (rgb >> 8) & 0xFFu, b = rgb & 0xFFu;
    r = r * (uint32_t)pct / 100u;
    g = g * (uint32_t)pct / 100u;
    b = b * (uint32_t)pct / 100u;
    return (r << 16) | (g << 8) | b;
}

static void term_draw(struct axgui_fb *fb, struct term_state *t, int x0,
                      int y0, int r0, int r1)
{
    int r;
    if (!fb || !fb->px || !t)
        return;
    if (r0 < 0)
        r0 = 0;
    if (r1 > t->rows - 1)
        r1 = t->rows - 1;
    {
        int base = t->hist_count - t->scroll_off;
        for (r = r0; r <= r1; r++)
        {
            const struct term_cell *row = term_line_at(t, base + r);
            int c;
            for (c = 0; c < t->cols; c++)
            {
                const struct term_cell *cell = &row[c];
                uint32_t fg = term_color_resolve(cell->fg, 1);
                uint32_t bg = term_color_resolve(cell->bg, 0);
                int cx = x0 + c * FONT_WIDTH;
                int cy = y0 + r * FONT_HEIGHT;
                if (cell->attr & TERM_ATTR_BOLD)
                {
                    if (cell->fg < 8)
                    {
                        fg = term_color_resolve((uint8_t)(cell->fg + 8), 1);
                    }
                    else if (cell->fg != TERM_COL_DEFAULT)
                    {
                        /* Brighten cube/gray colors toward white. */
                        uint32_t rr = (fg >> 16) & 0xFFu, gg = (fg >> 8) & 0xFFu, bb = fg & 0xFFu;
                        rr += (255 - rr) / 4; gg += (255 - gg) / 4; bb += (255 - bb) / 4;
                        fg = (rr << 16) | (gg << 8) | bb;
                    }
                }
                if (cell->attr & TERM_ATTR_DIM)
                    fg = term_shade(fg, 60);
                if (cell->attr & TERM_ATTR_REVERSE)
                {
                    uint32_t tmp = fg;
                    fg = bg;
                    bg = tmp;
                }
                axgui_glyph(fb, cell->ch, cx, cy, fg, bg);
                if (cell->attr & TERM_ATTR_UNDERLINE)
                    axgui_fill(fb, cx, cy + FONT_HEIGHT - 1, FONT_WIDTH, 1, fg);
            }
        }
    }
    if (t->cursor_visible && t->scroll_off == 0 && t->cx >= 0 && t->cx < t->cols &&
        t->cy >= r0 && t->cy <= r1)
    {
        axgui_fill(fb, x0 + t->cx * FONT_WIDTH, y0 + t->cy * FONT_HEIGHT,
                   FONT_WIDTH, FONT_HEIGHT, C_ACCENT);
    }
}

/* Translate one compositor key code into terminal input bytes. */
static int term_key_bytes(uint32_t code, char *out)
{
    if (!out)
        return 0;
    if (code == '\n' || code == '\r')
    {
        out[0] = '\n';
        return 1;
    }
    if (code == 127 || code == 8)
    {
        out[0] = 127;
        return 1;
    }
    if (code == 27)
    {
        out[0] = 27;
        return 1;
    }
    if (code == AXINPUT_KEY_UP)
    {
        out[0] = 27; out[1] = '['; out[2] = 'A';
        return 3;
    }
    if (code == AXINPUT_KEY_DOWN)
    {
        out[0] = 27; out[1] = '['; out[2] = 'B';
        return 3;
    }
    if (code == AXINPUT_KEY_RIGHT)
    {
        out[0] = 27; out[1] = '['; out[2] = 'C';
        return 3;
    }
    if (code == AXINPUT_KEY_LEFT)
    {
        out[0] = 27; out[1] = '['; out[2] = 'D';
        return 3;
    }
    if (code == AXINPUT_KEY_HOME)
    {
        out[0] = 27; out[1] = '['; out[2] = 'H';
        return 3;
    }
    if (code == AXINPUT_KEY_END)
    {
        out[0] = 27; out[1] = '['; out[2] = 'F';
        return 3;
    }
    if (code >= 32 && code < 127)
    {
        out[0] = (char)code;
        return 1;
    }
    if (code >= 1 && code < 32)
    {
        out[0] = (char)code;
        return 1;
    }
    return 0;
}

/* ---- helper utilities ---- */

static int write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    int tries = 0;
    if (!buf)
        return -1;
    while (off < len)
    {
        long r = write(fd, buf + off, len - off);
        if (r > 0)
        {
            off += (size_t)r;
            tries = 0;
            continue;
        }
        if (r == 0)
        {
            if (++tries > 1000)
                return -1;
            axgui_msleep(1);
            continue;
        }
        return -1;
    }
    return 0;
}

static void close_extra_fds(int keep_a, int keep_b, int keep_c, int keep_d)
{
    int fd;
    for (fd = 0; fd < AXTERM_MAX_FD; fd++)
    {
        if (fd == 0 || fd == 1 || fd == 2)
            continue;
        if (fd == keep_a || fd == keep_b || fd == keep_c || fd == keep_d)
            continue;
        close(fd);
    }
}

/* SIGKILL the process tree rooted at `root` (children before parents). */
static void kill_process_tree(long root)
{
    struct proc_info ps[64];
    int marked[64];
    int depth[64];
    long self;
    int n, i, j, pass;
    if (root <= 0)
        return;
    self = sys_getpid();
    if (root == self)
        return;
    for (pass = 0; pass < 3; pass++)
    {
        int maxd = 0;
        int changed;
        int root_seen = 0;
        n = sys_ps(ps, 64);
        if (n <= 0)
        {
            kill((int)root, SIGKILL);
            return;
        }
        if (n > 64)
            n = 64;
        for (i = 0; i < n; i++)
        {
            marked[i] = 0;
            depth[i] = -1;
            if (ps[i].pid == (int)root)
                root_seen = 1;
        }
        if (!root_seen)
            return;
        for (i = 0; i < n; i++)
        {
            if (ps[i].pid == (int)root)
                marked[i] = 1;
        }
        for (;;)
        {
            changed = 0;
            for (i = 0; i < n; i++)
            {
                if (marked[i] || ps[i].pid <= 0)
                    continue;
                for (j = 0; j < n; j++)
                {
                    if (marked[j] && ps[i].parent_pid == ps[j].pid)
                    {
                        marked[i] = 1;
                        changed = 1;
                        break;
                    }
                }
            }
            if (!changed)
                break;
        }
        for (i = 0; i < n; i++)
        {
            if (ps[i].pid == (int)root)
                depth[i] = 0;
        }
        for (;;)
        {
            changed = 0;
            for (i = 0; i < n; i++)
            {
                if (!marked[i] || depth[i] >= 0)
                    continue;
                for (j = 0; j < n; j++)
                {
                    if (marked[j] && depth[j] >= 0 &&
                        ps[i].parent_pid == ps[j].pid)
                    {
                        depth[i] = depth[j] + 1;
                        changed = 1;
                        break;
                    }
                }
            }
            if (!changed)
                break;
        }
        for (i = 0; i < n; i++)
        {
            if (!marked[i])
                continue;
            if (depth[i] < 0)
                depth[i] = 1000;
            if (depth[i] > maxd && depth[i] < 1000)
                maxd = depth[i];
        }
        {
            int d;
            for (d = maxd + 1; d >= 0; d--)
            {
                for (i = 0; i < n; i++)
                {
                    if (marked[i] && depth[i] == d &&
                        ps[i].pid != (int)self && ps[i].pid != (int)root)
                        kill(ps[i].pid, SIGKILL);
                }
            }
        }
        kill((int)root, SIGKILL);
    }
}

/* Blocking wait with a deadline. */
static int reap_child_deadline(long pid, int *status, int timeout_ms)
{
    int waited = 0;
    int st = 0;
    long q;
    if (pid <= 0)
        return -1;
    for (;;)
    {
        errno = 0;
        q = sys_waitpid_nb((int)pid, &st);
        if (q == pid)
        {
            if (status)
                *status = st;
            return 0;
        }
        if (q < 0 && errno == ECHILD)
            return 0;
        if (waited >= timeout_ms)
            return -1;
        axgui_msleep(10);
        waited += 10;
    }
}

static int shell_spawn(struct shell_session *s, int uid, int gid)
{
    int master = -1;
    int slave = -1;
    int slot = -1;
    long pid;
    if (!s)
        return -1;
    s->pid = -1;
    s->master = -1;
    s->slave = -1;
    /* PTY instead of pipes: the shell (and everything it runs) must see
       a tty on stdin/stdout (isatty, job fg routing for Ctrl-C). */
    /* Canonical devfs mount is /Devices (there is no /devices alias;
       lowercase opens fail). Fall back to lowercase for robustness. */
    master = open("/Devices/ptmx", O_RDWR);
    if (master < 0)
        master = open("/devices/ptmx", O_RDWR);
    if (master < 0)
        return -1;
    if (ioctl(master, PTY_IOC_GETIDX, &slot) < 0 || slot < 0)
    {
        close(master);
        return -1;
    }
    {
        char path[32];
        snprintf(path, sizeof(path), "/Devices/pts%d", slot);
        slave = open(path, O_RDWR);
        if (slave < 0)
        {
            snprintf(path, sizeof(path), "/devices/pts%d", slot);
            slave = open(path, O_RDWR);
        }
    }
    if (slave < 0)
    {
        close(master);
        return -1;
    }
    /* Raw input (sh does its own echo/line editing per char) + ISIG so
       Ctrl-C still signals the foreground instead of arriving as ^C;
       output keeps NL -> CR-NL mapping. Winsize from the term grid. */
    {
        struct pty_termios tm;
        struct pty_winsz wz;
        memset(&tm, 0, sizeof(tm));
        tm.iflag = PTY_IFLAG_ISIG;
        tm.oflag = PTY_OFLAG_OPOST | PTY_OFLAG_ONLCR;
        tm.rows = (uint16_t)(g_term.rows > 0 ? g_term.rows : 24);
        tm.cols = (uint16_t)(g_term.cols > 0 ? g_term.cols : 80);
        ioctl(slave, PTY_IOC_SETTERM, &tm);
        memset(&wz, 0, sizeof(wz));
        wz.rows = tm.rows;
        wz.cols = tm.cols;
        ioctl(slave, TIOCSWINSZ_AX, &wz);
    }
    pid = sys_fork();
    if (pid < 0)
    {
        close(master);
        close(slave);
        return -1;
    }
    if (pid == 0)
    {
        char *argv[2];
        char *envp[2];
        int fd;
        if (dup2(slave, 0) < 0)
            sys_exit(127);
        if (dup2(slave, 1) < 0)
            sys_exit(127);
        if (dup2(slave, 2) < 0)
            sys_exit(127);
        for (fd = 3; fd < AXTERM_MAX_FD; fd++)
            close(fd);
        if (uid >= 0)
        {
            if (setgid((gid_t)gid) < 0 || setuid((uid_t)uid) < 0)
            {
                write(2, "axterm: cannot drop privileges\n", 31);
                sys_exit(127);
            }
        }
        argv[0] = "sh";
        argv[1] = 0;
        envp[0] = "TERM=vt100";
        envp[1] = 0;
        execve("/bin/sh", argv, envp);
        write(2, "axterm: cannot exec /bin/sh\n", 28);
        sys_exit(127);
    }
    close(slave);
    s->pid = pid;
    s->master = master;
    s->slave = -1;
    /* Record the session leader so the kernel mirrors SYS_SETFG. */
    ioctl(master, PTY_IOC_SETFG, (void *)(uintptr_t)pid);
    return 0;
}

/* ---- axw compositor client mode using axmui for surface lifecycle ---- */

static int g_axw_fd = -1;
static struct axw_display *g_disp = 0;
static struct axw_compositor *g_comp = 0;
static struct axw_shm *g_shm = 0;
static struct axw_surface *g_surf = 0;
static struct axw_buffer *g_buf = 0;
static long g_shmid = -1;
static uint32_t g_surf_id = 0;
static uint8_t *g_buf_map = 0;
static struct axgui_fb g_fb;

static int g_running = 1;
static int g_shell_in = -1;
static long g_shell_pid = -1;
static int g_shell_gone = 0;
static int g_shell_status = 1;
static int g_out_eof = 0;
static int g_need_render = 1;

static int g_prev_cx = -1;
static int g_prev_cy = -1;
static int g_rendered_once = 0;

static void axterm_paint_full(void);

static int axterm_axw_event_handler(struct axw_display *d,
                                    uint32_t sender_id,
                                    uint16_t opcode,
                                    const uint32_t *args, int nargs)
{
    (void)d;
    /* Only process events addressed to our own surface. */
    if (!g_surf || sender_id != g_surf_id)
        return 0;

    if (opcode == AXW_SURFACE_CLOSE)
    {
        g_running = 0;
        return 0;
    }
    if (opcode == AXW_SURFACE_CONFIGURE && nargs >= 3)
    {
        int nw = (int)args[1], nh = (int)args[2];
        long new_shmid;
        uint8_t *map;
        struct axw_buffer *new_buf;
        struct axw_buffer *old_buf;
        long old_shmid;
        int new_cols, new_rows, r, c;
        if (nw < 200 || nh < 120 || !g_surf || !g_shm)
            return 0;
        if ((uint32_t)nw == g_fb.w && (uint32_t)nh == g_fb.h)
            return 0;
        new_shmid = shm_create((size_t)nw * (size_t)nh * 4u);
        if (new_shmid <= 0)
            return 0;
        map = (uint8_t *)shm_attach(new_shmid);
        if (!map)
        {
            shm_destroy(new_shmid);
            return 0;
        }
        new_buf = axw_shm_create_pool(g_shm, new_shmid, (uint32_t)nw,
                                      (uint32_t)nh, AXW_FORMAT_XRGB8888);
        if (!new_buf)
        {
            shm_destroy(new_shmid);
            return 0;
        }
        /* Rewrap the text grid first (preserves every character), then
           paint the NEW buffer fully BEFORE attaching it: the server's
           first composite of the new buffer already shows content
           instead of flashing the zeroed allocation. */
        new_cols = (nw - 16) / FONT_WIDTH;
        new_rows = (nh - 36) / FONT_HEIGHT;
        if (new_cols < 8) new_cols = 8;
        if (new_rows < 4) new_rows = 4;
        if (new_cols > TERM_MAX_COLS) new_cols = TERM_MAX_COLS;
        if (new_rows > TERM_MAX_ROWS) new_rows = TERM_MAX_ROWS;
        term_reflow(&g_term, new_cols, new_rows);
        old_buf = g_buf;
        old_shmid = g_shmid;
        g_buf = new_buf;
        g_shmid = new_shmid;
        g_fb.w = (uint32_t)nw;
        g_fb.h = (uint32_t)nh;
        g_fb.pitch = (uint32_t)nw * 4u;
        g_fb.size = (uint64_t)nw * (uint64_t)nh * 4u;
        g_fb.px = (uint32_t *)map;
        g_fb.handle = new_buf->id;
        axterm_paint_full();
        axw_surface_attach(g_surf, new_buf, 0, 0);
        axw_surface_damage(g_surf, 0, 0, nw, nh);
        axw_surface_commit(g_surf);
        if (old_buf)
            axw_buffer_destroy(old_buf);
        if (old_shmid > 0)
            shm_destroy(old_shmid);
        if (g_shell_in >= 0)
        {
            struct pty_winsz wz;
            memset(&wz, 0, sizeof(wz));
            wz.rows = (uint16_t)g_term.rows;
            wz.cols = (uint16_t)g_term.cols;
            ioctl(g_shell_in, TIOCSWINSZ_AX, &wz);
        }
        g_rendered_once = 1;
        g_prev_cx = g_term.cx;
        g_prev_cy = g_term.cy;
        g_term.dirty_first = -1;
        g_term.dirty_last = -1;
        g_need_render = 0;
        (void)r; (void)c;
        return 0;
    }
    if (opcode == AXW_KEYBOARD_KEY)
    {
        if (nargs < 2)
            return 0;
        uint32_t kc = args[1];
        if (nargs >= 3 && !(args[2] & AXW_KEY_FLAG_PRESS))
            return 0; /* key release: terminal input is press-driven */
        if (kc == AXINPUT_KEY_PGUP)
        {
            term_view_scroll(&g_term, g_term.rows - 1);
            g_need_render = 1;
            return 0;
        }
        if (kc == AXINPUT_KEY_PGDN)
        {
            term_view_scroll(&g_term, -(g_term.rows - 1));
            g_need_render = 1;
            return 0;
        }
        /* Ctrl+key -> control byte (Ctrl-C = 3, Ctrl-D = 4, ...). The
           kernel reports the plain keycode plus MOD_CTRL; terminals
           translate, toolkits ignore chords. */
        if (nargs >= 3 && (AXW_KEY_MODS(args[2]) & AXINPUT_MOD_CTRL) &&
            g_shell_in >= 0)
        {
            int c = (int)kc;
            int out = -1;
            if (c >= 'a' && c <= 'z') out = c & 0x1F;
            else if (c >= 'A' && c <= 'Z') out = c & 0x1F;
            else if (c >= '@' && c <= '_') out = c & 0x1F;
            else if (c == '?') out = 127;
            if (out >= 0)
            {
                char b = (char)out;
                write_all(g_shell_in, &b, 1);
                return 0;
            }
        }
        char seq[4];
        int n = term_key_bytes(kc, seq);
        if (n > 0 && g_shell_in >= 0)
            write_all(g_shell_in, seq, (size_t)n);
        return 0;
    }
    if (opcode == AXW_POINTER_AXIS)
    {
        if (nargs >= 3)
        {
            int32_t steps = (int32_t)args[2];
            if (steps != 0)
            {
                term_view_scroll(&g_term, 3 * steps);
                g_need_render = 1;
            }
        }
        return 0;
    }
    if (opcode == AXW_POINTER_BUTTON || opcode == AXW_POINTER_MOTION)
    {
        /* Terminal doesn't use mouse buttons/motion. */
        return 0;
    }
    return 0;
}

/* Scrollbar thumb/track at the right edge of the text area. */
static void axterm_draw_scrollbar(void)
{
    int track_x, track_y = 28, track_h, thumb_h, thumb_y;
    if (g_term.hist_count <= 0)
        return;
    track_x = (int)g_fb.w - 6;
    track_h = g_term.rows * FONT_HEIGHT;
    axgui_fill(&g_fb, track_x, track_y, 4, track_h, C_BAR);
    thumb_h = (track_h * g_term.rows) / (g_term.hist_count + g_term.rows);
    if (thumb_h < 10)
        thumb_h = 10;
    if (thumb_h > track_h)
        thumb_h = track_h;
    thumb_y = track_y + (track_h - thumb_h) *
                          (g_term.hist_count - g_term.scroll_off) /
                          g_term.hist_count;
    axgui_fill(&g_fb, track_x, thumb_y, 4, thumb_h, C_ACCENT);
}

/* Full repaint into g_fb only (no damage/commit): used by the resize
   path, which paints the new buffer before attaching it. */
static void axterm_paint_full(void)
{
    axgui_fill(&g_fb, 0, 0, (int)g_fb.w, (int)g_fb.h, C_BG);
    axgui_fill(&g_fb, 0, 0, (int)g_fb.w, 24, C_BAR);
    axgui_text(&g_fb, "axterm - /bin/sh", 8, 4, C_FG, C_BAR);
    term_draw(&g_fb, &g_term, 8, 28, 0, g_term.rows - 1);
    axterm_draw_scrollbar();
}

static void axterm_render_frame(void)
{
    int have_dirty = g_term.dirty_first >= 0;
    int cursor_moved = (g_prev_cx != g_term.cx || g_prev_cy != g_term.cy);

    if (g_rendered_once && (have_dirty || cursor_moved))
    {
        /* Partial update: repaint only changed rows (plus the rows the
           cursor moved between) and damage only that pixel rect. */
        int first = g_term.rows - 1;
        int last = 0;
        if (have_dirty)
        {
            first = g_term.dirty_first;
            last = g_term.dirty_last;
        }
        if (g_prev_cy >= 0)
        {
            if (g_prev_cy < first)
                first = g_prev_cy;
            if (g_prev_cy > last)
                last = g_prev_cy;
        }
        if (g_term.cy < first)
            first = g_term.cy;
        if (g_term.cy > last)
            last = g_term.cy;
        if (first < 0)
            first = 0;
        if (last > g_term.rows - 1)
            last = g_term.rows - 1;
        term_draw(&g_fb, &g_term, 8, 28, first, last);
        axterm_draw_scrollbar();
        {
            int dmg_w = g_term.hist_count > 0 ? (int)g_fb.w - 10
                                              : g_term.cols * FONT_WIDTH;
            axw_surface_damage(g_surf, 8, 28 + first * FONT_HEIGHT, dmg_w,
                               (last - first + 1) * FONT_HEIGHT);
        }
        axw_surface_commit(g_surf);
    }
    else if (g_rendered_once)
    {
        /* Nothing changed since the last frame. */
    }
    else
    {
        axterm_paint_full();
        axw_surface_damage(g_surf, 0, 0, g_fb.w, g_fb.h);
        axw_surface_commit(g_surf);
        g_rendered_once = 1;
    }
    g_term.dirty_first = -1;
    g_term.dirty_last = -1;
    g_prev_cx = g_term.cx;
    g_prev_cy = g_term.cy;
}

static int run_axw_client(const char *initial_cmd, int uid, int gid)
{
    struct shell_session sh;
    char out[TERM_OUT_CHUNK];
    int shell_status = 1;

    /* Connect to display server */
    g_axw_fd = axw_connect("/devices/axw0");
    if (g_axw_fd < 0)
        g_axw_fd = axw_connect("/Devices/axw0");
    if (g_axw_fd < 0)
    {
        printf("axterm: cannot connect to /devices/axw0\n");
        return 1;
    }

    g_disp = axw_display_create(g_axw_fd);
    if (!g_disp)
    {
        printf("axterm: display create failed\n");
        close(g_axw_fd);
        return 1;
    }
    axw_display_set_event_handler(g_disp, axterm_axw_event_handler, NULL);

    /* Bind globals */
    struct axw_registry *reg = axw_display_get_registry(g_disp);
    if (!reg)
    {
        printf("axterm: registry bind failed\n");
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }
    g_comp = axw_registry_bind_compositor(reg);
    g_shm = axw_registry_bind_shm(reg);
    if (!g_comp || !g_shm)
    {
        printf("axterm: compositor/shm bind failed\n");
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }

    /* Use axmui only for surface lifecycle (shm + buffer + surface + attach) */
    axmui_app_t *app = axmui_app_create();
    if (!app)
    {
        printf("axterm: axmui_app_create failed\n");
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }

    axmui_window_t *win = axmui_window_create(app, "Terminal", AXTERM_W, AXTERM_H);
    if (!win)
    {
        printf("axterm: axmui_window_create failed\n");
        axmui_app_destroy(app);
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }

    if (axmui_window_attach_axw(win, g_disp, g_comp, g_shm, AXTERM_W, AXTERM_H) < 0)
    {
        printf("axterm: axmui_window_attach_axw failed\n");
        axmui_app_destroy(app);
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }
    g_surf_id = win->surf_id;
    g_surf = win->surf;
    g_buf = win->buf;
    g_fb = win->fb; /* use axmui's framebuffer for direct drawing */
    g_shmid = win->shmid;

    /* Size the terminal grid to the surface body. Text is drawn at (8,28),
       so leave an 8px margin on the right and at the bottom. */
    term_init(&g_term, (int)(g_fb.w - 16) / FONT_WIDTH,
              (int)(g_fb.h - 36) / FONT_HEIGHT);

    /* Destroy axmui app - we only needed it for surface lifecycle */
    axmui_app_destroy(app);

    /* Spawn shell */
    if (shell_spawn(&sh, uid, gid) < 0)
    {
        printf("axterm: cannot start /bin/sh\n");
        shm_destroy(g_shmid);
        axw_display_destroy(g_disp);
        close(g_axw_fd);
        return 1;
    }

    if (initial_cmd && initial_cmd[0])
    {
        size_t n = strlen(initial_cmd);
        if (n + 1 < sizeof(out))
        {
            out[n++] = '\n';
            out[n] = 0;
            write_all(sh.master, out, n);
        }
    }

    /* Keyboard input goes to the PTY master (g_shell_in). */
    g_shell_in = sh.master;
    g_shell_pid = sh.pid;

    /* Make shell output pipe non-blocking */
    fcntl(sh.master, F_SETFL, O_NONBLOCK);

    /* Initial render */
    axterm_render_frame();

    for (;;)
    {
        int had_work = 0;
        /* Dispatch axw events (keyboard input, etc.) */
        if (axw_dispatch(g_disp) > 0)
            had_work = 1;

        if (!g_running)
            break;

        /* Drain shell output */
        long r = read(sh.master, out, sizeof(out));
        if (r > 0)
        {
            term_feed(&g_term, out, (size_t)r);
            g_need_render = 1;
            had_work = 1;
        }
        else if (r == 0)
        {
            g_out_eof = 1;
            had_work = 1;
        }

        /* Check if shell exited */
        if (!g_shell_gone)
        {
            int st = 0;
            long q;
            errno = 0;
            q = sys_waitpid_nb((int)sh.pid, &st);
            if (q == sh.pid)
            {
                g_shell_gone = 1;
                g_shell_status = st;
                char done[64];
                snprintf(done, sizeof(done), "[shell exited, status %d]", st);
                term_status(&g_term, done);
                g_need_render = 1;
            }
            else if (q < 0 && errno == ECHILD)
            {
                g_shell_gone = 1;
            }
        }

        /* Re-render if dirty */
        if (g_need_render)
        {
            g_need_render = 0;
            axterm_render_frame();
            had_work = 1;
        }

        if (g_out_eof && g_shell_gone)
            break;
        if (g_out_eof && !g_shell_gone)
        {
            kill_process_tree(sh.pid);
            if (reap_child_deadline(sh.pid, &g_shell_status, 2000) == 0)
            {
                g_shell_gone = 1;
                break;
            }
            axgui_msleep(10);
        }
        else if (had_work)
            sys_yield();
        else
        {
            struct pollfd pfds[2];
            int nf = 0;
            pfds[nf].fd = g_axw_fd;
            pfds[nf].events = POLLIN;
            pfds[nf].revents = 0;
            nf++;
            if (sh.master >= 0)
            {
                pfds[nf].fd = sh.master;
                pfds[nf].events = POLLIN;
                pfds[nf].revents = 0;
                nf++;
            }
            poll(pfds, (unsigned long)nf, 20);
        }
    }

    /* Cleanup */
    kill_process_tree(sh.pid);
    if (g_shell_in >= 0)
        close(g_shell_in);
    close(sh.master);
    shm_destroy(g_shmid);
    axw_display_destroy(g_disp);
    close(g_axw_fd);
    g_surf = 0;
    g_disp = 0;
    g_comp = 0;
    g_shm = 0;
    g_buf = 0;

    return g_shell_status;
}

int main(int argc, char **argv)
{
    const char *initial_cmd = 0;
    int uid = -1;
    int gid = -1;

    /* Parse args: axterm [-c cmd...] [--user <uid> <gid>] */
    int i = 1;
    while (i < argc)
    {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
        {
            initial_cmd = argv[i + 1];
            i += 2;
        }
        else if (strcmp(argv[i], "--user") == 0 && i + 2 < argc)
        {
            long u, g;
            char *end_u, *end_g;
            u = strtol(argv[i + 1], &end_u, 10);
            g = strtol(argv[i + 2], &end_g, 10);
            if (*end_u == 0 && *end_g == 0 && u >= 0 && g >= 0)
            {
                uid = (int)u;
                gid = (int)g;
            }
            i += 3;
        }
        else
        {
            i++;
        }
    }

    (void)initial_cmd;

    return run_axw_client(initial_cmd, uid, gid);
}
