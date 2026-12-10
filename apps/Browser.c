// Browser: a small early-90s style web browser, as a program. HTTP and HTTPS.
//
// On the P4 the page engine (apps/web, the library /System/Web.lib, used with WEB_ENGINE) draws the page
// in true colour: style sheets, fonts, pictures and forms, and runs the page's scripts (QuickJS). On the
// S3, or when the library or the engine's fonts are missing from the drive, the page is shown as text: headings, lists, links,
// preformatted text, rules and simple search forms.
//
// The window's frame is drawn on the ordinary canvas: a toolbar (Back, Forward, Reload/Stop, Home and
// the address), the page with its scroll bar, and a status line. The engine's page goes on the
// true-colour layer, with the frame copied around it. Pages, and the files a page needs, are fetched by
// the program's second thread, which also decodes the pictures.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/stat.h>
#include "bevel.h"
#include "app_font.h"

static const bevel_api_t *os;

#define MAX_PAGE (2 * 1024 * 1024)
#define URL_MAX 512
#define HIST_MAX 24
#define MARGIN 8
#define TOOL_H 30
#define STATUS_H 20
#define SB_W 16

// colours (RGB222)
#define K_WHITE BV_RGB(3, 3, 3)
#define K_BLACK BV_RGB(0, 0, 0)
#define K_FACE BV_RGB(2, 2, 2)
#define K_DK BV_RGB(1, 1, 1)
#define K_BLUE BV_RGB(0, 0, 3)
#define K_NAVY BV_RGB(0, 0, 2)

// box styles
#define ST_BOLD 1
#define ST_MONO 2
#define ST_BIG  4
#define ST_LINK 8
#define ST_DIM  16
#define ST_HR   32
#define ST_FIELD 64

typedef struct { int32_t y; int16_t x, w; uint8_t h, style; int16_t link; uint32_t off; uint16_t len; } box_t;

static int W, H;                    // the canvas
static char url[URL_MAX];
static char title[96];
static char *src; static int src_len; static int plain;
static char *text; static int text_len, text_cap;
static box_t *boxes; static int nbox, box_cap;
static char **links; static int nlinks, link_cap;
static int doc_h, scroll, focus_link = -1, laid_w;
static int doc_w, scroll_x;             // sideways, for pages wider than the window (page engine only)
static int frag_hold;                   // the page was opened at a part of it: keep it there while it loads
static char *hist[HIST_MAX]; static int hpos, hlen;
static int loading;
static int dirty = 1;
static char status_text[URL_MAX];

static void go(const char *url, int push);
static char *read_file(const char *path, int *len);
static void set_status(const char *s);
static void show_link(void);

#if WEB_ENGINE
#include "web_lib.h"
static int engine;                      // the page engine (/System/Web.lib) draws the page, with its fonts
static int engine_ok;                   // it could (File > Text only turns it off)
#define TEXT_ONLY_FILE "/disk/System/Browser/text-only"     // there while Text only is chosen
static web_doc_t *doc;
static int ov_key = -1;                 // the true-colour layer's key (see eng_draw); -1: not known yet (a new canvas)
static web_host_t s_web_host;           // what the engine's scripts get from the program
static void eng_open(const char *s, int len, int is_plain, const char *ctype);
static void eng_layout(void);
static void eng_draw(void);
static void eng_pump(void);
static int eng_loader_step(void);
static void eng_picture(const char *data, int len);
#endif

static void scpy(char *d, const char *s, int n) { if (n <= 0) return; int i = 0; for (; s[i] && i < n - 1; i++) d[i] = s[i]; d[i] = 0; }
static void scat(char *d, const char *s, int n) { int l = strlen(d); scpy(d + l, s, n - l); }
static char *sdup(const char *s) { char *d = malloc(strlen(s) + 1); if (d) strcpy(d, s); return d; }
static void *grow(void *old, int keep, int size) { void *p = realloc(old, size); (void)keep; return p; }

// ================================================================ text pool, boxes, links

static int pool_add(const char *s, int n)
{
    if (text_len + n + 1 > text_cap) {
        int nc = text_cap ? text_cap * 2 : 16384;
        while (nc < text_len + n + 1) nc *= 2;
        char *nt = grow(text, text_len, nc);
        if (!nt) return -1;
        text = nt; text_cap = nc;
    }
    int off = text_len;
    memcpy(text + off, s, n);
    text[off + n] = 0;          // each word is a string of its own, for os->text
    text_len += n + 1;
    return off;
}

static box_t *box_add(void)
{
    if (nbox == box_cap) {
        int nc = box_cap ? box_cap * 2 : 1024;
        if (nc > 60000) return NULL;
        box_t *nb = grow(boxes, nbox * sizeof(box_t), nc * sizeof(box_t));
        if (!nb) return NULL;
        boxes = nb; box_cap = nc;
    }
    box_t *x = &boxes[nbox++];
    memset(x, 0, sizeof(*x));
    x->link = -1;
    return x;
}

static int link_add(const char *u)
{
    if (nlinks >= 4000) return -1;
    if (nlinks == link_cap) {
        int nc = link_cap ? link_cap * 2 : 128;
        char **nl = grow(links, nlinks * sizeof(char *), nc * sizeof(char *));
        if (!nl) return -1;
        links = nl; link_cap = nc;
    }
    char *c = sdup(u);
    if (!c) return -1;
    links[nlinks] = c;
    return nlinks++;
}

static void page_free_layout(void)
{
    for (int i = 0; i < nlinks; i++) free(links[i]);
    nlinks = 0; nbox = 0; text_len = 0; doc_h = 0;
}

// ================================================================ URLs

static void url_resolve(const char *base, const char *href, char *out, int n)
{
    while (*href == ' ') href++;
    if (!strncasecmp(href, "http://", 7) || !strncasecmp(href, "https://", 8) || !strncasecmp(href, "file:", 5) ||
        !strncasecmp(href, "about:", 6)) { scpy(out, href, n); goto strip; }
    if (strchr(href, ':') && strchr(href, ':') < href + 12 && !strchr(href, '/')) { out[0] = 0; return; } // mailto:, javascript:, tel:
    {
        const char *p = strstr(base, "://");
        const char *host = p ? p + 3 : base;
        const char *path = strchr(host, '/');
        int scheme_len = p ? (int)(p - base) + 1 : 0;
        int origin_len = path ? (int)(path - base) : (int)strlen(base);
        if (href[0] == '/' && href[1] == '/') snprintf(out, n, "%.*s%s", scheme_len, base, href);
        else if (href[0] == '/') snprintf(out, n, "%.*s%s", origin_len, base, href);
        else if (href[0] == '#') { out[0] = 0; return; }
        else {
            // relative to the directory of the base (ignoring its query)
            char dir[URL_MAX];
            scpy(dir, base, sizeof(dir));
            for (char *q = dir + origin_len; *q; q++) if (*q == '?' || *q == '#') { *q = 0; break; }
            if (href[0] == '?') snprintf(out, n, "%s%s", dir, href);
            else {
                char *slash = strrchr(dir + origin_len, '/');
                if (slash) slash[1] = 0; else scat(dir, "/", sizeof(dir));
                snprintf(out, n, "%s%s", dir, href);
            }
        }
    }
strip:
    { char *h = strchr(out, '#'); if (h) *h = 0; }
    // collapse /./ and /dir/../ in the path
    char *p = strstr(out, "://");
    char *path = p ? strchr(p + 3, '/') : NULL;
    if (path) {
        char *q = strchr(path, '?');
        char tail[URL_MAX] = "";
        if (q) { scpy(tail, q, sizeof(tail)); *q = 0; }
        char *r;
        while ((r = strstr(path, "/./")) != NULL) memmove(r, r + 2, strlen(r + 2) + 1);
        while ((r = strstr(path, "/../")) != NULL) {
            char *prev = r;
            while (prev > path && *--prev != '/') { }
            memmove(prev, r + 3, strlen(r + 3) + 1);
        }
        scat(out, tail, n);
    }
    // spaces are not allowed in a request line
    for (char *c = out; *c; c++) if (*c == ' ') *c = '+';
}

static void url_encode(const char *in, char *out, int n)
{
    int o = 0;
    for (; *in && o < n - 4; in++) {
        unsigned char c = *in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = c;
        else if (c == ' ') out[o++] = '+';
        else o += snprintf(out + o, 4, "%%%02X", c);
    }
    out[o] = 0;
}

// ================================================================ text widths

static int font_of(uint8_t st) { return (st & ST_MONO) ? BV_FONT_MONO : (st & (ST_BOLD | ST_BIG)) ? BV_FONT_BOLD : BV_FONT_UI; }
static int style_h(uint8_t st) { return (st & ST_BIG) ? 28 : (st & ST_MONO) ? 16 : 15; }

// the UI font doubled, for big headings
static int big_w(const char *s)
{
    int w = 0;
    for (; *s; s++) { int g = app_font_index[(unsigned char)*s]; w += app_font_adv[g == 255 ? app_font_index['?'] : g] * 2; }
    return w;
}
static void big_text(int x, int y, const char *s, int col)
{
    for (; *s; s++) {
        int g = app_font_index[(unsigned char)*s];
        if (g == 255) g = app_font_index['?'];
        for (int r = 0; r < APP_FONT_H; r++) {
            uint16_t bits = app_font_rows[g][r];
            bits |= bits >> 1;      // a bolder stroke
            for (int k = 0; bits; k++, bits <<= 1) if (bits & 0x8000) os->fill(x + k * 2, y + r * 2, 2, 2, col);
        }
        x += app_font_adv[g] * 2;
    }
}

static int text_w(const char *s, uint8_t st) { return (st & ST_BIG) ? big_w(s) : os->text_width(s, font_of(st)); }

// ================================================================ HTML to boxes

typedef struct {
    int width, x, y, line_h, line_first;
    int indent;
    int link;
    int pre, space, in_title, gap_done;
    int bold, mono, big, dim;
    int list_depth, list_num[8];
    char word[200]; int wlen;
    char form_action[URL_MAX], form_hidden[256];
    int skip_form;
} lay_t;

static void lay_newline(lay_t *L, int force)
{
    if (L->x == L->indent && !force) return;
    int h = L->line_h ? L->line_h : 15;
    // boxes shorter than the line sit on its bottom edge
    for (int i = L->line_first; i < nbox; i++) boxes[i].y = L->y + (h - boxes[i].h);
    L->y += h;
    L->x = L->indent;
    L->line_h = 0;
    L->line_first = nbox;
    L->space = 0;
}

static void lay_block(lay_t *L, int gap)
{
    lay_newline(L, 0);
    if (gap && !L->gap_done && L->y > MARGIN) { L->y += gap; L->gap_done = 1; }
}

static void lay_box(lay_t *L, const char *s, int n, uint8_t st, int forced_w)
{
    int off = n ? pool_add(s, n) : pool_add("", 0);
    if (off < 0) return;
    int w = forced_w ? forced_w : text_w(text + off, st);
    int sp = L->space && L->x > L->indent ? text_w(" ", st) : 0;
    if (L->x + sp + w > L->width && L->x > L->indent && !L->pre) { lay_newline(L, 0); sp = 0; }
    box_t *x = box_add();
    if (!x) return;
    x->x = L->x + sp; x->w = w; x->h = style_h(st); x->style = st; x->link = L->link;
    x->off = off; x->len = n;
    if (x->h > L->line_h) L->line_h = x->h;
    L->x += sp + w;
    L->space = 0;
    L->gap_done = 0;
}

static uint8_t cur_style(lay_t *L)
{
    return (L->bold ? ST_BOLD : 0) | (L->mono || L->pre ? ST_MONO : 0) | (L->big ? ST_BIG : 0) | (L->link >= 0 ? ST_LINK : 0) |
           (L->dim ? ST_DIM : 0);
}

static void lay_flush_word(lay_t *L)
{
    if (!L->wlen) return;
    if (L->in_title) {
        int tl = strlen(title);
        if (tl && tl < (int)sizeof(title) - 2) title[tl++] = ' ';
        for (int i = 0; i < L->wlen && tl < (int)sizeof(title) - 1; i++) title[tl++] = L->word[i];
        title[tl] = 0;
    } else {
        lay_box(L, L->word, L->wlen, cur_style(L), 0);
    }
    L->wlen = 0;
}

static void lay_char(lay_t *L, char c)
{
    if (L->pre) {
        if (c == '\n') { lay_flush_word(L); lay_newline(L, 1); return; }
        if (c == '\t') c = ' ';
        if (L->wlen == sizeof(L->word)) lay_flush_word(L);
        L->word[L->wlen++] = c;
        return;
    }
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') { lay_flush_word(L); L->space = 1; return; }
    if (L->wlen == sizeof(L->word)) lay_flush_word(L);   // very long "word": break it
    L->word[L->wlen++] = c;
}

