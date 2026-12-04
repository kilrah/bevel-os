// Layout: block flow (with floats and margins), lines of inline content, inline blocks and images,
// absolutely positioned boxes, flexbox, tables and list markers. Every box's position is relative to
// its layout container (node->lc); line fragments are relative to the box that owns them.
#include <stdio.h>
#include "web_int.h"

#define INF 1.0e7f

typedef struct { float x, y, w, h; int side; } flt_t;     // a placed float's margin box, in BFC coordinates
typedef struct { flt_t *f; int n, cap; } bfc_t;

typedef struct {
    web_doc_t *d;
    float vw, vh;
    uint32_t gen;
    int depth;
} L_t;

typedef struct {
    float cbw, cbh;             // the containing block's content size (cbh < 0: not known)
    float avail;                // >= 0: shrink-to-fit in this much (margin box)
    float force_w, force_h;     // >= 0: the border-box size the caller decided
    bfc_t *bfc;                 // the float context, and this box's border-box position in it
    float bx, by;
    uint8_t flex_item;
} lin_t;

typedef struct { float t, r, b, l; } sides_t;
typedef struct { sides_t m, bd, pd; uint8_t auto_l, auto_r, auto_t, auto_b; } edges_t;

static float layout_box(L_t *L, web_node_t *n, const lin_t *in);
static void intrinsic(L_t *L, web_node_t *n, float *mn, float *mx);

// ================================================================ helpers


static float lpx(len_t l, float ref) { return l.px + (ref > 0 ? l.pct * ref / 100 : 0); }

static void get_edges(const style_t *s, float cbw, edges_t *e)
{
    memset(e, 0, sizeof(*e));
    float *m = &e->m.t, *p = &e->pd.t, *b = &e->bd.t;
    for (int i = 0; i < 4; i++) {
        if (s->margin[i].kind == LK_AUTO) {
            m[i] = 0;
            if (i == 1) e->auto_r = 1; else if (i == 3) e->auto_l = 1; else if (i == 0) e->auto_t = 1; else e->auto_b = 1;
        } else m[i] = lpx(s->margin[i], cbw);
        p[i] = lpx(s->padding[i], cbw);
        if (p[i] < 0) p[i] = 0;
        b[i] = s->border_w[i];
    }
}

static float h_edges(const edges_t *e) { return e->bd.l + e->bd.r + e->pd.l + e->pd.r; }
static float v_edges(const edges_t *e) { return e->bd.t + e->bd.b + e->pd.t + e->pd.b; }

static font_t *font_of(const style_t *s)
{
    return font_get(s->font_face, s->font_weight >= 600, (int)(s->font_size + 0.5f));
}

static float line_h(const style_t *s)
{
    return s->line_height >= 0 ? s->line_height : -s->line_height * s->font_size;
}

static int is_replaced(const web_node_t *n)
{
    switch (n->tag) {
    case T_img: case T_input: case T_select: case T_textarea: case T_svg: case T_video: case T_iframe: case T_canvas:
    case T_object: case T_embed: case T_progress: case T_meter: case T_audio: case T_math: return 1;
    }
    return 0;
}

static int is_positioned(const style_t *s) { return s->position != P_STATIC; }
static int out_of_flow(const style_t *s) { return s->position == P_ABSOLUTE || s->position == P_FIXED; }

static int block_display(int d)
{
    switch (d) {
    case D_BLOCK: case D_LIST_ITEM: case D_FLEX: case D_TABLE: case D_GRID: case D_TABLE_ROW: case D_TABLE_CELL:
    case D_TABLE_ROW_GROUP: case D_TABLE_HEADER_GROUP: case D_TABLE_FOOTER_GROUP: case D_TABLE_CAPTION: return 1;
    }
    return 0;
}

// an inline element with a block inside is treated as a block (instead of splitting it around the block)
static int inline_has_block(const web_node_t *n, int depth)
{
    if (depth > 30) return 0;
    for (const web_node_t *c = n->first; c; c = c->next) {
        if (c->type != N_ELEM || !c->st || c->st->display == D_NONE) continue;
        if (c->st->float_ || out_of_flow(c->st)) continue;
        if (block_display(c->st->display)) return 1;
        if ((c->st->display == D_INLINE || c->st->display == D_CONTENTS) && !is_replaced(c) && inline_has_block(c, depth + 1)) return 1;
    }
    return 0;
}

// is this child laid out as part of lines (text, inline things, floats and absolute ones among them)?
static int inline_level(const web_node_t *c)
{
    if (c->type == N_TEXT) return 1;
    if (c->type != N_ELEM || !c->st) return 0;
    const style_t *s = c->st;
    if (s->float_ || out_of_flow(s)) return 1;
    if (s->display == D_INLINE || s->display == D_CONTENTS) return is_replaced(c) || !inline_has_block(c, 0);
    return s->display == D_INLINE_BLOCK || s->display == D_INLINE_FLEX || s->display == D_INLINE_TABLE;
}

// ---------------------------------------------------------------- text buffer and fragments

static int ltext_add(web_doc_t *d, const char *s, int n)
{
    if (d->nltext + n + 1 > d->cap_ltext) {
        int nc = d->cap_ltext ? d->cap_ltext * 2 : 65536;
        while (nc < d->nltext + n + 1) nc *= 2;
        char *nb = realloc(d->ltext, nc);
        if (!nb) return -1;
        d->ltext = nb;
        d->cap_ltext = nc;
    }
    int off = d->nltext;
    memcpy(d->ltext + off, s, n);
    d->nltext += n;
    d->ltext[d->nltext] = 0;
    return off;
}

static frag_t *frag_add(web_doc_t *d, web_node_t *owner)
{
    if (d->nfrags == d->cap_frags) {
        int nc = d->cap_frags ? d->cap_frags * 2 : 1024;
        frag_t *nf = realloc(d->frags, nc * sizeof(frag_t));
        if (!nf) return NULL;
        d->frags = nf;
        d->cap_frags = nc;
    }
    int i = d->nfrags++;
    frag_t *f = &d->frags[i];
    memset(f, 0, sizeof(*f));
    f->next = -1;
    if (owner->frag_last >= 0) d->frags[owner->frag_last].next = i; else owner->frag_first = i;
    owner->frag_last = i;
    return f;
}

// ---------------------------------------------------------------- floats

static void bfc_add(bfc_t *b, float x, float y, float w, float h, int side)
{
    if (b->n == b->cap) {
        int nc = b->cap ? b->cap * 2 : 8;
        flt_t *nf = realloc(b->f, nc * sizeof(flt_t));
        if (!nf) return;
        b->f = nf;
        b->cap = nc;
    }
    flt_t *f = &b->f[b->n++];
    f->x = x; f->y = y; f->w = w; f->h = h; f->side = side;
}

// the free band between floats for [y, y+h), within [l, r]
static void bfc_band(const bfc_t *b, float y, float h, float *l, float *r)
{
    if (!b) return;
    if (h < 1) h = 1;
    for (int i = 0; i < b->n; i++) {
        const flt_t *f = &b->f[i];
        if (f->y >= y + h || f->y + f->h <= y) continue;
        if (f->side == FL_LEFT) { if (f->x + f->w > *l) *l = f->x + f->w; }
        else if (f->x < *r) *r = f->x;
    }
}

// the lowest bottom of the floats at or below y (that a line can move down to), or -1
static float bfc_next_bottom(const bfc_t *b, float y)
{
    float best = -1;
    if (!b) return -1;
    for (int i = 0; i < b->n; i++) {
        float bot = b->f[i].y + b->f[i].h;
        if (bot > y && (best < 0 || bot < best)) best = bot;
    }
    return best;
}

static float bfc_clear(const bfc_t *b, int which, float y)
{
    if (!b) return y;
    for (int i = 0; i < b->n; i++) {
        const flt_t *f = &b->f[i];
        if (((which & CL_LEFT) && f->side == FL_LEFT) || ((which & CL_RIGHT) && f->side == FL_RIGHT))
            if (f->y + f->h > y) y = f->y + f->h;
    }
    return y;
}

static float bfc_bottom(const bfc_t *b)
{
    float y = 0;
    if (b) for (int i = 0; i < b->n; i++) if (b->f[i].y + b->f[i].h > y) y = b->f[i].y + b->f[i].h;
    return y;
}

// places a float (margin box w x h) no higher than y; returns its position (BFC coordinates)
static void bfc_place(bfc_t *b, float w, float h, int side, float y, float left, float right, float *ox, float *oy)
{
    // not above an earlier float
    for (int i = 0; i < b->n; i++) if (b->f[i].y > y) y = b->f[i].y;
    for (int tries = 0; tries < 200; tries++) {
        float l = left, r = right;
        bfc_band(b, y, h, &l, &r);
        if (r - l >= w || (l == left && r == right)) {
            *ox = side == FL_LEFT ? l : r - w;
            *oy = y;
            return;
        }
        float nb = bfc_next_bottom(b, y);
        if (nb < 0) break;
        y = nb;
    }
    *ox = side == FL_LEFT ? left : right - w;
    *oy = y;
}

// ================================================================ replaced elements

static float avg_char(const style_t *s) { return s->font_size * 0.52f; }

static res_t *img_res(L_t *L, web_node_t *n)
{
    if (n->img < 0) {
        const char *src = dom_attr(n, "src");
        if (n->tag == T_input) src = dom_attr(n, "src");
        if (!src || !*src) return NULL;
        char u[1024];
        url_resolve(L->d->base ? L->d->base : L->d->url, src, u, sizeof(u));
        int r = web_res_add(L->d, u, WEB_RES_IMAGE);
        if (r < 0) return NULL;
        n->img = r;
    }
    return &L->d->res[n->img];
}

// the content size of a replaced element (before min/max)
static void replaced_size(L_t *L, web_node_t *n, float cbw, float cbh, float *ow, float *oh)
{
    const style_t *s = n->st;
    float iw = 0, ih = 0;       // intrinsic
    int has_ratio = 0;
    switch (n->tag) {
    case T_img: {
        res_t *r = img_res(L, n);
        if (r && r->img) { iw = r->img->w; ih = r->img->h; has_ratio = 1; }
        else {
            const char *a = dom_attr(n, "width"), *b = dom_attr(n, "height");
            if (a && b) { iw = (float)atoi(a); ih = (float)atoi(b); has_ratio = iw > 0 && ih > 0; }
            else if (r && r->state == RS_FAILED) {
                const char *alt = dom_attr(n, "alt");
                if (alt && *alt) { font_t *f = font_of(s); iw = font_width(f, alt, strlen(alt)) + 4; ih = line_h(s); }
            }
        }
        break;
    }
    case T_input: {
        const char *t = dom_attr(n, "type");
        if (t && (web_strieq(t, "checkbox") || web_strieq(t, "radio"))) { iw = ih = 13; break; }
        if (t && web_strieq(t, "image")) {
            res_t *r = img_res(L, n);
            if (r && r->img) { iw = r->img->w; ih = r->img->h; has_ratio = 1; }
            break;
        }
        font_t *f = font_of(s);
        ih = font_ascent(f) + font_descent(f) + 2;
        if (t && (web_strieq(t, "submit") || web_strieq(t, "button") || web_strieq(t, "reset"))) {
            const char *v = dom_attr(n, "value");
            if (!v) v = web_strieq(t, "reset") ? "Reset" : web_strieq(t, "submit") ? "Submit" : "";
            iw = font_width(f, v, strlen(v));
        } else if (t && web_strieq(t, "range")) { iw = 129; ih = 16; }
        else if (t && web_strieq(t, "color")) { iw = 40; ih = 21; }
        else {
            const char *sz = dom_attr(n, "size");
            int chars = sz && atoi(sz) > 0 ? atoi(sz) : 20;
            iw = chars * avg_char(s);
        }
        break;
    }
    case T_select: {
        font_t *f = font_of(s);
        float w = 0;
        for (web_node_t *o = n->first; o; o = dom_next(o, n)) {
            if (o->type != N_ELEM || o->tag != T_option) continue;
            char t[128];
            dom_text_content(o, t, sizeof(t));
            float tw = font_width(f, t, strlen(t));
            if (tw > w) w = tw;
        }
        iw = w + 22;
        ih = font_ascent(f) + font_descent(f) + 2;
        const char *sz = dom_attr(n, "size");
        if ((sz && atoi(sz) > 1) || dom_attr(n, "multiple")) ih = ih * (sz && atoi(sz) > 1 ? atoi(sz) : 4);
        break;
    }
    case T_textarea: {
        const char *c = dom_attr(n, "cols"), *r = dom_attr(n, "rows");
        iw = (c && atoi(c) > 0 ? atoi(c) : 20) * avg_char(s) * 1.15f;
        ih = (r && atoi(r) > 0 ? atoi(r) : 2) * line_h(s);
        break;
    }
    case T_svg: {
        const char *a = dom_attr(n, "width"), *b = dom_attr(n, "height"), *vb = dom_attr(n, "viewbox");
        if (!vb) vb = dom_attr(n, "viewBox");
        if (a && atoi(a) > 0) iw = (float)atoi(a);
        if (b && atoi(b) > 0) ih = (float)atoi(b);
        if (vb) {
            float v[4] = {0, 0, 0, 0};
            const char *p = vb;
            for (int i = 0; i < 4 && *p; i++) { while (*p == ' ' || *p == ',') p++; v[i] = (float)atof(p); while (*p && *p != ' ' && *p != ',') p++; }
            if (v[2] > 0 && v[3] > 0) {
                has_ratio = 1;
                if (!iw && !ih) { iw = s->font_size; ih = s->font_size * v[3] / v[2]; }
                else if (!ih) ih = iw * v[3] / v[2];
                else if (!iw) iw = ih * v[2] / v[3];
            }
        }
        if (!iw) iw = s->font_size;
        if (!ih) ih = s->font_size;
        has_ratio = 1;
        break;
    }
    case T_progress: case T_meter: iw = 160; ih = 16; break;
    default:
        iw = 300; ih = 150;
        if (n->tag == T_audio) { iw = 300; ih = 32; }
        has_ratio = 1;
    }
    float w = -1, h = -1;
    int bb = s->box_sizing == 1;
    edges_t e;
    get_edges(s, cbw, &e);
    if (s->width.kind == LK_LEN && (!s->width.pct || cbw > 0)) { w = lpx(s->width, cbw); if (bb) w -= h_edges(&e); }
    if (s->height.kind == LK_LEN && (!s->height.pct || cbh > 0)) { h = lpx(s->height, cbh); if (bb) h -= v_edges(&e); }
    if (w < 0 && h < 0) { w = iw; h = ih; }
    else if (w < 0) w = has_ratio && ih > 0 ? h * iw / ih : iw;
    else if (h < 0) h = has_ratio && iw > 0 ? w * ih / iw : ih;
    // max-width: 100% and the like keep the proportions
    float maxw = s->max_w.kind == LK_LEN && (!s->max_w.pct || cbw > 0) ? lpx(s->max_w, cbw) - (bb ? h_edges(&e) : 0) : -1;
    if (maxw >= 0 && w > maxw) { if (has_ratio && s->height.kind != LK_LEN) h = h * maxw / (w > 0 ? w : 1); w = maxw; }
    float maxh = s->max_h.kind == LK_LEN && !s->max_h.pct ? lpx(s->max_h, cbh) - (bb ? v_edges(&e) : 0) : -1;
    if (maxh >= 0 && h > maxh) { if (has_ratio && s->width.kind != LK_LEN) w = w * maxh / (h > 0 ? h : 1); h = maxh; }
    float minw = s->min_w.kind == LK_LEN ? lpx(s->min_w, cbw) : 0;
    if (w < minw) w = minw;
    *ow = w < 0 ? 0 : w;
    *oh = h < 0 ? 0 : h;
}

