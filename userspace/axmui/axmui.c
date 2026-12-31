/* axmui.c — axiomeOS native HTML+CSS UI toolkit (implementation).
 *
 * Compiled into the axmui.sl shared module (see Makefile). Internal helpers
 * are static; the public API is declared in axmui.h.
 *
 * Order: text & fonts, CSS values, sheet & cascade, tree, HTML, layout,
 * painting, events, public API, window & app.
 */
#include "axmui.h"
#include "ft_font.h"
#include "poll.h"
#include <time.h>

#define AXMUI_TRANSPARENT 0xFFFFFFFFu

/* pseudo-class bits */
#define PS_HOVER    1
#define PS_ACTIVE   2
#define PS_FOCUS    4
#define PS_CHECKED  8
#define PS_DISABLED 16
#define PS_UNKNOWN  32

#define ORIGIN_AUTHOR 100000

/* ------------------------------------------------------------------ */
/*  Strings                                                            */

static int is_space(char c){ return c==' '||c=='\n'||c=='\r'||c=='\t'||c=='\f'; }
static int is_digit(char c){ return c>='0'&&c<='9'; }
static char lower(char c){ return (c>='A'&&c<='Z') ? (char)(c+32) : c; }
static int ieq(const char *a, const char *b){
    while(*a && *b){ if(lower(*a)!=lower(*b)) return 0; a++; b++; }
    return *a==*b;
}
static void copy_str(char *dst, size_t cap, const char *src, size_t n){
    size_t i;
    for(i=0; i+1<cap && i<n && src[i]; i++) dst[i]=src[i];
    /* never cut a UTF-8 sequence in half */
    if(i<n && (((unsigned char)src[i])&0xC0)==0x80){
        while(i>0 && (((unsigned char)dst[i-1])&0xC0)==0x80) i--;
        if(i>0) i--;
    }
    dst[i]=0;
}
#define COPY(dst, src) copy_str((dst), sizeof(dst), (src), (size_t)-1)

static void trim(char *s){
    size_t n=strlen(s), st=0, i;
    while(st<n && is_space(s[st])) st++;
    while(n>st && is_space(s[n-1])) n--;
    for(i=0; i+st<n; i++) s[i]=s[st+i];
    s[i]=0;
}

/* byte index of the next / previous UTF-8 code point */
static int utf8_next(const char *s, int i){
    if(!s[i]) return i;
    i++;
    while((((unsigned char)s[i])&0xC0)==0x80) i++;
    return i;
}
static int utf8_prev(const char *s, int i){
    if(i<=0) return 0;
    i--;
    while(i>0 && (((unsigned char)s[i])&0xC0)==0x80) i--;
    return i;
}

/* ------------------------------------------------------------------ */
/*  Fonts and text measurement                                         */

#define FONT_SLOTS 8
static struct { int size, bold; struct ft_font *font; } g_fonts[FONT_SLOTS];
static int g_nfonts;

/* Loaded on first use and cached, including failures, so a missing file
   is not re-opened on every measurement. NULL = use the bitmap font. */
static struct ft_font *font_get(int size, int bold){
    int i;
    struct ft_font *f;
    for(i=0;i<g_nfonts;i++)
        if(g_fonts[i].size==size && g_fonts[i].bold==bold) return g_fonts[i].font;
    if(g_nfonts>=FONT_SLOTS)           /* cache full: reuse the first face */
        return g_fonts[0].font;
    f = ft_font_load(bold ? "/System/Fonts/DejaVuSans-Bold.ttf"
                          : "/System/Fonts/DejaVuSans.ttf", size);
    if(!f && bold) f=font_get(size,0);
    if(g_nfonts<FONT_SLOTS){
        g_fonts[g_nfonts].size=size; g_fonts[g_nfonts].bold=bold;
        g_fonts[g_nfonts].font=f; g_nfonts++;
    }
    return f;
}
static struct ft_font *node_font(const axmui_view_t *n){
    return font_get(n->style.font_size, n->style.font_bold);
}
static int line_h(struct ft_font *f){ return f ? ft_font_line_height(f) : FONT_HEIGHT; }

/* Layout measures the same strings many times per frame, so widths are
   memoised: direct-mapped on font, length and a 64-bit hash of the bytes. */
#define WIDTH_SLOTS 512
static struct { const struct ft_font *font; uint64_t hash; int len, width; } g_widths[WIDTH_SLOTS];

/* width of the first len bytes of s */
static int text_w(struct ft_font *f, const char *s, int len){
    char tmp[AXMUI_TEXT_CAP];
    uint64_t h=14695981039346656037ull;
    int n;
    unsigned slot;
    for(n=0; n<len && n<AXMUI_TEXT_CAP-1 && s[n]; n++) h=(h^(unsigned char)s[n])*1099511628211ull;
    if(!f){
        copy_str(tmp,sizeof(tmp),s,(size_t)n);
        return (int)ax_utf8_width(tmp)*FONT_WIDTH;
    }
    slot=(unsigned)(h^(h>>32))%WIDTH_SLOTS;
    if(g_widths[slot].font!=f || g_widths[slot].hash!=h || g_widths[slot].len!=n){
        copy_str(tmp,sizeof(tmp),s,(size_t)n);
        g_widths[slot].font=f; g_widths[slot].hash=h; g_widths[slot].len=n;
        g_widths[slot].width=ft_font_text_width(f,tmp);
    }
    return g_widths[slot].width;
}

/* Take one wrapped line from s. Sets *len to the bytes to draw and returns
   the bytes consumed. maxw <= 0 means no wrapping. */
static int next_line(struct ft_font *f, const char *s, int maxw, int *len){
    int i=0, fit=-1, used;
    for(;;){
        int j=i;
        while(s[j]==' ') j++;
        while(s[j] && s[j]!=' ' && s[j]!='\n') j++;
        if(maxw>0 && text_w(f,s,j)>maxw) break;
        fit=j; i=j;
        if(!s[j] || s[j]=='\n') break;
    }
    if(fit<0){                          /* one word wider than the box */
        fit=utf8_next(s,0);
        while(s[fit] && s[fit]!=' ' && s[fit]!='\n' && text_w(f,s,utf8_next(s,fit))<=maxw)
            fit=utf8_next(s,fit);
    }
    *len=fit;
    used=fit;
    while(s[used]==' ') used++;
    if(s[used]=='\n') used++;
    return used;
}
static void text_block(struct ft_font *f, const char *s, int maxw, int *widest, int *lines){
    int w=0, n=0;
    while(*s){
        int len, used=next_line(f,s,maxw,&len), lw=text_w(f,s,len);
        if(lw>w) w=lw;
        n++;
        if(used<=0) break;
        s+=used;
    }
    if(widest) *widest=w;
    if(lines) *lines=n;
}
static int longest_word(struct ft_font *f, const char *s){
    int best=0;
    while(*s){
        int j=0, w;
        while(s[j] && !is_space(s[j])) j++;
        w=text_w(f,s,j); if(w>best) best=w;
        s+=j; while(is_space(*s)) s++;
    }
    return best;
}

/* ------------------------------------------------------------------ */
/*  CSS values                                                         */

static int hexval(char c){
    if(c>='0'&&c<='9') return c-'0';
    c=lower(c);
    return (c>='a'&&c<='f') ? c-'a'+10 : -1;
}

static const struct { const char *name; uint32_t rgb; } g_colors[] = {
    {"white",0xFFFFFFu},{"black",0x000000u},{"transparent",AXMUI_TRANSPARENT},
    {"none",AXMUI_TRANSPARENT},{"red",0xE74C3Cu},{"blue",0x3498DBu},
    {"green",0x2ECC71u},{"yellow",0xF1C40Fu},{"orange",0xF39C12u},
    {"purple",0x9B59B6u},{"cyan",0x22D3EEu},{"pink",0xEC4899u},
    {"gray",0x808080u},{"grey",0x808080u},{"silver",0xC0C0C0u},
    /* theme aliases */
    {"surface",0x1E2A3Au},{"card",0x243447u},
};

static int parse_color(const char *s, uint32_t *out){
    int i;
    while(is_space(*s)) s++;
    if(s[0]=='#'){
        uint32_t v=0; int n=0;
        for(i=1; hexval(s[i])>=0 && n<8; i++, n++) v=(v<<4)|(uint32_t)hexval(s[i]);
        if(s[i] && !is_space(s[i])) return -1;
        if(n==3){
            uint32_t r=(v>>8)&15, g=(v>>4)&15, b=v&15;
            *out=(r*17<<16)|(g*17<<8)|(b*17); return 0;
        }
        if(n==6){ *out=v; return 0; }
        if(n==8){ *out=(v&0xFF) ? v>>8 : AXMUI_TRANSPARENT; return 0; }
        return -1;
    }
    if(strncmp(s,"rgb",3)==0){
        const char *p=strchr(s,'(');
        uint32_t v=0;
        if(!p) return -1;
        for(i=0;i<3;i++){
            long c=atol(p+1);
            if(c<0) c=0;
            if(c>255) c=255;
            v=(v<<8)|(uint32_t)c;
            p=strchr(p+1, ',');
            if(!p && i<2) return -1;
        }
        if(p){                           /* rgba: only alpha == 0 matters */
            const char *a=p+1;
            while(*a=='0'||*a=='.'||is_space(*a)) a++;
            if(*a==')') v=AXMUI_TRANSPARENT;
        }
        *out=v; return 0;
    }
    for(i=0;i<(int)(sizeof(g_colors)/sizeof(g_colors[0]));i++)
        if(ieq(s,g_colors[i].name)){ *out=g_colors[i].rgb; return 0; }
    return -1;
}

/* "12px", "12", "50%", "auto" */
static void parse_len(const char *s, int *px, int *pct, int *aut){
    size_t n;
    while(is_space(*s)) s++;
    n=strlen(s);
    *aut=ieq(s,"auto");
    *pct=(n>0 && s[n-1]=='%');
    *px=*aut ? 0 : atoi(s);
    if(*px>32000) *px=32000;
    if(*px<-32000) *px=-32000;
}
static int px_of(const char *s){ int px,pct,aut; parse_len(s,&px,&pct,&aut); return px; }
static int px_pos(const char *s){ int v=px_of(s); return v<0 ? 0 : v; }

/* split on spaces, keeping "rgb(1, 2, 3)" together; modifies s */
static int split_values(char *s, char **tok, int max){
    int n=0, depth=0;
    while(*s && n<max){
        while(is_space(*s)) s++;
        if(!*s) break;
        tok[n++]=s;
        while(*s && (depth>0 || !is_space(*s))){
            if(*s=='(') depth++;
            else if(*s==')' && depth>0) depth--;
            s++;
        }
        if(*s) *s++=0;
    }
    return n;
}

/* 1-4 value shorthand into top,right,bottom,left */
static void parse_box(char *v, int out[4], int *auto_x){
    char *t[4];
    int n=split_values(v,t,4), i;
    static const unsigned char map[4][4]={{0,0,0,0},{0,1,0,1},{0,1,2,1},{0,1,2,3}};
    if(!n) return;
    for(i=0;i<4;i++) out[i]=px_of(t[map[n-1][i]]);
    if(auto_x) *auto_x = ieq(t[map[n-1][1]],"auto") && ieq(t[map[n-1][3]],"auto");
}

/* "0.5" (CSS) or "50" (percent, as earlier versions accepted) */
static int parse_opacity(const char *v){
    int whole=atoi(v), frac=0;
    const char *dot=strchr(v,'.');
    if(dot){
        if(is_digit(dot[1])) frac=(dot[1]-'0')*10;
        if(is_digit(dot[1]) && is_digit(dot[2])) frac+=dot[2]-'0';
    }
    if(dot || whole==1) whole=whole*100+frac;
    return whole<0 ? 0 : whole>100 ? 100 : whole;
}

static void style_init(struct axmui_style *s){
    memset(s,0,sizeof(*s));
    s->display=AXMUI_DISPLAY_BLOCK;
    s->flex_dir=AXMUI_FLEX_COL;
    s->align=AXMUI_ALIGN_STRETCH;
    s->width_auto=1; s->height_auto=1;
    s->min_w=s->max_w=s->min_h=s->max_h=-1;
    s->border_color=0x2B3B55u;
    s->bg=AXMUI_TRANSPARENT;
    s->fg=0xD8DEE9u;
    s->font_size=16;
    s->opacity=100;
    s->visible=1;
}