// One Unicode code point to what the ASCII fonts can show.
static void lay_codepoint(lay_t *L, unsigned cp)
{
    if (cp < 0x80) { lay_char(L, cp < 32 && cp != '\n' && cp != '\t' ? ' ' : (char)cp); return; }
    static const char *lat = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (cp == 0xA0) { lay_char(L, ' '); return; }
    if (cp >= 0xC0 && cp <= 0xFF) { lay_char(L, lat[cp - 0xC0]); return; }
    // Latin Extended-A letters fold to their base letter
    if (cp >= 0x100 && cp <= 0x17F) {
        static const char *exta = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
        if (cp - 0x100 < strlen(exta)) lay_char(L, exta[cp - 0x100]); else lay_char(L, '?');
        return;
    }
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: lay_char(L, '\''); return;
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: lay_char(L, '"'); return;
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: lay_char(L, '-'); return;
    case 0x2026: lay_char(L, '.'); lay_char(L, '.'); lay_char(L, '.'); return;
    case 0x2022: case 0xB7: case 0x25CF: case 0x25AA: lay_char(L, '*'); return;
    case 0xA9: lay_char(L, '('); lay_char(L, 'c'); lay_char(L, ')'); return;
    case 0xAB: lay_char(L, '<'); lay_char(L, '<'); return;
    case 0xBB: lay_char(L, '>'); lay_char(L, '>'); return;
    case 0x2192: lay_char(L, '-'); lay_char(L, '>'); return;
    case 0x2190: lay_char(L, '<'); lay_char(L, '-'); return;
    case 0x20AC: lay_char(L, 'E'); lay_char(L, 'U'); lay_char(L, 'R'); return;
    case 0xB0: lay_char(L, 'o'); return;
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xAD: return;
    case 0x2002: case 0x2003: case 0x2009: case 0x202F: lay_char(L, ' '); return;
    }
    if (cp >= 0x80 && cp < 0xC0) return;
    lay_char(L, '?');
}

static const struct { const char *name; unsigned cp; } s_ent[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xA0}, {"copy", 0xA9}, {"mdash", 0x2014},
    {"ndash", 0x2013}, {"hellip", 0x2026}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"bull", 0x2022}, {"middot", 0xB7}, {"laquo", 0xAB}, {"raquo", 0xBB}, {"rarr", 0x2192}, {"larr", 0x2190}, {"euro", 0x20AC},
    {"deg", 0xB0}, {"reg", 'R'}, {"trade", 'T'}, {"times", 'x'}, {"shy", 0xAD}, {"ensp", ' '}, {"emsp", ' '}, {"thinsp", ' '},
};

// Decode text (entities, UTF-8) from s[0..n) into the layout.
static void lay_text(lay_t *L, const char *s, int n)
{
    for (int i = 0; i < n;) {
        unsigned char c = s[i];
        if (c == '&') {
            int j = i + 1;
            unsigned cp = 0;
            int ok = 0;
            if (j < n && s[j] == '#') {
                j++;
                if (j < n && (s[j] == 'x' || s[j] == 'X')) { j++; while (j < n && isxdigit((unsigned char)s[j]) && j - i < 10) { cp = cp * 16 + (isdigit((unsigned char)s[j]) ? s[j] - '0' : (tolower((unsigned char)s[j]) - 'a' + 10)); j++; ok = 1; } }
                else while (j < n && isdigit((unsigned char)s[j]) && j - i < 10) { cp = cp * 10 + (s[j] - '0'); j++; ok = 1; }
            } else {
                int k = j;
                while (k < n && isalnum((unsigned char)s[k]) && k - j < 10) k++;
                for (int e = 0; e < (int)(sizeof(s_ent) / sizeof(s_ent[0])); e++) {
                    if ((int)strlen(s_ent[e].name) == k - j && !strncmp(s + j, s_ent[e].name, k - j)) { cp = s_ent[e].cp; ok = 1; break; }
                }
                j = k;
            }
            if (ok) { if (j < n && s[j] == ';') j++; lay_codepoint(L, cp); i = j; continue; }
            lay_char(L, '&'); i++;
            continue;
        }
        if (c < 0x80) { lay_codepoint(L, c); i++; continue; }
        // UTF-8
        unsigned cp = 0xFFFD;
        int len = 1;
        if ((c & 0xE0) == 0xC0 && i + 1 < n) { cp = (c & 0x1F) << 6 | (s[i + 1] & 0x3F); len = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < n) { cp = (c & 0x0F) << 12 | (s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F); len = 3; }
        else if ((c & 0xF8) == 0xF0 && i + 3 < n) { cp = 0x1F000; len = 4; }
        else cp = c;    // stray Latin-1 byte
        if (len == 4) { i += 4; continue; }   // emoji and the like: drop
        lay_codepoint(L, cp);
        i += len;
    }
}

// Find attribute 'name' in the tag text; copies its value (&amp; decoded).
static int get_attr(const char *tag, int n, const char *name, char *out, int out_n)
{
    int nl = strlen(name);
    for (int i = 0; i + nl < n; i++) {
        if (!isspace((unsigned char)tag[i])) continue;
        if (strncasecmp(tag + i + 1, name, nl)) continue;
        int j = i + 1 + nl;
        while (j < n && isspace((unsigned char)tag[j])) j++;
        if (j >= n || tag[j] != '=') continue;
        j++;
        while (j < n && isspace((unsigned char)tag[j])) j++;
        char q = 0;
        if (j < n && (tag[j] == '"' || tag[j] == '\'')) q = tag[j++];
        int o = 0;
        while (j < n && o < out_n - 1 && (q ? tag[j] != q : (!isspace((unsigned char)tag[j]) && tag[j] != '>'))) {
            if (tag[j] == '&' && !strncmp(tag + j, "&amp;", 5)) { out[o++] = '&'; j += 5; continue; }
            if (tag[j] != '\n' && tag[j] != '\r' && tag[j] != '\t') out[o++] = tag[j];
            j++;
        }
        out[o] = 0;
        return 1;
    }
    out[0] = 0;
    return 0;
}

static int tag_is(const char *name, int n, const char *want) { return (int)strlen(want) == n && !strncasecmp(name, want, n); }
static int tag_in(const char *name, int n, const char *list)
{
    for (const char *p = list; *p;) {
        const char *q = strchr(p, ' ');
        int l = q ? (int)(q - p) : (int)strlen(p);
        if (l == n && !strncasecmp(p, name, n)) return 1;
        if (!q) break;
        p = q + 1;
    }
    return 0;
}

static void lay_tag(lay_t *L, const char *tag, int n, int closing)
{
    int nl = 0;
    while (nl < n && (isalnum((unsigned char)tag[nl]))) nl++;
    if (!nl) return;
    char val[URL_MAX], u[URL_MAX];

    if (tag_is(tag, nl, "title")) { lay_flush_word(L); L->in_title = !closing; return; }
    if (tag_is(tag, nl, "br")) { lay_flush_word(L); lay_newline(L, 1); return; }
    if (tag_is(tag, nl, "hr")) {
        lay_flush_word(L); lay_block(L, 4);
        box_t *x = box_add();
        if (x) { x->x = L->indent; x->w = L->width - L->indent; x->h = 8; x->style = ST_HR; x->y = L->y; }
        L->line_h = 8; L->x = L->indent + 1; lay_newline(L, 0);
        return;
    }
    if (tag_in(tag, nl, "h1 h2")) { lay_flush_word(L); lay_block(L, 10); L->big += closing ? -1 : 1; if (L->big < 0) L->big = 0; if (closing) lay_block(L, 6); return; }
    if (tag_in(tag, nl, "h3 h4 h5 h6")) { lay_flush_word(L); lay_block(L, 8); L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; if (closing) lay_block(L, 4); return; }
    if (tag_in(tag, nl, "p div section article header footer nav main aside figure figcaption address center table dl fieldset details summary")) {
        lay_flush_word(L); lay_block(L, tag_is(tag, nl, "p") || tag_is(tag, nl, "table") ? 7 : 0); return;
    }
    if (tag_in(tag, nl, "tr dt caption")) { lay_flush_word(L); lay_block(L, 0); return; }
    if (tag_in(tag, nl, "td th dd")) {
        lay_flush_word(L);
        if (!closing && L->x > L->indent) { L->space = 1; lay_box(L, " ", 1, 0, 12); }
        if (tag_is(tag, nl, "th")) { L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; }
        return;
    }
    if (tag_in(tag, nl, "b strong")) { lay_flush_word(L); L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; return; }
    if (tag_in(tag, nl, "code tt kbd samp")) { lay_flush_word(L); L->mono += closing ? -1 : 1; if (L->mono < 0) L->mono = 0; return; }
    if (tag_is(tag, nl, "pre")) { lay_flush_word(L); lay_block(L, 6); L->pre = !closing; return; }
    if (tag_is(tag, nl, "blockquote")) { lay_flush_word(L); lay_block(L, 6); L->indent += closing ? -20 : 20; if (L->indent < MARGIN) L->indent = MARGIN; L->x = L->indent; return; }
    if (tag_in(tag, nl, "ul ol")) {
        lay_flush_word(L); lay_block(L, L->list_depth ? 0 : 6);
        if (!closing) {
            if (L->list_depth < 8) L->list_num[L->list_depth] = tag_is(tag, nl, "ol") ? 1 : 0;
            L->list_depth++; L->indent += 18;
        } else if (L->list_depth > 0) { L->list_depth--; L->indent -= 18; }
        if (L->indent < MARGIN) L->indent = MARGIN;
        L->x = L->indent;
        return;
    }
    if (tag_is(tag, nl, "li")) {
        lay_flush_word(L);
        if (closing) return;
        lay_block(L, 0);
        char bullet[8] = "*";
        int d = L->list_depth > 0 && L->list_depth <= 8 ? L->list_depth - 1 : -1;
        if (d >= 0 && L->list_num[d]) snprintf(bullet, sizeof(bullet), "%d.", L->list_num[d]++);
        int save = L->indent;
        L->x = L->indent - 16 < MARGIN ? MARGIN : L->indent - 16;
        int lk = L->link; L->link = -1;
        lay_box(L, bullet, strlen(bullet), 0, 0);
        L->link = lk;
        L->x = save;
        return;
    }
    if (tag_is(tag, nl, "a")) {
        lay_flush_word(L);
        if (closing) { L->link = -1; return; }
        L->link = -1;
        if (get_attr(tag, n, "href", val, sizeof(val)) && val[0]) {
            url_resolve(url, val, u, sizeof(u));
            if (u[0]) L->link = link_add(u);
        }
        return;
    }
    if (tag_is(tag, nl, "img")) {
        lay_flush_word(L);
        if (closing) return;
        char alt[80];
        get_attr(tag, n, "alt", alt, sizeof(alt));
        if (!alt[0]) { if (L->link < 0) return; strcpy(alt, "image"); }
        L->dim++;
        lay_char(L, '[');
        lay_text(L, alt, strlen(alt));
        lay_char(L, ']');
        lay_flush_word(L);
        L->dim--;
        L->space = 1;
        return;
    }
    if (tag_is(tag, nl, "form")) {
        lay_flush_word(L); lay_block(L, 4);
        L->form_action[0] = 0; L->form_hidden[0] = 0; L->skip_form = 0;
        if (!closing) {
            get_attr(tag, n, "action", val, sizeof(val));
            url_resolve(url, val[0] ? val : url, L->form_action, sizeof(L->form_action));
            char *q = strchr(L->form_action, '?');
            if (q) *q = 0;
            char method[12];
            get_attr(tag, n, "method", method, sizeof(method));
            L->skip_form = !strcasecmp(method, "post");
        }
        return;
    }
    if (tag_is(tag, nl, "input") && !closing && L->form_action[0] && !L->skip_form) {
        char type[16], name[64];
        get_attr(tag, n, "type", type, sizeof(type));
        get_attr(tag, n, "name", name, sizeof(name));
        if (!strcasecmp(type, "hidden")) {
            char v[96], ev[128], en[96];
            get_attr(tag, n, "value", v, sizeof(v));
            url_encode(name, en, sizeof(en));
            url_encode(v, ev, sizeof(ev));
            if (name[0] && strlen(L->form_hidden) + strlen(en) + strlen(ev) + 3 < sizeof(L->form_hidden)) {
                scat(L->form_hidden, en, sizeof(L->form_hidden));
                scat(L->form_hidden, "=", sizeof(L->form_hidden));
                scat(L->form_hidden, ev, sizeof(L->form_hidden));
                scat(L->form_hidden, "&", sizeof(L->form_hidden));
            }
        } else if (name[0] && (!type[0] || !strcasecmp(type, "text") || !strcasecmp(type, "search"))) {
            // a text box: activating it asks for the text and submits the form
            lay_flush_word(L);
            char en[96];
            url_encode(name, en, sizeof(en));
            snprintf(u, sizeof(u), "form:%s?%s%s=", L->form_action, L->form_hidden, en);
            int lk = L->link;
            L->link = link_add(u);
            L->space = 1;
            lay_box(L, " Type here and press Enter ", 27, ST_FIELD, 180);
            L->link = lk;
            L->space = 1;
        }
        return;
    }
}