// ================================================================ inline content: items

enum { IT_TEXT, IT_SPACE, IT_BREAK, IT_ATOMIC, IT_OPEN, IT_CLOSE, IT_FLOAT, IT_ABS };

typedef struct {
    uint8_t kind, nobreak;      // nobreak: a line may not start here
    uint8_t dropped;            // a space at the end of a line
    web_node_t *node;           // the text node, or the element
    web_node_t *el;             // the element (for links), the owner for generated text
    const style_t *st;
    web_node_t *bg;             // the inline element drawn behind
    int off, len;               // text in doc->ltext
    float w, wmin;              // width (atomic: as laid out, or max-content when measuring); min-content
    float h, base;              // atomic: margin-box height and baseline from its margin top
    // placement
    float x, top, bot;
} item_t;

typedef struct {
    item_t *it; int n, cap;
    int measuring;
    float avail;                // for laying out atomic inlines
    float cbh;
    int space_before;           // collapsing white space: the last thing was a space (or a line start)
} items_t;

static item_t *it_add(items_t *I, int kind)
{
    if (I->n == I->cap) {
        int nc = I->cap ? I->cap * 2 : 64;
        item_t *ni = realloc(I->it, nc * sizeof(item_t));
        if (!ni) return NULL;
        I->it = ni;
        I->cap = nc;
    }
    item_t *x = &I->it[I->n++];
    memset(x, 0, sizeof(*x));
    x->kind = kind;
    return x;
}

// text with case transformed (into buf, up to n bytes); returns the length
static int transform(const char *s, int n, int tt, char *buf, int size, int *word_start)
{
    int o = 0;
    for (int i = 0; i < n && o < size - 4; i++) {
        unsigned char c = s[i];
        if (tt == TT_UPPER && c >= 'a' && c <= 'z') c -= 32;
        else if (tt == TT_LOWER && c >= 'A' && c <= 'Z') c += 32;
        else if (tt == TT_CAPITALIZE) {
            if (*word_start && c >= 'a' && c <= 'z') c -= 32;
            *word_start = c == ' ' || c == '-' || c == '(' || c == '"';
        }
        buf[o++] = c;
    }
    return o;
}

static void add_word(L_t *L, items_t *I, web_node_t *node, web_node_t *el, const style_t *st, web_node_t *bg,
                     const char *s, int n, int nobreak)
{
    char tmp[512];
    int ws = 1;
    if (st->text_transform && n < (int)sizeof(tmp)) { n = transform(s, n, st->text_transform, tmp, sizeof(tmp), &ws); s = tmp; }
    item_t *x = it_add(I, IT_TEXT);
    if (!x) return;
    x->node = node; x->el = el; x->st = st; x->bg = bg; x->nobreak = nobreak;
    x->off = ltext_add(L->d, s, n);
    x->len = n;
    font_t *f = font_of(st);
    x->w = x->wmin = font_width(f, s, n);
    I->space_before = 0;
}

static void add_space(L_t *L, items_t *I, web_node_t *node, web_node_t *el, const style_t *st, web_node_t *bg, int count, int nobreak)
{
    item_t *x = it_add(I, IT_SPACE);
    if (!x) return;
    char sp[64];
    if (count > 63) count = 63;
    memset(sp, ' ', count);
    x->node = node; x->el = el; x->st = st; x->bg = bg; x->nobreak = nobreak;
    x->off = ltext_add(L->d, sp, count);
    x->len = count;
    x->w = font_width(font_of(st), sp, count);
    I->space_before = 1;
}

static void text_items(L_t *L, items_t *I, web_node_t *node, web_node_t *el, const style_t *st, web_node_t *bg,
                       const char *s, int n)
{
    int ws = st->white_space;
    int nowrap = ws == WS_NOWRAP || ws == WS_PRE;
    int collapse = ws == WS_NORMAL || ws == WS_NOWRAP || ws == WS_PRE_LINE;
    const char *p = s, *end = s + n;
    int first = 1;
    while (p < end) {
        if (*p == '\n' && (ws == WS_PRE || ws == WS_PRE_WRAP || ws == WS_PRE_LINE)) {
            if (ws == WS_PRE_LINE) while (I->n && I->it[I->n - 1].kind == IT_SPACE) I->n--;
            item_t *x = it_add(I, IT_BREAK);
            if (x) { x->node = node; x->el = el; x->st = st; }
            I->space_before = 1;
            p++;
            first = 0;
            continue;
        }
        if (ws_char(*p) && *p != '\n' ? 1 : (*p == '\n' && collapse)) {
            const char *q = p;
            while (q < end && ws_char(*q) && !(*q == '\n' && !collapse)) q++;
            if (collapse) {
                if (!I->space_before) add_space(L, I, node, el, st, bg, 1, nowrap && !first);
            } else {
                // preserved spaces (tabs to the next multiple of eight)
                int cnt = 0;
                for (const char *r = p; r < q; r++) cnt += *r == '\t' ? 8 - (cnt % 8) : 1;
                if (ws == WS_PRE) {
                    char sp[64];
                    if (cnt > 63) cnt = 63;
                    memset(sp, ' ', cnt);
                    add_word(L, I, node, el, st, bg, sp, cnt, !first);
                } else add_space(L, I, node, el, st, bg, cnt, 0);
            }
            p = q;
            first = 0;
            continue;
        }
        const char *q = p;
        while (q < end && !ws_char(*q)) q++;
        // long words are split into pieces of at most 400 bytes
        while (p < q) {
            int len = (int)(q - p) > 400 ? 400 : (int)(q - p);
            while (len < (int)(q - p) && len > 0 && ((unsigned char)p[len] & 0xC0) == 0x80) len--;
            add_word(L, I, node, el, st, bg, p, len, (nowrap && !first) || (!I->space_before && I->n && I->it[I->n - 1].kind != IT_BREAK && I->it[I->n - 1].kind != IT_ATOMIC && I->it[I->n - 1].kind != IT_FLOAT && I->it[I->n - 1].kind != IT_ABS));
            p += len;
            first = 0;
        }
    }
}

