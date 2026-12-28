/* axbrowser - minimal tabbed web browser for axiomeOS (HTTP + HTTPS).
 * Ctrl+T new tab, Ctrl+W close, Ctrl+L address, Ctrl+R reload,
 * Backspace back, arrows / PgUp / PgDn / wheel scroll. */
#include "http_client.c" /* reuses its URL parser, TLS glue and reader */
#include "axw-protocol.h"
#include "axw-client.h"
#include "axgui.h"
#include "ft_font.h"
#include "wm_abi.h"

#define URLN 512
#define BODY_CAP (512 * 1024)
#define POOLN (256 * 1024)
#define ITEMS 12000
#define TABS 6
#define HIST 8
#define TOP 66 /* tab strip 30 + toolbar 36 */
#define FONT_MAX 16 /* max fonts in a fallback list */

#define C_PAGE 0x101418u
#define C_STRIP 0x0F1722u
#define C_BAR 0x1E2A3Au
#define C_TAB 0x2B3B55u
#define C_ACC 0x5E81ACu
#define C_FG 0xD8DEE9u
#define C_DIM 0x7B869Cu
#define C_LINK 0x88C0D0u

struct tab {
    char url[URLN], title[64], hist[HIST][URLN];
    char *html;
    int nh, plain, scroll;
};
struct item {
    int x, y, w, h;
    uint32_t color;
    const char *text, *href; /* text == 0: horizontal rule */
    struct ft_font **fonts;  /* fallback list, priority order */
    int nfonts;
};

static struct tab tabs[TABS];
static int ntabs, cur;
static struct item items[ITEMS];
static int nitems, pooln, page_h;
static char pool[POOLN];
/* Loaded fonts, highest priority first. Put emoji/symbol fonts (Twemoji)
   ahead of the basic UI fonts so their glyphs take precedence. */
static struct ft_font *g_body[FONT_MAX];
static int g_nbody, g_body_lh;  /* body text @16px */
static struct ft_font *g_head[FONT_MAX];
static int g_nhead, g_head_lh;  /* headings @24px */
static struct axgui_fb fb;
static struct axw_shm *shm;
static struct axw_surface *surf;
static struct axw_buffer *buf;
static long shmid = -1;
static uint32_t sid, prev_btn;
static char addr[URLN];
static int typing, fresh, running = 1, dirty = 1, relayout = 1, pending;

/* ---- network ---- */

static void join_url(const char *base, const char *ref, char *out)
{
    char t[URLN];
    const char *h = strstr(base, "://"), *root, *cut;
    h = h ? h + 3 : base;
    root = strchr(h, '/');
    if (strstr(ref, "://")) cut = base;
    else if (ref[0] == '/' && ref[1] == '/') cut = h - 2;
    else if (ref[0] == '/') cut = root ? root : base + strlen(base);
    else if (ref[0] == '?') cut = base + strcspn(base, "?");
    else cut = root ? strrchr(h, '/') + 1 : base + strlen(base);
    size_t n = (size_t)(cut - base);
    memcpy(t, base, n);
    t[n] = 0;
    if (!root && ref[0] != '/' && !strstr(ref, "://") && n + 1 < URLN)
        strcat(t, "/");
    strncat(t, ref, URLN - 1 - strlen(t));
    strcpy(out, t);
}