static void page_layout(int width)
{
    page_free_layout();
    title[0] = 0;
    laid_w = width;
    lay_t *L = calloc(1, sizeof(lay_t));
    if (!L) return;
    L->width = width - MARGIN; L->indent = MARGIN; L->x = MARGIN; L->y = MARGIN; L->link = -1;
    const char *s = src;
    int n = s ? src_len : 0;
    if (plain) {
        L->pre = 1;
        for (int i = 0; i < n; i++) lay_codepoint(L, (unsigned char)s[i] < 0x80 ? (unsigned char)s[i] : '?');
    } else {
        int i = 0;
        const char *skip_until = NULL;      // inside <script>, <style>, ...
        while (i < n) {
            if (s[i] != '<') {
                int j = i;
                while (j < n && s[j] != '<') j++;
                if (!skip_until) lay_text(L, s + i, j - i);
                i = j;
                continue;
            }
            if (i + 3 < n && !strncmp(s + i, "<!--", 4)) {
                const char *e = strstr(s + i + 4, "-->");
                i = e ? (int)(e - s) + 3 : n;
                continue;
            }
            int j = i + 1;
            int closing = j < n && s[j] == '/';
            if (closing) j++;
            if (j >= n || !(isalpha((unsigned char)s[j]) || s[j] == '!' || s[j] == '?')) { if (!skip_until) lay_char(L, '<'); i++; continue; }
            int k = j;
            char q = 0;
            while (k < n && (q || s[k] != '>')) {
                if (q) { if (s[k] == q) q = 0; }
                else if (s[k] == '"' || s[k] == '\'') q = s[k];
                k++;
                if (k - j > 4000) break;
            }
            int nl = 0;
            while (j + nl < k && isalnum((unsigned char)s[j + nl])) nl++;
            if (skip_until) {
                if (closing && tag_is(s + j, nl, skip_until)) skip_until = NULL;
            } else if (!closing && tag_in(s + j, nl, "script style svg select template iframe noscript object canvas video audio")) {
                static const char *const names[] = {"script", "style", "svg", "select", "template", "iframe", "noscript", "object", "canvas", "video", "audio"};
                for (int t = 0; t < 11; t++) if (tag_is(s + j, nl, names[t])) skip_until = names[t];
                if (k > j && s[k - 1] == '/') skip_until = NULL;   // self-closed
            } else {
                lay_tag(L, s + j, k - j, closing);
            }
            i = k < n ? k + 1 : n;
        }
    }
    lay_flush_word(L);
    lay_newline(L, 0);
    doc_h = L->y + MARGIN;
    free(L);
}

// ================================================================ the window's parts

// the page's area, inside its sunken frame; the scroll bar is at its right
static int view_x(void) { return 4; }
static int view_y(void) { return TOOL_H + 2; }
static int view_w(void) { return W - 8 - SB_W; }
static int view_h(void) { return H - TOOL_H - STATUS_H - 4; }

static void clamp_scroll(void)
{
    int max = doc_h - view_h();
    if (scroll > max) scroll = max;
    if (scroll < 0) scroll = 0;
    max = doc_w - view_w();
    if (scroll_x > max) scroll_x = max;
    if (scroll_x < 0) scroll_x = 0;
}

static int first_box_at(int y)
{
    int lo = 0, hi = nbox;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (boxes[mid].y + 28 < y) lo = mid + 1; else hi = mid;
    }
    return lo;
}

// --- the address field: a line of text with a caret; all of it selected when it gets the focus

enum { F_VIEW, F_URL };
static int focus = F_VIEW;
static char field[URL_MAX];
static int caret, field_off, field_all;

static int fx(void) { return 218; }
static int fw(void) { return W - 218 - 6; }

static int ui_w(const char *s, int n)      // UI font width of s[0..n)
{
    int w = 0;
    for (int i = 0; i < n && s[i]; i++) {
        int g = app_font_index[(unsigned char)s[i]];
        w += app_font_adv[g == 255 ? app_font_index['?'] : g];
    }
    return w;
}

static void field_set(const char *s) { scpy(field, s, sizeof(field)); caret = strlen(field); field_off = 0; field_all = 0; }

static void field_focus(int select_all)
{
    focus = F_URL;
    field_all = select_all;
    caret = strlen(field);
    dirty = 1;
}

static void field_insert(const char *s, int n)
{
    if (field_all) { field[0] = 0; caret = 0; field_all = 0; }
    int len = strlen(field);
    if (len + n >= URL_MAX) n = URL_MAX - 1 - len;
    if (n <= 0) return;
    memmove(field + caret + n, field + caret, len - caret + 1);
    memcpy(field + caret, s, n);
    caret += n;
}

static void draw_field(void)
{
    int x = fx(), y = 5, w = fw(), h = 20;
    os->fill(x, y, w, h, K_WHITE);
    os->bevel(x, y, w, h, 0);
    // keep the caret in view
    int room = w - 8;
    if (caret < field_off) field_off = caret;
    while (field_off < caret && ui_w(field + field_off, caret - field_off) > room) field_off++;
    char vis[URL_MAX];
    int n = 0;
    for (int i = field_off; field[i] && ui_w(field + field_off, i - field_off + 1) <= room; i++) vis[n++] = field[i];
    vis[n] = 0;
    int tx = x + 4, ty = y + 4;
    if (focus == F_URL && field_all && n) {
        os->fill(tx - 1, y + 3, ui_w(vis, n) + 2, h - 6, K_NAVY);
        os->text(tx, ty, vis, BV_FONT_UI, K_WHITE);
    } else {
        os->text(tx, ty, vis, BV_FONT_UI, K_BLACK);
    }
    if (focus == F_URL && !field_all) {
        int cx = tx + ui_w(field + field_off, caret - field_off);
        os->fill(cx, y + 3, 1, h - 6, K_BLACK);
    }
}

// --- buttons

typedef struct { int x, w; const char *label; } btn_t;
enum { B_BACK, B_FWD, B_RELOAD, B_HOME, NBTN };
static const btn_t btns[NBTN] = {{4, 48, "Back"}, {54, 56, "Forward"}, {112, 50, "Reload"}, {164, 46, "Home"}};
static int pressed = -1;

static int btn_enabled(int i) { return i == B_BACK ? hpos > 0 : i == B_FWD ? hpos < hlen - 1 : 1; }

static void draw_button(int i)
{
    const btn_t *b = &btns[i];
    int y = 3, h = 24, down = pressed == i;
    os->fill(b->x, y, b->w, h, K_FACE);
    os->bevel(b->x, y, b->w, h, !down);
    const char *label = i == B_RELOAD && loading ? "Stop" : b->label;
    int tw = os->text_width(label, BV_FONT_UI);
    int tx = b->x + (b->w - tw) / 2 + down, ty = y + 6 + down;
    if (btn_enabled(i)) os->text(tx, ty, label, BV_FONT_UI, K_BLACK);
    else { os->text(tx + 1, ty + 1, label, BV_FONT_UI, K_WHITE); os->text(tx, ty, label, BV_FONT_UI, K_DK); }
}

// --- the scroll bar

static int sb_x(void) { return W - 4 - SB_W; }
static void sb_thumb(int *ty, int *th)
{
    int track = view_h() - 2 * SB_W;
    if (doc_h <= view_h()) { *ty = view_y() + SB_W; *th = track; return; }
    *th = track * view_h() / doc_h;
    if (*th < 12) *th = 12;
    *ty = view_y() + SB_W + (track - *th) * scroll / (doc_h - view_h());
}

static void arrow(int cx, int cy, int up, int col)
{
    for (int i = 0; i < 4; i++) os->fill(cx - i, up ? cy - 2 + i : cy + 1 - i, 2 * i + 1, 1, col);
}

static void draw_scrollbar(void)
{
    int x = sb_x(), y = view_y(), h = view_h();
    os->fill(x, y, SB_W, h, BV_RGB(3, 3, 3));
    for (int yy = y; yy < y + h; yy += 2) os->fill(x + (yy & 2 ? 1 : 0), yy, SB_W, 1, BV_RGB(2, 2, 2));
    os->fill(x, y, SB_W, SB_W, K_FACE); os->bevel(x, y, SB_W, SB_W, 1);
    os->fill(x, y + h - SB_W, SB_W, SB_W, K_FACE); os->bevel(x, y + h - SB_W, SB_W, SB_W, 1);
    int can = doc_h > view_h();
    arrow(x + SB_W / 2, y + SB_W / 2, 1, can ? K_BLACK : K_DK);
    arrow(x + SB_W / 2, y + h - SB_W / 2, 0, can ? K_BLACK : K_DK);
    if (can) {
        int ty, th;
        sb_thumb(&ty, &th);
        os->fill(x, ty, SB_W, th, K_FACE);
        os->bevel(x, ty, SB_W, th, 1);
    }
}

// ================================================================ drawing

static void draw_page(void)
{
    int vx = view_x(), vy = view_y();
    os->fill(vx - 2, vy - 2, view_w() + 4 + SB_W, view_h() + 4, K_WHITE);
    int top = scroll, bottom = scroll + view_h();
    for (int i = first_box_at(top); i < nbox; i++) {
        box_t *x = &boxes[i];
        if (x->y > bottom) break;
        int px = vx + x->x, py = vy + x->y - top;
        if (x->style & ST_HR) { os->fill(px, py + 3, x->w, 1, K_DK); os->fill(px, py + 4, x->w, 1, K_FACE); continue; }
        int sel = x->link >= 0 && x->link == focus_link;
        int foc = focus == F_VIEW;
        if (x->style & ST_FIELD) {
            os->fill(px, py, x->w, x->h, K_WHITE);
            os->bevel(px, py, x->w, x->h, 0);
            os->text(px + 4, py + 2, text + x->off, BV_FONT_UI, K_DK);
            if (sel) os->frame(px - 1, py - 1, x->w + 2, x->h + 2, foc ? K_BLACK : K_DK);
            continue;
        }
        int col = (x->style & ST_LINK) ? K_BLUE : (x->style & ST_DIM) ? K_DK : K_BLACK;
        // words of one link on one line are joined: the gap gets the underline and highlight too
        int gap = 0;
        if (i > 0 && x->link >= 0 && boxes[i - 1].link == x->link && boxes[i - 1].y + boxes[i - 1].h == x->y + x->h &&
            boxes[i - 1].x < x->x) gap = x->x - (boxes[i - 1].x + boxes[i - 1].w);
        if (sel) { os->fill(px - 1 - gap, py, x->w + 2 + gap, x->h, foc ? K_NAVY : K_DK); col = K_WHITE; }
        if (gap && (x->style & ST_LINK) && !(x->style & ST_BIG)) os->fill(px - gap, py + (x->style & ST_MONO ? 14 : 12), gap, 1, col);
        const char *t = text + x->off;
        if (x->style & ST_BIG) big_text(px, py + 2, t, col);
        else os->text(px, py + (x->style & ST_MONO ? 0 : 1), t, font_of(x->style), col);
        if ((x->style & ST_LINK) && !(x->style & ST_BIG)) os->fill(px, py + (x->style & ST_MONO ? 14 : 12), x->w, 1, col);
    }
}

// the frame and everything around the page go on top, so text cut at the edges is hidden
static void draw_chrome(void)
{
    os->bevel(view_x() - 2, view_y() - 2, view_w() + 4 + SB_W, view_h() + 4, 0);
    draw_scrollbar();
    os->fill(0, 0, W, TOOL_H, K_FACE);
    for (int i = 0; i < NBTN; i++) draw_button(i);
    draw_field();
    os->fill(0, H - STATUS_H - 2, W, STATUS_H + 2, K_FACE);
    os->fill(2, 0, view_x() - 4, H, K_FACE);
    os->fill(sb_x() + SB_W + 2, TOOL_H, W - sb_x() - SB_W - 2, H - TOOL_H, K_FACE);
    os->bevel(2, H - STATUS_H, W - 4, STATUS_H - 2, 0);
    char st[URL_MAX];
    scpy(st, status_text, sizeof(st));
    while (strlen(st) && os->text_width(st, BV_FONT_UI) > W - 16) st[strlen(st) - 1] = 0;
    os->text(7, H - STATUS_H + 3, st, BV_FONT_UI, K_BLACK);
}