static void apply_decl(struct axmui_style *st, const char *prop, const char *val){
    char p[32], v[64];
    size_t i;
    uint32_t c;
    int px,pct,aut;
    for(i=0;i<sizeof(p)-1 && prop[i];i++) p[i]=lower(prop[i]);
    p[i]=0;
    COPY(v,val); trim(v);
    { char *bang=strchr(v,'!'); if(bang){ *bang=0; trim(v); } }
    if(!v[0]) return;

    if(!strcmp(p,"display")){
        st->display = ieq(v,"flex") ? AXMUI_DISPLAY_FLEX :
                      ieq(v,"none") ? AXMUI_DISPLAY_NONE : AXMUI_DISPLAY_BLOCK;
    } else if(!strcmp(p,"flex-direction")){
        st->flex_dir = ieq(v,"row") ? AXMUI_FLEX_ROW : AXMUI_FLEX_COL;
    } else if(!strcmp(p,"justify-content")){
        st->justify = ieq(v,"center") ? AXMUI_JUSTIFY_CENTER :
                      (ieq(v,"flex-end")||ieq(v,"end")) ? AXMUI_JUSTIFY_END :
                      ieq(v,"space-between") ? AXMUI_JUSTIFY_BETWEEN :
                      ieq(v,"space-around") ? AXMUI_JUSTIFY_AROUND : AXMUI_JUSTIFY_START;
    } else if(!strcmp(p,"align-items")){
        st->align = ieq(v,"center") ? AXMUI_ALIGN_CENTER :
                    (ieq(v,"flex-start")||ieq(v,"start")) ? AXMUI_ALIGN_START :
                    (ieq(v,"flex-end")||ieq(v,"end")) ? AXMUI_ALIGN_END : AXMUI_ALIGN_STRETCH;
    } else if(!strcmp(p,"flex") || !strcmp(p,"flex-grow")){
        int g=atoi(v); st->flex_grow = g<0 ? 0 : g>100 ? 100 : g;
    } else if(!strcmp(p,"gap")){ st->gap=px_pos(v);
    } else if(!strcmp(p,"width")){
        parse_len(v,&px,&pct,&aut); st->width=px; st->width_pct=pct; st->width_auto=aut;
    } else if(!strcmp(p,"height")){
        parse_len(v,&px,&pct,&aut); st->height=px; st->height_pct=pct; st->height_auto=aut;
    } else if(!strcmp(p,"min-width")){ st->min_w=px_pos(v);
    } else if(!strcmp(p,"max-width")){ st->max_w=ieq(v,"none")?-1:px_pos(v);
    } else if(!strcmp(p,"min-height")){ st->min_h=px_pos(v);
    } else if(!strcmp(p,"max-height")){ st->max_h=ieq(v,"none")?-1:px_pos(v);
    } else if(!strcmp(p,"margin")){ parse_box(v,st->margin,&st->margin_auto_x);
    } else if(!strcmp(p,"margin-top")){ st->margin[0]=px_of(v);
    } else if(!strcmp(p,"margin-right")){ st->margin[1]=px_of(v);
    } else if(!strcmp(p,"margin-bottom")){ st->margin[2]=px_of(v);
    } else if(!strcmp(p,"margin-left")){ st->margin[3]=px_of(v);
    } else if(!strcmp(p,"padding")){ parse_box(v,st->padding,0);
    } else if(!strcmp(p,"padding-top")){ st->padding[0]=px_pos(v);
    } else if(!strcmp(p,"padding-right")){ st->padding[1]=px_pos(v);
    } else if(!strcmp(p,"padding-bottom")){ st->padding[2]=px_pos(v);
    } else if(!strcmp(p,"padding-left")){ st->padding[3]=px_pos(v);
    } else if(!strcmp(p,"background") || !strcmp(p,"background-color")){
        if(parse_color(v,&c)==0) st->bg=c;
    } else if(!strcmp(p,"color")){
        if(parse_color(v,&c)==0 && c!=AXMUI_TRANSPARENT) st->fg=c;
    } else if(!strcmp(p,"border")){
        char *t[4];
        int n=split_values(v,t,4), k;
        for(k=0;k<n;k++){
            if(ieq(t[k],"none")) st->border_w=0;
            else if(is_digit(t[k][0])) st->border_w=px_pos(t[k]);
            else if(parse_color(t[k],&c)==0) st->border_color=c;
        }
    } else if(!strcmp(p,"border-width")){ st->border_w=px_pos(v);
    } else if(!strcmp(p,"border-color")){ if(parse_color(v,&c)==0) st->border_color=c;
    } else if(!strcmp(p,"border-radius")){ st->radius=px_pos(v);
    } else if(!strcmp(p,"font-size")){
        px=px_of(v); if(px>0) st->font_size = px<8 ? 8 : px>48 ? 48 : px;
    } else if(!strcmp(p,"font-weight")){
        st->font_bold = ieq(v,"bold") || ieq(v,"bolder") || atoi(v)>=600;
    } else if(!strcmp(p,"text-align")){
        st->text_align = ieq(v,"center") ? AXMUI_TEXT_CENTER :
                         (ieq(v,"right")||ieq(v,"end")) ? AXMUI_TEXT_RIGHT : AXMUI_TEXT_LEFT;
    } else if(!strcmp(p,"opacity")){ st->opacity=parse_opacity(v);
    } else if(!strcmp(p,"visibility")){ st->visible=!ieq(v,"hidden");
    } else if(!strcmp(p,"position")){ st->position_abs=ieq(v,"absolute")||ieq(v,"fixed");
    } else if(!strcmp(p,"left")){ st->left=px_of(v);
    } else if(!strcmp(p,"top")){ st->top=px_of(v);
    } else if(!strcmp(p,"z-index")){ st->z_index=atoi(v);
    }
}