/* Follows redirects (updating url). Returns 0 or an error message. */
static const char *fetch(char *url, char *body, int *plain)
{
    static struct reader r;
    static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
    static br_x509_trust_anchor *tas;
    static size_t ntas;

    char ua[256];
    {
        struct utsname u;
        if (uname(&u) == 0)
            snprintf(ua, sizeof(ua), "axbrowser/1.0 (%s %s; %s)",
                     u.sysname, u.release, u.machine);
        else
            snprintf(ua, sizeof(ua), "axbrowser/1.0");
    }

    for (int hop = 0; hop < 6; hop++)
    {
        char host[128], path[256], req[512], line[URLN], loc[URLN];
        int port, tls, status, ok = 1;
        unsigned int ip = 0;

        if (parse_url(url, host, sizeof(host), &port, path, sizeof(path), &tls))
            return "That address is not valid.";
        if (dns_resolve(host, &ip))
            return "The host name could not be resolved.";
        int fd = sock_create(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return "No socket available.";
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = (unsigned short)((port >> 8) | ((port & 0xFF) << 8));
        sa.sin_addr = ip;
        if (sock_connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
        {
            sock_close(fd);
            return "Could not connect to the server.";
        }
        memset(&r, 0, sizeof(r));
        r.fd = fd;
        r.use_tls = tls;
        snprintf(req, sizeof(req),
                 "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\n"
                 "Connection: close\r\n\r\n", path, host, ua);
        if (tls)
        {
            if (!tas)
                tas = tls_get_trust_anchors("/System/Certificates/cacert.pem", &ntas);
            ok = tas && ntas;
            if (ok)
            {
                br_ssl_client_init_full(&r.sc, &r.xc, tas, ntas);
                br_ssl_engine_set_buffer(&r.sc.eng, iobuf, sizeof(iobuf), 1);
                ok = br_ssl_client_reset(&r.sc, host, 0);
            }
            if (ok)
            {
                br_sslio_init(&r.ioc, &r.sc.eng, tls_read_cb, &r.fd,
                              tls_write_cb, &r.fd);
                ok = br_sslio_write_all(&r.ioc, req, strlen(req)) >= 0 &&
                     br_sslio_flush(&r.ioc) >= 0;
            }
        }
        else
            ok = sock_send(fd, req, strlen(req)) == (long)strlen(req);
        if (!ok || rd_line(&r, line, sizeof(line)) || strncmp(line, "HTTP/", 5))
        {
            sock_close(fd);
            return tls ? "The secure connection failed." : "No response from the server.";
        }
        char *sp = strchr(line, ' ');
        status = sp ? atoi(sp + 1) : 0;
        loc[0] = 0;
        *plain = 0;
        while (!rd_line(&r, line, sizeof(line)) && line[0])
        {
            char *v = strchr(line, ':');
            if (!v) continue;
            for (v++; *v == ' '; v++) {}
            if (ci_prefix(line, "location:")) strcpy(loc, v);
            if (ci_prefix(line, "content-type:") && ci_prefix(v, "text/plain"))
                *plain = 1;
        }
        if (status >= 300 && status < 400 && loc[0])
        {
            sock_close(fd);
            join_url(url, loc, url);
            continue;
        }
        size_t n = 0;
        while (n < BODY_CAP && !rd_fill(&r))
        {
            size_t take = r.len - r.pos;
            if (take > BODY_CAP - n) take = BODY_CAP - n;
            memcpy(body + n, r.buf + r.pos, take);
            n += take;
            r.pos += take;
        }
        body[n] = 0;
        sock_close(fd);
        return 0;
    }
    return "Too many redirects.";
}

/* ---- HTML to positioned words ---- */

static int L, W, pen, py, lineh, gapped, space, pre, bold, head, wn;
static const char *href;
static char word[256];

static const char *keep(const char *s)
{
    size_t n = strlen(s) + 1;
    if (pooln + n > POOLN) return "";
    char *d = pool + pooln;
    memcpy(d, s, n);
    pooln += n;
    return d;
}

static void para_break(int gap)
{
    if (pen) { py += lineh + 4; pen = 0; lineh = 0; }
    if (py && gap > gapped) { py += gap - gapped; gapped = gap; }
    space = 0;
}

static void add_item(const char *text, int x, int w, int h, uint32_t color,
                     struct ft_font **fonts, int nfonts)
{
    if (nitems >= ITEMS) return;
    struct item *it = &items[nitems++];
    it->x = x; it->y = py; it->w = w; it->h = h; it->color = color;
    it->text = text; it->href = href;
    it->fonts = fonts; it->nfonts = nfonts;
}

static void flush_word(void)
{
    if (!wn) return;
    word[wn] = 0;
    wn = 0;
    struct ft_font **fonts = head ? g_head : g_body;
    int nfonts = head ? g_nhead : g_nbody;
    int w = ft_font_text_width_fallback(fonts, nfonts, word);
    int h = ft_font_fallback_line_height(fonts, nfonts);
    if (pen && space)
        pen += ft_font_text_width_fallback(fonts, nfonts, " ");
    if (pen && pen + w > W && !pre)
        para_break(0);
    add_item(keep(word), L + pen, w, h, href ? C_LINK : C_FG, fonts, nfonts);
    pen += w;
    if (h > lineh)
        lineh = h;
    space = gapped = 0;
}

static void put(const char *s)
{
    while (*s && wn < 250) word[wn++] = *s++;
}

/* Decode the entity at s (which is '&') into out; returns bytes consumed. */
static int entity(const char *s, char *out)
{
    static const char *names[] = {"amp;", "&", "lt;", "<", "gt;", ">",
        "quot;", "\"", "apos;", "'", "nbsp;", " ", "copy;", "©", "mdash;", "—",
        "ndash;", "–", "hellip;", "…", "rsquo;", "’", "lsquo;", "‘",
        "ldquo;", "“", "rdquo;", "”", 0};
    for (int i = 0; names[i]; i += 2)
        if (!strncmp(s + 1, names[i], strlen(names[i])))
        {
            strcpy(out, names[i + 1]);
            return (int)strlen(names[i]) + 1;
        }
    if (s[1] == '#')
    {
        char *end;
        int hex = s[2] == 'x' || s[2] == 'X';
        long c = strtol(s + 2 + hex, &end, hex ? 16 : 10);
        if (*end == ';' && c > 0 && c <= 0x10FFFF)
        {
            int n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
            for (int i = n - 1; i > 0; i--, c >>= 6) out[i] = (char)(0x80 | (c & 63));
            out[0] = (char)(n == 1 ? c : (0xF00 >> n) | c);
            out[n] = 0;
            return (int)(end - s) + 1;
        }
    }
    strcpy(out, "&");
    return 1;
}

static void attr(const char *p, const char *end, const char *name, char *out)
{
    out[0] = 0;
    for (; p < end; p++)
    {
        if ((*p != ' ' && *p != '\n' && *p != '\t') || !ci_prefix(p + 1, name))
            continue;
        const char *v = p + 1 + strlen(name);
        if (*v != '=') continue;
        char q = *++v;
        if (q == '"' || q == '\'') v++; else q = 0;
        int n = 0;
        while (v < end && n < URLN - 8 && (q ? *v != q : *v != ' '))
        {
            if (*v == '&') { v += entity(v, out + n); n += strlen(out + n); }
            else out[n++] = *v++;
        }
        out[n] = 0;
        return;
    }
}

static void layout(void)
{
    struct tab *t = &tabs[cur];
    const char *p = t->html ? t->html : "";
    int in_title = 0, tn = 0;
    char dec[8], val[URLN];

    W = (int)fb.w - 48;
    if (W > 720) W = 720;
    L = ((int)fb.w - W) / 2;
    nitems = pooln = pen = lineh = gapped = space = bold = head = wn = 0;
    py = 32;
    href = 0;
    pre = t->plain;
    while (*p)
    {
        if (*p == '<' && !t->plain && (p[1] == '/' || p[1] == '!' ||
            ((p[1] | 32) >= 'a' && (p[1] | 32) <= 'z')))
        {
            if (!strncmp(p, "<!--", 4))
            {
                const char *e = strstr(p + 4, "-->");
                if (!e) break;
                p = e + 3;
                continue;
            }
            const char *e = p + 1;
            char q = 0, tag[14], key[18];
            for (; *e && (q || *e != '>'); e++)
                if (q) { if (*e == q) q = 0; }
                else if ((*e == '"' || *e == '\'') && e[-1] == '=') q = *e;
            if (!*e) break;
            int close = p[1] == '/', n = 0;
            const char *s = p + 1 + close;
            while (s < e && n < 12 && *s != ' ' && *s != '/' && *s != '\n' && *s != '\t')
                tag[n++] = (char)(*s >= 'A' && *s <= 'Z' ? *s++ + 32 : *s++);
            tag[n] = 0;
            flush_word();
            snprintf(key, sizeof(key), " %s ", tag);
            if (!close && (!strcmp(tag, "script") || !strcmp(tag, "style")))
            {
                snprintf(key, sizeof(key), "/%s", tag);
                for (p = e; (p = strchr(p + 1, '<')) && !ci_prefix(p + 1, key);) {}
                if (!p || !(p = strchr(p, '>'))) break;
                p++;
                continue;
            }
            if (!strcmp(tag, "title"))
            {
                in_title = !close;
                if (close) t->title[tn] = 0;
            }
            else if (!strcmp(tag, "a"))
            {
                href = 0;
                if (!close)
                {
                    attr(s, e, "href", val);
                    if (val[0]) href = keep(val);
                }
            }
            else if (!strcmp(tag, "b") || !strcmp(tag, "strong"))
                bold = !close;
            else if (!strcmp(tag, "br"))
            {
                if (!pen) py += g_body_lh;
                para_break(0);
            }
            else if (!strcmp(tag, "img"))
            {
                attr(s, e, "alt", val);
                if (val[0]) { put("["); put(val); put("]"); flush_word(); }
            }
            else if (!strcmp(tag, "td") || !strcmp(tag, "th"))
                space = 1;
            else if (strstr(" p div ul ol li h1 h2 h3 h4 table tr section article "
                            "header footer nav main blockquote pre form hr ", key))
            {
                int is_h = tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '4';
                para_break(!strcmp(tag, "li") || !strcmp(tag, "tr") ? 2 : 14);
                if (is_h) { head = !close && tag[1] < '3'; bold = !close; }
                if (!strcmp(tag, "pre")) pre = !close;
                if (!close && !strcmp(tag, "li")) { put("•"); flush_word(); space = 1; }
                if (!strcmp(tag, "hr"))
                {
                    add_item(0, L, W, 1, C_TAB, g_body, g_nbody);
                    py += 14;
                }
            }
            p = e + 1;
            continue;
        }
        if (*p == '&' && !t->plain)
        {
            p += entity(p, dec);
        }
        else if (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
        {
            char c = *p++;
            if (in_title) { if (tn && tn < 62) t->title[tn++] = ' '; continue; }
            flush_word();
            if (!pre) space = 1;
            else if (c == '\n') { if (!pen) py += g_body_lh; para_break(0); }
            else if (c != '\r')
                pen += ft_font_text_width_fallback(g_body, g_nbody,
                                                   c == '\t' ? "    " : " ");
            continue;
        }
        else
        {
            dec[0] = *p++;
            dec[1] = 0;
        }
        if (in_title)
            for (int i = 0; dec[i] && tn < 62; i++) t->title[tn++] = dec[i];
        else
            put(dec);
    }
    flush_word();
    page_h = py + lineh + 32;
    relayout = 0;
}

/* ---- drawing ---- */

static void text(const char *s, int x, int y, uint32_t color)
{
    ft_font_draw_text_fallback(g_body, g_nbody, &fb, s, x, y, color, 0);
}

static int tab_w(void)
{
    int w = ((int)fb.w - 40) / ntabs;
    return w > 190 ? 190 : w;
}

static void clip(int x0, int x1)
{
    fb.clip_on = 1;
    fb.clip_x0 = x0; fb.clip_x1 = x1;
    fb.clip_y0 = 0; fb.clip_y1 = (int)fb.h;
}

static void paint(void)
{
    if (relayout) layout();
    struct tab *t = &tabs[cur];
    int max = page_h - ((int)fb.h - TOP);
    if (max < 0) max = 0;
    if (t->scroll > max) t->scroll = max;
    if (t->scroll < 0) t->scroll = 0;

    axgui_fill(&fb, 0, 0, (int)fb.w, (int)fb.h, C_PAGE);
    for (int i = 0; i < nitems; i++)
    {
        struct item *it = &items[i];
        int y = TOP + it->y - t->scroll;
        if (y + it->h < TOP || y >= (int)fb.h) continue;
        if (!it->text) { axgui_fill(&fb, it->x, y, it->w, 1, it->color); continue; }
        ft_font_draw_text_fallback(it->fonts, it->nfonts, &fb, it->text,
                                   it->x, y, it->color, 0);
        if (it->href) axgui_fill(&fb, it->x, y + it->h - 2, it->w, 1, C_ACC);
    }
    if (max)
    {
        int h = (int)fb.h - TOP, th = h * h / page_h;
        if (th < 20) th = 20;
        axgui_fill(&fb, (int)fb.w - 6, TOP + (h - th) * t->scroll / max, 4, th, C_ACC);
    }

    axgui_fill(&fb, 0, 0, (int)fb.w, 30, C_STRIP);
    int tw = tab_w();
    for (int i = 0; i < ntabs; i++)
    {
        int x = i * tw + 4;
        axgui_fill(&fb, x, 4, tw - 3, 26, i == cur ? C_BAR : C_TAB);
        if (i == cur) axgui_fill(&fb, x, 4, tw - 3, 2, C_ACC);
        clip(x + 8, x + tw - 26);
        text(tabs[i].title, x + 8, 7, i == cur ? C_FG : C_DIM);
        fb.clip_on = 0;
        text("×", x + tw - 20, 7, C_DIM);
    }
    text("+", ntabs * tw + 14, 7, C_FG);

    axgui_fill(&fb, 0, 30, (int)fb.w, 36, C_BAR);
    text("‹", 17, 38, t->nh ? C_FG : C_DIM);
    int aw = (int)fb.w - 52;
    axgui_fill(&fb, 44, 35, aw, 26, typing ? C_ACC : C_TAB);
    axgui_fill(&fb, 45, 36, aw - 2, 24, C_STRIP);
    const char *s = typing ? addr : t->url;
    int off = typing ? ft_font_text_width_fallback(g_body, g_nbody, s) - (aw - 24) : 0;
    if (off < 0) off = 0;
    clip(52, 44 + aw - 6);
    text(s, 52 - off, 39, C_FG);
    if (typing)
        axgui_fill(&fb, 53 - off + ft_font_text_width_fallback(g_body, g_nbody, s),
                   40, 2, 16, C_LINK);
    fb.clip_on = 0;
    if (pending) axgui_fill(&fb, 0, TOP - 2, (int)fb.w / 2, 2, C_LINK);
}

static void present(void)
{
    paint();
    axw_surface_damage(surf, 0, 0, (int)fb.w, (int)fb.h);
    axw_surface_commit(surf);
    dirty = 0;
}

static void resize(int w, int h)
{
    if (w < 240 || h < 160 || ((uint32_t)w == fb.w && (uint32_t)h == fb.h)) return;
    long id = shm_create((size_t)w * h * 4);
    if (id <= 0) return;
    uint32_t *px = shm_attach(id);
    struct axw_buffer *nb = px ? axw_shm_create_pool(shm, id, w, h, AXW_FORMAT_XRGB8888) : 0;
    if (!nb) { shm_destroy(id); return; }
    struct axw_buffer *old = buf;
    long oldid = shmid;
    buf = nb; shmid = id;
    fb.w = w; fb.h = h; fb.pitch = w * 4; fb.px = px;
    relayout = 1;
    paint();
    axw_surface_attach(surf, buf, 0, 0);
    present();
    if (old) axw_buffer_destroy(old);
    if (oldid > 0) shm_destroy(oldid);
}

/* ---- navigation ---- */

static void navigate(const char *ref, int remember)
{
    struct tab *t = &tabs[cur];
    char next[URLN];
    if (!ref[0] || ref[0] == '#') return;
    strncpy(next, ref, URLN - 1);
    next[URLN - 1] = 0;
    next[strcspn(next, "#")] = 0;
    if (remember && t->url[0])
    {
        if (t->nh == HIST)
            memmove(t->hist[0], t->hist[1], (HIST - 1) * URLN), t->nh--;
        strcpy(t->hist[t->nh++], t->url);
    }
    strcpy(t->url, next);
    typing = 0;
    pending = dirty = 1;
}

static void load(void)
{
    struct tab *t = &tabs[cur];
    char *body = malloc(BODY_CAP + 1);
    strcpy(t->title, "Loading…");
    present();
    const char *err = body ? fetch(t->url, body, &t->plain) : "Out of memory.";
    free(t->html);
    if (err)
    {
        char page[256];
        snprintf(page, sizeof(page), "<h1>Can't load this page</h1><p>%s</p>"
                 "<p>Check the address, then press Ctrl+R to retry.</p>", err);
        t->html = strdup(page);
        t->plain = 0;
        free(body);
    }
    else
        t->html = body;
    strcpy(t->title, t->url + (strstr(t->url, "://") ? 7 : 0));
    t->scroll = pending = 0;
    relayout = dirty = 1;
}

static void new_tab(void)
{
    if (ntabs >= TABS) return;
    cur = ntabs++;
    memset(&tabs[cur], 0, sizeof(tabs[cur]));
    strcpy(tabs[cur].title, "New tab");
    addr[0] = 0;
    typing = relayout = dirty = 1;
    fresh = 0;
}

static void close_tab(int i)
{
    free(tabs[i].html);
    memmove(&tabs[i], &tabs[i + 1], (size_t)(ntabs - i - 1) * sizeof(tabs[0]));
    ntabs--;
    if (cur > i || cur >= ntabs) cur--;
    typing = 0;
    relayout = dirty = 1;
    if (!ntabs) running = 0;
}

static void go_back(void)
{
    struct tab *t = &tabs[cur];
    if (t->nh) navigate(t->hist[--t->nh], 0);
}

static void focus_address(void)
{
    strcpy(addr, tabs[cur].url);
    typing = fresh = dirty = 1;
}

/* ---- input ---- */

static void click(int x, int y)
{
    struct tab *t = &tabs[cur];
    dirty = 1;
    if (y < 30)
    {
        int tw = tab_w(), i = (x - 4) / tw;
        if (i < ntabs)
        {
            if (x - 4 - i * tw > tw - 26) close_tab(i);
            else { cur = i; typing = 0; relayout = 1; }
        }
        else if (x < ntabs * tw + 36) new_tab();
    }
    else if (y < TOP)
    {
        if (x < 40) go_back();
        else focus_address();
    }
    else
    {
        typing = 0;
        int py0 = y - TOP + t->scroll;
        for (int i = 0; i < nitems; i++)
        {
            struct item *it = &items[i];
            if (it->href && x >= it->x && x < it->x + it->w &&
                py0 >= it->y && py0 < it->y + it->h && it->href[0] != '#')
            {
                char next[URLN];
                join_url(t->url, it->href, next);
                navigate(next, 1);
                return;
            }
        }
    }
}

static void key(uint32_t k, uint32_t mods)
{
    struct tab *t = &tabs[cur];
    dirty = 1;
    if (mods & AXINPUT_MOD_CTRL)
    {
        k |= 32;
        if (k == 't') new_tab();
        else if (k == 'w') close_tab(cur);
        else if (k == 'l') focus_address();
        else if (k == 'r' && t->url[0]) pending = 1;
    }
    else if (typing)
    {
        size_t n = strlen(addr);
        if (k == 27) typing = 0;
        else if (k == '\n' || k == '\r')
        {
            char full[URLN];
            if (!addr[0]) return;
            snprintf(full, sizeof(full), "%s%s",
                     strstr(addr, "://") ? "" : "http://", addr);
            navigate(full, 1);
        }
        else if (k == 8 || k == 127) { if (n) addr[n - 1] = 0; fresh = 0; }
        else if (k > 32 && k < 127)
        {
            if (fresh) n = 0;
            fresh = 0;
            if (n < URLN - 16) { addr[n] = (char)k; addr[n + 1] = 0; }
        }
        else fresh = 0;
    }
    else if (k == 8 || k == 127) go_back();
    else if (k == AXINPUT_KEY_UP) t->scroll -= 48;
    else if (k == AXINPUT_KEY_DOWN) t->scroll += 48;
    else if (k == AXINPUT_KEY_PGUP) t->scroll -= (int)fb.h - TOP - 32;
    else if (k == AXINPUT_KEY_PGDN) t->scroll += (int)fb.h - TOP - 32;
    else if (k == AXINPUT_KEY_HOME) t->scroll = 0;
    else if (k == AXINPUT_KEY_END) t->scroll = page_h;
}

static int on_event(struct axw_display *d, uint32_t from, uint16_t op,
                    const uint32_t *a, int n)
{
    (void)d;
    if (from != sid) return 0;
    if (op == AXW_SURFACE_CLOSE) running = 0;
    else if (n < 3) return 0;
    else if (op == AXW_SURFACE_CONFIGURE) resize((int)a[1], (int)a[2]);
    else if (op == AXW_POINTER_BUTTON)
    {
        if (a[2] & ~prev_btn & AXINPUT_BTN_LEFT)
            click((int)(a[1] & 0xFFFF), (int)(a[1] >> 16));
        prev_btn = a[2];
    }
    else if (op == AXW_POINTER_AXIS)
    {
        tabs[cur].scroll -= 48 * (int32_t)a[2];
        dirty = 1;
    }
    else if (op == AXW_KEYBOARD_KEY && (a[2] & AXW_KEY_FLAG_PRESS))
        key(a[1], AXW_KEY_MODS(a[2]));
    return 0;
}

/* Load every font we want the browser to use, highest priority first.
   Emoji/symbol fonts (Twemoji) go first so their glyphs take precedence
   over the basic UI fonts (DejaVuSans/Roboto). Missing fonts are skipped
   instead of aborting the browser. */
static void load_fonts(void)
{
    static const char *body_paths[] = {
        "/System/Fonts/DejaVuSans.ttf",
        "/System/Fonts/Twemoji.Mozilla.ttf", /* emoji fallback */
        "/System/Fonts/Roboto-Bold.ttf",
    };
    static const int body_sizes[] = {16, 16, 16};
    static const char *head_paths[] = {
        "/System/Fonts/Roboto-Bold.ttf",
        "/System/Fonts/Twemoji.Mozilla.ttf",
    };
    static const int head_sizes[] = {24, 24};

    g_nbody = 0;
    for (size_t i = 0;
         i < sizeof(body_paths) / sizeof(body_paths[0]) && g_nbody < FONT_MAX;
         i++)
    {
        struct ft_font *f = ft_font_load(body_paths[i], body_sizes[i]);
        if (f)
        {
            g_body[g_nbody++] = f;
            printf("axbrowser: loaded font %s (%dpx)\n", body_paths[i],
                   body_sizes[i]);
        }
        else
            printf("axbrowser: failed to load font %s\n", body_paths[i]);
    }
    g_nhead = 0;
    for (size_t i = 0;
         i < sizeof(head_paths) / sizeof(head_paths[0]) && g_nhead < FONT_MAX;
         i++)
    {
        struct ft_font *f = ft_font_load(head_paths[i], head_sizes[i]);
        if (f)
        {
            g_head[g_nhead++] = f;
            printf("axbrowser: loaded font %s (%dpx)\n", head_paths[i],
                   head_sizes[i]);
        }
        else
            printf("axbrowser: failed to load font %s\n", head_paths[i]);
    }

    g_body_lh = ft_font_fallback_line_height(g_body, g_nbody);
    g_head_lh = ft_font_fallback_line_height(g_head, g_nhead);
}

static void unload_fonts(void)
{
    for (int i = 0; i < g_nbody; i++)
        ft_font_free(g_body[i]);
    for (int i = 0; i < g_nhead; i++)
        ft_font_free(g_head[i]);
    g_nbody = g_nhead = 0;
}

int main(int argc, char **argv)
{
    int fd = axw_connect("/devices/axw0");
    if (fd < 0) fd = axw_connect("/Devices/axw0");
    struct axw_display *disp = fd < 0 ? 0 : axw_display_create(fd);
    load_fonts();
    if (!disp || g_nbody == 0 || g_nhead == 0)
    {
        printf("axbrowser: no display or fonts\n");
        unload_fonts();
        return 1;
    }
    axw_display_set_event_handler(disp, on_event, 0);
    struct axw_registry *reg = axw_display_get_registry(disp);
    struct axw_compositor *comp = reg ? axw_registry_bind_compositor(reg) : 0;
    shm = reg ? axw_registry_bind_shm(reg) : 0;
    surf = comp && shm ? axw_compositor_create_surface(comp) : 0;
    if (!surf)
    {
        unload_fonts();
        return 1;
    }
    sid = axw_surface_id(surf);

    new_tab();
    typing = 0;
    navigate(argc > 1 ? argv[1] : "http://example.com", 0);
    if (!strstr(tabs[0].url, "://"))
    {
        char full[URLN];
        snprintf(full, sizeof(full), "http://%s", tabs[0].url);
        strcpy(tabs[0].url, full);
    }
    resize(WM_WIN_W, WM_WIN_H);
    axw_surface_set_title(surf, "Browser");

    while (running)
    {
        axw_dispatch(disp);
        if (!running) break;
        if (pending) load();
        if (dirty) present();
        axgui_msleep(5);
    }
    axw_surface_destroy(surf);
    axw_buffer_destroy(buf);
    shm_destroy(shmid);
    axw_display_destroy(disp);
    unload_fonts();
    return 0;
}