static void draw(void)
{
#if WEB_ENGINE
    if (engine) { eng_draw(); return; }
#endif
    draw_page();
    draw_chrome();
    os->flush();
}

// ================================================================ links and status

static void set_status(const char *s) { if (strcmp(status_text, s)) { scpy(status_text, s, sizeof(status_text)); dirty = 1; } }

static void show_link(void)
{
#if WEB_ENGINE
    if (engine) { set_status(loading ? "Loading..." : "Done"); return; }
#endif
    if (focus_link >= 0 && focus_link < nlinks) {
        const char *u = links[focus_link];
        set_status(!strncmp(u, "form:", 5) ? "Search box: press Enter to type" : u);
    } else set_status(loading ? "Loading..." : "Done");
}

static void focus_on_link(int link)
{
    focus_link = link;
    if (link >= 0) {
        for (int i = 0; i < nbox; i++) {
            if (boxes[i].link != link) continue;
            if (boxes[i].y < scroll + 4) scroll = boxes[i].y - 20;
            if (boxes[i].y + boxes[i].h > scroll + view_h() - 4) scroll = boxes[i].y - view_h() / 2;
            clamp_scroll();
            break;
        }
    }
    show_link();
    dirty = 1;
}

static void follow(int link)
{
    if (link < 0 || link >= nlinks) return;
    const char *u = links[link];
    if (!strncmp(u, "form:", 5)) {
        char q[96] = "", eq[200], dest[URL_MAX];
        if (!os->input_box("Search", "Text to send:", q, sizeof(q)) || !q[0]) return;
        url_encode(q, eq, sizeof(eq));
        snprintf(dest, sizeof(dest), "%s%s", u + 5, eq);
        go(dest, 1);
        return;
    }
    char dest[URL_MAX];
    scpy(dest, u, sizeof(dest));
    go(dest, 1);
}

// the first (or last) link with a box in view, for Tab from nothing
static int first_visible_link(int backwards)
{
    int best = -1;
    for (int i = 0; i < nbox; i++) {
        box_t *x = &boxes[i];
        if (x->link < 0) continue;
        if (!(x->y + x->h > scroll && x->y < scroll + view_h())) continue;
        if (!backwards) return x->link;
        best = x->link;
    }
    return best;
}

static int link_at(int x, int y)
{
    int dy = y - view_y() + scroll, dx = x - view_x(), hit = -1;
    if (x < view_x() || x >= view_x() + view_w() || y < view_y() || y >= view_y() + view_h()) return -1;
    for (int i = first_box_at(dy - 30); i < nbox; i++) {
        box_t *b = &boxes[i];
        if (b->y > dy) break;
        if (b->link >= 0 && dx >= b->x && dx < b->x + b->w && dy >= b->y && dy < b->y + b->h) hit = b->link;
    }
    return hit;
}

// ================================================================ loading, on the second thread

static const char s_home_top[] = "<title>Home</title><h1>Bevel Browser</h1>";
static const char s_home_text[] =
    "<p>A small web browser for a small computer. It shows text, headings, lists and links. It does not run scripts or "
    "style sheets, so it works best with simple pages.</p>";
#if WEB_ENGINE
static const char s_home_engine[] =
    "<p>A small web browser for a small computer. It shows pages with their style sheets, fonts and pictures, and "
    "sends forms, and runs their scripts (File &gt; Run scripts). Big pages are slow; File &gt; Text only shows "
    "pages as plain text instead.</p>";
#endif
static const char s_home[] =
    "<h3>Places that work well</h3><ul>"
    "<li><a href=\"http://frogfind.com/\">FrogFind</a> - search the web; results and pages are simplified for old computers</li>"
    "<li><a href=\"https://text.npr.org/\">NPR text edition</a> - news as plain text</li>"
    "<li><a href=\"https://lite.cnn.com/\">CNN Lite</a> - news headlines</li>"
    "<li><a href=\"http://wttr.in/?0AT\">wttr.in</a> - the weather as text</li>"
    "<li><a href=\"https://en.m.wikipedia.org/wiki/Special:Random\">Wikipedia</a> - a random article</li>"
    "<li><a href=\"http://info.cern.ch/hypertext/WWW/TheProject.html\">The first web page</a> - CERN, 1991</li>"
    "<li><a href=\"http://example.com/\">example.com</a> - the simplest test page</li></ul>"
    "<h3>On this computer</h3><ul>"
    "<li><a href=\"file:///disk/Documents/Welcome.txt\">Welcome.txt</a> on the drive</li></ul>"
    "<h3>Keys</h3><ul>"
    "<li><b>Tab</b> / <b>Shift+Tab</b>: next / previous link. <b>Enter</b>: follow it</li>"
    "<li><b>Arrows</b>, <b>PgUp</b>, <b>PgDn</b>, <b>Space</b>: scroll (<b>Left</b> / <b>Right</b> and <b>Shift</b>+wheel: "
    "sideways, on wide pages)</li>"
    "<li><b>Ctrl+L</b> or <b>F6</b>: type an address, or words to search for</li>"
    "<li><b>Backspace</b> or <b>Alt+Left</b>: back. <b>Alt+Right</b>: forward. <b>Alt+Home</b>: this page</li>"
    "<li><b>F5</b>: reload. <b>Esc</b>: stop loading</li></ul>"
    "<hr><p>Network: open <b>Network</b> in the Bevel menu to join a Wi-Fi network.</p>";

#if WEB_ENGINE
// Some servers (WLED's) send their pages gzip-compressed whatever the request asked for: inflated here.
// (malloc and os->alloc are the same heap, so the new body is freed like the old one.)
static int header_has(const char *headers, const char *name, const char *value)
{
    int nl = strlen(name);
    for (const char *h = headers; h && *h;) {
        if (!strncasecmp(h, name, nl) && h[nl] == ':') {
            const char *v = h + nl + 1;
            while (*v == ' ') v++;
            return !strncasecmp(v, value, strlen(value));
        }
        h = strchr(h, '\n');
        if (h) h++;
    }
    return 0;
}

static void gunzip_result(bv_fetch_result_t *r)
{
    if (!r->body || r->len < 18 || !header_has(r->headers, "content-encoding", "gzip")) return;
    int n = 0;
    char *z = web_gunzip(r->body, r->len, &n);
    if (!z) return;
    os->free(r->body);
    r->body = z;
    r->len = n;
}
#endif

// one job at a time: the window posts an address, the thread posts the answer
static volatile int job_gen;            // the load the window wants; a newer one abandons the older
static volatile int job_pending;
static char job_url[URL_MAX];
static volatile int done_gen;           // non-zero: res holds the answer for that load
static bv_fetch_result_t res;
static volatile int cancel, progress;
#if WEB_ENGINE
static char job_body[16384];            // a form sent with POST
static volatile int job_body_len = -1;  // -1: GET
static const char *go_body;             // for go(): the form to send
static int go_body_len;
#endif

static void loader(void *arg)
{
    (void)arg;
    for (;;) {
        if (!job_pending || done_gen) {
#if WEB_ENGINE
            if (engine && eng_loader_step()) continue;      // the files the page wants, in between
#endif
            os->sleep_ms(15);
            continue;
        }
        char u[URL_MAX];
        __sync_synchronize();
        int gen = job_gen;
        scpy(u, job_url, sizeof(u));
        job_pending = 0;
        cancel = 0;
        progress = 0;
        bv_fetch_t q = {.url = u, .max_bytes = MAX_PAGE, .cancel = &cancel, .progress = &progress};
#if WEB_ENGINE
        static char body[sizeof(job_body)];
        int blen = job_body_len;
        if (blen >= 0 && blen <= (int)sizeof(body)) {
            memcpy(body, job_body, blen);
            q.method = "POST";
            q.headers = "Content-Type: application/x-www-form-urlencoded\r\n";
            q.body = body;
            q.body_len = blen;
        }
#endif
        bv_fetch_result_t r;
        // just after power-on the network may still be coming up: wait for it a little
        for (int tries = 0;; tries++) {
            os->fetch(&q, &r);
            if (r.status != BV_NET_OFFLINE || tries >= 40 || cancel || job_gen != gen) break;
            os->sleep_ms(200);
        }
#if WEB_ENGINE
        gunzip_result(&r);
#endif
        res = r;
        __sync_synchronize();
        done_gen = gen;
    }
}

static void update_menu(void)
{
    os->menu_state(10, hpos > 0 ? 0 : BV_MI_DISABLED);
    os->menu_state(11, hpos < hlen - 1 ? 0 : BV_MI_DISABLED);
    os->menu_state(4, loading ? 0 : BV_MI_DISABLED);
}

static void set_loading(int on)
{
    if (on == loading) return;
    loading = on;
    os->busy(on);
    update_menu();
    dirty = 1;
}

static void set_page(char *s, int len, int is_plain, const char *ctype)
{
    free(src);
    src = s; src_len = len; plain = is_plain;
    scroll = 0; scroll_x = 0; focus_link = -1;
#if WEB_ENGINE
    if (engine) eng_open(s, len, is_plain, ctype);
    else
#endif
    page_layout(view_w());
    (void)ctype;
    char t[140];
    snprintf(t, sizeof(t), "%s - Browser", title[0] ? title : url);
    os->win_title(t);
    if (focus != F_URL) field_set(url);
    dirty = 1;
}

static void error_page(const char *msg)
{
    char *h = malloc(600 + strlen(url) + strlen(msg));
    if (!h) return;
    int n = sprintf(h, "<title>Problem loading page</title><h2>The page could not be shown</h2><p>%s</p><p><code>%s</code></p>"
                       "<p><a href=\"about:home\">Go to the home page</a></p>", msg, url);
    set_page(h, n, 0, NULL);
}

// the answer arrived (in the window's thread)
static void load_done(void)
{
    bv_fetch_result_t r = res;
    int gen = done_gen;
    __sync_synchronize();
    done_gen = 0;
    if (gen != job_gen) { os->free(r.body); os->free(r.headers); return; }     // an abandoned load
    set_loading(0);
    os->free(r.headers);
    if (r.status < 0) {
        if (r.status != BV_NET_CANCELLED) error_page(os->net_error(r.status));
    } else {
        if (r.url[0] && strcmp(r.url, url)) {
            scpy(url, r.url, sizeof(url));
            free(hist[hpos]);
            hist[hpos] = sdup(url);
        }
        int is_text = !strncasecmp(r.type, "text/plain", 10);
        int is_html = !r.type[0] || !strncasecmp(r.type, "text/html", 9) || !strncasecmp(r.type, "application/xhtml", 17);
        if (is_text || is_html) {
            if (r.status >= 400 && r.len < 20) {
                char m[80];
                snprintf(m, sizeof(m), "The server answered with error %d.", r.status);
                error_page(m);
            } else {
                // the page is kept in the program's ordinary heap
                char *copy = malloc(r.len + 1);
                if (copy) { memcpy(copy, r.body, r.len + 1); set_page(copy, r.len, is_text, r.type); }
                else error_page(os->net_error(BV_NET_NO_MEMORY));
            }
#if WEB_ENGINE
        } else if (engine && !strncasecmp(r.type, "image/", 6) && r.status < 400) {
            eng_picture(r.body, r.len);
#endif
        } else {
            char m[160];
            snprintf(m, sizeof(m), "This is not a text page (it is \"%.60s\", %d KB). The browser shows text pages only.", r.type, r.len / 1024);
            error_page(m);
        }
    }
    os->free(r.body);
    update_menu();
    show_link();
}

static char *read_file(const char *path, int *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = n >= 0 && n <= MAX_PAGE ? malloc(n + 1) : NULL;
    if (b) { n = fread(b, 1, n, f); b[n] = 0; *len = n; }
    fclose(f);
    return b;
}

static int ext_is(const char *p, const char *ext)
{
    const char *d = strrchr(p, '.');
    return d && !strcasecmp(d + 1, ext);
}