/* Walk "prop:val; prop:val". Returns the next declaration or NULL. */
static const char *next_decl(const char *s, char *prop, size_t pcap, char *val, size_t vcap){
    while(s && *s){
        const char *end=s, *colon=0;
        int depth=0;
        while(*end && (depth>0 || *end!=';')){
            if(*end=='(') depth++;
            else if(*end==')' && depth>0) depth--;
            else if(*end==':' && !colon) colon=end;
            end++;
        }
        if(colon){
            copy_str(prop,pcap,s,(size_t)(colon-s)); trim(prop);
            copy_str(val,vcap,colon+1,(size_t)(end-colon-1)); trim(val);
            return *end ? end+1 : end;
        }
        s = *end ? end+1 : end;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Selectors                                                          */

struct compound {
    char tag[AXMUI_TAG_CAP];
    char id[AXMUI_ID_CAP];
    char cls[3][32];
    int ncls, pseudo, child;    /* child: joined to the previous one by '>' */
};
#define MAX_COMPOUNDS 6

static const char *take_name(const char *p, char *out, size_t cap){
    const char *s=p;
    while(*p && !is_space(*p) && !strchr(".#:>",*p)) p++;
    copy_str(out,cap,s,(size_t)(p-s));
    return p;
}

static int parse_selector(const char *s, struct compound *c){
    int n=0, child=0;
    while(*s){
        while(is_space(*s)) s++;
        if(*s=='>'){ child=1; s++; continue; }
        if(!*s) break;
        if(n>=MAX_COMPOUNDS) return 0;
        memset(&c[n],0,sizeof(c[n]));
        c[n].child=child; child=0;
        while(*s && !is_space(*s) && *s!='>'){
            if(*s=='.'){
                char tmp[32];
                s=take_name(s+1,tmp,sizeof(tmp));
                if(c[n].ncls>=3) return 0;
                COPY(c[n].cls[c[n].ncls], tmp); c[n].ncls++;
            } else if(*s=='#'){
                s=take_name(s+1,c[n].id,sizeof(c[n].id));
            } else if(*s==':'){
                char tmp[16];
                while(*s==':') s++;
                s=take_name(s,tmp,sizeof(tmp));
                c[n].pseudo |= ieq(tmp,"hover") ? PS_HOVER : ieq(tmp,"active") ? PS_ACTIVE :
                               ieq(tmp,"focus") ? PS_FOCUS : ieq(tmp,"checked") ? PS_CHECKED :
                               ieq(tmp,"disabled") ? PS_DISABLED : PS_UNKNOWN;
            } else {
                s=take_name(s,c[n].tag,sizeof(c[n].tag));
            }
        }
        n++;
    }
    return n;
}

static int has_class(const char *klass, const char *name){
    size_t n=strlen(name);
    const char *p=klass;
    while(*p){
        const char *s;
        while(is_space(*p)) p++;
        s=p;
        while(*p && !is_space(*p)) p++;
        if((size_t)(p-s)==n && n && strncmp(s,name,n)==0) return 1;
    }
    return 0;
}

static int node_state(const axmui_view_t *n){
    return (n->hovered && !n->disabled ? PS_HOVER : 0) |
           (n->active  && !n->disabled ? PS_ACTIVE : 0) |
           (n->focused ? PS_FOCUS : 0) |
           (n->checked ? PS_CHECKED : 0) |
           (n->disabled ? PS_DISABLED : 0);
}

static int match_compound(const axmui_view_t *n, const struct compound *c, int ignore){
    int i, need=c->pseudo & ~ignore;
    if(c->tag[0] && strcmp(c->tag,"*") && !ieq(n->tag,c->tag)) return 0;
    if(c->id[0] && !ieq(n->id,c->id)) return 0;
    for(i=0;i<c->ncls;i++) if(!has_class(n->klass,c->cls[i])) return 0;
    return (node_state(n)&need)==need;
}

static int match_chain(const axmui_view_t *n, const struct compound *c, int i){
    const axmui_view_t *a;
    if(!match_compound(n,&c[i],0)) return 0;
    if(i==0) return 1;
    for(a=n->parent;a;a=a->parent){
        if(match_chain(a,c,i-1)) return 1;
        if(c[i].child) break;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Style sheet and cascade                                            */

static void add_rule(struct axmui_sheet *sh, const char *sel, const struct axmui_rule *body, int origin){
    struct compound c[MAX_COMPOUNDS];
    struct axmui_rule *r;
    int i, n=parse_selector(sel,c), spec=0, pseudo=0;
    if(!n || strlen(sel)>=sizeof(r->selector) || sh->nrules>=AXMUI_MAX_RULES) return;
    for(i=0;i<n;i++){
        int bits=c[i].pseudo;
        pseudo|=bits;
        spec += (c[i].id[0]?100:0) + c[i].ncls*10 + ((c[i].tag[0]&&strcmp(c[i].tag,"*"))?1:0);
        for(;bits;bits>>=1) spec += (bits&1)*10;
    }
    if(pseudo&PS_UNKNOWN) return;
    r=&sh->rules[sh->nrules++];
    *r=*body;
    COPY(r->selector,sel);
    r->pseudo=pseudo;
    r->weight=origin+spec;
}

static void css_parse(struct axmui_sheet *sh, const char *css, int origin){
    size_t len=strlen(css), i=0, o=0;
    char *buf=(char*)malloc(len+1), *p;
    if(!buf) return;
    while(i<len){                                   /* strip comments */
        if(css[i]=='/' && css[i+1]=='*'){
            const char *e=strstr(css+i+2,"*/");
            if(!e) break;
            i=(size_t)(e-css)+2; buf[o++]=' ';
        } else buf[o++]=css[i++];
    }
    buf[o]=0;
    p=buf;
    while(*p){
        char *brace, *end, *sel;
        struct axmui_rule body;
        const char *d;
        int depth=1;
        while(is_space(*p)) p++;
        brace=strchr(p,'{');
        if(!brace) break;
        for(end=brace+1; *end; end++){
            if(*end=='{') depth++;
            else if(*end=='}' && --depth==0) break;
        }
        *brace=0;
        if(*end) *end++=0;
        sel=p; p=end;
        if(*sel=='@') continue;                     /* at-rules unsupported */
        memset(&body,0,sizeof(body));
        d=brace+1;
        while(body.ndecls<AXMUI_MAX_DECLS){
            struct axmui_decl *dc=&body.decls[body.ndecls];
            d=next_decl(d,dc->prop,sizeof(dc->prop),dc->val,sizeof(dc->val));
            if(!d) break;
            body.ndecls++;
        }
        while(sel){                                 /* comma groups */
            char *comma=strchr(sel,',');
            if(comma) *comma++=0;
            trim(sel);
            add_rule(sh,sel,&body,origin);
            sel=comma;
        }
    }
    free(buf);
}

static int is_tag(const axmui_view_t *n, const char *t){ return ieq(n->tag,t); }
static int is_text_input(const axmui_view_t *n){ return is_tag(n,"input") && !n->is_checkbox; }

static void set_box(int b[4], int tb, int lr){ b[0]=b[2]=tb; b[1]=b[3]=lr; }

static uint32_t mix(uint32_t a, uint32_t b, int alpha /* 0..255 of a */){
    uint32_t out=0; int sh;
    for(sh=0;sh<24;sh+=8){
        uint32_t ca=(a>>sh)&255, cb=(b>>sh)&255;
        out |= ((ca*(uint32_t)alpha + cb*(uint32_t)(255-alpha) + 127)/255) << sh;
    }
    return out;
}

/* built-in look of each element, below every sheet rule */
static void default_style(axmui_view_t *n){
    struct axmui_style *s=&n->style;
    if(is_tag(n,"h1")){ s->font_bold=1; s->font_size=24; s->padding[2]=4; }
    else if(is_tag(n,"h2")){ s->font_bold=1; s->font_size=20; s->padding[2]=4; }
    else if(is_tag(n,"h3")){ s->font_bold=1; s->padding[2]=4; }
    else if(is_tag(n,"b")||is_tag(n,"strong")){ s->font_bold=1; }
    else if(is_tag(n,"small")){ s->font_size=13; }
    else if(is_tag(n,"hr")){ s->height=1; s->height_auto=0; s->bg=0x334155u; }
    else if(is_tag(n,"button")){
        s->display=AXMUI_DISPLAY_FLEX; s->flex_dir=AXMUI_FLEX_ROW;
        s->justify=AXMUI_JUSTIFY_CENTER; s->align=AXMUI_ALIGN_CENTER;
        s->text_align=AXMUI_TEXT_CENTER;
        s->bg=0x2B3B55u; s->fg=0xD8DEE9u; s->radius=8;
        s->border_w=1; s->border_color=0x3D5A80u;
        set_box(s->padding,6,14);
    } else if(is_tag(n,"input")){
        s->bg=0x0B0F14u; s->fg=0xE2E8F0u; s->border_w=1; s->width_auto=0; s->height_auto=0;
        if(n->is_checkbox){
            s->width=s->height=18; s->radius=4; s->border_color=0x475569u;
            if(n->hovered) s->border_color=0x64748Bu;
            if(n->checked){ s->bg=0x3B82F6u; s->border_color=0x2563EBu; }
        } else {
            s->width=240; s->height=34; s->radius=8; s->border_color=0x334155u;
            set_box(s->padding,6,10);
            if(n->focused){ s->border_color=0x3B82F6u; s->border_w=2; }
        }
    }
}

static void compute_style(axmui_view_t *n){
    axmui_window_t *win=n->owner;
    struct axmui_style *s=&n->style;
    int order[AXMUI_MAX_RULES], count=0, i, j, painted=0;
    style_init(s);
    if(n->parent){                                  /* inherited properties */
        const struct axmui_style *ps=&n->parent->style;
        s->fg=ps->fg; s->font_size=ps->font_size; s->font_bold=ps->font_bold;
        s->text_align=ps->text_align; s->visible=ps->visible;
    }
    if(n->is_text) return;
    default_style(n);
    for(i=0;i<win->sheet.nrules;i++){
        struct compound c[MAX_COMPOUNDS];
        int nc=parse_selector(win->sheet.rules[i].selector,c);
        if(!nc || !match_chain(n,c,nc-1)) continue;
        for(j=count; j>0 && win->sheet.rules[order[j-1]].weight > win->sheet.rules[i].weight; j--)
            order[j]=order[j-1];
        order[j]=i; count++;
    }
    for(i=0;i<count;i++){
        const struct axmui_rule *r=&win->sheet.rules[order[i]];
        for(j=0;j<r->ndecls;j++){
            apply_decl(s,r->decls[j].prop,r->decls[j].val);
            /* did a state rule already restyle the background? */
            if((r->pseudo&(PS_HOVER|PS_ACTIVE)) && !strncmp(r->decls[j].prop,"background",10))
                painted=1;
        }
    }
    {
        const char *d=n->inline_style;
        char prop[32], val[64];
        while((d=next_decl(d,prop,sizeof(prop),val,sizeof(val)))) apply_decl(s,prop,val);
    }
    if(is_tag(n,"button")){
        if(!painted && s->bg!=AXMUI_TRANSPARENT && !n->disabled){
            if(n->active) s->bg=mix(0x000000u,s->bg,38);
            else if(n->hovered) s->bg=mix(0xFFFFFFu,s->bg,26);
        }
        if(n->focused && win->kbd_focus){ s->border_w=2; s->border_color=0x93C5FDu; }
    }
}
static void compute_styles(axmui_view_t *n){
    axmui_view_t *c;
    compute_style(n);
    for(c=n->first_child;c;c=c->next_sibling) compute_styles(c);
}

/* ------------------------------------------------------------------ */
/*  Tree                                                               */

static void dirty_all(axmui_window_t *win){
    if(win){ win->needs_render=1; win->paint_clip=0; }
}

static axmui_view_t *alloc_node(axmui_window_t *win){
    axmui_view_t *n;
    if(!win) return 0;
    if(win->free_nodes){ n=win->free_nodes; win->free_nodes=n->next_sibling; }
    else if(win->pool_used<AXMUI_MAX_NODES) n=&win->pool[win->pool_used++];
    else return 0;
    memset(n,0,sizeof(*n));
    style_init(&n->style);
    n->owner=win;
    return n;
}
static void unlink_node(axmui_view_t *c){
    axmui_view_t *p=c->parent;
    if(!p) return;
    if(c->prev_sibling) c->prev_sibling->next_sibling=c->next_sibling;
    else p->first_child=c->next_sibling;
    if(c->next_sibling) c->next_sibling->prev_sibling=c->prev_sibling;
    else p->last_child=c->prev_sibling;
    c->parent=0; c->next_sibling=c->prev_sibling=0;
}
static void append_child(axmui_view_t *p, axmui_view_t *c){
    axmui_view_t *a;
    if(!p||!c) return;
    for(a=p;a;a=a->parent) if(a==c) return;          /* would form a cycle */
    unlink_node(c);
    c->parent=p;
    c->prev_sibling=p->last_child;
    if(p->last_child) p->last_child->next_sibling=c;
    else p->first_child=c;
    p->last_child=c;
}
static int contains(const axmui_view_t *root, const axmui_view_t *n){
    for(;n;n=n->parent) if(n==root) return 1;
    return 0;
}
static void release_subtree(axmui_window_t *win, axmui_view_t *n){
    axmui_view_t *c=n->first_child;
    while(c){ axmui_view_t *next=c->next_sibling; release_subtree(win,c); c=next; }
    memset(n,0,sizeof(*n));
    n->next_sibling=win->free_nodes;
    win->free_nodes=n;
}
/* document-order successor inside root */
static axmui_view_t *tree_next(axmui_view_t *root, axmui_view_t *n){
    if(n->first_child) return n->first_child;
    while(n && n!=root){
        if(n->next_sibling) return n->next_sibling;
        n=n->parent;
    }
    return 0;
}
static void set_focus(axmui_window_t *win, axmui_view_t *v){
    axmui_view_t *n;
    if(win->focused==v && (!v || v->focused)) return;
    for(n=win->root;n;n=tree_next(win->root,n)) n->focused=0;
    win->focused=v;
    if(v) v->focused=1;
    dirty_all(win);
}

/* ------------------------------------------------------------------ */
/*  HTML                                                               */

/* decode entities and, for text, collapse runs of whitespace */
static void decode(char *out, size_t cap, const char *s, size_t n, int collapse){
    static const struct { const char *name; char ch; } ent[]={
        {"amp;",'&'},{"lt;",'<'},{"gt;",'>'},{"quot;",'"'},{"apos;",'\''},{"nbsp;",' '} };
    size_t i=0, o=0;
    while(i<n && o+4<cap){
        char ch=s[i];
        if(ch=='&' && i+2<n){
            size_t k;
            for(k=0;k<sizeof(ent)/sizeof(ent[0]);k++){
                size_t l=strlen(ent[k].name);
                if(i+1+l<=n && !strncmp(s+i+1,ent[k].name,l)){ out[o++]=ent[k].ch; i+=1+l; break; }
            }
            if(k<sizeof(ent)/sizeof(ent[0])) continue;
            if(s[i+1]=='#'){
                size_t j=i+2; long cp=0; int hex=0;
                if(j<n && lower(s[j])=='x'){ hex=1; j++; }
                while(j<n && cp<0x110000 && (hex ? hexval(s[j])>=0 : is_digit(s[j]))){
                    cp=cp*(hex?16:10)+hexval(s[j]); j++;
                }
                if(j<n && s[j]==';' && cp>0 && cp<0x110000){
                    if(cp<0x80) out[o++]=(char)cp;
                    else if(cp<0x800){ out[o++]=(char)(0xC0|(cp>>6)); out[o++]=(char)(0x80|(cp&63)); }
                    else if(cp<0x10000){ out[o++]=(char)(0xE0|(cp>>12)); out[o++]=(char)(0x80|((cp>>6)&63)); out[o++]=(char)(0x80|(cp&63)); }
                    else { out[o++]=(char)(0xF0|(cp>>18)); out[o++]=(char)(0x80|((cp>>12)&63)); out[o++]=(char)(0x80|((cp>>6)&63)); out[o++]=(char)(0x80|(cp&63)); }
                    i=j+1; continue;
                }
            }
        }
        if(collapse && is_space(ch)){
            if(o && out[o-1]!=' ') out[o++]=' ';
            i++; continue;
        }
        out[o++]=ch; i++;
    }
    if(collapse && o && out[o-1]==' ') o--;
    out[o]=0;
}

static void join_text(char *dst, size_t cap, const char *src){
    size_t l=strlen(dst);
    if(l && dst[l-1]!='\n' && src[0]!='\n' && l+1<cap){ dst[l++]=' '; dst[l]=0; }
    copy_str(dst+l,cap-l,src,(size_t)-1);
}
static axmui_view_t *text_child(axmui_window_t *win, axmui_view_t *parent, const char *s){
    axmui_view_t *t=alloc_node(win);
    if(!t) return 0;
    t->is_text=1;
    COPY(t->tag,"#text");
    COPY(t->text,s);
    append_child(parent,t);
    return t;
}
static void add_text(axmui_window_t *win, axmui_view_t *par, const char *s){
    if(!par->first_child) join_text(par->text,sizeof(par->text),s);
    else if(par->last_child->is_text) join_text(par->last_child->text,sizeof(par->text),s);
    else text_child(win,par,s);
}

static void parse_attrs(const char *p, const char *end, axmui_view_t *node){
    while(p<end){
        char name[32], val[AXMUI_STYLE_CAP];
        const char *s;
        while(p<end && (is_space(*p)||*p=='/')) p++;
        s=p;
        while(p<end && !is_space(*p) && *p!='=' && *p!='/') p++;
        if(p==s){ if(p<end) p++; continue; }
        copy_str(name,sizeof(name),s,(size_t)(p-s));
        while(p<end && is_space(*p)) p++;
        val[0]=0;
        if(p<end && *p=='='){
            char q=0;
            p++;
            while(p<end && is_space(*p)) p++;
            if(p<end && (*p=='"'||*p=='\'')) q=*p++;
            s=p;
            while(p<end && (q ? *p!=q : !is_space(*p))) p++;
            decode(val,sizeof(val),s,(size_t)(p-s),0);
            if(q && p<end) p++;
        }
        if(ieq(name,"id")) COPY(node->id,val);
        else if(ieq(name,"class")) COPY(node->klass,val);
        else if(ieq(name,"style")) COPY(node->inline_style,val);
        else if(ieq(name,"placeholder")) COPY(node->placeholder,val);
        else if(ieq(name,"value")){ COPY(node->value,val); COPY(node->text,val); node->cursor=(int)strlen(node->value); }
        else if(ieq(name,"type")){
            if(ieq(val,"password")) node->input_secure=1;
            else if(ieq(val,"checkbox")) node->is_checkbox=1;
            else if(is_tag(node,"input") && (ieq(val,"button")||ieq(val,"submit"))) COPY(node->tag,"button");
        }
        else if(ieq(name,"checked")) node->checked=1;
        else if(ieq(name,"disabled")) node->disabled=1;
    }
}

static int is_void_tag(const char *t){
    return ieq(t,"input")||ieq(t,"br")||ieq(t,"img")||ieq(t,"hr")||ieq(t,"meta")||ieq(t,"link");
}
/* the '>' that closes a tag, ignoring any inside quoted attribute values */
static const char *tag_end(const char *p){
    char q=0;
    for(;*p;p++){
        if(q){ if(*p==q) q=0; }
        else if(*p=='"'||*p=='\'') q=*p;
        else if(*p=='>') return p;
    }
    return 0;
}

#define HTML_DEPTH 32
static void parse_html(axmui_window_t *win, axmui_view_t *root, const char *p){
    axmui_view_t *stack[HTML_DEPTH];
    int sp=1;
    stack[0]=root;
    while(*p){
        axmui_view_t *par=stack[sp-1];
        if(!strncmp(p,"<!--",4)){
            const char *e=strstr(p+4,"-->"); if(!e) break;
            p=e+3;
        } else if(*p=='<' && (p[1]=='!'||p[1]=='?')){
            const char *e=tag_end(p+1); if(!e) break;
            p=e+1;
        } else if(*p=='<' && p[1]=='/'){
            char name[AXMUI_TAG_CAP];
            const char *e=strchr(p,'>'), *s=p+2;
            int i;
            if(!e) break;
            while(s<e && !is_space(*s)) s++;
            copy_str(name,sizeof(name),p+2,(size_t)(s-(p+2)));
            for(i=sp-1;i>0;i--) if(ieq(stack[i]->tag,name)){ sp=i; break; }  /* stray tags are ignored */
            p=e+1;
        } else if(*p=='<' && ((lower(p[1])>='a'&&lower(p[1])<='z'))){
            const char *e=tag_end(p+1), *s=p+1, *ae;
            char tag[AXMUI_TAG_CAP];
            axmui_view_t *node;
            int self=0, i;
            if(!e) break;
            while(s<e && !is_space(*s) && *s!='/') s++;
            copy_str(tag,sizeof(tag),p+1,(size_t)(s-(p+1)));
            for(i=0;tag[i];i++) tag[i]=lower(tag[i]);
            ae=e;
            if(ae>s && ae[-1]=='/'){ self=1; ae--; }
            if(!strcmp(tag,"style") || !strcmp(tag,"script")){   /* raw-text elements */
                const char *body=e+1, *close=body;
                while((close=strstr(close,"</")) && strncmp(close+2,tag,strlen(tag))) close+=2;
                if(!close) break;
                if(!strcmp(tag,"style")){
                    size_t n=(size_t)(close-body);
                    char *css=(char*)malloc(n+1);
                    if(css){ memcpy(css,body,n); css[n]=0; css_parse(&win->sheet,css,ORIGIN_AUTHOR); free(css); }
                }
                e=strchr(close,'>'); if(!e) break;
                p=e+1;
                continue;
            }
            p=e+1;
            if(!strcmp(tag,"br")){ add_text(win,par,"\n"); continue; }
            if(!strcmp(tag,"html")||!strcmp(tag,"body")||!strcmp(tag,"head")) continue;
            if(par->text[0] && !par->first_child){       /* text came first: keep it */
                char saved[AXMUI_TEXT_CAP];
                COPY(saved,par->text);
                if(text_child(win,par,saved)) par->text[0]=0;
            }
            node=alloc_node(win);
            if(node){
                COPY(node->tag,tag);
                parse_attrs(s,ae,node);
                append_child(par,node);
            }
            /* keep the stack balanced even when the node pool is exhausted */
            if(!self && !is_void_tag(tag) && sp<HTML_DEPTH) stack[sp++] = node ? node : par;
        } else {
            char text[AXMUI_TEXT_CAP];
            const char *lt=strchr(p+1,'<');
            if(!lt) lt=p+strlen(p);
            decode(text,sizeof(text),p,(size_t)(lt-p),1);
            if(text[0]) add_text(win,par,text);
            p=lt;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Layout                                                             */
/* Sizes are border-box. pref/min give a node's natural and narrowest
   widths, height_for its height at a given width, place() positions the
   children of a node whose own rectangle is already known. */

static int hpad(const axmui_view_t *n){ return n->style.padding[1]+n->style.padding[3]+2*n->style.border_w; }
static int vpad(const axmui_view_t *n){ return n->style.padding[0]+n->style.padding[2]+2*n->style.border_w; }
static int mh(const axmui_view_t *n){ return n->style.margin[1]+n->style.margin[3]; }
static int mv(const axmui_view_t *n){ return n->style.margin[0]+n->style.margin[2]; }
static int shown(const axmui_view_t *n){ return n->style.display!=AXMUI_DISPLAY_NONE; }
static int in_flow(const axmui_view_t *n){ return shown(n) && !n->style.position_abs; }
static int is_row(const axmui_view_t *n){ return n->style.display==AXMUI_DISPLAY_FLEX && n->style.flex_dir==AXMUI_FLEX_ROW; }
static int clampv(int v, int lo, int hi){
    if(hi>=0 && v>hi) v=hi;
    if(lo>=0 && v<lo) v=lo;
    return v<0 ? 0 : v;
}
static int clamp_w(const axmui_view_t *n, int w){ return clampv(w,n->style.min_w,n->style.max_w); }
static int clamp_h(const axmui_view_t *n, int h){ return clampv(h,n->style.min_h,n->style.max_h); }
static int fixed_w(const axmui_view_t *n){ return !n->style.width_auto && !n->style.width_pct; }
static int fixed_h(const axmui_view_t *n){ return !n->style.height_auto && !n->style.height_pct; }

/* narrow=0: preferred (unwrapped) width, narrow=1: minimum width */
static int measure_w(const axmui_view_t *n, int narrow){
    const axmui_view_t *c;
    int w=0, cnt=0;
    if(fixed_w(n)) return clamp_w(n,n->style.width);
    if(n->first_child){
        int row=is_row(n);
        for(c=n->first_child;c;c=c->next_sibling){
            int cw;
            if(!in_flow(c)) continue;
            cw=measure_w(c,narrow)+mh(c);
            if(row){ w+=cw; cnt++; }
            else if(cw>w) w=cw;
        }
        if(cnt>1) w+=n->style.gap*(cnt-1);
    } else if(is_text_input(n)){ w=0;
    } else if(n->text[0]){
        if(narrow) w=longest_word(node_font(n),n->text);
        else text_block(node_font(n),n->text,0,&w,0);
    } else if(n->custom_draw) w=80;
    return clamp_w(n,w+hpad(n));
}

static int child_w(const axmui_view_t *p, const axmui_view_t *c, int cw){
    int avail=cw-mh(c), w;
    if(c->style.width_pct) w=cw*c->style.width/100;
    else if(fixed_w(c)) w=c->style.width;
    else if((p->style.display==AXMUI_DISPLAY_FLEX && p->style.align!=AXMUI_ALIGN_STRETCH)
            || c->style.margin_auto_x){
        w=measure_w(c,0);
        if(w>avail) w=avail;
    } else w=avail;
    w=clamp_w(c,w);
    if(w>avail) w=avail;
    return w<0 ? 0 : w;
}

/* set c->w for every child of a row; returns the number of visible ones */
static int row_widths(axmui_view_t *n, int cw){
    axmui_view_t *c;
    int cnt=0, used=0, grow=0, slack=0, over;
    for(c=n->first_child;c;c=c->next_sibling){
        if(!in_flow(c)) continue;
        cnt++;
        if(c->style.flex_grow>0 && c->style.width_auto){ c->w=0; grow+=c->style.flex_grow; }
        else c->w = c->style.width_pct ? clamp_w(c,cw*c->style.width/100) : measure_w(c,0);
        used+=c->w+mh(c);
    }
    if(cnt>1) used+=n->style.gap*(cnt-1);
    if(grow){
        int rest=cw-used>0 ? cw-used : 0;
        used=0;
        for(c=n->first_child;c;c=c->next_sibling){
            if(!in_flow(c)) continue;
            if(c->style.flex_grow>0 && c->style.width_auto){
                int share=rest*c->style.flex_grow/grow, least=measure_w(c,1);
                rest-=share; grow-=c->style.flex_grow;
                c->w=clamp_w(c, share>least ? share : least);
            }
            used+=c->w+mh(c);
        }
        used+=n->style.gap*(cnt-1);
    }
    /* too wide: shrink auto-width items towards their minimum so text wraps */
    over=used-cw;
    if(over>0){
        for(c=n->first_child;c;c=c->next_sibling)
            if(in_flow(c) && c->style.width_auto){ int s=c->w-measure_w(c,1); if(s>0) slack+=s; }
        if(over>slack) over=slack;
        for(c=n->first_child;c && slack>0;c=c->next_sibling)
            if(in_flow(c) && c->style.width_auto){
                int s=c->w-measure_w(c,1);
                if(s>0){ int cut=(over*s+slack-1)/slack; c->w-=cut; over-=cut; slack-=s; if(over<0) over=0; }
            }
    }
    return cnt;
}

static int height_for(axmui_view_t *n, int w);

static int content_h(axmui_view_t *n, int cw){
    axmui_view_t *c;
    int h=0, cnt=0;
    if(is_row(n)){
        row_widths(n,cw);
        for(c=n->first_child;c;c=c->next_sibling){
            int ch;
            if(!in_flow(c)) continue;
            ch=height_for(c,c->w)+mv(c);
            if(ch>h) h=ch;
        }
        return h;
    }
    for(c=n->first_child;c;c=c->next_sibling){
        if(!in_flow(c)) continue;
        h+=height_for(c,child_w(n,c,cw))+mv(c);
        cnt++;
    }
    if(cnt>1) h+=n->style.gap*(cnt-1);
    return h;
}

static int height_for(axmui_view_t *n, int w){
    int cw=w-hpad(n), h=0;
    if(cw<0) cw=0;
    if(fixed_h(n)) return clamp_h(n,n->style.height);
    if(n->first_child) h=content_h(n,cw);
    else if(is_text_input(n)) h=line_h(node_font(n));
    else if(n->text[0]){
        int lines;
        text_block(node_font(n),n->text,cw>0?cw:1,0,&lines);
        h=lines*line_h(node_font(n));
    } else if(n->custom_draw) h=24;
    return clamp_h(n,h+vpad(n));
}

static void clear_geometry(axmui_view_t *n){
    axmui_view_t *c;
    n->x=n->y=n->w=n->h=n->abs_x=n->abs_y=0;
    for(c=n->first_child;c;c=c->next_sibling) clear_geometry(c);
}

static void place(axmui_view_t *n);

static void place_child(axmui_view_t *n, axmui_view_t *c, int x, int y, int h){
    c->x=x; c->y=y; c->h=h<0?0:h;
    c->abs_x=n->abs_x+x; c->abs_y=n->abs_y+y;
    place(c);
}

static void place(axmui_view_t *n){
    const struct axmui_style *s=&n->style;
    axmui_view_t *c;
    int cw=n->w-hpad(n), ch=n->h-vpad(n);
    int ox=s->padding[3]+s->border_w, oy=s->padding[0]+s->border_w;
    int flex=s->display==AXMUI_DISPLAY_FLEX;
    int cnt=0, used=0, grow=0, spare, cur, between=0;
    int i;
    if(cw<0) cw=0;
    if(ch<0) ch=0;
    for(i=0;i<4;i++){ n->padding[i]=s->padding[i]; n->margin[i]=s->margin[i]; }
    for(c=n->first_child;c;c=c->next_sibling) if(!shown(c)) clear_geometry(c);

    /* main-axis sizes */
    if(is_row(n)){
        cnt=row_widths(n,cw);
        for(c=n->first_child;c;c=c->next_sibling) if(in_flow(c)) used+=c->w+mh(c);
    } else {
        for(c=n->first_child;c;c=c->next_sibling){
            if(!in_flow(c)) continue;
            c->w=child_w(n,c,cw);
            c->h=c->style.height_pct ? clamp_h(c,ch*c->style.height/100) : height_for(c,c->w);
            cnt++;
            if(flex && c->style.flex_grow>0) grow+=c->style.flex_grow;
            else used+=c->h;
            used+=mv(c);
        }
    }
    if(cnt){
        used+=s->gap*(cnt-1);
        if(grow){                                       /* column flex-grow */
            int rest=ch-used>0 ? ch-used : 0;
            for(c=n->first_child;c;c=c->next_sibling){
                int share;
                if(!in_flow(c) || c->style.flex_grow<=0) continue;
                share=rest*c->style.flex_grow/grow;
                rest-=share; grow-=c->style.flex_grow;
                if(share>c->h || !c->style.height_auto) c->h=clamp_h(c,share);
                used+=c->h;
            }
        }

        spare=(is_row(n)?cw:ch)-used;
        if(spare<0) spare=0;
        cur=is_row(n)?ox:oy;
        if(flex){
            if(s->justify==AXMUI_JUSTIFY_CENTER) cur+=spare/2;
            else if(s->justify==AXMUI_JUSTIFY_END) cur+=spare;
            else if(s->justify==AXMUI_JUSTIFY_BETWEEN && cnt>1) between=spare/(cnt-1);
            else if(s->justify==AXMUI_JUSTIFY_AROUND){ between=spare/cnt; cur+=between/2; }
        }

        for(c=n->first_child;c;c=c->next_sibling){
            if(!in_flow(c)) continue;
            if(is_row(n)){
                int h, y=oy+c->style.margin[0];
                if(c->style.height_pct) h=clamp_h(c,ch*c->style.height/100);
                else if(c->style.height_auto && s->align==AXMUI_ALIGN_STRETCH) h=clamp_h(c,ch-mv(c));
                else h=height_for(c,c->w);
                if(s->align==AXMUI_ALIGN_CENTER) y=oy+(ch-h-mv(c))/2+c->style.margin[0];
                else if(s->align==AXMUI_ALIGN_END) y=oy+ch-h-c->style.margin[2];
                place_child(n,c,cur+c->style.margin[3],y,h);
                cur+=c->w+mh(c)+s->gap+between;
            } else {
                int x=ox+c->style.margin[3], y=cur+c->style.margin[0];
                if(c->style.margin_auto_x || (flex && s->align==AXMUI_ALIGN_CENTER)) x=ox+(cw-c->w)/2;
                else if(flex && s->align==AXMUI_ALIGN_END) x=ox+cw-c->w-c->style.margin[1];
                cur+=c->h+mv(c)+s->gap+between;
                place_child(n,c,x,y,c->h);
            }
        }
    }

    /* positioned/popup children sit above the flow and don't affect it. */
    for(c=n->first_child;c;c=c->next_sibling){
        if(!shown(c) || !c->style.position_abs) continue;
        c->w=child_w(n,c,cw);
        c->h=c->style.height_pct ? clamp_h(c,ch*c->style.height/100)
                                 : height_for(c,c->w);
        int x=ox+(c->style.left?c->style.left:(cw-c->w)/2);
        int y=oy+c->style.top;
        place_child(n,c,x,y,c->h);
    }
}

static uint32_t layout_signature(axmui_window_t *win){
    uint32_t h=2166136261u;
    axmui_view_t *n;
    for(n=win->root;n;n=tree_next(win->root,n)){
        int v[4], i;
        v[0]=n->abs_x; v[1]=n->abs_y; v[2]=n->w; v[3]=n->h;
        for(i=0;i<4;i++) h=(h^(uint32_t)v[i])*16777619u;
    }
    return h;
}

/* ------------------------------------------------------------------ */
/*  Painting                                                           */

static void blend_px(struct axgui_fb *fb, int x, int y, uint32_t rgb, int alpha){
    uint32_t *p;
    if(alpha<=0 || x<0 || y<0 || x>=(int)fb->w || y>=(int)fb->h) return;
    if(fb->clip_on && (x<fb->clip_x0||x>=fb->clip_x1||y<fb->clip_y0||y>=fb->clip_y1)) return;
    p=fb->px+(size_t)y*(fb->pitch/4)+x;
    *p = alpha>=255 ? rgb : mix(rgb,*p,alpha);
}
static void fill(struct axgui_fb *fb, int x, int y, int w, int h, uint32_t rgb, int alpha){
    int i,j;
    if(x<0){ w+=x; x=0; }
    if(y<0){ h+=y; y=0; }
    if(w>(int)fb->w-x) w=(int)fb->w-x;
    if(h>(int)fb->h-y) h=(int)fb->h-y;
    if(w<=0||h<=0||alpha<=0) return;
    if(alpha>=255){ axgui_fill(fb,x,y,w,h,rgb); return; }
    for(j=0;j<h;j++) for(i=0;i<w;i++) blend_px(fb,x+i,y+j,rgb,alpha);
}

/* coverage (0..16) of pixel (i,j) inside a w*h box with corner radius r */
static int coverage(int i, int j, int w, int h, int r){
    int dx, dy, sx, sy, hit=0;
    if(i<0||j<0||i>=w||j>=h) return 0;
    if(i>=w-r) i=w-1-i;                 /* mirror into the top-left corner */
    if(j>=h-r) j=h-1-j;
    if(i>=r || j>=r) return 16;
    for(sy=0;sy<4;sy++) for(sx=0;sx<4;sx++){
        dx=r*8-(i*8+sx*2+1); dy=r*8-(j*8+sy*2+1);
        if(dx*dx+dy*dy <= r*r*64) hit++;
    }
    return hit;
}
static int fit_radius(int r, int w, int h){
    if(r>w/2) r=w/2;
    if(r>h/2) r=h/2;
    if(r>512) r=512;                    /* keeps coverage() within int */
    return r<0?0:r;
}

/* anti-aliased rounded rectangle */
static void fill_round(struct axgui_fb *fb, int x, int y, int w, int h, int r, uint32_t rgb, int alpha){
    int i,j;
    r=fit_radius(r,w,h);
    if(!r){ fill(fb,x,y,w,h,rgb,alpha); return; }
    fill(fb,x,y+r,w,h-2*r,rgb,alpha);
    fill(fb,x+r,y,w-2*r,r,rgb,alpha);
    fill(fb,x+r,y+h-r,w-2*r,r,rgb,alpha);
    for(j=0;j<r;j++) for(i=0;i<r;i++){
        int a=coverage(i,j,w,h,r)*alpha/16;
        blend_px(fb,x+i,y+j,rgb,a);       blend_px(fb,x+w-1-i,y+j,rgb,a);
        blend_px(fb,x+i,y+h-1-j,rgb,a);   blend_px(fb,x+w-1-i,y+h-1-j,rgb,a);
    }
}

/* border ring only: the inside is never touched */
static void stroke_round(struct axgui_fb *fb, int x, int y, int w, int h, int r, int bw, uint32_t rgb, int alpha){
    int i,j,c;
    if(bw<=0||w<=0||h<=0) return;
    if(2*bw>=w || 2*bw>=h){ fill_round(fb,x,y,w,h,r,rgb,alpha); return; }
    r=fit_radius(r,w,h);
    c = r>bw ? r : bw;
    fill(fb,x+c,y,w-2*c,bw,rgb,alpha);
    fill(fb,x+c,y+h-bw,w-2*c,bw,rgb,alpha);
    fill(fb,x,y+c,bw,h-2*c,rgb,alpha);
    fill(fb,x+w-bw,y+c,bw,h-2*c,rgb,alpha);
    for(j=0;j<c;j++) for(i=0;i<c;i++){
        int in=coverage(i-bw,j-bw,w-2*bw,h-2*bw,r>bw?r-bw:0);
        int a=(coverage(i,j,w,h,r)-in)*alpha/16;
        blend_px(fb,x+i,y+j,rgb,a);       blend_px(fb,x+w-1-i,y+j,rgb,a);
        blend_px(fb,x+i,y+h-1-j,rgb,a);   blend_px(fb,x+w-1-i,y+h-1-j,rgb,a);
    }
}

static void put_text(struct axgui_fb *fb, struct ft_font *f, const char *s, int x, int y, uint32_t fg, uint32_t bg){
    if(f) ft_font_draw_text(f,fb,s,x,y,fg,bg);
    else axgui_text(fb,s,x,y,fg,bg);
}

static void draw_check(struct axgui_fb *fb, int x, int y, int size, int alpha){
    int i, ax=size*4/18, ay=size*9/18, bx=size*7/18, by=size*12/18, cx=size*13/18, cy=size*5/18;
    int t=size/9>2 ? size/9 : 2;
    for(i=0;i<=bx-ax;i++) fill(fb,x+ax+i,y+ay+i*(by-ay)/(bx-ax>0?bx-ax:1),1,t,0xFFFFFFu,alpha);
    for(i=0;i<=cx-bx;i++) fill(fb,x+bx+i,y+by-i*(by-cy)/(cx-bx>0?cx-bx:1),1,t,0xFFFFFFu,alpha);
}

/* what the user sees in an input: the value, or one '*' per character */
static void input_display(const axmui_view_t *v, char *out, size_t cap){
    size_t o=0;
    int i;
    if(!v->input_secure){ copy_str(out,cap,v->value,(size_t)-1); return; }
    for(i=0;v->value[i] && o+1<cap;i=utf8_next(v->value,i)) out[o++]='*';
    out[o]=0;
}
/* byte offset in the display string matching byte offset pos in value */
static int display_pos(const axmui_view_t *v, int pos){
    int i, n=0;
    if(!v->input_secure) return pos;
    for(i=0;i<pos && v->value[i];i=utf8_next(v->value,i)) n++;
    return n;
}

static void draw_input(struct axgui_fb *fb, axmui_view_t *n, uint32_t bg, int alpha){
    struct ft_font *f=node_font(n);
    struct axgui_fb old=*fb;
    char disp[AXMUI_TEXT_CAP];
    int x0=n->abs_x+n->style.border_w+n->style.padding[3];
    int iw=n->w-hpad(n), lh=line_h(f), len, cx=0;
    int ty=n->abs_y+(n->h-lh)/2;
    int x1=x0+iw, y0=n->abs_y+n->style.border_w, y1=n->abs_y+n->h-n->style.border_w;
    int vlen=(int)strlen(n->value);
    if(iw<=0) return;
    if(n->cursor<0) n->cursor=0;
    if(n->cursor>vlen) n->cursor=vlen;
    input_display(n,disp,sizeof(disp));
    len=(int)strlen(disp);
    if(n->focused){                     /* scroll so the caret stays visible */
        cx=text_w(f,disp,display_pos(n,n->cursor));
        if(cx-n->scroll_x>iw-2) n->scroll_x=cx-(iw-2);
        if(cx-n->scroll_x<0) n->scroll_x=cx;
    } else n->scroll_x=0;
    if(len && n->scroll_x>0 && text_w(f,disp,len)-n->scroll_x<iw-2){
        n->scroll_x=text_w(f,disp,len)-(iw-2);
        if(n->scroll_x<0) n->scroll_x=0;
    }
    /* clip to the content box, within any existing clip */
    if(old.clip_on){
        if(old.clip_x0>x0) x0=old.clip_x0;
        if(old.clip_x1<x1) x1=old.clip_x1;
        if(old.clip_y0>y0) y0=old.clip_y0;
        if(old.clip_y1<y1) y1=old.clip_y1;
    }
    if(x0>=x1||y0>=y1) return;
    fb->clip_on=1; fb->clip_x0=x0; fb->clip_y0=y0; fb->clip_x1=x1; fb->clip_y1=y1;
    {
        int tx=n->abs_x+n->style.border_w+n->style.padding[3];
        if(len) put_text(fb,f,disp,tx-n->scroll_x,ty,mix(n->style.fg,bg,alpha),bg);
        else if(n->placeholder[0]) put_text(fb,f,n->placeholder,tx,ty,mix(0x6B7280u,bg,alpha),bg);
        if(n->focused) fill(fb,tx+cx-n->scroll_x,ty,2,lh,n->style.fg,alpha);
    }
    fb->clip_on=old.clip_on;
    fb->clip_x0=old.clip_x0; fb->clip_y0=old.clip_y0;
    fb->clip_x1=old.clip_x1; fb->clip_y1=old.clip_y1;
}

static void draw_text(struct axgui_fb *fb, axmui_view_t *n, uint32_t bg, int alpha){
    struct ft_font *f=node_font(n);
    const char *s=n->text;
    char line[AXMUI_TEXT_CAP];
    int cw=n->w-hpad(n), lh=line_h(f), lines;
    int x0=n->abs_x+n->style.border_w+n->style.padding[3];
    int y=n->abs_y+n->style.border_w+n->style.padding[0];
    uint32_t fg=mix(n->style.fg,bg,alpha);
    if(is_tag(n,"button")){             /* centred in both directions */
        text_block(f,s,cw>0?cw:1,0,&lines);
        y=n->abs_y+(n->h-lines*lh)/2;
    }
    while(*s){
        int len, used=next_line(f,s,cw>0?cw:1,&len), tx=x0;
        if(n->style.text_align==AXMUI_TEXT_CENTER) tx+=(cw-text_w(f,s,len))/2;
        else if(n->style.text_align==AXMUI_TEXT_RIGHT) tx+=cw-text_w(f,s,len);
        copy_str(line,sizeof(line),s,(size_t)len);
        if(y<n->abs_y+n->h && line[0]) put_text(fb,f,line,tx,y,fg,bg);
        if(used<=0) break;
        s+=used; y+=lh;
    }
}

/* under: colour behind this node; alpha: inherited opacity 0..255 */
static void paint_node(struct axgui_fb *fb, axmui_view_t *n, uint32_t under, int alpha){
    const struct axmui_style *s=&n->style;
    axmui_view_t *c;
    uint32_t bg=under;
    if(!shown(n)) return;
    alpha=alpha*s->opacity/100;
    if(n->disabled) alpha=alpha*45/100;
    if(!n->is_text && s->bg!=AXMUI_TRANSPARENT && s->visible) bg=mix(s->bg,under,alpha);
    if(s->visible && n->w>0 && n->h>0){
        int x=n->abs_x, y=n->abs_y;
        if(!n->is_text){
            if(s->bg!=AXMUI_TRANSPARENT) fill_round(fb,x,y,n->w,n->h,s->radius,s->bg,alpha);
            if(s->border_w>0 && s->border_color!=AXMUI_TRANSPARENT)
                stroke_round(fb,x,y,n->w,n->h,s->radius,s->border_w,s->border_color,alpha);
        }
        if(n->custom_draw) n->custom_draw(fb,n,n->custom_data);
        else if(n->is_checkbox){ if(n->checked) draw_check(fb,x,y,n->w<n->h?n->w:n->h,alpha); }
        else if(is_text_input(n)) draw_input(fb,n,bg,alpha);
        else if(n->text[0] && !n->first_child) draw_text(fb,n,bg,alpha);
    }
    for(c=n->first_child;c;c=c->next_sibling) paint_node(fb,c,bg,alpha);
}

/* ------------------------------------------------------------------ */
/*  Pointer and keyboard                                               */

static axmui_view_t *hit_test(axmui_view_t *n, int x, int y){
    axmui_view_t *c, *hit=0, *h;
    if(!shown(n)) return 0;
    for(c=n->first_child;c;c=c->next_sibling)       /* later siblings are on top */
        if((h=hit_test(c,x,y))) hit=h;
    if(hit) return hit;
    if(!n->style.visible || n->is_text) return 0;
    return (x>=n->abs_x && y>=n->abs_y && x<n->abs_x+n->w && y<n->abs_y+n->h) ? n : 0;
}

/* nearest ancestor-or-self that reacts to clicks */
static axmui_view_t *click_target(axmui_view_t *n){
    for(;n;n=n->parent){
        if(n->disabled) return 0;
        if(is_tag(n,"input")||is_tag(n,"button")||is_tag(n,"label")||n->on_click) return n;
    }
    return 0;
}
static axmui_view_t *label_checkbox(axmui_view_t *label){
    axmui_view_t *c;
    for(c=label->first_child;c;c=c->next_sibling) if(c->is_checkbox) return c;
    for(c=label->prev_sibling;c;c=c->prev_sibling) if(c->is_checkbox) return c;
    for(c=label->next_sibling;c;c=c->next_sibling) if(c->is_checkbox) return c;
    return 0;
}

/* Run callbacks last: they may destroy or replace any node. */
static void activate(axmui_window_t *win, axmui_view_t *n){
    unsigned gen=win->generation;
    if(is_tag(n,"label") && label_checkbox(n)){
        n=label_checkbox(n);
        set_focus(win,n);
    }
    if(n->disabled) return;
    if(n->is_checkbox){
        n->checked=!n->checked;
        dirty_all(win);
        if(n->on_change) n->on_change(n,n->on_change_data);
        if(gen!=win->generation) return;
    }
    if(n->on_click) n->on_click(n,n->on_click_data);
}

static void set_hover(axmui_window_t *win, axmui_view_t *hit){
    axmui_view_t *n;
    for(n=win->root;n;n=tree_next(win->root,n)) n->hovered=n->active=0;
    for(n=hit;n;n=n->parent) n->hovered=1;
    win->hovered=hit;
}

static void place_caret(axmui_view_t *v, int x){
    struct ft_font *f=node_font(v);
    char disp[AXMUI_TEXT_CAP];
    int target=x-(v->abs_x+v->style.border_w+v->style.padding[3])+v->scroll_x;
    int i=0, d=0, best=0, bestd=1<<30;
    input_display(v,disp,sizeof(disp));
    for(;;){
        int dist=text_w(f,disp,d)-target;
        if(dist<0) dist=-dist;
        if(dist<bestd){ bestd=dist; best=i; }
        if(!v->value[i]) break;
        i=utf8_next(v->value,i);
        d=v->input_secure ? d+1 : i;
    }
    v->cursor=best;
}

static void handle_mouse(axmui_window_t *win, int x, int y, uint32_t btn, uint32_t *prev_btn){
    axmui_view_t *hit=hit_test(win->root,x,y), *release=0;
    uint32_t pressed=btn&~*prev_btn, released=~btn&*prev_btn;
    *prev_btn=btn;
    set_hover(win,hit);
    if(pressed&AXINPUT_BTN_LEFT){
        axmui_view_t *t=click_target(hit);
        win->active=t;
        win->kbd_focus=0;
        if(t && (is_tag(t,"input")||is_tag(t,"button"))){
            set_focus(win,t);
            if(is_text_input(t)){ place_caret(t,x); dirty_all(win); }
        }
    }
    if(win->active && hit && contains(win->active,hit)){
        if(btn&AXINPUT_BTN_LEFT) win->active->active=1;
        else if(released&AXINPUT_BTN_LEFT) release=win->active;
    }
    if(!(btn&AXINPUT_BTN_LEFT)) win->active=0;
    if(release) activate(win,release);        /* a click = press and release */
}

/* text inputs */
static void input_insert(axmui_view_t *v, char ch){
    int l=(int)strlen(v->value), i;
    if(l+1>=(int)sizeof(v->value)) return;
    for(i=l;i>=v->cursor;i--) v->value[i+1]=v->value[i];
    v->value[v->cursor++]=ch;
    COPY(v->text,v->value);
}
static void input_erase(axmui_view_t *v, int from, int to){
    int i=0;
    if(to<=from) return;
    do { v->value[from+i]=v->value[to+i]; } while(v->value[to+i++]);
    v->cursor=from;
    COPY(v->text,v->value);
}

static int focusable(const axmui_view_t *n){
    const axmui_view_t *p;
    if(!(is_tag(n,"input")||is_tag(n,"button")) || n->disabled || !n->style.visible) return 0;
    for(p=n;p;p=p->parent) if(!shown(p)) return 0;
    return 1;
}
static int cycle_focus(axmui_window_t *win, int dir){
    axmui_view_t *list[AXMUI_MAX_NODES], *n;
    int count=0, idx=-1, k;
    for(n=win->root;n;n=tree_next(win->root,n))
        if(focusable(n) && count<AXMUI_MAX_NODES) list[count++]=n;
    if(!count) return 0;
    for(k=0;k<count;k++) if(list[k]==win->focused) idx=k;
    idx = idx<0 ? (dir>0?0:count-1) : (idx+dir+count)%count;
    win->kbd_focus=1;
    set_focus(win,list[idx]);
    dirty_all(win);
    return 1;
}

static void queue_node(axmui_window_t *win, axmui_view_t *v);

static void handle_key(axmui_window_t *win, uint32_t kc, uint32_t mods){
    axmui_view_t *f=win->focused;
    int enter=(kc=='\n'||kc=='\r');
    if((mods & AXINPUT_MOD_CTRL) && (kc=='c' || kc=='C' || kc=='v' || kc=='V')){
        if(f && is_text_input(f)){
            if(kc=='c' || kc=='C'){
                axmui_window_set_clipboard(win,f->value);
            } else {
                const char *s=win->clipboard;
                while(s && *s){ input_insert(f,*s++); }
                dirty_all(win);
            }
        }
        return;
    }
    if((kc=='\t'||kc==AXINPUT_KEY_DOWN||kc==AXINPUT_KEY_UP) &&
       cycle_focus(win, kc==AXINPUT_KEY_UP?-1:1))
        return;
    if(f && !f->disabled && is_text_input(f)){
        int len=(int)strlen(f->value), edit=0, handled=1;
        if(f->cursor<0) f->cursor=0;
        if(f->cursor>len) f->cursor=len;
        if(kc==AXINPUT_KEY_LEFT) f->cursor=utf8_prev(f->value,f->cursor);
        else if(kc==AXINPUT_KEY_RIGHT) f->cursor=utf8_next(f->value,f->cursor);
        else if(kc==AXINPUT_KEY_HOME) f->cursor=0;
        else if(kc==AXINPUT_KEY_END) f->cursor=len;
        else if(kc==AXINPUT_KEY_DELETE){ input_erase(f,f->cursor,utf8_next(f->value,f->cursor)); edit=1; }
        else if(kc==127||kc==8){ input_erase(f,utf8_prev(f->value,f->cursor),f->cursor); edit=1; }
        else if(kc>=32 && kc<127){ input_insert(f,(char)kc); edit=1; }
        else if(enter && f->on_change) f->on_change(f,f->on_change_data);
        else handled=0;                       /* Esc, bare Enter, ... */
        if(handled){
            queue_node(win,f);
            if(edit && f->on_input) f->on_input(f,f->on_input_data);
            return;
        }
    } else if(f && (enter||kc==' ') && (is_tag(f,"button")||f->is_checkbox) && !f->disabled){
        activate(win,f);
        return;
    }
    if(win->on_key) win->on_key(win->focused,kc,win->on_key_data);
}

/* ------------------------------------------------------------------ */
/*  Public view API                                                    */

axmui_view_t *axmui_view_create(axmui_window_t *win, const char *tag, const char *klass){
    axmui_view_t *n=alloc_node(win);
    if(!n) return 0;
    if(tag) COPY(n->tag,tag);
    if(klass) COPY(n->klass,klass);
    return n;
}
axmui_view_t *axmui_label_create(axmui_window_t *win, const char *text){
    axmui_view_t *n=axmui_view_create(win,"label",0);
    if(n && text) COPY(n->text,text);
    return n;
}
axmui_view_t *axmui_button_create(axmui_window_t *win, const char *title){
    axmui_view_t *n=axmui_view_create(win,"button",0);
    if(n && title) COPY(n->text,title);
    return n;
}
axmui_view_t *axmui_input_create(axmui_window_t *win, const char *placeholder, int secure){
    axmui_view_t *n=axmui_view_create(win,"input",0);
    if(!n) return 0;
    if(placeholder) COPY(n->placeholder,placeholder);
    n->input_secure=secure;
    return n;
}
axmui_view_t *axmui_container_create(axmui_window_t *win, const char *klass){
    return axmui_view_create(win,"div",klass);
}
void axmui_view_append(axmui_view_t *parent, axmui_view_t *child){
    if(!parent||!child) return;
    append_child(parent,child);
    dirty_all(parent->owner);
}

/* forget pointers into a subtree that is leaving the window */
static void drop_refs(axmui_window_t *win, axmui_view_t *v){
    if(win->focused && contains(v,win->focused)) set_focus(win,0);
    if(win->hovered && contains(v,win->hovered)) win->hovered=0;
    if(win->active && contains(v,win->active)) win->active=0;
}
void axmui_view_remove(axmui_view_t *parent, axmui_view_t *child){
    if(!parent||!child||child->parent!=parent) return;
    drop_refs(parent->owner,child);
    unlink_node(child);
    dirty_all(parent->owner);
}
void axmui_view_destroy(axmui_view_t *v){
    axmui_window_t *win;
    if(!v || !v->owner || v==v->owner->root) return;
    win=v->owner;
    drop_refs(win,v);
    unlink_node(v);
    release_subtree(win,v);
    dirty_all(win);
}
axmui_view_t *axmui_view_find(axmui_view_t *root, const char *id){
    axmui_view_t *n;
    if(!root||!id||!id[0]) return 0;
    for(n=root;n;n=tree_next(root,n)) if(ieq(n->id,id)) return n;
    return 0;
}

/* copy a string into a node field; repaint only if it changed */
static void set_field(axmui_view_t *v, char *dst, size_t cap, const char *src){
    char tmp[AXMUI_STYLE_CAP];
    copy_str(tmp,cap<sizeof(tmp)?cap:sizeof(tmp),src,(size_t)-1);
    if(!strcmp(dst,tmp)) return;
    copy_str(dst,cap,tmp,(size_t)-1);
    dirty_all(v->owner);
}
void axmui_view_set_text(axmui_view_t *v, const char *text){
    if(!v||!text) return;
    if(v->first_child && v->first_child->is_text){ axmui_view_set_text(v->first_child,text); return; }
    set_field(v,v->text,sizeof(v->text),text);
    if(strncmp(v->value,text,sizeof(v->value)-1)){
        set_field(v,v->value,sizeof(v->value),text);
        v->cursor=(int)strlen(v->value);
    }
}
void axmui_view_set_attr(axmui_view_t *v, const char *name, const char *value){
    if(!v||!name||!value) return;
    if(ieq(name,"id")) set_field(v,v->id,sizeof(v->id),value);
    else if(ieq(name,"class")) set_field(v,v->klass,sizeof(v->klass),value);
    else if(ieq(name,"style")) set_field(v,v->inline_style,sizeof(v->inline_style),value);
    else if(ieq(name,"placeholder")) set_field(v,v->placeholder,sizeof(v->placeholder),value);
    else if(ieq(name,"value")) axmui_view_set_text(v,value);
    else if(ieq(name,"checked")) axmui_view_set_checked(v,!ieq(value,"false") && !ieq(value,"0"));
    else if(ieq(name,"disabled")) axmui_view_set_disabled(v,!ieq(value,"false") && !ieq(value,"0"));
}
void axmui_view_set_style(axmui_view_t *v, const char *prop, const char *value){
    char out[AXMUI_STYLE_CAP], p[32], val[64];
    const char *d;
    size_t o=0;
    int pass;
    if(!v||!prop||!value) return;
    /* rebuild the inline style with this property replaced, not appended */
    d=v->inline_style;
    out[0]=0;
    for(pass=0;;){
        const char *k=0, *x=0;
        if(!pass && (d=next_decl(d,p,sizeof(p),val,sizeof(val)))){
            if(ieq(p,prop)) continue;
            k=p; x=val;
        } else { pass=1; k=prop; x=value; }
        if(o+strlen(k)+strlen(x)+3>=sizeof(out)) return;
        strcpy(out+o,k); o+=strlen(k);
        out[o++]=':';
        strcpy(out+o,x); o+=strlen(x);
        out[o++]=';'; out[o]=0;
        if(pass) break;
    }
    apply_decl(&v->style,prop,value);
    set_field(v,v->inline_style,sizeof(v->inline_style),out);
}
void axmui_view_set_class(axmui_view_t *v, const char *cls){ if(v&&cls) set_field(v,v->klass,sizeof(v->klass),cls); }
void axmui_view_set_id(axmui_view_t *v, const char *id){ if(v&&id) set_field(v,v->id,sizeof(v->id),id); }
void axmui_view_on_click(axmui_view_t *v, axmui_callback_t cb, void *ud){ if(v){ v->on_click=cb; v->on_click_data=ud; } }
void axmui_view_on_input(axmui_view_t *v, axmui_callback_t cb, void *ud){ if(v){ v->on_input=cb; v->on_input_data=ud; } }
void axmui_view_on_change(axmui_view_t *v, axmui_callback_t cb, void *ud){ if(v){ v->on_change=cb; v->on_change_data=ud; } }
void axmui_view_set_draw(axmui_view_t *v, axmui_draw_fn_t fn, void *ud){
    if(v){ v->custom_draw=fn; v->custom_data=ud; dirty_all(v->owner); }
}
void axmui_view_set_checked(axmui_view_t *v, int checked){
    if(v && v->checked!=!!checked){ v->checked=!!checked; dirty_all(v->owner); }
}
int axmui_view_is_checked(axmui_view_t *v){ return v ? v->checked : 0; }
void axmui_view_set_disabled(axmui_view_t *v, int disabled){
    if(v && v->disabled!=!!disabled){ v->disabled=!!disabled; dirty_all(v->owner); }
}
void axmui_view_focus(axmui_view_t *v){
    if(v && v->owner){ v->owner->kbd_focus=1; set_focus(v->owner,v); }
}
const char *axmui_view_get_value(axmui_view_t *v){ return v ? v->value : ""; }
const char *axmui_view_get_text(axmui_view_t *v){
    if(!v) return "";
    if(!v->text[0] && v->first_child && v->first_child->is_text) return v->first_child->text;
    return v->text;
}

/* ------------------------------------------------------------------ */
/*  Window                                                             */

static const char *const g_ua_css =
    ".window{ background:#0F1722; padding:16px; display:flex; flex-direction:column; gap:12px; }"
    ".card{ background:#1E2A3A; border:1px solid #2B3B55; border-radius:12px; padding:16px; display:flex; flex-direction:column; gap:10px; }"
    ".card-hover:hover{ background:#243447; }"
    "h1{ color:#E2E8F0; } h2{ color:#CBD5E1; } p{ color:#94A3B8; } label{ color:#E2E8F0; }"
    ".btn-primary{ background:#3B82F6; border-color:#2563EB; color:white; padding:8px 16px; }"
    ".btn-primary:hover{ background:#2563EB; }"
    ".btn-primary:active{ background:#1D4ED8; }"
    ".btn-danger{ background:#EF4444; border-color:#DC2626; color:white; }"
    ".btn-secondary{ background:#334155; border-color:#475569; color:#E2E8F0; }"
    ".header{ display:flex; flex-direction:row; justify-content:space-between; align-items:center; padding:8px 0; }"
    ".row{ display:flex; flex-direction:row; gap:12px; align-items:center; }"
    ".col{ display:flex; flex-direction:column; gap:12px; }"
    ".center{ display:flex; justify-content:center; align-items:center; }"
    ".muted{ color:#64748B; }"
    ".title{ color:#F1F5F9; font-weight:bold; text-align:center; }"
    ".popup{ background:#1E2A3A; border:1px solid #3D5A80; border-radius:10px; padding:12px; display:flex; flex-direction:column; gap:8px; }";

axmui_window_t *axmui_window_create(axmui_app_t *app, const char *title, int w, int h){
    axmui_window_t *win;
    if(!app) return 0;
    win=(axmui_window_t*)malloc(sizeof(*win));
    if(!win) return 0;
    memset(win,0,sizeof(*win));
    if(title) COPY(win->title,title);
    win->req_w=w; win->req_h=h;
    win->app=app;
    css_parse(&win->sheet,g_ua_css,0);
    win->ua_nrules=win->sheet.nrules;
    win->root=alloc_node(win);
    COPY(win->root->tag,"div");
    COPY(win->root->klass,"window");
    if(app->nwindows<AXMUI_MAX_WINDOWS)
        app->windows[app->nwindows++]=win;
    if(!app->win) app->win=win;
    return win;
}

/* css == NULL keeps the current rules; otherwise it replaces yours */
void axmui_window_set_html(axmui_window_t *win, const char *html, const char *css){
    axmui_view_t *root;
    if(!win||!html) return;
    root=win->root;
    root->first_child=root->last_child=0;
    root->text[0]=0;
    root->focused=root->hovered=root->active=0;
    win->focused=win->hovered=win->active=0;
    win->free_nodes=0;
    win->pool_used=1;                  /* pool[0] is the root */
    win->generation++;
    if(css){
        win->sheet.nrules=win->ua_nrules;
        css_parse(&win->sheet,css,ORIGIN_AUTHOR);
    }
    parse_html(win,root,html);
    win->needs_layout=1;
    dirty_all(win);
}

axmui_view_t *axmui_window_root(axmui_window_t *win){ return win? win->root:0; }

axmui_view_t *axmui_popup_create(axmui_window_t *win, const char *html,
                                 const char *css, int x, int y, int w, int h){
    axmui_view_t *p;
    char st[AXMUI_STYLE_CAP];
    if(!win || !win->root) return 0;
    p=alloc_node(win);
    if(!p) return 0;
    COPY(p->tag,"div");
    COPY(p->klass,"popup");
    if(css) css_parse(&win->sheet,css,ORIGIN_AUTHOR);
    if(html) parse_html(win,p,html);
    append_child(win->root,p);
    if(w>0 && h>0)
        snprintf(st,sizeof(st),"position:absolute;left:%dpx;top:%dpx;width:%dpx;height:%dpx;z-index:100;",x,y,w,h);
    else
        snprintf(st,sizeof(st),"position:absolute;left:%dpx;top:%dpx;z-index:100;",x,y);
    COPY(p->inline_style,st);
    dirty_all(win);
    return p;
}
void axmui_popup_close(axmui_view_t *popup){ axmui_view_destroy(popup); }

void axmui_window_on_close(axmui_window_t *win, axmui_close_fn_t cb, void *ud){
    if(win){ win->on_close=cb; win->on_close_data=ud; }
}
void axmui_window_set_clipboard(axmui_window_t *win, const char *text){
    if(!win || !text) return;
    COPY(win->clipboard,text);
    if(win->surf) axw_surface_set_clipboard(win->surf,win->clipboard);
}
const char *axmui_window_get_clipboard(axmui_window_t *win){
    if(!win) return "";
    if(win->surf) axw_surface_get_clipboard(win->surf);
    return win->clipboard;
}
int axmui_timer_create(axmui_window_t *win, unsigned interval_ms, int repeat,
                       axmui_timer_fn_t cb, void *userdata){
    axmui_app_t *app;
    if(!win || !win->app || !cb) return -1;
    app=win->app;
    if(interval_ms==0) interval_ms=1;
    for(int i=0;i<AXMUI_MAX_TIMERS;i++){
        if(app->timers[i].used) continue;
        struct axmui_timer *t=&app->timers[i];
        t->used=1; t->id=++app->next_timer_id;
        t->interval_us=(uint64_t)interval_ms*1000ULL;
        t->due_us=axgui_now_us()+t->interval_us;
        t->repeat=repeat ? 1 : 0;
        t->cb=cb; t->userdata=userdata;
        return t->id;
    }
    return -1;
}
void axmui_timer_cancel(axmui_window_t *win, int id){
    axmui_app_t *app;
    if(!win || !win->app) return;
    app=win->app;
    for(int i=0;i<AXMUI_MAX_TIMERS;i++)
        if(app->timers[i].used && app->timers[i].id==id)
            app->timers[i].used=0;
}
axmui_window_t *axmui_app_window(axmui_app_t *app, int index){
    if(!app || index<0 || index>=app->nwindows) return 0;
    return app->windows[index];
}
int axmui_app_window_count(axmui_app_t *app){ return app ? app->nwindows : 0; }
void axmui_window_invalidate(axmui_window_t *win){ dirty_all(win); }

void axmui_window_set_scroll(axmui_window_t *win, int y){
    int max;
    if(!win) return;
    max=win->content_height-(int)win->fb.h;
    if(max<0) max=0;
    if(y<0) y=0;
    if(y>max) y=max;
    if(win->scroll_y!=y){ win->scroll_y=y; dirty_all(win); }
}
void axmui_window_scroll(axmui_window_t *win, int dy){
    if(win) axmui_window_set_scroll(win, win->scroll_y+dy);
}
int axmui_window_get_scroll(axmui_window_t *win){ return win ? win->scroll_y : 0; }
int axmui_window_content_height(axmui_window_t *win){ return win ? win->content_height : 0; }
/* Fullscreen: decoration-free, scanout-sized (the server's CONFIGURE reply
   reallocates the buffer). Before attach it is applied at attach time. */
void axmui_window_set_fullscreen(axmui_window_t *win, int on){
    if(!win) return;
    win->want_fullscreen = on ? 1 : 0;
    if(win->surf) axw_surface_set_fullscreen(win->surf, on);
}
void axmui_window_on_key(axmui_window_t *win, axmui_key_callback_t cb, void *ud){ if(win){ win->on_key=cb; win->on_key_data=ud; } }

/* Paint into the current framebuffer without talking to the server. Attach
   and resize paint the NEW buffer first, so the server never composites a
   zeroed one. */
void axmui_window_paint(axmui_window_t *win){
    axmui_view_t *root;
    uint32_t sig, clear;
    if(!win||!win->root||!win->fb.px) return;
    root=win->root;
    compute_styles(root);
    clear_geometry(root);
    root->w=(int)win->fb.w; root->h=(int)win->fb.h;
    place(root);
    /* Vertical scroll: compute content height, clamp the offset, and
       translate absolute layout coordinates for painting/hit-testing. */
    win->content_height=content_h(root, root->w-hpad(root))+vpad(root);
    {
        int max=win->content_height-(int)win->fb.h;
        if(max<0) max=0;
        if(win->scroll_y<0) win->scroll_y=0;
        if(win->scroll_y>max) win->scroll_y=max;
    }
    if(win->scroll_y){
        axmui_view_t *sn;
        for(sn=root->first_child;sn;sn=tree_next(root,sn))
            if(!sn->style.position_abs) sn->abs_y-=win->scroll_y;
    }
    sig=layout_signature(win);
    if(sig!=win->layout_sig) win->paint_clip=0;   /* something moved */
    win->layout_sig=sig;
    if(win->paint_clip){
        int x0=win->clip_x, y0=win->clip_y;
        int x1=x0+win->clip_w, y1=y0+win->clip_h;
        if(x0<0) x0=0;
        if(y0<0) y0=0;
        if(x1>(int)win->fb.w) x1=(int)win->fb.w;
        if(y1>(int)win->fb.h) y1=(int)win->fb.h;
        if(x0<x1 && y0<y1){
            win->fb.clip_on=1;
            win->fb.clip_x0=x0; win->fb.clip_y0=y0;
            win->fb.clip_x1=x1; win->fb.clip_y1=y1;
        }
    }
    clear = root->style.bg!=AXMUI_TRANSPARENT ? root->style.bg : 0x0F1722u;
    /* an opaque root paints the whole window itself */
    if(root->style.bg==AXMUI_TRANSPARENT || root->style.radius || root->style.opacity<100 || !root->style.visible || !shown(root))
        fill(&win->fb,0,0,(int)win->fb.w,(int)win->fb.h,clear,255);
    paint_node(&win->fb,root,clear,255);
    win->fb.clip_on=0;
}

/* attach to the display server surface */
int axmui_window_attach_axw(axmui_window_t *win,
                            struct axw_display *disp,
                            struct axw_compositor *comp,
                            struct axw_shm *shm,
                            int w, int h)
{
    if(!win||!disp||!comp||!shm) return -1;
    win->disp=disp; win->comp=comp; win->shm=shm;
    /* Declare title and fullscreen BEFORE the first buffer attach, so the
       first composited frame is already at its final size. */
    win->surf=axw_compositor_create_surface(comp);
    if(!win->surf) return -1;
    win->surf_id=axw_surface_id(win->surf);
    if(win->title[0]) axw_surface_set_title(win->surf,win->title);
    if(win->want_fullscreen) axw_surface_set_fullscreen(win->surf,1);
    win->shmid=shm_create((size_t)w*h*4);
    if(win->shmid<=0){ axw_surface_destroy(win->surf); win->surf=0; return -1; }
    win->buf_map=(uint8_t*)shm_attach(win->shmid);
    if(!win->buf_map){ shm_destroy(win->shmid); axw_surface_destroy(win->surf); win->surf=0; return -1; }
    win->buf=axw_shm_create_pool(shm,win->shmid,(uint32_t)w,(uint32_t)h,AXW_FORMAT_XRGB8888);
    if(!win->buf){ shm_destroy(win->shmid); axw_surface_destroy(win->surf); win->surf=0; return -1; }

    win->fb.fd=-1;
    win->fb.w=(uint32_t)w;
    win->fb.h=(uint32_t)h;
    win->fb.pitch=(uint32_t)w*4;
    win->fb.handle=win->buf->id;
    win->fb.size=(uint64_t)w*h*4;
    win->fb.px=(uint32_t*)win->buf_map;

    axmui_window_paint(win);
    axw_surface_attach(win->surf,win->buf,0,0);
    axw_surface_damage(win->surf,0,0,w,h);
    axw_surface_commit(win->surf);
    return 0;
}

/* Publish a painted frame: copy only rows that differ from the last one, so
   the compositor never sees a half-painted frame and damage stays small. */
static void publish(axmui_window_t *win){
    int w=(int)win->fb.w, h=(int)win->fb.h, y, y0=h, y1=-1;
    size_t row=(size_t)w, bytes=(size_t)w*(size_t)h*4u;
    uint32_t *cur = win->render_buf ? win->render_buf : win->fb.px;
    if(!win->shadow){
        win->shadow=(uint32_t*)malloc(bytes);
        if(win->shadow) memcpy(win->shadow,cur,bytes);
        if(cur!=win->fb.px) memcpy(win->fb.px,cur,bytes);
        axw_surface_damage(win->surf,0,0,(uint32_t)w,(uint32_t)h);
        return;
    }
    for(y=0;y<h;y++){
        const uint32_t *cp=cur+(size_t)y*row;
        uint32_t *sp=win->shadow+(size_t)y*row;
        int x;
        for(x=0;x<w && cp[x]==sp[x];x++){}
        if(x==w) continue;
        memcpy(win->fb.px+(size_t)y*row,cp,row*4u);
        memcpy(sp,cp,row*4u);
        if(y<y0) y0=y;
        y1=y;
    }
    if(y1>=0) axw_surface_damage(win->surf,0,(uint32_t)y0,(uint32_t)w,(uint32_t)(y1-y0+1));
}

void axmui_window_render(axmui_window_t *win){
    if(!win||!win->root||!win->surf) return;
    win->needs_render=0;
    if(!win->render_buf){
        win->render_buf=(uint32_t*)malloc((size_t)win->fb.w*win->fb.h*4u);
        win->paint_clip=0;           /* fresh buffer: paint all of it */
    }
    if(win->render_buf){
        uint32_t *front=win->fb.px;
        win->fb.px=win->render_buf;
        axmui_window_paint(win);
        win->fb.px=front;
    } else axmui_window_paint(win);
    win->paint_clip=0;
    publish(win);
    axw_surface_commit(win->surf);
}

/* ------------------------------------------------------------------ */
/*  Events                                                             */

/* Add one widget to the pending repaint. needs_render with paint_clip == 0
   means everything is already queued; rects from several events in one
   dispatch accumulate. */
static void queue_node(axmui_window_t *win, axmui_view_t *v){
    int x,y,x1,y1;
    if(!v || v->w<=0 || v->h<=0) return;
    if(!win->needs_render) win->paint_clip=0;
    else if(!win->paint_clip) return;
    x=v->abs_x-6; y=v->abs_y-6; x1=x+v->w+12; y1=y+v->h+12;
    if(win->paint_clip){
        if(win->clip_x<x) x=win->clip_x;
        if(win->clip_y<y) y=win->clip_y;
        if(win->clip_x+win->clip_w>x1) x1=win->clip_x+win->clip_w;
        if(win->clip_y+win->clip_h>y1) y1=win->clip_y+win->clip_h;
    }
    win->paint_clip=1;
    win->clip_x=x; win->clip_y=y; win->clip_w=x1-x; win->clip_h=y1-y;
    win->needs_render=1;
}

/* The outermost node in v's chain whose looks depend on hover/active, or
   NULL. Moving over plain text then costs no repaint. */
static axmui_view_t *hover_visual(axmui_window_t *win, axmui_view_t *v){
    axmui_view_t *p, *top=0;
    int i,k;
    for(p=v;p;p=p->parent){
        int hit=is_tag(p,"button")||is_tag(p,"input");
        for(i=0;i<win->sheet.nrules && !hit;i++){
            struct compound c[MAX_COMPOUNDS];
            int n;
            if(!(win->sheet.rules[i].pseudo&(PS_HOVER|PS_ACTIVE))) continue;
            n=parse_selector(win->sheet.rules[i].selector,c);
            for(k=0;k<n && !hit;k++)
                hit=(c[k].pseudo&(PS_HOVER|PS_ACTIVE)) && match_compound(p,&c[k],PS_HOVER|PS_ACTIVE);
        }
        if(hit) top=p;
    }
    return top;
}

static axmui_app_t *g_axw_app = 0;

static axmui_window_t *window_by_surface(uint32_t sender_id){
    int i;
    if(!g_axw_app) return 0;
    for(i=0;i<g_axw_app->nwindows;i++){
        axmui_window_t *w=g_axw_app->windows[i];
        if(w && w->surf && w->surf_id==sender_id) return w;
    }
    return 0;
}

static void repaint_hover(axmui_window_t *win, axmui_view_t *a, axmui_view_t *b){
    if(win->needs_render && !win->paint_clip) return;   /* full repaint queued */
    queue_node(win,hover_visual(win,a));
    queue_node(win,hover_visual(win,b));
}

int axmui_window_resize(axmui_window_t *win, int w, int h);

static int axw_axmui_event_handler(struct axw_display *d,
                                   uint32_t sender_id,
                                   uint16_t opcode,
                                   const uint32_t *args, int nargs)
{
    (void)d;
    axmui_window_t *win=window_by_surface(sender_id);
    if(!win) return 0;

    if(opcode==AXW_SURFACE_CLOSE){
        if(win->on_close && !win->on_close(win,win->on_close_data)){
            if(win->surf) axw_surface_cancel_close(win->surf);
            return 0;
        }
        win->closed=1;
    } else if(opcode==AXW_SURFACE_CONFIGURE){
        if(nargs>=3) axmui_window_resize(win,(int)(args[1]&0xFFFFu),(int)(args[2]&0xFFFFu));
    } else if(opcode==AXW_SURFACE_CLIPBOARD){
        if(nargs>=3){
            int off=(int)args[1], total=(int)args[2];
            int o=off;
            if(off==0) win->clipboard[0]=0;
            for(int i=3;i<nargs && o<(int)sizeof(win->clipboard)-1;i++){
                uint32_t w=args[i];
                for(int k=0;k<4 && o<(int)sizeof(win->clipboard)-1;k++)
                    win->clipboard[o++]=(char)((w>>(8*k))&0xFFu);
            }
            if(total>=0 && total<(int)sizeof(win->clipboard))
                win->clipboard[total]=0;
            else
                win->clipboard[o]=0;
        }
    } else if(opcode==AXW_POINTER_AXIS){
        if(nargs>=3){
            int32_t steps=(int32_t)args[2];
            if(steps) axmui_window_scroll(win, -steps*3*FONT_HEIGHT);
        }
    } else if(opcode==AXW_POINTER_LEAVE){
        axmui_view_t *old=win->hovered;
        set_hover(win,0);
        win->active=0;
        repaint_hover(win,old,0);
    } else if(opcode==AXW_POINTER_MOTION || opcode==AXW_POINTER_BUTTON || opcode==AXW_POINTER_ENTER){
        axmui_view_t *old_hover=win->hovered, *old_active=win->active;
        uint32_t old_btn=win->prev_btn;
        if(nargs<3) return 0;
        handle_mouse(win,(int)(args[1]&0xFFFFu),(int)((args[1]>>16)&0xFFFFu),args[2],&win->prev_btn);
        /* pointers below are only compared and re-checked: a click callback
           that changed the tree has already queued a full repaint */
        if(old_btn!=win->prev_btn || old_hover!=win->hovered){
            repaint_hover(win,old_hover,win->hovered);
            if(old_btn!=win->prev_btn) repaint_hover(win,old_active,win->active);
        }
    } else if(opcode==AXW_KEYBOARD_KEY){
        if(nargs<2) return 0;
        /* key releases do nothing */
        if(nargs>=3 && !(args[2]&AXW_KEY_FLAG_PRESS)) return 0;
        uint32_t mods=nargs>=3 ? AXW_KEY_MODS(args[2]) : 0;
        handle_key(win,args[1],mods);
    }
    return 0;
}

/* new content size from the server (CONFIGURE after a resize drag) */
int axmui_window_resize(axmui_window_t *win, int w, int h){
    struct axw_buffer *old_buf, *new_buf;
    long old_shmid, new_shmid;
    uint8_t *map;
    if(!win || !win->surf || w<200 || h<120) return -1;
    if((uint32_t)w==win->fb.w && (uint32_t)h==win->fb.h) return 0;
    new_shmid=shm_create((size_t)w*(size_t)h*4u);
    if(new_shmid<=0) return -1;
    map=(uint8_t*)shm_attach(new_shmid);
    if(!map){ shm_destroy(new_shmid); return -1; }
    new_buf=axw_shm_create_pool(win->shm,new_shmid,(uint32_t)w,(uint32_t)h,AXW_FORMAT_XRGB8888);
    if(!new_buf){ shm_destroy(new_shmid); return -1; }
    old_buf=win->buf; old_shmid=win->shmid;
    win->buf=new_buf; win->shmid=new_shmid; win->buf_map=map;
    win->fb.w=(uint32_t)w;
    win->fb.h=(uint32_t)h;
    win->fb.pitch=(uint32_t)w*4u;
    win->fb.size=(uint64_t)w*(uint64_t)h*4u;
    win->fb.px=(uint32_t*)map;
    win->fb.handle=new_buf->id;
    free(win->shadow); win->shadow=0;
    free(win->render_buf); win->render_buf=0;
    /* paint the new buffer BEFORE attaching it */
    win->paint_clip=0;
    axmui_window_paint(win);
    axw_surface_attach(win->surf,new_buf,0,0);
    axw_surface_damage(win->surf,0,0,w,h);
    axw_surface_commit(win->surf);
    if(old_buf) axw_buffer_destroy(old_buf);
    if(old_shmid>0) shm_destroy(old_shmid);
    win->needs_render=0;
    return 0;
}

/* ------------------------------------------------------------------ */
/*  App                                                                */

axmui_app_t *axmui_app_create(void){
    axmui_app_t *a=(axmui_app_t*)malloc(sizeof(*a));
    if(!a) return 0;
    memset(a,0,sizeof(*a));
    a->running=1;
    return a;
}
void axmui_app_quit(axmui_app_t *a){ if(a) a->running=0; }
void axmui_app_destroy(axmui_app_t *a){
    if(!a) return;
    for(int i=0;i<a->nwindows;i++){
        axmui_window_t *w=a->windows[i];
        if(!w) continue;
        free(w->shadow);
        free(w->render_buf);
        free(w);
    }
    free(a);
}

static int app_run_timers(axmui_app_t *app){
    uint64_t now=axgui_now_us();
    int fired=0;
    for(int i=0;i<AXMUI_MAX_TIMERS;i++){
        struct axmui_timer *t=&app->timers[i];
        if(!t->used || t->due_us>now) continue;
        axmui_timer_fn_t cb=t->cb;
        void *ud=t->userdata;
        if(t->repeat) t->due_us+=t->interval_us;
        else t->used=0;
        if(cb){ cb(ud); fired++; }
    }
    return fired;
}
static int app_timer_timeout_ms(axmui_app_t *app){
    uint64_t now=axgui_now_us(), best=0;
    for(int i=0;i<AXMUI_MAX_TIMERS;i++){
        struct axmui_timer *t=&app->timers[i];
        if(!t->used) continue;
        if(t->due_us<=now) return 0;
        uint64_t d=t->due_us-now;
        if(!best || d<best) best=d;
    }
    if(!best) return 100;
    uint64_t ms=(best+999)/1000;
    if(ms>1000) ms=1000;
    if(ms==0) ms=1;
    return (int)ms;
}

/* Connect to /devices/axw0, create the surfaces and buffers, run the loop. */
int axmui_app_run(axmui_app_t *app, int argc, char **argv, const char *prog){
    struct axw_display *disp;
    struct axw_registry *reg;
    struct axw_compositor *comp;
    struct axw_shm *shm;
    int fd;
    (void)argc; (void)argv; (void)prog;
    if(!app) return 1;
    if(app->nwindows==0 && !axmui_window_create(app,"axmui",WM_WIN_W,WM_WIN_H)) return 1;

    fd=axw_connect("/devices/axw0");
    if(fd<0) fd=axw_connect("/Devices/axw0");
    if(fd<0) return 1;

    disp=axw_display_create(fd);
    if(!disp){ close(fd); return 1; }
    axw_display_set_event_handler(disp,axw_axmui_event_handler,NULL);

    reg=axw_display_get_registry(disp);
    if(!reg){ axw_display_destroy(disp); close(fd); return 1; }
    comp=axw_registry_bind_compositor(reg);
    shm=axw_registry_bind_shm(reg);
    if(!comp || !shm){ axw_display_destroy(disp); close(fd); return 1; }

    g_axw_app=app;
    for(int i=0;i<app->nwindows;i++){
        axmui_window_t *w=app->windows[i];
        if(!w) continue;
        w->prev_btn=0;
        if(!w->surf){
            if(axmui_window_attach_axw(w,disp,comp,shm,
                                       w->req_w>=200?w->req_w:WM_WIN_W,
                                       w->req_h>=120?w->req_h:WM_WIN_H)<0){
                axw_display_destroy(disp);
                close(fd);
                g_axw_app=0;
                return 1;
            }
        }
        axmui_window_render(w);
    }

    while(app->running){
        int open=0;
        for(int i=0;i<app->nwindows;i++)
            if(app->windows[i] && !app->windows[i]->closed) open=1;
        if(!open) break;
        int n=axw_dispatch(disp);
        for(int i=0;i<app->nwindows;i++){
            axmui_window_t *w=app->windows[i];
            if(w && w->needs_render) axmui_window_render(w);
        }
        int fired=app_run_timers(app);
        if(n==0 && !fired){
            struct pollfd pfd;
            pfd.fd=fd;
            pfd.events=POLLIN;
            pfd.revents=0;
            poll(&pfd,1,app_timer_timeout_ms(app));
        } else sys_yield();
    }

    for(int i=0;i<app->nwindows;i++){
        axmui_window_t *w=app->windows[i];
        if(!w) continue;
        if(w->surf) axw_surface_destroy(w->surf);
        if(w->buf) axw_buffer_destroy(w->buf);
        if(w->shmid>0) shm_destroy(w->shmid);
        w->surf=0; w->buf=0; w->shmid=0;
    }
    axw_display_destroy(disp);
    close(fd);
    g_axw_app=0;
    return 0;
}