static const char *marker_text(const style_t *s, int index, char *buf)
{
    switch (s->list_style) {
    case LS_DISC: return "\xE2\x80\xA2";
    case LS_CIRCLE: return "\xE2\x97\xA6";
    case LS_SQUARE: return "\xE2\x96\xAA";
    case LS_NONE: return NULL;
    case LS_LOWER_ALPHA: case LS_UPPER_ALPHA: {
        int n = 0, v = index;
        char t[8];
        while (v > 0 && n < 7) { v--; t[n++] = (char)((s->list_style == LS_LOWER_ALPHA ? 'a' : 'A') + v % 26); v /= 26; }
        for (int i = 0; i < n; i++) buf[i] = t[n - 1 - i];
        buf[n] = '.';
        buf[n + 1] = 0;
        return buf;
    }
    case LS_LOWER_ROMAN: case LS_UPPER_ROMAN: {
        static const struct { int v; const char *s; } r[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"},
            {90, "xc"}, {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
        int v = index, o = 0;
        for (int i = 0; i < 13 && o < 20; i++) while (v >= r[i].v && o < 20) { for (const char *c = r[i].s; *c; c++) buf[o++] = s->list_style == LS_UPPER_ROMAN ? *c - 32 : *c; v -= r[i].v; }
        buf[o++] = '.';
        buf[o] = 0;
        return buf;
    }
    case LS_DECIMAL_ZERO: sprintf(buf, "%02d.", index); return buf;
    default: sprintf(buf, "%d.", index); return buf;
    }
}

static void build_items(L_t *L, items_t *I, web_node_t *container, web_node_t *first, web_node_t *stop, int with_before,
                        int with_after, web_node_t *bg, int depth);

static void pseudo_items(L_t *L, items_t *I, web_node_t *el, const style_t *ps, web_node_t *bg)
{
    if (!ps || !ps->content || !*ps->content) return;
    text_items(L, I, el, el, ps, bg, ps->content, strlen(ps->content));
}

static void element_items(L_t *L, items_t *I, web_node_t *c, web_node_t *bg, int depth)
{
    const style_t *s = c->st;
    if (!s || s->display == D_NONE) return;
    if (out_of_flow(s)) { item_t *x = it_add(I, IT_ABS); if (x) { x->node = x->el = c; x->st = s; } return; }
    if (s->float_) {
        item_t *x = it_add(I, IT_FLOAT);
        if (!x) return;
        x->node = x->el = c; x->st = s;
        if (I->measuring) {
            float mn, mx;
            intrinsic(L, c, &mn, &mx);
            x->w = mx; x->wmin = mn;
        }
        return;
    }
    if (c->tag == T_br) {
        while (I->n && I->it[I->n - 1].kind == IT_SPACE && s->white_space != WS_PRE && s->white_space != WS_PRE_WRAP) I->n--;
        item_t *x = it_add(I, IT_BREAK);
        if (x) { x->node = x->el = c; x->st = s; }
        I->space_before = 1;
        return;
    }
    if (c->tag == T_wbr) return;
    if (s->display == D_INLINE && !is_replaced(c)) {
        int deco = s->bg_color >> 24 || s->border_w[0] || s->border_w[1] || s->border_w[2] || s->border_w[3] || s->has_grad;
        edges_t e;
        get_edges(s, I->avail, &e);
        item_t *o = it_add(I, IT_OPEN);
        if (o) { o->node = o->el = c; o->st = s; o->w = o->wmin = e.m.l + e.bd.l + e.pd.l; o->bg = deco ? c : bg; o->nobreak = !I->space_before && I->n > 1; }
        web_node_t *inner_bg = deco ? c : bg;
        build_items(L, I, c, c->first, NULL, 1, 1, inner_bg, depth + 1);
        item_t *cl = it_add(I, IT_CLOSE);
        if (cl) { cl->node = cl->el = c; cl->st = s; cl->w = cl->wmin = e.m.r + e.bd.r + e.pd.r; cl->bg = deco ? c : bg; cl->nobreak = 1; }
        return;
    }
    // an atomic inline: inline-block, an image, a form control
    item_t *x = it_add(I, IT_ATOMIC);
    if (!x) return;
    x->node = x->el = c; x->st = s; x->bg = bg;
    I->space_before = 0;
    if (I->measuring) {
        float mn, mx;
        intrinsic(L, c, &mn, &mx);
        x->w = mx; x->wmin = mn;
    }
}

static void build_items(L_t *L, items_t *I, web_node_t *container, web_node_t *first, web_node_t *stop, int with_before,
                        int with_after, web_node_t *bg, int depth)
{
    if (depth > 60) return;
    if (with_before && container->type == N_ELEM) pseudo_items(L, I, container, container->st_before, bg);
    for (web_node_t *c = first; c && c != stop; c = c->next) {
        if (c->type == N_TEXT) {
            const style_t *s = c->parent->st;
            if (s) text_items(L, I, c, c->parent, s, bg, c->text, c->text_len);
        } else if (c->type == N_ELEM) element_items(L, I, c, bg, depth);
    }
    if (with_after && container->type == N_ELEM) pseudo_items(L, I, container, container->st_after, bg);
}

// ================================================================ lines

typedef struct {
    web_node_t *owner;          // the box that gets the fragments
    float x0, y0, w;            // the content area (owner coordinates) the lines go in
    bfc_t *bfc; float bx, by;   // the float context and the owner's position in it
    const style_t *st;          // the block's own style (the strut, text-align, text-indent)
    float cbh;
} run_t;

static void item_metrics(item_t *x, const style_t *block)
{
    if (x->kind == IT_ATOMIC) {
        const style_t *s = x->st;
        float top = -x->base, bot = x->h - x->base;
        if (s->vertical_align == VA_MIDDLE) { float xm = block->font_size * 0.27f; top = -xm - x->h / 2; bot = x->h / 2 - xm; }
        else if (s->vertical_align == VA_TEXT_TOP || s->vertical_align == VA_TOP) { font_t *f = font_of(block); top = -font_ascent(f); bot = x->h + top; }
        else if (s->vertical_align == VA_SUB) { top += s->font_size * 0.2f; bot += s->font_size * 0.2f; }
        else if (s->vertical_align == VA_SUPER) { top -= s->font_size * 0.35f; bot -= s->font_size * 0.35f; }
        x->top = top; x->bot = bot;
        return;
    }
    const style_t *s = x->st;
    font_t *f = font_of(s);
    float a = font_ascent(f), dsc = font_descent(f), lh = line_h(s);
    float half = (lh - (a + dsc)) / 2;
    x->top = -(a + half);
    x->bot = dsc + half;
    float shift = 0;
    // sub and super move the text (and the inline boxes around it) off the baseline
    for (const style_t *v = s; v; v = NULL) {
        if (v->vertical_align == VA_SUB) shift = v->font_size * 0.25f;
        else if (v->vertical_align == VA_SUPER) shift = -v->font_size * 0.4f;
        else if (v->has_vert_len) shift = -v->vert_len.px;
    }
    x->top += shift;
    x->bot += shift;
}

// the vertical shift of an inline element's text (sub, super) inherited by the text inside it
static float va_shift(const web_node_t *n, const web_node_t *owner)
{
    float sh = 0;
    for (const web_node_t *p = n; p && p != owner; p = p->parent) {
        if (p->type != N_ELEM || !p->st) continue;
        const style_t *s = p->st;
        if (s->display != D_INLINE) break;
        if (s->vertical_align == VA_SUB) sh += s->font_size * 0.25f;
        else if (s->vertical_align == VA_SUPER) sh -= s->font_size * 0.4f;
    }
    return sh;
}

// lays out an atomic inline at the width available; sets its size and baseline
static void atomic_measure(L_t *L, item_t *x, float avail, float cbh)
{
    web_node_t *n = x->node;
    lin_t in = {avail, cbh, avail, -1, -1, NULL, 0, 0, 0};
    layout_box(L, n, &in);
    float mt = n->m[0], mb = n->m[2];
    x->w = n->m[3] + n->w + n->m[1];
    x->h = mt + n->h + mb;
    // the baseline: the last line's in an inline-block, else the bottom margin edge
    const style_t *s = n->st;
    if (!is_replaced(n) && n->base > 0 && s->overflow == OV_VISIBLE) x->base = mt + n->base;
    else if (n->tag == T_input || n->tag == T_select || n->tag == T_textarea) {
        font_t *f = font_of(s);
        edges_t e;
        get_edges(s, avail, &e);
        x->base = n->tag == T_textarea ? x->h - mb : mt + e.bd.t + e.pd.t + (n->h - v_edges(&e) - font_ascent(f) - font_descent(f)) / 2 + font_ascent(f) + 1;
    } else x->base = x->h - mb;
}

static void place_float(L_t *L, run_t *R, item_t *x, float line_y)
{
    web_node_t *n = x->node;
    lin_t in = {R->w, R->cbh, R->w, -1, -1, NULL, 0, 0, 0};
    layout_box(L, n, &in);
    n->lflags |= LF_FLOAT;
    float mw = n->m[3] + n->w + n->m[1], mh = n->m[0] + n->h + n->m[2];
    float left = R->bx + R->x0, right = left + R->w;
    float y = R->by + line_y;
    if (n->st->clear) y = bfc_clear(R->bfc, n->st->clear, y);
    float fx, fy;
    if (R->bfc) {
        bfc_place(R->bfc, mw, mh, n->st->float_, y, left, right, &fx, &fy);
        bfc_add(R->bfc, fx, fy, mw, mh, n->st->float_);
    } else { fx = n->st->float_ == FL_LEFT ? left : right - mw; fy = y; }
    n->lc = R->owner;
    n->x = fx - R->bx + n->m[3];
    n->y = fy - R->by + n->m[0];
    // painted by the owner, after its blocks
    n->float_next = NULL;
    web_node_t **pp = &R->owner->abs_first;
    (void)pp;
    frag_t *f = frag_add(L->d, R->owner);
    if (f) { f->kind = FR_BOX; f->node = f->el = n; f->x = n->x; f->y = n->y; f->w = n->w; f->h = n->h; f->st = n->st; f->flt = 1; }
}

static web_node_t *abs_cb(web_doc_t *d, web_node_t *n);
static void abs_queue(web_node_t *cb, web_node_t *a);

// lays out the items in lines from y; returns the y after the last line
static float run_lines(L_t *L, run_t *R, items_t *I, float y, float *last_base)
{
    web_doc_t *d = L->d;
    const style_t *bs = R->st;
    font_t *bf = font_of(bs);
    float strut_a = font_ascent(bf), strut_d = font_descent(bf), strut_lh = line_h(bs);
    float strut_half = (strut_lh - (strut_a + strut_d)) / 2;
    float strut_top = -(strut_a + strut_half), strut_bot = strut_d + strut_half;
    int i = 0, first_line = 1;
    // items that start the run: leading spaces go
    while (i < I->n && I->it[i].kind == IT_SPACE && (I->it[i].st->white_space == WS_NORMAL || I->it[i].st->white_space == WS_NOWRAP || I->it[i].st->white_space == WS_PRE_LINE)) i++;
    while (i < I->n) {
        float left = R->x0, right = R->x0 + R->w;
        if (R->bfc) {
            float l = R->bx + left, r = R->bx + right;
            bfc_band(R->bfc, R->by + y, strut_lh, &l, &r);
            left = l - R->bx;
            right = r - R->bx;
        }
        float avail = right - left;
        float indent = first_line ? bs->text_indent : 0;
        float x = indent;
        int start = i, end = i, last_opp = -1, has_content = 0;
        float x_at_opp = 0;
        int forced = 0;
        for (; end < I->n; end++) {
            item_t *it = &I->it[end];
            if (it->kind == IT_BREAK) { forced = 1; break; }
            if (it->kind == IT_FLOAT) {
                // a float goes on this line if it fits, else below it
                float fw;
                if (!(it->node->lflags & LF_FLOAT) || 1) {
                    lin_t in = {R->w, R->cbh, R->w, -1, -1, NULL, 0, 0, 0};
                    layout_box(L, it->node, &in);
                }
                fw = it->node->m[3] + it->node->w + it->node->m[1];
                if (!has_content || x + fw <= avail) {
                    place_float(L, R, it, y);
                    // the line gets narrower
                    float l = R->bx + R->x0, r = R->bx + R->x0 + R->w;
                    if (R->bfc) bfc_band(R->bfc, R->by + y, strut_lh, &l, &r);
                    left = l - R->bx; right = r - R->bx; avail = right - left;
                    it->kind = IT_ABS;      // done: nothing more to place for it
                    it->w = 0;
                    it->node->lflags |= LF_IN_RUN;
                } else { it->w = 0; }
                continue;
            }
            if (it->kind == IT_ABS) { it->x = x; continue; }
            if (it->kind == IT_ATOMIC && !it->h) atomic_measure(L, it, avail > 0 ? avail : R->w, R->cbh);
            int can_break_before = !it->nobreak && end > start &&
                (I->it[end - 1].kind == IT_SPACE || it->kind == IT_ATOMIC || I->it[end - 1].kind == IT_ATOMIC);
            if (can_break_before && it->kind != IT_SPACE && it->kind != IT_CLOSE) { last_opp = end; x_at_opp = x; }
            if ((it->kind == IT_TEXT || it->kind == IT_ATOMIC) && has_content && x + it->w > avail + 0.01f) {
                if (last_opp > start) { end = last_opp; break; }
                // no place to break: a long word (an address, say) too wide for the line is cut; a short one
                // sticks out, as browsers have it (a number in a narrow bubble)
            }
            if (it->kind == IT_TEXT && x + it->w > avail + 0.01f && it->len > 1 && it->st->white_space != WS_PRE &&
                it->st->white_space != WS_NOWRAP && ((it->w > R->w && it->len >= 12) || it->st->word_break)) {
                if (has_content && last_opp > start) { end = last_opp; break; }
                if (!has_content || it->w > R->w) {
                    // split the word where the line ends
                    font_t *f = font_of(it->st);
                    const char *s = d->ltext + it->off, *p = s, *e = s + it->len;
                    float w = 0;
                    const char *cut = s;
                    while (p < e) {
                        const char *q = p;
                        uint32_t cp = utf8_next(&q, e);
                        float cw = font_cp_width(f, cp);
                        if (x + w + cw > avail && p > s) break;
                        w += cw;
                        p = q;
                        cut = p;
                    }
                    if (cut > s && cut < e) {
                        // the rest becomes a new item after this one (copied before the array can move)
                        int cut_len = (int)(cut - s);
                        item_t tail = *it;
                        tail.off = it->off + cut_len;
                        tail.len = it->len - cut_len;
                        tail.w = tail.wmin = font_width(f, d->ltext + tail.off, tail.len);
                        tail.nobreak = 0;
                        if (!it_add(I, IT_TEXT)) break;
                        it = &I->it[end];
                        memmove(&I->it[end + 2], &I->it[end + 1], (I->n - end - 2) * sizeof(item_t));
                        I->it[end + 1] = tail;
                        it->len = cut_len;
                        it->w = w;
                        it->x = x;
                        x += it->w;
                        has_content = 1;
                        end++;
                        break;
                    }
                }
            }
            // a first word that does not fit beside floats: move down past them
            if (!has_content && (it->kind == IT_TEXT || it->kind == IT_ATOMIC) && x + it->w > avail + 0.01f && avail < R->w && R->bfc) {
                float nb = bfc_next_bottom(R->bfc, R->by + y);
                if (nb > R->by + y) { y = nb - R->by; end = -1; break; }
            }
            it->x = x;
            x += it->w;
            if (it->kind == IT_TEXT || it->kind == IT_ATOMIC) has_content = 1;
        }
        (void)x_at_opp;
        if (end == -1) continue;        // try this line again lower down
        // the line is items [start, end); drop the spaces at its end
        int last = end;
        while (last > start && (I->it[last - 1].kind == IT_SPACE) &&
               I->it[last - 1].st->white_space != WS_PRE && I->it[last - 1].st->white_space != WS_PRE_WRAP) last--;
        // a space before the end of an element at the end of the line goes too
        for (int k = last - 1; k >= start; k--) {
            item_t *t = &I->it[k];
            if (t->kind == IT_CLOSE || t->kind == IT_ABS) continue;
            if (t->kind == IT_SPACE && t->st->white_space != WS_PRE && t->st->white_space != WS_PRE_WRAP) { t->dropped = 1; continue; }
            break;
        }
        float used = 0;
        for (int k = start; k < last; k++) if (I->it[k].kind != IT_ABS && I->it[k].kind != IT_FLOAT && !I->it[k].dropped) used = I->it[k].x + I->it[k].w;
        // the line's height
        float top = 0, bot = 0;
        int any = 0;
        for (int k = start; k < last; k++) {
            item_t *it = &I->it[k];
            if (it->kind == IT_ABS || it->kind == IT_FLOAT) continue;
            if (it->kind != IT_ATOMIC) {
                item_metrics(it, bs);
                float sh = it->kind == IT_TEXT || it->kind == IT_SPACE ? va_shift(it->el, R->owner) : 0;
                it->top += sh; it->bot += sh;
            } else item_metrics(it, bs);
            if (it->kind == IT_TEXT || it->kind == IT_ATOMIC || it->kind == IT_SPACE || it->kind == IT_OPEN) {
                if (!any || it->top < top) top = it->top;
                if (!any || it->bot > bot) bot = it->bot;
                any = 1;
            }
        }
        int empty = !has_content && !forced;
        for (int k = start; k < last && !has_content; k++) if (I->it[k].kind == IT_OPEN && I->it[k].w > 0) empty = 0;
        if (!empty || forced) {
            if (strut_top < top || !any) top = any ? (strut_top < top ? strut_top : top) : strut_top;
            if (strut_bot > bot || !any) bot = any ? (strut_bot > bot ? strut_bot : bot) : strut_bot;
        }
        float lh = empty ? 0 : bot - top, base = -top;
        // alignment
        float shift = 0;
        int ta = bs->text_align;
        if (ta == TA_RIGHT || ta == TA_END) shift = avail - used;
        else if (ta == TA_CENTER || ta == TA_WCENTER) shift = (avail - used) / 2;
        if (shift < 0 && ta != TA_RIGHT) shift = 0;
        // fragments: runs of text of one node and style are joined
        frag_t *cur = NULL;
        for (int k = start; k < last; k++) {
            item_t *it = &I->it[k];
            float fx = left + shift + it->x, fy = y + base;
            if (it->kind == IT_ABS) {
                if (it->node->lflags & LF_IN_RUN) continue;       // a float placed above
                web_node_t *n = it->node;
                n->lc = R->owner;
                n->x = fx;
                n->y = y;
                n->lflags |= LF_ABS;
                abs_queue(abs_cb(d, n), n);
                continue;
            }
            if (it->dropped) continue;
            if (it->kind == IT_TEXT || it->kind == IT_SPACE) {
                if (cur && cur->node == it->node && cur->st == it->st && cur->bg == it->bg && cur->off + cur->len == (uint32_t)it->off &&
                    cur->len + it->len < 60000) {
                    cur->len += it->len;
                    cur->w = fx + it->w - cur->x;
                    continue;
                }
                if (it->kind == IT_SPACE && !it->bg) { cur = NULL; continue; }
                font_t *f = font_of(it->st);
                frag_t *fr = frag_add(d, R->owner);
                if (!fr) break;
                fr->kind = FR_TEXT;
                fr->node = it->node; fr->el = it->el; fr->st = it->st; fr->bg = it->bg;
                fr->off = it->off; fr->len = it->len;
                fr->x = fx; fr->w = it->w;
                float sh = va_shift(it->el, R->owner);
                fr->y = fy + sh - font_ascent(f);
                fr->h = font_ascent(f) + font_descent(f);
                fr->base = font_ascent(f);
                cur = fr;
                continue;
            }
            cur = NULL;
            if (it->kind == IT_ATOMIC) {
                web_node_t *n = it->node;
                n->lc = R->owner;
                n->lflags |= LF_INLINE_BOX;
                n->x = fx + n->m[3];
                n->y = fy + it->top + n->m[0];
                frag_t *fr = frag_add(d, R->owner);
                if (!fr) break;
                fr->kind = FR_BOX;
                fr->node = fr->el = n; fr->st = n->st; fr->bg = it->bg;
                fr->x = n->x; fr->y = n->y; fr->w = n->w; fr->h = n->h;
            } else if ((it->kind == IT_OPEN || it->kind == IT_CLOSE) && it->w > 0 && it->bg == it->node) {
                font_t *f = font_of(it->st);
                frag_t *fr = frag_add(d, R->owner);
                if (!fr) break;
                fr->kind = FR_SPACER;
                fr->node = fr->el = it->node; fr->st = it->st; fr->bg = it->node;
                fr->x = fx; fr->w = it->w;
                fr->y = fy - font_ascent(f);
                fr->h = font_ascent(f) + font_descent(f);
                fr->base = font_ascent(f);
                fr->open = it->kind == IT_OPEN;
            }
        }
        if (!empty) *last_base = y + base;
        y += lh;
        first_line = 0;
        i = end;
        if (forced) {
            i++;
            // after a forced break, collapsible spaces at the start of the next line go too
        }
        while (i < I->n && I->it[i].kind == IT_SPACE && I->it[i].st->white_space != WS_PRE && I->it[i].st->white_space != WS_PRE_WRAP) i++;
    }
    return y;
}

// lays out a run of inline children [first, stop) of the owner; returns the y after it
static float layout_run(L_t *L, run_t *R, web_node_t *first, web_node_t *stop, int with_before, int with_after, float y, float *last_base)
{
    items_t I;
    memset(&I, 0, sizeof(I));
    I.avail = R->w;
    I.cbh = R->cbh;
    I.space_before = 1;
    build_items(L, &I, R->owner, first, stop, with_before, with_after, NULL, 0);
    // a run of nothing but collapsible white space makes no line
    int content = 0;
    for (int i = 0; i < I.n; i++) {
        int k = I.it[i].kind;
        if (k == IT_TEXT || k == IT_ATOMIC || k == IT_BREAK || k == IT_FLOAT || k == IT_ABS || (k == IT_OPEN && I.it[i].w > 0) ||
            (k == IT_SPACE && (I.it[i].st->white_space == WS_PRE || I.it[i].st->white_space == WS_PRE_WRAP))) { content = 1; break; }
    }
    if (content) y = run_lines(L, R, &I, y, last_base);
    free(I.it);
    return y;
}

// min-content and max-content of a run
static void run_intrinsic(L_t *L, web_node_t *owner, web_node_t *first, web_node_t *stop, int wb, int wa, float *mn, float *mx)
{
    items_t I;
    memset(&I, 0, sizeof(I));
    I.measuring = 1;
    I.space_before = 1;
    int mark = L->d->nltext;
    build_items(L, &I, owner, first, stop, wb, wa, NULL, 0);
    float line = 0, chunk = 0, best_line = 0, best_chunk = 0, floats = 0;
    const style_t *bs = owner->st;
    if (bs) line = bs->text_indent;
    for (int i = 0; i < I.n; i++) {
        item_t *it = &I.it[i];
        switch (it->kind) {
        case IT_BREAK:
            if (line > best_line) best_line = line;
            line = 0;
            if (chunk > best_chunk) best_chunk = chunk;
            chunk = 0;
            break;
        case IT_SPACE:
            line += it->w;
            if (it->st->white_space == WS_NOWRAP || it->st->white_space == WS_PRE) chunk += it->w;
            else { if (chunk > best_chunk) best_chunk = chunk; chunk = 0; }
            break;
        case IT_FLOAT:
            floats += it->w;
            if (it->wmin > best_chunk) best_chunk = it->wmin;
            break;
        case IT_ABS: break;
        case IT_ATOMIC:
            if (chunk > best_chunk) best_chunk = chunk;
            chunk = 0;
            if (it->wmin > best_chunk) best_chunk = it->wmin;
            line += it->w;
            break;
        default:        // text, open, close
            line += it->w;
            if (it->kind == IT_TEXT && !it->nobreak && i > 0 && I.it[i - 1].kind != IT_OPEN && I.it[i - 1].kind != IT_TEXT) {
                if (chunk > best_chunk) best_chunk = chunk;
                chunk = 0;
            }
            chunk += it->kind == IT_TEXT && it->st->word_break ? 0 : it->wmin;
        }
    }
    // trailing spaces do not count
    if (line > best_line) best_line = line;
    if (chunk > best_chunk) best_chunk = chunk;
    free(I.it);
    L->d->nltext = mark;
    *mx = best_line + floats;
    *mn = best_chunk;
}

// ================================================================ intrinsic widths

typedef struct ent { uint8_t kind; web_node_t *n; } ent_t;     // a child, or the ::before (1) / ::after (2) box
static int entries(web_node_t *n, ent_t **out);

static void intrinsic_content(L_t *L, web_node_t *n, float *mn, float *mx);

// min-content and max-content widths of a box's margin box
static void intrinsic(L_t *L, web_node_t *n, float *mn, float *mx)
{
    if (n->igen == L->gen) { *mn = n->imin; *mx = n->imax; return; }
    const style_t *s = n->st;
    edges_t e;
    get_edges(s, 0, &e);
    float edge = h_edges(&e) + e.m.l + e.m.r;
    float cmn, cmx;
    if (is_replaced(n)) {
        float w, h;
        replaced_size(L, n, 0, -1, &w, &h);
        if (s->width.kind == LK_LEN && s->width.pct && !s->width.px) { cmn = 0; cmx = w; }
        else cmn = cmx = w;
    } else if (s->width.kind == LK_LEN && !s->width.pct) {
        cmn = cmx = s->width.px - (s->box_sizing ? h_edges(&e) : 0);
        if (cmn < 0) cmn = cmx = 0;
    } else {
        if (L->depth > 80) { *mn = *mx = 0; return; }
        L->depth++;
        intrinsic_content(L, n, &cmn, &cmx);
        L->depth--;
    }
    if (s->max_w.kind == LK_LEN && !s->max_w.pct) {
        float m = s->max_w.px - (s->box_sizing ? h_edges(&e) : 0);
        if (cmx > m) cmx = m;
        if (cmn > m) cmn = m;
    }
    if (s->min_w.kind == LK_LEN && !s->min_w.pct) {
        float m = s->min_w.px - (s->box_sizing ? h_edges(&e) : 0);
        if (cmx < m) cmx = m;
        if (cmn < m) cmn = m;
    }
    if (cmn > cmx) cmx = cmn;
    n->imin = *mn = cmn + edge;
    n->imax = *mx = cmx + edge;
    n->igen = L->gen;
}

static int table_grid(L_t *L, web_node_t *t, int measure, float *mn, float *mx);
static int table_has_rows(web_node_t *t);

static void intrinsic_content(L_t *L, web_node_t *n, float *mn, float *mx)
{
    const style_t *s = n->st;
    *mn = *mx = 0;
    if ((s->display == D_TABLE || s->display == D_INLINE_TABLE) && table_has_rows(n)) { table_grid(L, n, 1, mn, mx); return; }
    if (s->display == D_FLEX || s->display == D_INLINE_FLEX) {
        int row = s->flex_dir == FD_ROW || s->flex_dir == FD_ROW_REV;
        int count = 0;
        for (web_node_t *c = n->first; c; c = c->next) {
            float a, b;
            if (c->type == N_TEXT) {
                int ws = 1;
                for (int i = 0; i < c->text_len; i++) if (!ws_char(c->text[i])) { ws = 0; break; }
                if (ws) continue;
                run_intrinsic(L, n, c, c->next, 0, 0, &a, &b);
            } else if (c->type == N_ELEM && c->st && c->st->display != D_NONE && !out_of_flow(c->st)) intrinsic(L, c, &a, &b);
            else continue;
            if (row) {
                *mx += b;
                if (s->flex_wrap) { if (a > *mn) *mn = a; } else *mn += a;
                if (count) { *mx += s->col_gap; if (!s->flex_wrap) *mn += s->col_gap; }
            } else {
                if (a > *mn) *mn = a;
                if (b > *mx) *mx = b;
            }
            count++;
        }
        return;
    }
    ent_t *E;
    int ne = entries(n, &E);
    for (int i = 0; i < ne;) {
        if (E[i].kind == 0 && !inline_level(E[i].n) && E[i].n->type == N_ELEM) {
            web_node_t *c = E[i].n;
            if (c->st && c->st->display != D_NONE && !out_of_flow(c->st)) {
                float a, b;
                intrinsic(L, c, &a, &b);
                // a caption takes the table's width: only its narrowest counts
                if (c->st->display == D_TABLE_CAPTION) b = a;
                if (a > *mn) *mn = a;
                if (b > *mx) *mx = b;
            }
            i++;
            continue;
        }
        if (E[i].kind == 3 || E[i].kind == 4) {
            // a generated block: its text
            const style_t *ps = E[i].kind == 3 ? n->st_before : n->st_after;
            if (ps && ps->content) {
                float w = font_width(font_of(ps), ps->content, strlen(ps->content));
                if (w > *mx) *mx = w;
            }
            i++;
            continue;
        }
        // a run of inline children
        int j = i;
        while (j < ne && E[j].kind != 3 && E[j].kind != 4 && (E[j].kind != 0 || inline_level(E[j].n) || E[j].n->type != N_ELEM)) j++;
        int wb = 0, wa = 0;
        web_node_t *first = NULL, *stop = NULL;
        for (int k = i; k < j; k++) {
            if (E[k].kind == 1) wb = 1;
            else if (E[k].kind == 2) wa = 1;
            else if (!first) first = E[k].n;
        }
        if (first || wb || wa) {
            stop = j < ne && E[j].kind == 0 ? E[j].n : NULL;
            if (!first) first = stop;
            float a, b;
            run_intrinsic(L, n, first, stop, wb, wa, &a, &b);
            if (a > *mn) *mn = a;
            if (b > *mx) *mx = b;
        }
        i = j;
    }
    free(E);
    if (s->display == D_LIST_ITEM) { /* markers sit outside */ }
}

// ================================================================ the children of a block, in order

// kinds: 0 a child, 1 ::before, 2 ::after
static int entries(web_node_t *n, ent_t **out)
{
    int cnt = 2;
    for (web_node_t *c = n->first; c; c = c->next) cnt++;
    ent_t *E = malloc(cnt * sizeof(ent_t));
    int k = 0;
    if (!E) { *out = NULL; return 0; }
    if (n->st_before) { E[k].kind = 1; E[k].n = n; k++; }
    for (web_node_t *c = n->first; c; c = c->next) {
        if (c->type == N_TEXT || (c->type == N_ELEM && c->st && c->st->display != D_NONE)) { E[k].kind = 0; E[k].n = c; k++; }
    }
    if (n->st_after) { E[k].kind = 2; E[k].n = n; k++; }
    // generated boxes that are blocks stand on their own
    for (int i = 0; i < k; i++) {
        if (E[i].kind == 0) continue;
        const style_t *ps = E[i].kind == 1 ? n->st_before : n->st_after;
        if (block_display(ps->display) || ps->clear) E[i].kind = E[i].kind == 1 ? 3 : 4;
    }
    *out = E;
    return k;
}

// ================================================================ absolutely positioned boxes

static web_node_t *abs_cb(web_doc_t *d, web_node_t *n)
{
    if (n->st->position == P_FIXED) return d->html;
    for (web_node_t *p = n->parent; p && p->type == N_ELEM; p = p->parent) {
        if (!p->st) continue;
        if (p->st->position != P_STATIC && (block_display(p->st->display) || p->st->display == D_INLINE_BLOCK ||
                                            p->st->display == D_INLINE_FLEX || p->st->display == D_INLINE_TABLE || is_replaced(p)))
            return p;
        if (p == d->html) return p;
    }
    return d->html;
}

static void abs_queue(web_node_t *cb, web_node_t *a)
{
    for (web_node_t *x = cb->abs_first; x; x = x->abs_next) if (x == a) return;
    a->abs_next = NULL;
    web_node_t **pp = &cb->abs_first;
    while (*pp) pp = &(*pp)->abs_next;
    *pp = a;
}

// a box's position relative to an ancestor box (following the layout containers)
static int offset_to(web_node_t *n, web_node_t *anc, float *x, float *y)
{
    float ox = 0, oy = 0;
    for (int guard = 0; n && n != anc && guard < 200; guard++) {
        if (!n->lc) return 0;
        ox += n->x; oy += n->y;
        n = n->lc;
    }
    if (n != anc) return 0;
    *x = ox; *y = oy;
    return 1;
}

static void extent(web_doc_t *d, web_node_t *n, float ox, float oy, float *maxx, float *maxy, int depth);

// a box that clips what it holds: how far that goes (its scroll size), and its scroll position kept in it
static void scroll_box(web_doc_t *d, web_node_t *n, const edges_t *e)
{
    n->lflags |= LF_SCROLL;
    float mx = n->w - e->bd.r, my = n->h - e->bd.b;
    for (int32_t f = n->frag_first; f >= 0; f = d->frags[f].next) {
        frag_t *fr = &d->frags[f];
        if (fr->x + fr->w + e->pd.r > mx) mx = fr->x + fr->w + e->pd.r;
        if (fr->y + fr->h + e->pd.b > my) my = fr->y + fr->h + e->pd.b;
        if (fr->kind == FR_BOX) extent(d, fr->node, 0, 0, &mx, &my, 1);
    }
    for (web_node_t *c = n->first; c; c = dom_next(c, n)) {
        if (c->type != N_ELEM || !(c->lflags & LF_BOX) || c->lc != n || (c->lflags & LF_IN_RUN)) continue;
        float cx = 0, cy = 0;
        extent(d, c, 0, 0, &cx, &cy, 1);
        if (cx + c->m[1] + e->pd.r > mx) mx = cx + c->m[1] + e->pd.r;
        if (cy + c->m[2] + e->pd.b > my) my = cy + c->m[2] + e->pd.b;
    }
    n->scw = mx + e->bd.r;
    n->sch = my + e->bd.b;
    // what can be scrolled to
    float xm = n->scw - n->w, ym = n->sch - n->h;
    if (n->sx > xm) n->sx = xm > 0 ? xm : 0;
    if (n->sy > ym) n->sy = ym > 0 ? ym : 0;
    if (n->sx < 0) n->sx = 0;
    if (n->sy < 0) n->sy = 0;
}

typedef struct { web_node_t *n; lin_t in; } abs_rec_t;

static void abs_keep(web_doc_t *d, web_node_t *a, const lin_t *in)
{
    if (d->nabsr == d->cap_absr) {
        int nc = d->cap_absr ? d->cap_absr * 2 : 32;
        abs_rec_t *r = realloc(d->absr, nc * sizeof(abs_rec_t));
        if (!r) return;
        d->absr = r;
        d->cap_absr = nc;
    }
    abs_rec_t *r = (abs_rec_t *)d->absr + d->nabsr++;
    r->n = a;
    r->in = *in;
}

static const lin_t *abs_in(web_doc_t *d, web_node_t *a)
{
    for (int i = d->nabsr - 1; i >= 0; i--) if (((abs_rec_t *)d->absr)[i].n == a) return &((abs_rec_t *)d->absr)[i].in;
    return NULL;
}

static void layout_abs(L_t *L, web_node_t *cb)
{
    web_doc_t *d = L->d;
    float pbw, pbh, ox, oy;
    edges_t ce;
    get_edges(cb->st, 0, &ce);
    if (cb == d->html) { pbw = L->vw; pbh = L->vh; ox = -cb->x; oy = -cb->y; }
    else { pbw = cb->w - ce.bd.l - ce.bd.r; pbh = cb->h - ce.bd.t - ce.bd.b; ox = ce.bd.l; oy = ce.bd.t; }
    for (web_node_t *a = cb->abs_first; a; a = a->abs_next) {
        const style_t *s = a->st;
        // where it would have been in the flow
        float sx = 0, sy = 0;
        if (a->lc && a->lc != cb) {
            float lx, ly;
            if (offset_to(a->lc, cb, &lx, &ly)) { sx = lx + a->x; sy = ly + a->y; }
            else { sx = ox; sy = oy; }
        } else { sx = a->x; sy = a->y; }
        edges_t e;
        get_edges(s, pbw, &e);
        int has_l = s->inset[3].kind == LK_LEN, has_r = s->inset[1].kind == LK_LEN;
        int has_t = s->inset[0].kind == LK_LEN, has_b = s->inset[2].kind == LK_LEN;
        float l = has_l ? lpx(s->inset[3], pbw) : 0, r = has_r ? lpx(s->inset[1], pbw) : 0;
        float t = has_t ? lpx(s->inset[0], pbh) : 0, b = has_b ? lpx(s->inset[2], pbh) : 0;
        lin_t in = {pbw, pbh, -1, -1, -1, NULL, 0, 0, 0};
        if (s->width.kind != LK_LEN && !is_replaced(a)) {
            if (has_l && has_r) in.force_w = pbw - l - r - e.m.l - e.m.r;
            else in.avail = pbw - (has_l ? l : 0) - (has_r ? r : 0);
            if (in.force_w < 0 && has_l && has_r) in.force_w = 0;
        }
        if (s->height.kind != LK_LEN && has_t && has_b && !is_replaced(a)) {
            in.force_h = pbh - t - b - e.m.t - e.m.b;
            if (in.force_h < 0) in.force_h = 0;
        }
        abs_keep(d, a, &in);
        layout_box(L, a, &in);
        a->lflags |= LF_ABS;
        // auto margins centre it when both sides are set
        float ml = a->m[3], mr = a->m[1];
        if (has_l && has_r && e.auto_l && e.auto_r) { float fr = pbw - l - r - a->w; if (fr > 0) ml = fr / 2; }
        if (has_l) a->x = ox + l + ml;
        else if (has_r) a->x = ox + pbw - r - mr - a->w;
        else a->x = sx + (cb == d->html ? 0 : 0) + ml * 0;
        float mt = a->m[0], mb = a->m[2];
        if (has_t && has_b && e.auto_t && e.auto_b) { float fr = pbh - t - b - a->h; if (fr > 0) mt = fr / 2; }
        if (has_t) a->y = oy + t + mt;
        else if (has_b) a->y = oy + pbh - b - mb - a->h;
        else a->y = sy + mt;
        a->lc = cb;
    }
}

// ================================================================ flexbox

typedef struct {
    web_node_t *n;              // the element, or a text node (an anonymous item)
    edges_t e;
    float basis, hypo, target, minm, maxm, cross, outer_main_extra, outer_cross_extra;
    float grow, shrink;
    int frozen, line;
    int32_t f0, f1;             // a text item's fragments
    float pos_main, pos_cross;
    float base;
} fitem_t;

static int fitem_cmp(const void *a, const void *b)
{
    const fitem_t *x = a, *y = b;
    int ox = x->n->type == N_ELEM ? x->n->st->order : 0, oy = y->n->type == N_ELEM ? y->n->st->order : 0;
    return ox < oy ? -1 : ox > oy;
}

static float text_item_layout(L_t *L, web_node_t *owner, web_node_t *t, float w, float cbh)
{
    run_t R = {owner, 0, 0, w, NULL, 0, 0, owner->st, cbh};
    float lb = 0;
    return layout_run(L, &R, t, t->next, 0, 0, 0, &lb);
}

static void shift_frags(web_doc_t *d, int32_t f0, int32_t f1, float dx, float dy)
{
    for (int32_t i = f0; i < f1 && i < d->nfrags; i++) {
        d->frags[i].x += dx;
        d->frags[i].y += dy;
        if (d->frags[i].kind == FR_BOX) { d->frags[i].node->x += dx; d->frags[i].node->y += dy; }
    }
}

// lays out a flex container's items in its content box at (cx, cy) of width cw (height ch, or < 0)
static float layout_flex(L_t *L, web_node_t *n, float cw, float ch, float cx, float cy, float *last_base)
{
    web_doc_t *d = L->d;
    const style_t *s = n->st;
    int row = s->flex_dir == FD_ROW || s->flex_dir == FD_ROW_REV;
    int rev = s->flex_dir == FD_ROW_REV || s->flex_dir == FD_COL_REV;
    float gap_main = row ? s->col_gap : s->row_gap, gap_cross = row ? s->row_gap : s->col_gap;
    int cnt = 0;
    for (web_node_t *c = n->first; c; c = c->next) cnt++;
    fitem_t *it = calloc(cnt + 1, sizeof(fitem_t));
    if (!it) return 0;
    int ni = 0;
    for (web_node_t *c = n->first; c; c = c->next) {
        if (c->type == N_TEXT) {
            int ws = 1;
            for (int i = 0; i < c->text_len; i++) if (!ws_char(c->text[i])) { ws = 0; break; }
            if (ws) continue;
        } else if (c->type != N_ELEM || !c->st || c->st->display == D_NONE) continue;
        else if (out_of_flow(c->st)) {
            c->lc = n; c->x = cx; c->y = cy;
            c->lflags |= LF_ABS;
            abs_queue(abs_cb(d, c), c);
            continue;
        }
        it[ni++].n = c;
    }
    web_sort(it, ni, sizeof(fitem_t), fitem_cmp);
    if (rev) for (int i = 0; i < ni / 2; i++) { fitem_t t = it[i]; it[i] = it[ni - 1 - i]; it[ni - 1 - i] = t; }
    float main_size = row ? cw : ch;     // < 0: not known (a column with no height)
    // the base sizes
    for (int i = 0; i < ni; i++) {
        fitem_t *f = &it[i];
        web_node_t *c = f->n;
        if (c->type == N_TEXT) {
            float a, b;
            run_intrinsic(L, n, c, c->next, 0, 0, &a, &b);
            f->grow = 0; f->shrink = 1;
            if (row) { f->basis = b; f->minm = a; }
            else {
                int32_t mark = d->nfrags, last = n->frag_last;
                f->basis = text_item_layout(L, n, c, cw, ch);
                // that was to measure: the fragments go again
                d->nfrags = mark;
                n->frag_last = last;
                if (last >= 0) d->frags[last].next = -1; else n->frag_first = -1;
                f->minm = 0;
            }
            f->maxm = INF;
            f->hypo = f->basis;
            continue;
        }
        const style_t *cs = c->st;
        get_edges(cs, cw, &f->e);
        f->grow = cs->flex_grow;
        f->shrink = cs->flex_shrink;
        float pad_main = row ? h_edges(&f->e) : v_edges(&f->e);
        f->outer_main_extra = row ? f->e.m.l + f->e.m.r : f->e.m.t + f->e.m.b;
        len_t msz = row ? cs->width : cs->height;
        float mref = row ? cw : ch;
        if (cs->flex_basis.kind == LK_LEN && (!cs->flex_basis.pct || mref >= 0)) {
            f->basis = lpx(cs->flex_basis, mref);
            if (cs->box_sizing) f->basis -= pad_main;
        } else if (msz.kind == LK_LEN && (!msz.pct || mref >= 0)) {
            f->basis = lpx(msz, mref);
            if (cs->box_sizing) f->basis -= pad_main;
        } else if (row) {
            float a, b;
            intrinsic(L, c, &a, &b);
            f->basis = b - f->outer_main_extra - pad_main;
        } else {
            lin_t in = {cw, -1, -1, -1, -1, NULL, 0, 0, 1};
            if (cs->width.kind != LK_LEN && (cs->align_self == JC_STRETCH || (cs->align_self == JC_AUTO && s->align_items == JC_STRETCH)))
                in.force_w = cw - f->e.m.l - f->e.m.r;
            else in.avail = cw;
            layout_box(L, c, &in);
            f->basis = c->h - pad_main;
        }
        if (f->basis < 0) f->basis = 0;
        // min and max: an automatic minimum keeps the content from being squeezed below its min-content
        len_t mn = row ? cs->min_w : cs->min_h, mx = row ? cs->max_w : cs->max_h;
        f->minm = mn.kind == LK_LEN ? lpx(mn, mref) - (cs->box_sizing ? pad_main : 0) : 0;
        if (row && (mn.kind != LK_LEN || (!mn.px && !mn.pct)) && cs->overflow == OV_VISIBLE && !is_replaced(c)) {
            float a, b;
            intrinsic(L, c, &a, &b);
            float auto_min = a - f->outer_main_extra - pad_main;
            if (msz.kind == LK_LEN && !msz.pct) { float spec = msz.px - (cs->box_sizing ? pad_main : 0); if (spec < auto_min) auto_min = spec; }
            if (auto_min > f->minm) f->minm = auto_min;
        }
        f->maxm = mx.kind == LK_LEN && (!mx.pct || mref >= 0) ? lpx(mx, mref) - (cs->box_sizing ? pad_main : 0) : INF;
        if (f->minm < 0) f->minm = 0;
        f->hypo = f->basis < f->minm ? f->minm : f->basis > f->maxm ? f->maxm : f->basis;
        f->outer_main_extra += pad_main;
    }
    // lines
    int nlines = 0;
    int line_start[64], line_end[64];
    {
        int i = 0;
        while (i < ni && nlines < 64) {
            int j = i;
            float used = 0;
            while (j < ni) {
                float o = it[j].hypo + it[j].outer_main_extra + (j > i ? gap_main : 0);
                if (s->flex_wrap && main_size >= 0 && j > i && used + o > main_size + 0.01f) break;
                used += o;
                j++;
            }
            line_start[nlines] = i;
            line_end[nlines] = j;
            nlines++;
            i = j;
        }
        if (i < ni && nlines) line_end[nlines - 1] = ni;
    }
    float cross_pos = 0, total_main = 0;
    for (int ln = 0; ln < nlines; ln++) {
        int a = line_start[ln], b = line_end[ln];
        // flexing
        for (int i = a; i < b; i++) { it[i].target = it[i].hypo; it[i].frozen = 0; }
        if (main_size >= 0) {
            for (int pass = 0; pass < 4; pass++) {
                float free_ = main_size;
                float tg = 0, ts = 0;
                for (int i = a; i < b; i++) {
                    free_ -= (it[i].frozen ? it[i].target : it[i].basis) + it[i].outer_main_extra + (i > a ? gap_main : 0);
                    if (!it[i].frozen) { tg += it[i].grow; ts += it[i].shrink * it[i].basis; }
                }
                int clamped = 0;
                for (int i = a; i < b; i++) {
                    fitem_t *f = &it[i];
                    if (f->frozen) continue;
                    float t = f->basis;
                    if (free_ > 0 && tg > 0) t = f->basis + free_ * f->grow / (tg < 1 ? 1 : tg) * (tg < 1 ? tg / (tg > 0 ? tg : 1) : 1);
                    else if (free_ < 0 && ts > 0) t = f->basis + free_ * f->shrink * f->basis / ts;
                    else t = f->hypo;
                    if (t < f->minm) { t = f->minm; f->frozen = 1; clamped = 1; }
                    if (t > f->maxm) { t = f->maxm; f->frozen = 1; clamped = 1; }
                    f->target = t;
                }
                if (!clamped) break;
            }
        }
        // each item at its size: now its cross size is known
        float lc_ = 0;
        for (int i = a; i < b; i++) {
            fitem_t *f = &it[i];
            web_node_t *c = f->n;
            f->f0 = d->nfrags;
            if (c->type == N_TEXT) {
                if (row) f->cross = text_item_layout(L, n, c, f->target, ch);
                else { text_item_layout(L, n, c, cw, ch); f->cross = 0; }
                f->f1 = d->nfrags;
                if (!row) {
                    // its width: the widest line
                    float w = 0;
                    for (int32_t k = f->f0; k < f->f1; k++) if (d->frags[k].x + d->frags[k].w > w) w = d->frags[k].x + d->frags[k].w;
                    f->cross = w;
                }
            } else {
                const style_t *cs = c->st;
                int al = cs->align_self == JC_AUTO ? s->align_items : cs->align_self;
                lin_t in = {cw, ch, -1, -1, -1, NULL, 0, 0, 1};
                if (row) {
                    in.force_w = f->target + h_edges(&f->e);
                    // stretched to a known line height
                    if (al == JC_STRETCH && cs->height.kind != LK_LEN && ch >= 0 && !s->flex_wrap) in.force_h = ch - f->e.m.t - f->e.m.b;
                } else {
                    in.force_h = f->target + v_edges(&f->e);
                    if (cs->width.kind != LK_LEN && al == JC_STRETCH) in.force_w = cw - f->e.m.l - f->e.m.r;
                    else in.avail = cw;
                }
                layout_box(L, c, &in);
                f->cross = row ? c->h + f->e.m.t + f->e.m.b : c->w + f->e.m.l + f->e.m.r;
                f->base = c->base > 0 ? c->base : c->h;
                f->f1 = d->nfrags;
            }
            if (f->cross > lc_) lc_ = f->cross;
        }
        if (nlines == 1) {
            float cs_ = row ? ch : cw;
            if (cs_ >= 0) lc_ = cs_;
        }
        // stretch (rows: the items' height grows to the line)
        for (int i = a; i < b && row; i++) {
            fitem_t *f = &it[i];
            if (f->n->type != N_ELEM) continue;
            const style_t *cs = f->n->st;
            int al = cs->align_self == JC_AUTO ? s->align_items : cs->align_self;
            if (al == JC_STRETCH && cs->height.kind != LK_LEN && !f->e.auto_t && !f->e.auto_b) {
                float h = lc_ - f->e.m.t - f->e.m.b;
                float maxh = cs->max_h.kind == LK_LEN ? lpx(cs->max_h, ch) : INF;
                if (h > maxh) h = maxh;
                if (h > f->n->h) {
                    // the box grows; content in it that is centred or at the end is not moved again
                    f->n->h = h;
                }
                f->cross = f->n->h + f->e.m.t + f->e.m.b;
            }
        }
        // main axis positions
        float used_main = 0;
        int autos = 0;
        for (int i = a; i < b; i++) {
            used_main += it[i].target + it[i].outer_main_extra + (i > a ? gap_main : 0);
            if (it[i].n->type == N_ELEM) autos += row ? it[i].e.auto_l + it[i].e.auto_r : it[i].e.auto_t + it[i].e.auto_b;
        }
        float msz = main_size >= 0 ? main_size : used_main;
        float free_ = msz - used_main, start = 0, between = 0;
        int cnt_ = b - a;
        int jc = s->justify;
        if (rev) { if (jc == JC_START) jc = JC_END; else if (jc == JC_END) jc = JC_START; }
        if (autos && free_ > 0) { /* auto margins take the space */ }
        else if (jc == JC_END) start = free_;
        else if (jc == JC_CENTER) start = free_ / 2;
        else if (jc == JC_BETWEEN && cnt_ > 1 && free_ > 0) between = free_ / (cnt_ - 1);
        else if (jc == JC_AROUND && free_ > 0) { between = free_ / cnt_; start = between / 2; }
        else if (jc == JC_EVENLY && free_ > 0) { between = free_ / (cnt_ + 1); start = between; }
        if (free_ < 0 && jc == JC_CENTER) start = free_ / 2;
        float per_auto = autos && free_ > 0 ? free_ / autos : 0;
        float pos = start;
        for (int i = a; i < b; i++) {
            fitem_t *f = &it[i];
            if (f->n->type == N_ELEM) pos += (row ? (f->e.auto_l ? per_auto : 0) : (f->e.auto_t ? per_auto : 0));
            f->pos_main = pos + (f->n->type == N_ELEM ? (row ? f->e.m.l : f->e.m.t) : 0);
            pos += f->target + f->outer_main_extra + gap_main + between;
            if (f->n->type == N_ELEM) pos += (row ? (f->e.auto_r ? per_auto : 0) : (f->e.auto_b ? per_auto : 0));
            // cross position
            int al = f->n->type == N_ELEM ? (f->n->st->align_self == JC_AUTO ? s->align_items : f->n->st->align_self) : s->align_items;
            float cfree = lc_ - f->cross, off = 0;
            if (f->n->type == N_ELEM && (row ? f->e.auto_t : f->e.auto_l)) off = cfree > 0 ? cfree / ((row ? f->e.auto_t + f->e.auto_b : f->e.auto_l + f->e.auto_r)) : 0;
            else if (al == JC_END) off = cfree;
            else if (al == JC_CENTER) off = cfree / 2;
            f->pos_cross = cross_pos + off + (f->n->type == N_ELEM ? (row ? f->e.m.t : f->e.m.l) : 0);
        }
        if (used_main > total_main) total_main = used_main;
        cross_pos += lc_ + gap_cross;
    }
    float cross_total = cross_pos - (nlines ? gap_cross : 0);
    // align-content for several lines in a known cross size
    float ccs = row ? ch : cw;
    if (nlines > 1 && ccs > cross_total) {
        float extra = ccs - cross_total, add = 0, step = 0;
        int ac = s->align_content;
        if (ac == JC_CENTER) add = extra / 2;
        else if (ac == JC_END) add = extra;
        else if (ac == JC_BETWEEN) step = extra / (nlines - 1);
        else if (ac == JC_AROUND) { step = extra / nlines; add = step / 2; }
        else if (ac == JC_STRETCH) step = extra / nlines;
        for (int ln = 0; ln < nlines; ln++)
            for (int i = line_start[ln]; i < line_end[ln]; i++) it[i].pos_cross += add + step * ln;
    }
    // to the items' boxes
    for (int i = 0; i < ni; i++) {
        fitem_t *f = &it[i];
        float x = row ? f->pos_main : f->pos_cross, y = row ? f->pos_cross : f->pos_main;
        if (f->n->type == N_TEXT) shift_frags(d, f->f0, f->f1, cx + x, cy + y);
        else {
            web_node_t *c = f->n;
            c->lc = n;
            c->x = cx + x;
            c->y = cy + y;
            if (c->st->position == P_RELATIVE) {
                edges_t e;
                get_edges(c->st, cw, &e);
                if (c->st->inset[3].kind == LK_LEN) c->x += lpx(c->st->inset[3], cw);
                else if (c->st->inset[1].kind == LK_LEN) c->x -= lpx(c->st->inset[1], cw);
                if (c->st->inset[0].kind == LK_LEN) c->y += lpx(c->st->inset[0], ch);
                else if (c->st->inset[2].kind == LK_LEN) c->y -= lpx(c->st->inset[2], ch);
            }
            if (i == 0 || (row && !*last_base)) *last_base = cy + y + (c->base > 0 ? c->base : c->h);
        }
    }
    free(it);
    return row ? cross_total : total_main;
}

// ================================================================ tables

typedef struct { web_node_t *cell; int row, col, rs, cs; float mn, mx; } tcell_t;

typedef struct {
    tcell_t *c; int nc;
    web_node_t *rows[512]; int nrows;
    int ncols;
    float colmin[128], colmax[128], colpct[128], colw[128];
    web_node_t *caption;
} tgrid_t;

static int row_group(int d) { return d == D_TABLE_ROW_GROUP || d == D_TABLE_HEADER_GROUP || d == D_TABLE_FOOTER_GROUP; }

static void grid_rows(tgrid_t *G, web_node_t *t)
{
    // header groups first, then the bodies and rows, then the footers
    for (int pass = 0; pass < 3; pass++)
        for (web_node_t *c = t->first; c; c = c->next) {
            if (c->type != N_ELEM || !c->st || c->st->display == D_NONE) continue;
            int dd = c->st->display;
            if (dd == D_TABLE_CAPTION) { if (!pass && !G->caption) G->caption = c; continue; }
            int which = dd == D_TABLE_HEADER_GROUP ? 0 : dd == D_TABLE_FOOTER_GROUP ? 2 : 1;
            if (which != pass) continue;
            if (row_group(dd)) {
                for (web_node_t *r = c->first; r; r = r->next)
                    if (r->type == N_ELEM && r->st && r->st->display == D_TABLE_ROW && G->nrows < 512) G->rows[G->nrows++] = r;
            } else if (dd == D_TABLE_ROW && G->nrows < 512) G->rows[G->nrows++] = c;
        }
}

static int table_grid_build(L_t *L, web_node_t *t, tgrid_t *G)
{
    memset(G, 0, sizeof(*G));
    grid_rows(G, t);
    int cap = 64;
    G->c = malloc(cap * sizeof(tcell_t));
    if (!G->c) return 0;
    // which slots rowspans already took: a count per column
    int span_left[128];
    memset(span_left, 0, sizeof(span_left));
    for (int r = 0; r < G->nrows; r++) {
        int col = 0;
        for (web_node_t *c = G->rows[r]->first; c; c = c->next) {
            if (c->type != N_ELEM || !c->st || c->st->display != D_TABLE_CELL) continue;
            while (col < 128 && span_left[col] > 0) col++;
            if (col >= 128) break;
            const char *a = dom_attr(c, "colspan"), *b = dom_attr(c, "rowspan");
            int cs = a ? atoi(a) : 1, rs = b ? atoi(b) : 1;
            if (cs < 1) cs = 1;
            if (cs > 64) cs = 64;
            if (rs < 1) rs = rs == 0 ? G->nrows - r : 1;
            if (r + rs > G->nrows) rs = G->nrows - r;
            if (col + cs > 128) cs = 128 - col;
            if (G->nc == cap) { cap *= 2; tcell_t *nc = realloc(G->c, cap * sizeof(tcell_t)); if (!nc) break; G->c = nc; }
            tcell_t *tc = &G->c[G->nc++];
            tc->cell = c; tc->row = r; tc->col = col; tc->rs = rs; tc->cs = cs;
            intrinsic(L, c, &tc->mn, &tc->mx);
            for (int k = 0; k < cs; k++) if (rs > 1) span_left[col + k] = rs;
            col += cs;
            if (col > G->ncols) G->ncols = col;
        }
        for (int k = 0; k < 128; k++) if (span_left[k] > 0) span_left[k]--;
    }
    // column widths from single-column cells, then the spanning ones
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < G->nc; i++) {
            tcell_t *tc = &G->c[i];
            const style_t *cs = tc->cell->st;
            if ((tc->cs == 1) != (pass == 0)) continue;
            float mn = tc->mn, mx = tc->mx;
            if (cs->width.kind == LK_LEN && cs->width.pct && tc->cs == 1 && cs->width.pct > G->colpct[tc->col]) G->colpct[tc->col] = cs->width.pct;
            if (tc->cs == 1) {
                if (mn > G->colmin[tc->col]) G->colmin[tc->col] = mn;
                if (mx > G->colmax[tc->col]) G->colmax[tc->col] = mx;
            } else {
                float smn = 0, smx = 0;
                for (int k = 0; k < tc->cs; k++) { smn += G->colmin[tc->col + k]; smx += G->colmax[tc->col + k]; }
                if (mn > smn) for (int k = 0; k < tc->cs; k++) G->colmin[tc->col + k] += (mn - smn) / tc->cs;
                if (mx > smx) for (int k = 0; k < tc->cs; k++) G->colmax[tc->col + k] += (mx - smx) / tc->cs;
            }
        }
    for (int k = 0; k < G->ncols; k++) if (G->colmax[k] < G->colmin[k]) G->colmax[k] = G->colmin[k];
    return 1;
}

// collapsed borders: the cells overlap by their border (so a shared border is drawn once)
static float spacing_of(const style_t *s) { return s->collapse ? -1 : s->border_spacing; }

static int table_has_rows(web_node_t *t)
{
    for (web_node_t *c = t->first; c; c = c->next) {
        if (c->type != N_ELEM || !c->st) continue;
        int dd = c->st->display;
        if (dd == D_TABLE_ROW) return 1;
        if (row_group(dd)) for (web_node_t *r = c->first; r; r = r->next) if (r->type == N_ELEM && r->st && r->st->display == D_TABLE_ROW) return 1;
    }
    return 0;
}

// measure: the table's content min/max widths
static int table_grid(L_t *L, web_node_t *t, int measure, float *mn, float *mx)
{
    tgrid_t *G = malloc(sizeof(tgrid_t));
    if (!G) return 0;
    table_grid_build(L, t, G);
    float sp = spacing_of(t->st);
    float a = sp * (G->ncols + 1), b = a;
    for (int k = 0; k < G->ncols; k++) { a += G->colmin[k]; b += G->colmax[k]; }
    if (G->caption) { float cm, cx; intrinsic(L, G->caption, &cm, &cx); if (cm > a) a = cm; }
    *mn = a; *mx = b;
    (void)measure;
    free(G->c);
    free(G);
    return 1;
}

// lays the table out in its content box (cw wide, or shrink to fit when auto); returns the content height
static float layout_table(L_t *L, web_node_t *t, float *pcw, int auto_w, float cx, float cy, float cbh)
{
    tgrid_t *G = malloc(sizeof(tgrid_t));
    if (!G) return 0;
    table_grid_build(L, t, G);
    const style_t *s = t->st;
    float sp = spacing_of(s);
    float cw = *pcw;
    float smin = 0, smax = 0;
    for (int k = 0; k < G->ncols; k++) { smin += G->colmin[k]; smax += G->colmax[k]; }
    float avail = cw - sp * (G->ncols + 1);
    if (avail < 0) avail = 0;
    float target = auto_w ? (smax < avail ? smax : avail) : avail;
    if (target < smin) target = smin;
    // percentage columns first
    float pct_used = 0;
    int pct_cols = 0;
    for (int k = 0; k < G->ncols; k++) if (G->colpct[k] > 0) { G->colw[k] = G->colpct[k] * avail / 100; if (G->colw[k] < G->colmin[k]) G->colw[k] = G->colmin[k]; pct_used += G->colw[k]; pct_cols++; }
    float rest = target - pct_used, rmin = 0, rmax = 0;
    for (int k = 0; k < G->ncols; k++) if (!(G->colpct[k] > 0)) { rmin += G->colmin[k]; rmax += G->colmax[k]; }
    if (pct_cols && auto_w && pct_used + rmax < target) { target = pct_used + rmax; rest = rmax; }
    if (rest < rmin) rest = rmin;
    for (int k = 0; k < G->ncols; k++) {
        if (G->colpct[k] > 0) continue;
        if (rest >= rmax) G->colw[k] = G->colmax[k] + (rmax > 0 ? (rest - rmax) * G->colmax[k] / rmax : (rest - rmax) / (G->ncols - pct_cols));
        else G->colw[k] = G->colmin[k] + (rmax > rmin ? (rest - rmin) * (G->colmax[k] - G->colmin[k]) / (rmax - rmin) : 0);
    }
    float tw = sp * (G->ncols + 1);
    for (int k = 0; k < G->ncols; k++) tw += G->colw[k];
    if (auto_w || tw > cw) *pcw = tw;
    float y = cy;
    // the caption above
    if (G->caption) {
        web_node_t *c = G->caption;
        lin_t in = {*pcw, -1, -1, -1, -1, NULL, 0, 0, 0};
        layout_box(L, c, &in);
        c->lc = t;
        c->x = cx + c->m[3];
        c->y = y + c->m[0];
        y += c->m[0] + c->h + c->m[2];
    }
    // cells: laid out at their width, rows as tall as their tallest cell
    float rowh[512], rowy[512];
    memset(rowh, 0, sizeof(rowh));
    for (int r = 0; r < G->nrows; r++) {
        const style_t *rs = G->rows[r]->st;
        if (rs && rs->height.kind == LK_LEN && !rs->height.pct) rowh[r] = rs->height.px;
    }
    for (int i = 0; i < G->nc; i++) {
        tcell_t *tc = &G->c[i];
        float w = sp * (tc->cs - 1);
        for (int k = 0; k < tc->cs; k++) w += G->colw[tc->col + k];
        lin_t in = {w, -1, -1, w, -1, NULL, 0, 0, 1};
        layout_box(L, tc->cell, &in);
        if (tc->rs == 1 && tc->cell->h > rowh[tc->row]) rowh[tc->row] = tc->cell->h;
    }
    for (int i = 0; i < G->nc; i++) {
        tcell_t *tc = &G->c[i];
        if (tc->rs < 2) continue;
        float h = sp * (tc->rs - 1);
        for (int k = 0; k < tc->rs; k++) h += rowh[tc->row + k];
        if (tc->cell->h > h) rowh[tc->row + tc->rs - 1] += tc->cell->h - h;
    }
    y += sp;
    for (int r = 0; r < G->nrows; r++) { rowy[r] = y; y += rowh[r] + sp; }
    // positions, and the cells stretched to their rows (their content aligned in them)
    for (int i = 0; i < G->nc; i++) {
        tcell_t *tc = &G->c[i];
        web_node_t *c = tc->cell;
        float x = cx + sp;
        for (int k = 0; k < tc->col; k++) x += G->colw[k] + sp;
        float h = sp * (tc->rs - 1);
        for (int k = 0; k < tc->rs; k++) h += rowh[tc->row + k];
        c->lc = t;
        c->x = x;
        c->y = rowy[tc->row];
        float extra = h - c->h;
        if (extra > 0) {
            int va = c->st->vertical_align;
            float dy = va == VA_MIDDLE ? extra / 2 : va == VA_BOTTOM ? extra : 0;
            if (dy > 0) {
                for (web_node_t *k = c->first; k; k = k->next) if (k->type == N_ELEM && k->lc == c && !(k->lflags & LF_ABS)) k->y += dy;
                for (int32_t f = c->frag_first; f >= 0; f = L->d->frags[f].next) {
                    frag_t *fr = &L->d->frags[f];
                    fr->y += dy;
                    if (fr->kind == FR_BOX && fr->node->lc == c && !fr->flt) { /* moved with the children above */ }
                }
                if (c->base > 0) c->base += dy;
            }
            c->h = h;
        }
    }
    free(G->c);
    free(G);
    return y - cy;
}

// ================================================================ block flow

static float collapse_m(float a, float b)
{
    if (a >= 0 && b >= 0) return a > b ? a : b;
    if (a < 0 && b < 0) return a < b ? a : b;
    return a + b;
}

// lays out the children of a block container; returns the content height
static float layout_flow(L_t *L, web_node_t *n, float cw, float ch, float cx, float cy, bfc_t *bfc, float bx, float by, float *last_base)
{
    web_doc_t *d = L->d;
    ent_t *E;
    int ne = entries(n, &E);
    float y = cy, pm = 0;       // pm: the bottom margin of the block before, not yet added
    int started = 0;
    run_t R = {n, cx, cy, cw, bfc, bx, by, n->st, ch};
    for (int i = 0; i < ne;) {
        ent_t *e = &E[i];
        if (e->kind == 3 || e->kind == 4) {
            // a generated block (a clearfix, usually)
            const style_t *ps = e->kind == 3 ? n->st_before : n->st_after;
            if (ps->clear && bfc) {
                float yy = bfc_clear(bfc, ps->clear, by + y + pm) - by;
                if (yy > y + pm) { y = yy; pm = 0; }
            }
            if (ps->content && *ps->content) {
                y += pm; pm = 0;
                y = layout_run(L, &R, NULL, NULL, e->kind == 3, e->kind == 4, y, last_base);
            }
            i++;
            continue;
        }
        if (e->kind == 0 && e->n->type == N_ELEM && !inline_level(e->n)) {
            web_node_t *c = e->n;
            const style_t *cs = c->st;
            edges_t ce;
            get_edges(cs, cw, &ce);
            float mt = ce.m.t;
            float top = y + (started ? collapse_m(pm, mt) : collapse_m(pm, mt));
            if (cs->clear && bfc) {
                float yy = bfc_clear(bfc, cs->clear, by + y + pm) - by;
                if (yy > top - mt) top = yy + (mt > 0 ? 0 : mt);
            }
            c->lc = n;
            c->x = cx + ce.m.l;
            c->y = top;
            int new_bfc = cs->overflow != OV_VISIBLE || cs->display_outer || cs->display == D_FLEX || cs->display == D_TABLE;
            lin_t in = {cw, ch, -1, -1, -1, bfc, bx + c->x, by + c->y, 0};
            // a box that makes its own float context is placed beside the floats
            float shift_l = 0;
            for (int tries = 0;; tries++) {
                float l = bx + cx, r = bx + cx + cw;
                if (new_bfc && bfc && bfc->n) bfc_band(bfc, by + top, 1, &l, &r);
                shift_l = 0;
                in.cbw = cw; in.force_w = -1; in.by = by + top;
                if (l > bx + cx || r < bx + cx + cw) {
                    shift_l = l - (bx + cx);
                    in.cbw = r - l;
                    if (cs->width.kind != LK_LEN && cs->display != D_TABLE) in.force_w = r - l - ce.m.l - ce.m.r;
                }
                layout_box(L, c, &in);
                // too wide for the gap beside the floats: move below the next one
                if (shift_l == 0 && r >= bx + cx + cw) break;
                if (c->m[3] + c->w + c->m[1] <= r - l + 0.5f || tries >= 8) break;
                float nb = bfc_next_bottom(bfc, by + top);
                if (nb <= by + top) break;
                top = nb - by;
                c->y = top;
            }
            // auto margins (centring) were decided in layout_box
            c->x = cx + shift_l + c->m[3];
            if (n->st->text_align == TA_WCENTER && !cs->float_) {
                float rest = cw - shift_l - (c->m[3] + c->w + c->m[1]);
                if (rest > 0 && !ce.auto_l && !ce.auto_r) c->x += rest / 2;
            }
            if (cs->position == P_RELATIVE || cs->position == P_STICKY) {
                if (cs->inset[3].kind == LK_LEN) c->x += lpx(cs->inset[3], cw);
                else if (cs->inset[1].kind == LK_LEN) c->x -= lpx(cs->inset[1], cw);
                float dy = cs->inset[0].kind == LK_LEN ? lpx(cs->inset[0], ch) : cs->inset[2].kind == LK_LEN ? -lpx(cs->inset[2], ch) : 0;
                c->y += dy;
                y = c->y - dy + c->h;
            } else y = c->y + c->h;
            if (c->base > 0) *last_base = c->y + c->base;
            pm = c->m[2];
            // an empty box lets the margins through
            if (c->h == 0 && !cs->height.px) { y = top - mt; pm = collapse_m(collapse_m(pm, mt), 0); }
            started = 1;
            i++;
            continue;
        }
        // inline content: up to the next block
        int j = i;
        while (j < ne && E[j].kind != 3 && E[j].kind != 4 && (E[j].kind != 0 || E[j].n->type != N_ELEM || inline_level(E[j].n))) j++;
        int wb = 0, wa = 0, only_ws = 1;
        web_node_t *first = NULL;
        for (int k = i; k < j; k++) {
            if (E[k].kind == 1) { wb = 1; only_ws = 0; }
            else if (E[k].kind == 2) { wa = 1; only_ws = 0; }
            else {
                if (!first) first = E[k].n;
                web_node_t *c = E[k].n;
                if (c->type == N_ELEM) only_ws = 0;
                else for (int q = 0; q < c->text_len && only_ws; q++) if (!ws_char(c->text[q]) || (n->st->white_space == WS_PRE || n->st->white_space == WS_PRE_WRAP)) only_ws = 0;
            }
        }
        if (!only_ws) {
            web_node_t *stop = j < ne && E[j].kind == 0 ? E[j].n : NULL;
            if (!first) first = stop;
            float y0 = y + pm;
            float y1 = layout_run(L, &R, first, stop, wb, wa, y0, last_base);
            if (y1 > y0) { y = y1; pm = 0; started = 1; }
        }
        i = j;
    }
    free(E);
    (void)d;
    return y + pm - cy;
}

// the list marker of a list item: a fragment to the left of its first line
static void add_marker(L_t *L, web_node_t *n, float cx, float cy)
{
    const style_t *s = n->st;
    if (s->list_style == LS_NONE) return;
    // its number: the items before it in the list
    int idx = 1;
    web_node_t *list = n->parent;
    if (list && list->tag == T_ol) { const char *st = dom_attr(list, "start"); if (st) idx = atoi(st); }
    for (web_node_t *p = n->prev; p; p = p->prev) if (p->type == N_ELEM && p->st && p->st->display == D_LIST_ITEM) idx++;
    const char *v = dom_attr(n, "value");
    if (v) idx = atoi(v);
    char buf[24];
    const char *t = marker_text(s, idx, buf);
    if (!t) return;
    font_t *f = font_of(s);
    float w = font_width(f, t, strlen(t));
    float lh = line_h(s), a = font_ascent(f), dsc = font_descent(f);
    float base = cy + (lh - (a + dsc)) / 2 + a;
    if (n->base > 0 && n->base < cy + lh * 1.5f) base = n->base;
    frag_t *fr = frag_add(L->d, n);
    if (!fr) return;
    fr->kind = FR_MARKER;
    fr->node = fr->el = n;
    fr->st = s;
    fr->off = ltext_add(L->d, t, strlen(t));
    fr->len = strlen(t);
    fr->w = w;
    fr->h = a + dsc;
    fr->base = a;
    fr->x = s->list_inside ? cx : cx - w - (s->list_style <= LS_SQUARE ? 0.4f : 0.3f) * s->font_size;
    fr->y = base - a;
}

// ================================================================ a box

static float layout_box(L_t *L, web_node_t *n, const lin_t *in)
{
    web_doc_t *d = L->d;
    const style_t *s = n->st;
    n->frag_first = n->frag_last = -1;
    n->abs_first = NULL;
    n->base = 0;
    n->lflags = (n->lflags & (LF_ABS | LF_FLOAT | LF_IN_RUN)) | LF_BOX;
    if (L->depth > 120) { n->w = n->h = 0; return 0; }
    L->depth++;
    edges_t e;
    get_edges(s, in->cbw, &e);
    int disp = s->display;
    int table = disp == D_TABLE || disp == D_INLINE_TABLE;
    int flex = disp == D_FLEX || disp == D_INLINE_FLEX;
    int replaced = is_replaced(n);
    int bb = s->box_sizing == 1;
    float he = h_edges(&e), ve = v_edges(&e);
    // the content width
    float cw;
    int auto_w = 0;
    if (in->force_w >= 0) cw = in->force_w - he;
    else if (replaced) { float w, h; replaced_size(L, n, in->cbw, in->cbh, &w, &h); cw = w; }
    else if (s->width.kind == LK_LEN && (!s->width.pct || in->cbw >= 0)) cw = lpx(s->width, in->cbw) - (bb ? he : 0);
    else if (in->avail >= 0 || table || (s->width.kind == LK_CONTENT)) {
        float mn, mx;
        intrinsic(L, n, &mn, &mx);
        float av = (in->avail >= 0 ? in->avail : in->cbw) - e.m.l - e.m.r;
        mn -= e.m.l + e.m.r + he;
        mx -= e.m.l + e.m.r + he;
        cw = av - he;
        if (cw > mx) cw = mx;
        if (cw < mn) cw = mn;
        auto_w = table;
    } else cw = in->cbw - e.m.l - e.m.r - he;
    // min and max
    if (!replaced && in->force_w < 0) {
        if (s->max_w.kind == LK_LEN && (!s->max_w.pct || in->cbw >= 0)) { float m = lpx(s->max_w, in->cbw) - (bb ? he : 0); if (cw > m) cw = m; }
        if (s->min_w.kind == LK_LEN) { float m = lpx(s->min_w, in->cbw) - (bb ? he : 0); if (cw < m) cw = m; }
        // max-width: max-content (or fit-content): no wider than what it holds
        if (s->max_w.kind == LK_CONTENT || s->min_w.kind == LK_CONTENT) {
            float mn, mx;
            intrinsic(L, n, &mn, &mx);
            mx -= e.m.l + e.m.r + he;
            if (s->max_w.kind == LK_CONTENT && cw > mx) cw = mx;
            if (s->min_w.kind == LK_CONTENT && cw < mx) cw = mx;
        }
    }
    if (cw < 0) cw = 0;
    // auto margins in the flow centre a box narrower than its container
    if (in->avail < 0 && in->force_w < 0 && !s->float_ && !out_of_flow(s) && !in->flex_item) {
        float rest = in->cbw - cw - he - e.m.l - e.m.r;
        if (e.auto_l && e.auto_r) { e.m.l += rest / 2; e.m.r += rest / 2; }
        else if (e.auto_l) e.m.l += rest;
        else if (e.auto_r) e.m.r += rest;
        if (e.m.l < 0 && (e.auto_l)) e.m.l = 0;
    }
    n->m[0] = e.m.t; n->m[1] = e.m.r; n->m[2] = e.m.b; n->m[3] = e.m.l;
    n->w = cw + he;
    // a definite height for percentages inside
    float ch_def = -1;
    if (in->force_h >= 0) ch_def = in->force_h - ve;
    else if (s->height.kind == LK_LEN && (!s->height.pct || in->cbh >= 0)) ch_def = lpx(s->height, in->cbh) - (bb ? ve : 0);
    if (ch_def >= 0) {
        if (s->max_h.kind == LK_LEN && (!s->max_h.pct || in->cbh >= 0)) { float m = lpx(s->max_h, in->cbh) - (bb ? ve : 0); if (ch_def > m) ch_def = m; }
        if (s->min_h.kind == LK_LEN && (!s->min_h.pct || in->cbh >= 0)) { float m = lpx(s->min_h, in->cbh) - (bb ? ve : 0); if (ch_def < m) ch_def = m; }
        if (ch_def < 0) ch_def = 0;
    }
    float cx = e.bd.l + e.pd.l, cy = e.bd.t + e.pd.t;
    float content_h = 0, last_base = 0;
    if (replaced) {
        float w, h;
        replaced_size(L, n, in->cbw, in->cbh, &w, &h);
        if (in->force_w >= 0 && w > 0) h = h * cw / w;
        content_h = h;
        n->lflags |= LF_REPLACED;
    } else if (flex) {
        content_h = layout_flex(L, n, cw, ch_def, cx, cy, &last_base);
    } else if (table && !table_has_rows(n)) {
        // a table with no rows (a figure styled as a table, say): its content as a block
        bfc_t own = {0, 0, 0};
        content_h = layout_flow(L, n, cw, ch_def, cx, cy, &own, 0, 0, &last_base);
        float fb = bfc_bottom(&own) - cy;
        if (fb > content_h) content_h = fb;
        free(own.f);
    } else if (table) {
        float w = cw;
        content_h = layout_table(L, n, &w, auto_w || s->width.kind != LK_LEN, cx, cy, ch_def);
        if (w > cw) { cw = w; n->w = cw + he; }
        else if (auto_w && w < cw) { cw = w; n->w = cw + he; }
        // a table narrower than its container, with auto margins, is centred
        if (in->avail < 0 && !s->float_ && !in->flex_item) {
            float rest = in->cbw - n->w - e.m.l - e.m.r;
            if (e.auto_l && e.auto_r && rest > 0) { n->m[3] = e.m.l + rest / 2; n->m[1] = e.m.r + rest / 2; }
            else if (e.auto_l && rest > 0) n->m[3] = e.m.l + rest;
        }
    } else {
        int new_bfc = !in->bfc || s->float_ || out_of_flow(s) || s->overflow != OV_VISIBLE || s->display_outer ||
                      disp == D_INLINE_BLOCK || disp == D_TABLE_CELL || disp == D_TABLE_CAPTION || in->flex_item || n == d->html;
        bfc_t own = {0, 0, 0};
        bfc_t *b = new_bfc ? &own : in->bfc;
        float bx = new_bfc ? 0 : in->bx, by = new_bfc ? 0 : in->by;
        content_h = layout_flow(L, n, cw, ch_def, cx, cy, b, bx, by, &last_base);
        // a float context's box holds its floats
        if (new_bfc && own.n) {
            float fb = bfc_bottom(&own) - cy;
            if (fb > content_h) content_h = fb;
        }
        free(own.f);
    }
    if (disp == D_LIST_ITEM) add_marker(L, n, cx, cy);
    float ch = ch_def >= 0 && !replaced ? ch_def : content_h;
    if (ch_def < 0 && !replaced) {
        if (s->max_h.kind == LK_LEN && (!s->max_h.pct || in->cbh >= 0)) { float m = lpx(s->max_h, in->cbh) - (bb ? ve : 0); if (ch > m) ch = m; }
        if (s->min_h.kind == LK_LEN && (!s->min_h.pct || in->cbh >= 0)) { float m = lpx(s->min_h, in->cbh) - (bb ? ve : 0); if (ch < m) ch = m; }
    }
    if (ch < 0) ch = 0;
    n->h = ch + ve;
    n->base = last_base;
    if (is_positioned(s) || n == d->html) {
        if (n == d->html) { n->x = n->m[3]; n->y = n->m[0]; }
        layout_abs(L, n);
    }
    if (s->overflow != OV_VISIBLE && n != d->html && n != d->body && !replaced) scroll_box(d, n, &e);
    L->depth--;
    return n->h;
}

// ================================================================ the document

static void reset_flags(web_node_t *root)
{
    for (web_node_t *n = root; n; n = dom_next(n, root)) {
        n->lflags = 0;
        n->lc = NULL;
        n->abs_first = n->abs_next = NULL;
        n->frag_first = n->frag_last = -1;
    }
}

static void extent(web_doc_t *d, web_node_t *n, float ox, float oy, float *maxx, float *maxy, int depth)
{
    if (depth > 200 || !n->st) return;
    float x = ox + n->x, y = oy + n->y;
    if (x + n->w > *maxx) *maxx = x + n->w;
    if (y + n->h > *maxy) *maxy = y + n->h;
    if (n->st->overflow != OV_VISIBLE && n != d->html && n != d->body) return;
    for (int32_t f = n->frag_first; f >= 0; f = d->frags[f].next) {
        frag_t *fr = &d->frags[f];
        if (x + fr->x + fr->w > *maxx) *maxx = x + fr->x + fr->w;
        if (y + fr->y + fr->h > *maxy) *maxy = y + fr->y + fr->h;
        if (fr->kind == FR_BOX) extent(d, fr->node, x, y, maxx, maxy, depth + 1);
    }
    for (web_node_t *c = n->first; c; c = dom_next(c, n)) {
        if (c->type != N_ELEM || !(c->lflags & LF_BOX) || c->lc != n) continue;
        if (c->lflags & LF_IN_RUN) continue;
        int via_frag = 0;
        for (int32_t f = n->frag_first; f >= 0; f = d->frags[f].next) if (d->frags[f].node == c && d->frags[f].kind == FR_BOX) { via_frag = 1; break; }
        if (!via_frag) extent(d, c, x, y, maxx, maxy, depth + 1);
    }
}

static uint32_t s_gen;

// ---------------------------------------------------------------- damage (what needs drawing again)

static void grow(float r[4], float x0, float y0, float x1, float y1)
{
    if (r[2] <= r[0]) { r[0] = x0; r[1] = y0; r[2] = x1; r[3] = y1; return; }
    if (x0 < r[0]) r[0] = x0;
    if (y0 < r[1]) r[1] = y0;
    if (x1 > r[2]) r[2] = x1;
    if (y1 > r[3]) r[3] = y1;
}

// where a box (its border box at x, y in the document) and all it holds are drawn
static void bounds(web_doc_t *d, web_node_t *n, float x, float y, float r[4], int depth)
{
    if (depth > 200 || !n->st) return;
    grow(r, x, y, x + n->w, y + n->h);
    if (n->st->overflow != OV_VISIBLE && n != d->html && n != d->body) return;     // it clips the rest
    for (int32_t f = n->frag_first; f >= 0; f = d->frags[f].next) {
        frag_t *fr = &d->frags[f];
        grow(r, x + fr->x, y + fr->y, x + fr->x + fr->w, y + fr->y + fr->h);
        if (fr->kind == FR_BOX) bounds(d, fr->node, x + fr->node->x + tr_dx(fr->node), y + fr->node->y + tr_dy(fr->node), r, depth + 1);
    }
    for (web_node_t *c = n->first; c; c = dom_next(c, n)) {
        if (c->type != N_ELEM || !(c->lflags & LF_BOX) || c->lc != n || (c->lflags & LF_IN_RUN)) continue;
        int via_frag = 0;
        for (int32_t f = n->frag_first; f >= 0; f = d->frags[f].next) if (d->frags[f].node == c && d->frags[f].kind == FR_BOX) { via_frag = 1; break; }
        if (!via_frag) bounds(d, c, x + c->x + tr_dx(c), y + c->y + tr_dy(c), r, depth + 1);
    }
}

void dmg_all(web_doc_t *d) { d->dmg_full = 1; }

void dmg_node(web_doc_t *d, web_node_t *n)
{
    if (d->dmg_full) return;
    if (!d->laid || !n) { d->dmg_full = 1; return; }
    // inside an <svg>: the picture it makes; an inline element: the block its lines are in
    web_node_t *svg = NULL;
    for (web_node_t *p = n; p && p->type == N_ELEM; p = p->parent) if (p->tag == T_svg) svg = p;
    if (svg) n = svg;
    if (n->type != N_ELEM) n = n->parent;
    while (n && n->type == N_ELEM && !(n->lflags & LF_BOX)) n = n->parent;
    if (!n || n->type != N_ELEM || n == d->html || (!n->lc && n != d->html)) { d->dmg_full = 1; return; }
    float x, y, r[4] = {0, 0, 0, 0};
    node_abs_pos(n, &x, &y);
    bounds(d, n, x, y, r, 0);
    if (r[2] <= r[0]) return;
    // focus rings, shadows and anti-aliasing reach a little out; a slider's thumb can be bigger than its track
    float pad = 4;
    if (n->tag == T_input) {
        pad = 16;
        const style_t *t = n->st_thumb;
        if (t && t->width.kind == LK_LEN && t->width.px > pad) pad = t->width.px;
        if (t && t->height.kind == LK_LEN && t->height.px > pad) pad = t->height.px;
    }
    grow(d->dmg, r[0] - pad, r[1] - pad, r[2] + pad + 2, r[3] + pad + 2);
}

// what is inside n changed: the absolutely positioned box around it is laid out again alone, if there
// is one and the last full layout placed it; else the whole page
void layout_mark(web_doc_t *d, web_node_t *n)
{
    if (!d->laid) return;
    // what is inside an <svg> is drawn from the elements as they are: the box does not change
    for (web_node_t *p = n; p && p->type == N_ELEM; p = p->parent) if (p->tag == T_svg) return;
    for (web_node_t *p = n; p && p->type == N_ELEM; p = p->parent) {
        if (!(p->lflags & LF_ABS) || !p->st || p->st->position != P_ABSOLUTE) continue;
        if (!abs_in(d, p)) break;
        for (int i = 0; i < d->nrelay; i++) if (d->relay[i] == p) return;
        if (d->nrelay == (int)(sizeof(d->relay) / sizeof(d->relay[0]))) break;
        d->relay[d->nrelay++] = p;
        return;
    }
    d->laid = 0;
}

// the boxes layout_mark noted, each laid out again where it was; 0 if that cannot do (one's size or
// what it covers changed, or it holds a fixed box): then the whole page
static int relayout_parts(web_doc_t *d)
{
    if (d->nfrags > 2 * d->frags_full + 1024 || d->nltext > 2 * d->ltext_full + 8192) return 0;
    L_t L = {d, (float)d->lay_w, (float)d->lay_h, ++s_gen, 0};
    for (int i = 0; i < d->nrelay; i++) {
        web_node_t *a = d->relay[i];
        int under = 0;
        for (int j = 0; j < d->nrelay; j++) if (j != i && d->relay[j] != a && dom_is_ancestor(d->relay[j], a)) under = 1;
        if (under) continue;
        const lin_t *in = abs_in(d, a);
        if (!in || !dom_is_ancestor(d->root, a) || !(a->lflags & LF_ABS) || !a->st || a->st->position != P_ABSOLUTE) return 0;
        for (web_node_t *x = a->first; x; x = dom_next(x, a))
            if (x->type == N_ELEM && (!x->st || x->st->position == P_FIXED)) return 0;
        dmg_node(d, a);
        float x = a->x, y = a->y, w = a->w, h = a->h, mx = 0, my = 0;
        extent(d, a, -x, -y, &mx, &my, 0);
        lin_t lin = *in;
        for (web_node_t *c = a->first; c; c = c->next) reset_flags(c);
        layout_box(&L, a, &lin);
        a->x = x; a->y = y;
        float mx2 = 0, my2 = 0;
        extent(d, a, -x, -y, &mx2, &my2, 0);
        // the same size, and what it holds inside it (or reaching as far out as before)
        if (a->w != w || a->h != h) return 0;
        if ((mx2 != mx || my2 != my) && (mx > w + 0.5f || my > h + 0.5f || mx2 > w + 0.5f || my2 > h + 0.5f)) return 0;
        dmg_node(d, a);
    }
    d->nrelay = 0;
    return 1;
}

int layout_doc(web_doc_t *d, int width, int height)
{
    if (!d || !d->html) return 0;
    if (d->media_w != width || d->media_h != height) { d->styled = 0; d->media_w = width; d->media_h = height; }
    if (!d->styled) { css_cascade(d); d->laid = 0; }
    else if (d->ndirty) css_restyle(d);
    if (d->laid && d->lay_w == width && d->lay_h == height) {
        if (!d->nrelay || relayout_parts(d)) return d->doc_h;
    }
    d->nrelay = 0;
    d->nabsr = 0;
    d->dmg_full = 1;
    L_t L = {d, (float)width, (float)height, ++s_gen, 0};
    d->nfrags = 0;
    d->nltext = 0;
    reset_flags(d->root);
    web_node_t *html = d->html;
    lin_t in = {(float)width, (float)height, -1, -1, -1, NULL, 0, 0, 0};
    // the root is at least as tall as the view (its background fills it)
    layout_box(&L, html, &in);
    html->lc = NULL;
    float mx = (float)width, my = 0;
    extent(d, html, 0, 0, &mx, &my, 0);
    // positioned boxes anywhere
    d->doc_h = (int)(my + 0.99f);
    if (html->y + html->h + html->m[2] > d->doc_h) d->doc_h = (int)(html->y + html->h + html->m[2] + 0.99f);
    d->doc_w = (int)(mx + 0.99f);
    d->lay_w = width;
    d->lay_h = height;
    d->laid = 1;
    d->frags_full = d->nfrags;
    d->ltext_full = d->nltext;
    return d->doc_h;
}

int node_abs_pos(web_node_t *n, float *x, float *y)
{
    float ox = 0, oy = 0;
    int guard = 0;
    while (n && guard++ < 300) {
        ox += n->x + tr_dx(n);
        oy += n->y + tr_dy(n);
        if (!n->lc) break;
        n = n->lc;
        if (n->lflags & LF_SCROLL) { ox -= n->sx; oy -= n->sy; }
    }
    *x = ox;
    *y = oy;
    return 1;
}

int web_layout(web_doc_t *d, int width, int height) { return layout_doc(d, width, height); }
int web_doc_height(web_doc_t *d) { return d ? d->doc_h : 0; }
int web_doc_width(web_doc_t *d) { return d ? d->doc_w : 0; }
uint32_t web_background(web_doc_t *d) { return d ? d->bg : 0xFFFFFF; }

void layout_now(web_doc_t *d)
{
    if (d && d->lay_w > 0 && (!d->styled || !d->laid || d->ndirty || d->nrelay)) layout_doc(d, d->lay_w, d->lay_h);
}