static void go(const char *url_in, int push)
{
    char u[URL_MAX];
    while (*url_in == ' ') url_in++;
    if (!*url_in) return;
    if (strstr(url_in, "://") || !strncmp(url_in, "about:", 6) || !strncmp(url_in, "file:", 5)) scpy(u, url_in, sizeof(u));
    else if (url_in[0] == '/') snprintf(u, sizeof(u), "file://%s", url_in);
    else if (strchr(url_in, ' ') || !strchr(url_in, '.')) {
        // not an address: search for it
        char q[300];
        url_encode(url_in, q, sizeof(q));
        snprintf(u, sizeof(u), "http://frogfind.com/?q=%s", q);
    } else snprintf(u, sizeof(u), "http://%s", url_in);
    for (char *c = u; *c; c++) if (*c == ' ') *c = '+';

    cancel = 1;                 // any load in flight is abandoned
    job_gen++;
    set_loading(0);
    scpy(url, u, sizeof(url));
    if (push) {
        for (int i = hpos + 1; i < hlen; i++) { free(hist[i]); hist[i] = NULL; }
        if (hlen && hpos == HIST_MAX - 1) { free(hist[0]); memmove(hist, hist + 1, (HIST_MAX - 1) * sizeof(char *)); hpos--; }
        hpos = hlen ? hpos + 1 : 0;
        hist[hpos] = sdup(u);
        hlen = hpos + 1;
    }
    focus = F_VIEW;
    field_set(u);

    if (!strncmp(u, "about:", 6)) {
        const char *intro = s_home_text;
#if WEB_ENGINE
        if (engine) intro = s_home_engine;
#endif
        int a = strlen(s_home_top), b = strlen(intro), c = sizeof(s_home);
        char *h = malloc(a + b + c);
        if (h) {
            memcpy(h, s_home_top, a); memcpy(h + a, intro, b); memcpy(h + a + b, s_home, c);
            set_page(h, a + b + c - 1, 0, NULL);
        }
    } else if (!strncmp(u, "file://", 7)) {
        int n = 0;
        char *body = read_file(u + 7, &n);
        if (!body) error_page("There is no such file on the drive.");
#if WEB_ENGINE
        else if (engine && (ext_is(u, "png") || ext_is(u, "jpg") || ext_is(u, "jpeg") || ext_is(u, "gif") || ext_is(u, "bmp"))) {
            eng_picture(body, n);
            free(body);
        }
#endif
        else set_page(body, n, !(ext_is(u, "htm") || ext_is(u, "html")), NULL);
    } else {
        scpy(job_url, u, sizeof(job_url));
#if WEB_ENGINE
        if (go_body) { memcpy(job_body, go_body, go_body_len); job_body_len = go_body_len; }
        else job_body_len = -1;
#endif
        __sync_synchronize();
        job_pending = 1;
        set_loading(1);
    }
    update_menu();
    show_link();
    dirty = 1;
}

static void stop(void)
{
    if (!loading) return;
    cancel = 1;
    job_gen++;
    set_loading(0);
    set_status("Stopped");
}

static void back(void) { if (hpos > 0) { hpos--; go(hist[hpos], 0); } }
static void forward(void) { if (hpos < hlen - 1) { hpos++; go(hist[hpos], 0); } }
static void reload(void) { if (loading) stop(); else { char u[URL_MAX]; scpy(u, url, sizeof(u)); go(u, 0); } }

#if WEB_ENGINE
// ================================================================ the page engine (P4)

// The files a page wants (style sheets, pictures): the window asks, the loader fetches them one at a
// time between pages and decodes the pictures, the window hands the answers to the engine. Each is
// tagged with the page it is for; the answers for a page that was left are thrown away.
#define RQ_N 32
// a script's request (WEB_RES_FETCH) has its method, headers and body (allocated, freed by the loader)
typedef struct { int id, kind, gen; char url[URL_MAX]; char method[12]; char *headers, *body; int body_len; } rq_t;
// the answer: its text or picture, and for a script's request the status, type and headers
typedef struct { int id, kind, gen, status; char *data; int len; web_image_t *img; char *headers; char type[96]; } rr_t;
static rq_t rq[RQ_N];
static volatile unsigned rq_in, rq_out;     // the window adds requests, the loader takes them
static rr_t rr[RQ_N];
static volatile unsigned rr_in, rr_out;     // the loader adds answers, the window takes them
static volatile int res_gen;                // the page whose files are wanted
static volatile int rcancel;
static int res_waiting, res_shown = -1;     // asked for and not answered yet
static int relayout;
static uint32_t relayout_at;
static char *img_page; static int img_page_len;   // a picture opened as the page: its bytes
static char refresh_url[URL_MAX];           // <meta http-equiv="refresh">
static uint32_t refresh_at;
static int refresh_on;
static web_node_t *hover;
static int page_ver;            // bumped when the page's picture changes other than by scrolling

static int eng_busy(void) { return res_waiting > 0 || relayout || refresh_on; }

// on the loader thread: one file the page wants. 0 if there was nothing to do.
static int eng_loader_step(void)
{
    if (rq_out == rq_in || rr_in - rr_out >= RQ_N) return 0;
    __sync_synchronize();
    rq_t q = rq[rq_out % RQ_N];
    rr_t a = {q.id, q.kind, q.gen, 0, NULL, 0, NULL, NULL, ""};
    rcancel = 0;
    __sync_synchronize();
    if (q.gen == res_gen) {
        char *body = NULL;
        int len = 0;
        if (!strncmp(q.url, "file://", 7)) { body = read_file(q.url + 7, &len); a.status = body ? 200 : 404; }
        else {
            bv_fetch_t f = {.url = q.url, .max_bytes = q.kind == WEB_RES_CSS ? 1024 * 1024 : 4 * 1024 * 1024, .cancel = &rcancel};
            if (q.kind == WEB_RES_FETCH) {
                f.method = q.method;
                f.headers = q.headers && *q.headers ? q.headers : NULL;
                f.body = q.body;
                f.body_len = q.body_len;
            }
            bv_fetch_result_t r;
            os->fetch(&f, &r);
            gunzip_result(&r);
            a.status = r.status;
            scpy(a.type, r.type, sizeof(a.type));
            // a script sees every answer (404 too); a style sheet or picture only a good one
            if (r.body && (q.kind == WEB_RES_FETCH || (r.status >= 200 && r.status < 300))) { body = r.body; len = r.len; }
            else os->free(r.body);
            if (q.kind == WEB_RES_FETCH) a.headers = r.headers; else os->free(r.headers);
        }
        if (body && q.kind == WEB_RES_IMAGE) {
            if (q.gen == res_gen) a.img = web_image_decode(body, len);
            free(body);
        } else {
            a.data = body; a.len = len;
        }
    }
    free(q.headers);
    free(q.body);
    rr[rr_in % RQ_N] = a;
    __sync_synchronize();
    rr_in++;
    rq_out++;
    return 1;
}

static void eng_layout(void)
{
    if (!doc) return;
    doc_h = web_layout(doc, view_w(), view_h());
    doc_w = web_doc_width(doc);
    laid_w = view_w();
    clamp_scroll();
}

// a link to a part of the page (url#part): scroll it to the top
static int eng_scroll_to(const char *u)
{
    const char *h = strchr(u, '#');
    web_node_t *n = h ? web_by_id(doc, h + 1) : NULL;
    int x, y, w, hh;
    if (!n || !web_rect(doc, n, &x, &y, &w, &hh)) return 0;
    scroll = y - 4;
    clamp_scroll();
    dirty = 1;
    return 1;
}

// the page engine on or off (File > Text only): its page is let go, with what it was fetching
static void set_engine(int on)
{
    if (!on && doc) { web_free(doc); doc = NULL; }
    hover = NULL;
    res_gen++;
    rcancel = 1;
    res_waiting = 0; relayout = 0; refresh_on = 0; doc_w = 0; scroll_x = 0;
    free(img_page); img_page = NULL;
    // the true-colour layer too: while any layer is up, the display merges every picture of the whole
    // screen with the layers, more than twice the work. A new canvas of the same size lets it go.
    if (!on && os->canvas_resize(W, H) == 0) ov_key = -1;
    engine = on;
    dirty = 1;
}

static void eng_open(const char *s, int len, int is_plain, const char *ctype)
{
    if (doc) web_free(doc);
    doc = NULL; hover = NULL;
    res_gen++;
    rcancel = 1;                // the files of the page before are not wanted any more
    res_waiting = 0; relayout = 0; refresh_on = 0; doc_w = 0;
    free(img_page); img_page = NULL;
    doc = web_load(s, len, url, ctype, is_plain);
    page_ver++;
    if (!doc) { set_status(os->net_error(BV_NET_NO_MEMORY)); return; }
    const char *t = web_title(doc);
    scpy(title, t ? t : "", sizeof(title));
    eng_layout();
    int delay = 0;
    const char *to = web_refresh(doc, &delay);
    if (to && delay >= 0 && delay <= 600) {
        scpy(refresh_url, to, sizeof(refresh_url));
        refresh_at = os->ticks_ms() + delay * 1000;
        refresh_on = 1;
    }
    frag_hold = eng_scroll_to(url);
}

// a picture as the page: a page that shows it, with the bytes at hand for its one request
static void eng_picture(const char *data, int len)
{
    char esc[URL_MAX * 3];
    int k = 0;
    for (const char *c = url; *c && k < (int)sizeof(esc) - 4; c++) {
        if (*c == '"' || *c == '<' || *c == '>' || *c == '&') k += snprintf(esc + k, 4, "%%%02X", (unsigned char)*c);
        else esc[k++] = *c;
    }
    esc[k] = 0;
    const char *name = strrchr(esc, '/');
    name = name && name[1] ? name + 1 : esc;
    char *h = malloc(2 * sizeof(esc) + 200);
    if (!h) return;
    int n = sprintf(h, "<title>%s</title><body style=\"margin:0;padding:8px;background:#303030;text-align:center\">"
                       "<img src=\"%s\" style=\"max-width:100%%\">", name, esc);
    set_page(h, n, 0, "text/html");
    img_page = malloc(len);
    if (img_page) { memcpy(img_page, data, len); img_page_len = len; }
}

// in the window's loop: answers to the engine, the engine's new requests to the loader
static void eng_pump(void)
{
    while (rr_out != rr_in) {
        __sync_synchronize();
        rr_t a = rr[rr_out % RQ_N];
        __sync_synchronize();
        rr_out++;
        if (doc && a.gen == res_gen) {
            res_waiting--;
            if (a.kind == WEB_RES_FETCH) web_resource_answer(doc, a.id, a.status, a.type, a.headers, a.data, a.len);
            else if (a.kind == WEB_RES_IMAGE) { web_resource_image(doc, a.id, a.img); a.img = NULL; }
            else web_resource_text(doc, a.id, a.data, a.len);
            if (a.kind != WEB_RES_FETCH) relayout = 1;
        }
        free(a.data);
        free(a.headers);
        if (a.img) web_image_free(a.img);
    }
    while (doc && rq_in - rq_out < RQ_N) {
        int id, kind;
        char u[URL_MAX];
        if (!web_next_request(doc, &id, u, sizeof(u), &kind)) break;
        if (img_page && kind == WEB_RES_IMAGE && !strcmp(u, url)) {
            web_resource_image(doc, id, web_image_decode(img_page, img_page_len));
            free(img_page); img_page = NULL;
            relayout = 1;
            continue;
        }
        if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8) && strncmp(u, "file://", 7)) {
            if (kind == WEB_RES_FETCH) web_resource_answer(doc, id, BV_NET_UNREACHABLE, "", "", NULL, 0);
            else if (kind == WEB_RES_IMAGE) web_resource_image(doc, id, NULL);
            else web_resource_text(doc, id, NULL, 0);
            continue;
        }
        rq_t *q = &rq[rq_in % RQ_N];
        q->id = id; q->kind = kind; q->gen = res_gen;
        q->headers = q->body = NULL;
        q->body_len = 0;
        scpy(q->url, u, sizeof(q->url));
        if (kind == WEB_RES_FETCH) {
            const char *m, *h, *b;
            int bl;
            web_request_info(doc, id, &m, &h, &b, &bl);
            scpy(q->method, m, sizeof(q->method));
            q->headers = sdup(h);
            if (bl > 0 && (q->body = malloc(bl)) != NULL) { memcpy(q->body, b, bl); q->body_len = bl; }
        }
        __sync_synchronize();
        rq_in++;
        res_waiting++;
    }
    // lay the page out again as its files come: when the last one is in, and every half second before
    if (relayout && (!res_waiting || os->ticks_ms() - relayout_at > 500)) {
        relayout = 0;
        relayout_at = os->ticks_ms();
        eng_layout();
        if (frag_hold) eng_scroll_to(url);
        page_ver++;
        dirty = 1;
    }
    if (res_waiting != res_shown && !loading) {
        res_shown = res_waiting;
        if (res_waiting) {
            char m[64];
            snprintf(m, sizeof(m), "Loading the page's files: %d to go", res_waiting);
            set_status(m);
        } else show_link();
    }
    if (refresh_on && !loading && (int32_t)(os->ticks_ms() - refresh_at) >= 0) {
        refresh_on = 0;
        char u[URL_MAX];
        scpy(u, refresh_url, sizeof(u));
        free(hist[hpos]);       // the new page takes this one's place in the history
        hist[hpos] = sdup(u);
        go(u, 0);
    }
}

static void go_post(const char *u, const char *body, int len);

// What the page's scripts did: a page to load, a place to scroll to, a page that changed. In the window's
// loop after its events, and after web_run.
static void eng_after_scripts(void)
{
    if (!doc) return;
    char u[URL_MAX], *body;
    int blen;
    if (web_navigation(doc, u, sizeof(u), &body, &blen)) {
        if (body) { go_post(u, body, blen); free(body); }
        else go(u, 1);
        return;
    }
    if (web_changed(doc)) {
        eng_layout();
        page_ver++;
        dirty = 1;
        const char *t = web_title(doc);
        if (t && strcmp(t, title)) {
            scpy(title, t, sizeof(title));
            char wt[140];
            snprintf(wt, sizeof(wt), "%s - Browser", title[0] ? title : url);
            os->win_title(wt);
        }
    }
    int x, y;
    if (web_scroll_request(doc, &x, &y)) {
        eng_layout();
        scroll_x = x; scroll = y; frag_hold = 0;
        clamp_scroll();
        dirty = 1;
    }
}

// the scripts' turn: returns the milliseconds until they want another (-1: none)
static int eng_scripts(void)
{
    if (!doc) return -1;
    web_set_view(doc, scroll_x, scroll);
    int next = web_run(doc);
    eng_after_scripts();
    return next;
}

static int dialog(int kind, const char *text, char *buf, int size)
{
    if (kind == 0) { os->msgbox("Message from the page", text, BV_MB_OK); return 1; }
    if (kind == 1) return os->msgbox("Question from the page", text, BV_MB_YESNO) == BV_ID_YES;
    return os->input_box("Question from the page", text, buf, size);
}

static void js_log(const char *s) { os->log(s); }

// The scripts run on a big stack of their own (QuickJS recurses deeply; the window's thread has 32 KB),
// in PSRAM: what they call must not use files, which the engine knows (see web_host_t.on_stack)
#define SCRIPT_STACK (512 * 1024)
static int js_on_stack(void (*fn)(void *), void *arg) { return os->big_stack_call(fn, arg, SCRIPT_STACK); }

// The page goes on the true-colour layer, which shows through the canvas wherever the canvas holds the
// layer's key: a byte the RGB222 palette cannot make, which the whole canvas is set to when the layer is
// made. The frame is drawn on the canvas as in the text view, with the page's area left at the key.

// a part of the view (view coordinates, clipped to it) painted and shown
static void eng_paint_part(uint16_t *fb, int w16, int x0, int y0, int x1, int y1)
{
    int vx = view_x(), vy = view_y(), vw = view_w(), vh = view_h();
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > vw) x1 = vw;
    if (y1 > vh) y1 = vh;
    if (x1 <= x0 || y1 <= y0) return;
    web_paint(doc, fb, w16, vx + x0, vy + y0, x1 - x0, y1 - y0, scroll_x + x0, scroll + y0);
    os->flush16_rect(vx + x0, vy + y0, x1 - x0, y1 - y0);
}

static void eng_draw(void)
{
    if (doc) eng_layout();      // nothing to do unless something changed
    int vx = view_x(), vy = view_y(), vw = view_w(), vh = view_h();
    int w16, h16, w8, h8;
    uint16_t *fb = os->canvas16(&w16, &h16);
    uint8_t *cv = os->canvas(&w8, &h8);
    int fresh = ov_key < 0;
    if (fresh && cv) ov_key = cv[0] >= 0x40 ? cv[0] : 0x40;
    // the page first, so the frame never uncovers an old picture of it; only when it changed (typing
    // an address or the status line leave it alone)
    // (the page's own changes the engine can tell: then only where they are, if nothing else moved)
    static uintptr_t last[10];
    uintptr_t now[10] = {(uintptr_t)doc, scroll, scroll_x, vx, vy, vw, vh, doc_h, page_ver, (uintptr_t)(doc ? web_focus(doc) : NULL)};
    int dx = 0, dy = 0, dw = 0, dh = 0;
    int part = doc && web_damage(doc, &dx, &dy, &dw, &dh);
    if (fresh || memcmp(now, last, sizeof(now))) {
        // the same page in the same place, perhaps scrolled up or down
        int same = !fresh && now[0] == last[0] && now[2] == last[2] && !memcmp(&now[3], &last[3], 5 * sizeof(uintptr_t));
        int sdy = scroll - (int)(intptr_t)last[1];
        memcpy(last, now, sizeof(now));
        if (fb && vw > 0 && vh > 0 && vx + vw <= w16 && vy + vh <= h16) {
            if (!doc) {
                for (int y = vy; y < vy + vh; y++) for (int x = vx; x < vx + vw; x++) fb[y * w16 + x] = 0xFFFF;
                os->flush16_rect(vx, vy, vw, vh);
            } else if (same && part && sdy > -vh && sdy < vh) {
                // scrolled: what stays in view moves, only what comes into it is painted
                if (sdy > 0) {
                    for (int y = 0; y < vh - sdy; y++) memmove(fb + (vy + y) * w16 + vx, fb + (vy + y + sdy) * w16 + vx, vw * 2);
                    eng_paint_part(fb, w16, 0, vh - sdy, vw, vh);
                } else if (sdy < 0) {
                    for (int y = vh - 1; y >= -sdy; y--) memmove(fb + (vy + y) * w16 + vx, fb + (vy + y + sdy) * w16 + vx, vw * 2);
                    eng_paint_part(fb, w16, 0, 0, vw, -sdy);
                }
                // and what changed in the page
                if (dw > 0) eng_paint_part(fb, w16, dx - scroll_x, dy - scroll, dx - scroll_x + dw, dy - scroll + dh);
                if (sdy) os->flush16_rect(vx, vy, vw, vh);
            } else {
                eng_paint_part(fb, w16, 0, 0, vw, vh);
            }
        }
    }
    os->fill(vx - 2, vy - 2, vw + 4 + SB_W, vh + 4, K_WHITE);
    draw_chrome();
    if (fb && cv) for (int y = vy; y < vy + vh && y < h8; y++) memset(cv + y * w8 + vx, ov_key, vw);
    os->flush();
}

static web_node_t *eng_at(int x, int y)
{
    if (!doc || x < view_x() || x >= view_x() + view_w() || y < view_y() || y >= view_y() + view_h()) return NULL;
    return web_hit(doc, x - view_x() + scroll_x, y - view_y() + scroll);
}

// what an element does, in the status line
static void eng_describe(web_node_t *n)
{
    web_node_t *ctl;
    switch (n ? web_control(doc, n, &ctl) : WEB_CTL_NONE) {
    case WEB_CTL_TEXT: case WEB_CTL_PASSWORD: case WEB_CTL_TEXTAREA: set_status("A text field: click it and type"); return;
    case WEB_CTL_CHECK: case WEB_CTL_RADIO: set_status("A choice: click it (or Enter) to change it"); return;
    case WEB_CTL_SELECT: set_status("A list: click it (or Enter) to choose"); return;
    case WEB_CTL_RANGE: set_status("A slider: drag it, or use the arrow keys"); return;
    case WEB_CTL_SUBMIT: set_status("Sends the form"); return;
    case WEB_CTL_BUTTON: case WEB_CTL_RESET:
        set_status(web_scripts_on() ? "A button" : "This button needs scripts, which are turned off");
        return;
    }
    char u[URL_MAX];
    if (n && web_link(doc, n, u, sizeof(u))) set_status(u);
    else show_link();
}

static void eng_hover(int x, int y)
{
    web_node_t *n = eng_at(x, y);
    if (n == hover) return;
    hover = n;
    eng_describe(n);
}

static void go_post(const char *u, const char *body, int len)
{
    if (len >= (int)sizeof(job_body)) { set_status("The form is too large to send"); return; }
    go_body = body;
    go_body_len = len;
    go(u, 1);
    go_body = NULL;
}

static void eng_submit(web_node_t *ctl)
{
    char u[URL_MAX], *body = NULL;
    int len = 0;
    if (web_submit_event(doc, ctl)) return;        // a script took care of it
    int m = web_form_submit(doc, ctl, u, sizeof(u), &body, &len);
    if (m == WEB_POST) go_post(u, body ? body : "", len);
    else if (m == WEB_GET) go(u, 1);
    free(body);
}

// a click on an element, or Enter on the one with the focus
// the key's name for scripts (KeyboardEvent.key)
static const char *key_name(const bv_event_t *e, char *one)
{
    switch (e->key) {
    case BV_K_ENTER: case BV_K_KP_ENTER: return "Enter";
    case BV_K_ESC: return "Escape";
    case BV_K_TAB: return "Tab";
    case BV_K_BACKSPACE: return "Backspace";
    case BV_K_DELETE: return "Delete";
    case BV_K_UP: return "ArrowUp";
    case BV_K_DOWN: return "ArrowDown";
    case BV_K_LEFT: return "ArrowLeft";
    case BV_K_RIGHT: return "ArrowRight";
    case BV_K_HOME: return "Home";
    case BV_K_END: return "End";
    case BV_K_PGUP: return "PageUp";
    case BV_K_PGDN: return "PageDown";
    case BV_K_F5: return "F5";
    }
    one[0] = e->ch >= 32 ? e->ch : 0;
    one[1] = 0;
    return one[0] ? one : "Unidentified";
}

static int eng_key_event(const bv_event_t *e, int down)
{
    char one[2];
    int mods = (e->mods & BV_MOD_CTRL ? 1 : 0) | (e->mods & BV_MOD_SHIFT ? 2 : 0) | (e->mods & BV_MOD_ALT ? 4 : 0);
    return doc ? web_key_event(doc, down, key_name(e, one), e->key, mods) : 0;
}

// a click on an element (by_key: Enter on the focused one)
static void eng_activate(web_node_t *n, int by_key)
{
    if (!doc || !n) return;
    web_node_t *ctl;
    int k = web_control(doc, n, &ctl);
    if (k != WEB_CTL_NONE) { web_set_focus(doc, ctl); dirty = 1; }
    // Enter in a field of one line sends its form (its scripts saw the key already)
    if (by_key && (k == WEB_CTL_TEXT || k == WEB_CTL_PASSWORD)) { eng_submit(ctl); return; }
    // the page's scripts see the click first: 1 they cancelled it, 2 they had a checkbox or radio button change
    int sc = web_click(doc, n);
    if (sc == 1) return;
    switch (k) {
    case WEB_CTL_TEXT: case WEB_CTL_PASSWORD: case WEB_CTL_TEXTAREA: case WEB_CTL_RANGE:
        page_ver++;     // typed in place (eng_field_key); the caret is where the pointer was pressed
        return;
    case WEB_CTL_SELECT:
        web_select_open(doc, ctl);
        page_ver++;
        return;
    case WEB_CTL_CHECK: case WEB_CTL_RADIO:
        if (sc != 2) {
            web_control_click(doc, ctl);
            web_input_event(doc, ctl);
        }
        page_ver++;
        return;
    case WEB_CTL_SUBMIT: eng_submit(ctl); return;
    case WEB_CTL_BUTTON: case WEB_CTL_RESET: if (!web_scripts_on()) eng_describe(n); return;
    }
    char u[URL_MAX];
    if (!web_link(doc, n, u, sizeof(u))) return;
    if (!strncasecmp(u, "javascript:", 11)) {
        if (!web_scripts_on()) { set_status("This link needs scripts, which are turned off"); return; }
        // its code, %-decoded
        char code[URL_MAX];
        int o = 0;
        for (const char *c = u + 11; *c && o < (int)sizeof(code) - 1; c++) {
            if (c[0] == '%' && isxdigit((unsigned char)c[1]) && isxdigit((unsigned char)c[2])) {
                char hx[3] = {c[1], c[2], 0};
                code[o++] = (char)strtol(hx, NULL, 16);
                c += 2;
            } else code[o++] = *c;
        }
        code[o] = 0;
        web_eval(doc, code);
        return;
    }
    if (!strncasecmp(u, "mailto:", 7)) { set_status("The browser cannot send e-mail"); return; }
    // another part of this page: no need to load it again
    const char *h = strchr(u, '#'), *uh = strchr(url, '#');
    int base = uh ? (int)(uh - url) : (int)strlen(url);
    if (h && (int)(h - u) == base && !strncmp(u, url, base)) {
        scpy(url, u, sizeof(url));
        if (focus != F_URL) field_set(url);
        eng_scroll_to(u);
        frag_hold = 0;
        return;
    }
    go(u, 1);
}

// the engine's name for an editing key, or 0
static int edit_code(const bv_event_t *e)
{
    switch (e->key) {
    case BV_K_LEFT: return WEB_KEY_LEFT;
    case BV_K_RIGHT: return WEB_KEY_RIGHT;
    case BV_K_UP: return WEB_KEY_UP;
    case BV_K_DOWN: return WEB_KEY_DOWN;
    case BV_K_HOME: return WEB_KEY_HOME;
    case BV_K_END: return WEB_KEY_END;
    case BV_K_PGUP: return WEB_KEY_PGUP;
    case BV_K_PGDN: return WEB_KEY_PGDN;
    case BV_K_BACKSPACE: return WEB_KEY_BACKSPACE;
    case BV_K_DELETE: return WEB_KEY_DELETE;
    case BV_K_ENTER: case BV_K_KP_ENTER: return WEB_KEY_ENTER;
    case BV_K_ESC: return WEB_KEY_ESC;
    case BV_K_TAB: return WEB_KEY_TAB;
    }
    return 0;
}

// A key for an open list, or for the focused text field or slider: 1 if it was used; 2 if not, but the
// page's scripts had it already (its keydown); 0 if it is not for them.
static int eng_field_key(const bv_event_t *e)
{
    int ctrl = e->mods & BV_MOD_CTRL;
    if (e->mods & BV_MOD_ALT) return 0;
    if (web_popup_open(doc)) {
        int k = edit_code(e);
        if (k) web_edit_key(doc, k);
        page_ver++;
        dirty = 1;
        return 1;
    }
    web_node_t *f = web_focus(doc), *ctl;
    int kind = f ? web_control(doc, f, &ctl) : WEB_CTL_NONE;
    int text = kind == WEB_CTL_TEXT || kind == WEB_CTL_PASSWORD || kind == WEB_CTL_TEXTAREA;
    if (!text && kind != WEB_CTL_RANGE) return 0;
    if (eng_key_event(e, 1)) return 1;      // a script took it
    int used = 0;
    if (ctrl) {
        if (!text) return 2;
        if (e->key == BV_K_A) used = web_edit_key(doc, WEB_KEY_SELECT_ALL);
        else if (e->key == BV_K_C || e->key == BV_K_X) {
            char b[URL_MAX];
            int n = web_edit_selection(doc, b, sizeof(b));
            if (n) { os->clip_set(b, n); if (e->key == BV_K_X) web_edit_key(doc, WEB_KEY_DELETE); }
            used = 1;
        } else if (e->key == BV_K_V) {
            char clip[URL_MAX];
            os->clip_get(clip, sizeof(clip));
            used = web_edit_text(doc, clip);
        } else return 2;
    } else if (e->key == BV_K_ESC && text) {
        web_set_focus(doc, NULL);         // done typing: the keys are the page's again
        used = 1;
    } else {
        int k = edit_code(e);
        used = k ? web_edit_key(doc, k) : 0;
        if (!used && text && (unsigned char)e->ch >= 32 && e->ch != 127) {
            // the character, as UTF-8 (Latin-1 above 127)
            unsigned c = (unsigned char)e->ch;
            char u[3] = {(char)c, 0, 0};
            if (c >= 0x80) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); }
            used = web_edit_text(doc, u);
        }
    }
    if (!used) return 2;
    page_ver++;
    dirty = 1;
    return 1;
}

static int eng_key(const bv_event_t *e)
{
    if (!doc) return 0;
    switch (e->key) {
    case BV_K_TAB: {
        web_node_t *n = web_focus_next(doc, (e->mods & BV_MOD_SHIFT) ? -1 : 1, scroll, scroll + view_h());
        if (!n) return 1;
        web_set_focus(doc, n);
        int x, y, w, h;
        if (web_rect(doc, n, &x, &y, &w, &h)) {
            if (y < scroll + 4 || y + h > scroll + view_h() - 4) scroll = y - view_h() / 3;
            if (x < scroll_x || x + w > scroll_x + view_w()) scroll_x = x - 8;
            frag_hold = 0;
            clamp_scroll();
        }
        eng_describe(n);
        dirty = 1;
        return 1;
    }
    case BV_K_ENTER: case BV_K_KP_ENTER: eng_activate(web_focus(doc), 1); return 1;
    case BV_K_LEFT: scroll_x -= 40; clamp_scroll(); dirty = 1; return 1;
    case BV_K_RIGHT: scroll_x += 40; clamp_scroll(); dirty = 1; return 1;
    }
    return 0;
}
#endif

// ================================================================ input

enum { BC_OPEN = 1, BC_HOME, BC_RELOAD, BC_STOP, BC_NETWORK = 7, BC_SOURCE, BC_CLOSE, BC_BACK, BC_FWD, BC_SCRIPTS = 12,
       BC_TEXT_ONLY, BC_BM = 100 };
static const char *const s_bm_urls[] = {"http://frogfind.com/", "https://text.npr.org/", "https://lite.cnn.com/", "http://wttr.in/?0AT",
    "https://en.m.wikipedia.org/wiki/Special:Random", "http://info.cern.ch/hypertext/WWW/TheProject.html"};
static const char s_menu[] =
    "&File\n|1|&Open address...\tCtrl+L\n|3|&Reload\tF5\n|4|&Stop\tEsc\n|-\n|8|&View page source\n"
#if WEB_ENGINE
    "|12|Run &scripts\n|13|&Text only\n"
#endif
    "|7|&Network...\n|-\n|9|&Close\tAlt+F4\n"
    "&Go\n|10|&Back\tAlt+Left\n|11|&Forward\tAlt+Right\n|2|&Home\tAlt+Home\n"
    "&Bookmarks\n|100|&FrogFind search\n|101|&NPR text news\n|102|&CNN Lite\n|103|&Weather (wttr.in)\n|104|Wikipedia: &random article\n"
    "|105|The f&irst web page\n";

static int quit;

static void command(int cmd)
{
    switch (cmd) {
    case BC_OPEN: field_focus(1); break;
    case BC_HOME: go("about:home", 1); break;
    case BC_BACK: back(); break;
    case BC_FWD: forward(); break;
    case BC_RELOAD: reload(); break;
    case BC_STOP: stop(); break;
    case BC_NETWORK: os->run("Network", NULL); break;
    case BC_CLOSE: quit = 1; break;
#if WEB_ENGINE
    case BC_SCRIPTS:
        if (!engine) break;
        s_web_host.scripts = !s_web_host.scripts;
        web_set_host(&s_web_host);
        os->menu_state(BC_SCRIPTS, s_web_host.scripts ? BV_MI_CHECKED : 0);
        reload();
        break;
    case BC_TEXT_ONLY: {
        if (!engine_ok) break;
        set_engine(!engine);
        os->menu_state(BC_TEXT_ONLY, engine ? 0 : BV_MI_CHECKED);
        os->menu_state(BC_SCRIPTS, engine ? (s_web_host.scripts ? BV_MI_CHECKED : 0) : BV_MI_DISABLED);
        // remembered for the next time
        if (engine) remove(TEXT_ONLY_FILE);
        else { mkdir("/disk/System/Browser", 0777); FILE *f = fopen(TEXT_ONLY_FILE, "wb"); if (f) fclose(f); }
        // the page again, drawn the other way
        if (loading) stop();
        char u[URL_MAX];
        scpy(u, url, sizeof(u));
        go(u, 0);
        break;
    }
#endif
    case BC_SOURCE:
        if (src) {
            FILE *f = fopen("/disk/Documents/page-source.txt", "wb");
            if (f) { fwrite(src, 1, src_len, f); fclose(f); os->run("Editor", "/disk/Documents/page-source.txt"); }
        }
        break;
    default:
        if (cmd >= BC_BM && cmd < BC_BM + 6) go(s_bm_urls[cmd - BC_BM], 1);
    }
}

static void scroll_by(int dy) { scroll += dy; frag_hold = 0; clamp_scroll(); dirty = 1; }

static int field_key(const bv_event_t *e)
{
    int ctrl = e->mods & BV_MOD_CTRL, len = strlen(field);
    if (e->key == BV_K_ENTER || e->key == BV_K_KP_ENTER) { char u[URL_MAX]; scpy(u, field, sizeof(u)); go(u, 1); return 1; }
    if (e->key == BV_K_ESC) { field_set(url); focus = F_VIEW; dirty = 1; return 1; }
    if (ctrl && e->key == BV_K_A) { field_all = 1; dirty = 1; return 1; }
    if (ctrl && (e->key == BV_K_C || e->key == BV_K_X)) {
        os->clip_set(field, len);
        if (e->key == BV_K_X) { field[0] = 0; caret = 0; field_all = 0; }
        dirty = 1;
        return 1;
    }
    if (ctrl && e->key == BV_K_V) {
        char clip[URL_MAX];
        os->clip_get(clip, sizeof(clip));
        for (char *c = clip; *c; c++) if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
        field_insert(clip, strlen(clip));
        dirty = 1;
        return 1;
    }
    if (e->key == BV_K_BACKSPACE) {
        if (field_all) { field[0] = 0; caret = 0; field_all = 0; }
        else if (caret > 0) { memmove(field + caret - 1, field + caret, len - caret + 1); caret--; }
    } else if (e->key == BV_K_DELETE) {
        if (field_all) { field[0] = 0; caret = 0; field_all = 0; }
        else if (caret < len) memmove(field + caret, field + caret + 1, len - caret);
    } else if (e->key == BV_K_LEFT) { if (field_all) caret = 0; else if (caret > 0) caret--; field_all = 0; }
    else if (e->key == BV_K_RIGHT) { if (!field_all && caret < len) caret++; field_all = 0; }
    else if (e->key == BV_K_HOME) { caret = 0; field_all = 0; }
    else if (e->key == BV_K_END) { caret = len; field_all = 0; }
    else if (e->ch >= 32 && e->ch < 127 && !ctrl) { char c = e->ch; field_insert(&c, 1); }
    else if (e->key == BV_K_TAB) { focus = F_VIEW; }
    else return 0;
    dirty = 1;
    return 1;
}

static void key(const bv_event_t *e)
{
    int ctrl = e->mods & BV_MOD_CTRL, alt = e->mods & BV_MOD_ALT, shift = e->mods & BV_MOD_SHIFT;
    if (ctrl && !alt && e->key == BV_K_L) { command(BC_OPEN); return; }
    if (!ctrl && !alt && e->key == BV_K_F6) { command(BC_OPEN); return; }
    if (!ctrl && !alt && e->key == BV_K_F5) { reload(); return; }
    if (ctrl && !alt && e->key == BV_K_R) { reload(); return; }
    if (alt && !ctrl && e->key == BV_K_LEFT) { back(); return; }
    if (alt && !ctrl && e->key == BV_K_RIGHT) { forward(); return; }
    if (alt && !ctrl && e->key == BV_K_HOME) { go("about:home", 1); return; }
    if (e->key == BV_K_ESC && loading) { stop(); return; }
    if (focus == F_URL) { field_key(e); return; }
#if WEB_ENGINE
    int seen = 0;       // the page's scripts had its keydown
    if (engine && doc) {
        int r = eng_field_key(e);
        if (r == 1) return;
        seen = r == 2;
    }
#endif
    if (ctrl || alt) return;
#if WEB_ENGINE
    if (engine && !seen && eng_key_event(e, 1)) return;     // a script took the key
    if (engine && eng_key(e)) return;
#endif
    int page = view_h() - 30;
    switch (e->key) {
    case BV_K_UP: scroll_by(-30); break;
    case BV_K_DOWN: scroll_by(30); break;
    case BV_K_PGUP: scroll_by(-page); break;
    case BV_K_PGDN: scroll_by(page); break;
    case BV_K_SPACE: scroll_by(shift ? -page : page); break;
    case BV_K_HOME: scroll = 0; dirty = 1; break;
    case BV_K_END: scroll = doc_h; clamp_scroll(); dirty = 1; break;
    case BV_K_BACKSPACE: back(); break;
    case BV_K_TAB: {
        if (!nlinks) break;
        int vis_first = first_visible_link(0), vis_last = first_visible_link(1);
        int n = focus_link;
        int focus_visible = n >= 0 && vis_first >= 0 && n >= vis_first && n <= vis_last;
        if (!focus_visible && vis_first >= 0) n = shift ? vis_last : vis_first;
        else if (n < 0) n = shift ? nlinks - 1 : 0;
        else n = (n + (shift ? nlinks - 1 : 1)) % nlinks;
        focus_on_link(n);
        break;
    }
    case BV_K_ENTER: case BV_K_KP_ENTER: follow(focus_link); break;
    }
}

static void key_up(const bv_event_t *e)
{
#if WEB_ENGINE
    if (engine && focus == F_VIEW && !(e->mods & (BV_MOD_CTRL | BV_MOD_ALT))) eng_key_event(e, 0);
#endif
    (void)e;
}

// the pointer: buttons, the address, the scroll bar, links; dragging the page scrolls it (for touch)
static enum { M_NONE, M_BUTTON, M_THUMB, M_PAGE, M_ENGINE } mdrag;
static int press_x, press_y, press_scroll, press_scroll_x, press_link, dragged;
#if WEB_ENGINE
static web_node_t *press_node;
static int last_x, last_y;      // where a drag was at its last move
static int in_view(int x, int y) { return x >= view_x() && x < view_x() + view_w() && y >= view_y() && y < view_y() + view_h(); }
static int doc_x(int x) { return x - view_x() + scroll_x; }
static int doc_y(int y) { return y - view_y() + scroll; }
#endif

static void mouse_down(int x, int y, int clicks)
{
    for (int i = 0; i < NBTN; i++)
        if (x >= btns[i].x && x < btns[i].x + btns[i].w && y >= 3 && y < 27 && btn_enabled(i)) { pressed = i; mdrag = M_BUTTON; dirty = 1; return; }
    if (x >= fx() && x < fx() + fw() && y >= 5 && y < 25) {
        if (focus != F_URL || clicks >= 2) { field_focus(1); return; }
        // the caret where it was clicked
        field_all = 0;
        int rx = x - fx() - 4, i = field_off;
        while (field[i] && ui_w(field + field_off, i - field_off + 1) - 3 < rx) i++;
        caret = i;
        dirty = 1;
        return;
    }
    if (focus == F_URL) { focus = F_VIEW; field_set(url); dirty = 1; }
#if WEB_ENGINE
    // a press outside the page closes a list open on it
    if (engine && doc && web_popup_open(doc) && !in_view(x, y)) { web_edit_key(doc, WEB_KEY_ESC); page_ver++; dirty = 1; }
#endif
    int sx = sb_x();
    if (x >= sx && x < sx + SB_W && y >= view_y() && y < view_y() + view_h()) {
        int ty, th;
        sb_thumb(&ty, &th);
        if (y < view_y() + SB_W) scroll_by(-30);
        else if (y >= view_y() + view_h() - SB_W) scroll_by(30);
        else if (y < ty) scroll_by(-(view_h() - 30));
        else if (y >= ty + th) scroll_by(view_h() - 30);
        else { mdrag = M_THUMB; press_y = y; press_scroll = scroll; }
        return;
    }
    mdrag = M_PAGE;
    press_x = x; press_y = y; press_scroll = scroll; press_scroll_x = scroll_x; dragged = 0;
    press_link = link_at(x, y);
#if WEB_ENGINE
    press_node = engine ? eng_at(x, y) : NULL;
    last_x = x; last_y = y;
    if (engine && doc && in_view(x, y)) {
        // the page's own first: scripts, sliders, an open list
        int had_list = web_popup_open(doc);
        int r = web_pointer(doc, WEB_PTR_DOWN, doc_x(x), doc_y(y));
        if (r & WEB_PTR_PAINT) { page_ver++; dirty = 1; }
        if (had_list) press_node = NULL;
        if (r & WEB_PTR_TAKEN) mdrag = M_ENGINE;
    }
#endif
}

static void mouse_move(int x, int y, int buttons)
{
    if (mdrag == M_THUMB) {
        int track = view_h() - 2 * SB_W, ty, th;
        sb_thumb(&ty, &th);
        if (track > th && doc_h > view_h()) { scroll = press_scroll + (y - press_y) * (doc_h - view_h()) / (track - th); clamp_scroll(); dirty = 1; }
        return;
    }
#if WEB_ENGINE
    if (mdrag == M_ENGINE) {
        if (!dragged && (y - press_y > 8 || press_y - y > 8 || x - press_x > 8 || press_x - x > 8)) dragged = 1;
        if (web_pointer(doc, WEB_PTR_MOVE, doc_x(x), doc_y(y)) & WEB_PTR_PAINT) { page_ver++; dirty = 1; }
        return;
    }
#endif
    if (mdrag == M_PAGE) {
        if (!dragged && (y - press_y > 8 || press_y - y > 8 || x - press_x > 8 || press_x - x > 8)) dragged = 1;
#if WEB_ENGINE
        if (engine && doc) {
            if (web_pointer(doc, WEB_PTR_MOVE, doc_x(x), doc_y(y)) & WEB_PTR_PAINT) { page_ver++; dirty = 1; }
            if (dragged) {
                // a box with its own scrolling under the press moves first, then the page
                int dx = last_x - x, dy = last_y - y;
                last_x = x; last_y = y;
                if (web_scroll_box(doc, doc_x(press_x), doc_y(press_y), dx, dy)) { page_ver++; dirty = 1; return; }
                scroll += dy; scroll_x += dx; frag_hold = 0; clamp_scroll(); dirty = 1;
            }
            return;
        }
#endif
        if (dragged) { scroll = press_scroll - (y - press_y); scroll_x = press_scroll_x - (x - press_x); frag_hold = 0; clamp_scroll(); dirty = 1; }
        return;
    }
    if (!buttons) {     // hovering: the link under the pointer in the status line
#if WEB_ENGINE
        if (engine) { if (focus == F_VIEW) eng_hover(x, y); return; }
#endif
        int hit = link_at(x, y);
        if (hit >= 0 && hit != focus_link && focus == F_VIEW) { focus_link = hit; show_link(); dirty = 1; }
    }
}

static void mouse_up(int x, int y)
{
    if (mdrag == M_BUTTON) {
        int i = pressed;
        pressed = -1;
        dirty = 1;
        if (i >= 0 && x >= btns[i].x && x < btns[i].x + btns[i].w && y >= 3 && y < 27) {
            if (i == B_BACK) back(); else if (i == B_FWD) forward(); else if (i == B_RELOAD) reload(); else go("about:home", 1);
        }
#if WEB_ENGINE
    } else if (engine) {
        if ((mdrag == M_PAGE || mdrag == M_ENGINE) && doc && (web_pointer(doc, WEB_PTR_UP, doc_x(x), doc_y(y)) & WEB_PTR_PAINT)) { page_ver++; dirty = 1; }
        if ((mdrag == M_PAGE || mdrag == M_ENGINE) && !dragged && press_node && press_node == eng_at(x, y)) eng_activate(press_node, 0);
#endif
    } else if (mdrag == M_PAGE && !dragged && press_link >= 0 && press_link == link_at(x, y)) {
        focus_link = press_link;
        follow(press_link);
    }
    mdrag = M_NONE;
}

static void resized(int w, int h)
{
    if (os->canvas_resize(w, h)) return;
    W = w; H = h;
#if WEB_ENGINE
    ov_key = -1;                // a new canvas: the layer is made again, with a key of its own
    if (engine) {
        // the engine keeps the place itself if nothing moved; otherwise keep the reading position roughly
        int frac = doc_h > 0 ? (int)((unsigned)scroll * 1000u / (unsigned)doc_h) : 0;
        int old_h = doc_h;
        eng_layout();
        if (doc_h != old_h) scroll = doc_h / 1000 * frac + doc_h % 1000 * frac / 1000;
    } else
#endif
    if (src && view_w() != laid_w) {
        // keep the reading position roughly where it was
        int frac = doc_h > 0 ? (int)((unsigned)scroll * 1000u / (unsigned)doc_h) : 0;  // no 64-bit division: the S3 cannot link it
        int fl = focus_link;
        page_layout(view_w());
        scroll = doc_h / 1000 * frac + doc_h % 1000 * frac / 1000;
        focus_link = fl < nlinks ? fl : -1;
    }
    clamp_scroll();
    dirty = 1;
}

// ================================================================ the program

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->version < 6) {
        os->msgbox("Browser", "This program needs a newer Bevel OS (program interface version 6).", BV_MB_OK);
        return 1;
    }
    W = 600; H = 400;
    os->win_style(BV_WIN_RESIZABLE, 360, 160);
    os->win_menu(s_menu);
    if (os->win_open("Browser", W, H)) return 1;
    os->single_instance();
#if WEB_ENGINE
    // the page engine is a library (program interface 8), and needs its fonts; without them the page
    // is shown as text
    engine_ok = web_lib_open(os) == 0 && web_init("/disk/System/Fonts") == 0;
    if (!engine_ok) os->log("[browser] no page engine (/System/Web.lib) or no fonts in /disk/System/Fonts: text view\n");
    FILE *tf = fopen(TEXT_ONLY_FILE, "rb");     // Text only was chosen last time
    if (tf) fclose(tf);
    engine = engine_ok && !tf;
    // the page's scripts (localStorage keeps its files in /disk/System/Browser)
    s_web_host.scripts = engine_ok;
    s_web_host.now_ms = os->ticks_ms;
    s_web_host.log = js_log;
    s_web_host.dialog = dialog;
    s_web_host.storage_dir = "/disk/System/Browser";
    s_web_host.on_stack = js_on_stack;
    s_web_host.stack_size = SCRIPT_STACK - 128 * 1024;    // the rest for the engine's own calls (layout...)
    web_set_host(&s_web_host);
    os->menu_state(BC_SCRIPTS, engine ? BV_MI_CHECKED : BV_MI_DISABLED);
    os->menu_state(BC_TEXT_ONLY, !engine_ok ? BV_MI_DISABLED : engine ? 0 : BV_MI_CHECKED);
#endif
    // the loader decodes pictures for the engine (PNG's inflate tables are on the stack). Without the
    // engine (the S3) it only fetches, TLS included, and 32 KB is more than the S3's largest free block of
    // internal RAM (31 KB), so the thread could not start there at all.
#if WEB_ENGINE
    if (os->thread_start(loader, NULL, 32768)) {
#else
    if (os->thread_start(loader, NULL, 16384)) {
#endif
        os->msgbox("Browser", "The browser could not start its loader.", BV_MB_OK); return 1; }
    // started with no address: the program's own path is the argument then
    go(arg && arg[0] && !ext_is(arg, "elf") ? arg : "about:home", 1);
    uint32_t last_tick = 0;
    int js_next = -1;           // when the page's scripts want their next turn (ms), -1: not by themselves
    while (!quit) {
        bv_event_t ev;
        int busy = loading;
#if WEB_ENGINE
        if (engine) busy |= eng_busy();
#endif
        int wait = busy ? 30 : 200;
        if (js_next >= 0 && js_next < wait) wait = js_next;
        if (os->event(&ev, wait)) {
            do {
                switch (ev.type) {
                case BV_CLOSE: quit = 1; break;
                case BV_KEY_DOWN: key(&ev); break;
                case BV_KEY_UP: key_up(&ev); break;
                case BV_MOUSE_DOWN: if (ev.button & 1) mouse_down(ev.x, ev.y, ev.repeat); break;
                case BV_MOUSE_MOVE: mouse_move(ev.x, ev.y, ev.button); break;
                case BV_MOUSE_UP: mouse_up(ev.x, ev.y); break;
                case BV_WHEEL:
#if WEB_ENGINE
                    // over the page: an open list, or a box with its own scrolling, before the page
                    if (engine && doc && in_view(ev.x, ev.y)) {
                        int st = -BV_WHEEL_STEPS(&ev), sh = ev.mods & BV_MOD_SHIFT;
                        if (web_popup_scroll(doc, doc_x(ev.x), doc_y(ev.y), st) ||
                            web_scroll_box(doc, doc_x(ev.x), doc_y(ev.y), sh ? st * 45 : 0, sh ? 0 : st * 45)) { page_ver++; dirty = 1; break; }
                    }
#endif
                    if (ev.mods & BV_MOD_SHIFT) { scroll_x -= BV_WHEEL_STEPS(&ev) * 45; clamp_scroll(); dirty = 1; }
                    else scroll_by(-BV_WHEEL_STEPS(&ev) * 45);
                    break;
                case BV_RESIZE: resized(ev.x, ev.y); break;
                case BV_COMMAND: command(ev.x); break;
                case BV_OPEN: { char p[URL_MAX]; while (os->open_next(p, sizeof(p))) go(p, 1); break; }
                }
            } while (!quit && os->event(&ev, 0));
        }
        if (done_gen) load_done();
#if WEB_ENGINE
        if (engine) { eng_pump(); js_next = eng_scripts(); }
        else js_next = -1;      // Text only: the scripts' timers went with the page
#endif
        if (loading && os->ticks_ms() - last_tick > 300) {
            last_tick = os->ticks_ms();
            char s[64];
            if (progress) snprintf(s, sizeof(s), "Loading... %d KB", progress / 1024 + 1);
            else snprintf(s, sizeof(s), "Contacting the server...");
            set_status(s);
        }
        if (dirty) { dirty = 0; draw(); }
    }
    cancel = 1;
    return 0;
}
