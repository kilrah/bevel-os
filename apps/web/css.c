// CSS: parsing style sheets, matching selectors, the cascade and computed values.
#include <stdio.h>
#include "web_int.h"


// ================================================================ properties

#define PROPS(X) \
    X(display, 0) X(position, 0) X(float, 0) X(clear, 0) X(top, 0) X(right, 0) X(bottom, 0) X(left, 0) X(inset, 0) \
    X(width, 0) X(height, 0) X(min_width, 0) X(min_height, 0) X(max_width, 0) X(max_height, 0) \
    X(margin, 0) X(margin_top, 0) X(margin_right, 0) X(margin_bottom, 0) X(margin_left, 0) X(margin_block, 0) \
    X(margin_inline, 0) X(margin_block_start, 0) X(margin_block_end, 0) X(margin_inline_start, 0) X(margin_inline_end, 0) \
    X(padding, 0) X(padding_top, 0) X(padding_right, 0) X(padding_bottom, 0) X(padding_left, 0) X(padding_block, 0) \
    X(padding_inline, 0) X(padding_block_start, 0) X(padding_block_end, 0) X(padding_inline_start, 0) X(padding_inline_end, 0) \
    X(border, 0) X(border_top, 0) X(border_right, 0) X(border_bottom, 0) X(border_left, 0) X(border_width, 0) \
    X(border_style, 0) X(border_color, 0) X(border_top_width, 0) X(border_right_width, 0) X(border_bottom_width, 0) \
    X(border_left_width, 0) X(border_top_style, 0) X(border_right_style, 0) X(border_bottom_style, 0) \
    X(border_left_style, 0) X(border_top_color, 0) X(border_right_color, 0) X(border_bottom_color, 0) \
    X(border_left_color, 0) X(border_radius, 0) X(border_top_left_radius, 0) X(border_top_right_radius, 0) \
    X(border_bottom_left_radius, 0) X(border_bottom_right_radius, 0) X(border_block, 0) X(border_inline, 0) \
    X(border_block_start, 0) X(border_block_end, 0) X(border_inline_start, 0) X(border_inline_end, 0) \
    X(box_sizing, 0) X(color, 1) X(background, 0) X(background_color, 0) X(background_image, 0) \
    X(background_repeat, 0) X(background_size, 0) X(background_position, 0) X(font, 1) X(font_family, 1) \
    X(font_size, 1) X(font_weight, 1) X(font_style, 1) X(line_height, 1) X(text_align, 1) X(text_decoration, 0) \
    X(text_decoration_line, 0) X(text_transform, 1) X(text_indent, 1) X(white_space, 1) X(vertical_align, 0) \
    X(visibility, 1) X(overflow, 0) X(overflow_x, 0) X(overflow_y, 0) X(opacity, 0) X(z_index, 0) X(list_style, 1) \
    X(list_style_type, 1) X(list_style_position, 1) X(flex, 0) X(flex_direction, 0) X(flex_wrap, 0) X(flex_flow, 0) \
    X(flex_grow, 0) X(flex_shrink, 0) X(flex_basis, 0) X(justify_content, 0) X(align_items, 0) X(align_self, 0) \
    X(align_content, 0) X(order, 0) X(gap, 0) X(row_gap, 0) X(column_gap, 0) X(grid_gap, 0) X(content, 0) \
    X(border_collapse, 1) X(border_spacing, 1) X(word_wrap, 1) X(overflow_wrap, 1) X(word_break, 1) X(cursor, 1) \
    X(text_wrap, 1) X(place_items, 0) X(place_content, 0) X(text_align_last, 1) X(mask_image, 0) X(mask, 0) X(transform, 0) \
    X(fill, 1) X(stroke, 1) X(stroke_width, 1) X(appearance, 0) X(pointer_events, 1)

enum {
#define X(n, inh) PR_##n,
    PROPS(X)
#undef X
    PR_COUNT,
    PR_VAR = 0xFFFF   // a custom property: the decl's value is "name\0value"
};
static const char *const s_prop_names[PR_COUNT] = {
#define X(n, inh) #n,
    PROPS(X)
#undef X
};

static int prop_id(const char *s, int n)
{
    char b[40];
    if (n <= 0 || n >= (int)sizeof(b)) return -1;
    for (int i = 0; i < n; i++) b[i] = s[i] == '-' ? '_' : lc((unsigned char)s[i]);
    b[n] = 0;
    // the vendor-prefixed forms of a few that pages still write
    const char *name = b;
    if (!strncmp(name, "_webkit_", 8)) name += 8;
    else if (!strncmp(name, "_moz_", 5)) name += 5;
    else if (!strncmp(name, "_ms_", 4)) name += 4;
    for (int i = 0; i < PR_COUNT; i++) if (!strcmp(s_prop_names[i], name)) return i;
    return -1;
}

// ================================================================ selectors

enum { S_ID, S_CLASS, S_ATTR, S_PSEUDO };
enum { A_EXISTS, A_EQ, A_WORD, A_DASH, A_PREFIX, A_SUFFIX, A_SUBSTR };
enum { PC_FIRST_CHILD, PC_LAST_CHILD, PC_ONLY_CHILD, PC_NTH_CHILD, PC_NTH_LAST_CHILD, PC_NTH_OF_TYPE,
       PC_NTH_LAST_OF_TYPE, PC_FIRST_OF_TYPE, PC_LAST_OF_TYPE, PC_ONLY_OF_TYPE, PC_NOT, PC_IS, PC_ROOT, PC_EMPTY,
       PC_LINK, PC_CHECKED, PC_DISABLED, PC_ENABLED, PC_NEVER, PC_HAS_FOCUS };

typedef struct simple {
    uint8_t type, op, ci;
    const char *name, *val;
    int a, b;               // :nth-*(an+b)
    sel_t **list; int nlist; // :not(), :is()
} simple_t;

struct sel {
    uint16_t tag;           // T_*, 0 = any
    const char *tag_name;   // for T_OTHER
    simple_t *s; int ns;
    uint8_t comb;           // how `left` relates: ' ', '>', '+', '~', or 0 (none)
    sel_t *left;
};

typedef struct {
    web_doc_t *d;
    const char *p, *end;
    const char *base;       // a style sheet's own address: its url() values are made absolute with it
} cur_t;

// a value with its url(...) made absolute
static const char *abs_urls(web_doc_t *d, const char *base, const char *v, int n)
{
    char out[2048];
    int o = 0;
    const char *p = v, *end = v + n;
    while (p < end && o < (int)sizeof(out) - 1) {
        if (end - p > 4 && web_strnieq(p, "url(", 4)) {
            p += 4;
            while (p < end && ws_char(*p)) p++;
            char q = 0;
            if (p < end && (*p == '"' || *p == '\'')) q = *p++;
            const char *s = p;
            while (p < end && (q ? *p != q : *p != ')')) p++;
            const char *e = p;
            while (!q && e > s && ws_char(e[-1])) e--;
            if (q && p < end) p++;
            while (p < end && *p != ')') p++;
            if (p < end) p++;
            char raw[1024], abs_[1024];
            int rl = (int)(e - s) < (int)sizeof(raw) - 1 ? (int)(e - s) : (int)sizeof(raw) - 1;
            memcpy(raw, s, rl);
            raw[rl] = 0;
            if (web_strnieq(raw, "data:", 5)) snprintf(abs_, sizeof(abs_), "%s", rl < 1000 ? raw : "");
            else url_resolve(base, raw, abs_, sizeof(abs_));
            o += snprintf(out + o, sizeof(out) - o, "url(\"%s\")", abs_);
            if (o >= (int)sizeof(out)) o = sizeof(out) - 1;
            continue;
        }
        out[o++] = *p++;
    }
    return ar_strndup(&d->ar, out, o);
}

static void skip_ws(cur_t *c)
{
    for (;;) {
        while (c->p < c->end && ws_char(*c->p)) c->p++;
        if (c->p + 1 < c->end && c->p[0] == '/' && c->p[1] == '*') {
            const char *e = c->p + 2;
            while (e + 1 < c->end && !(e[0] == '*' && e[1] == '/')) e++;
            c->p = e + 1 < c->end ? e + 2 : c->end;
            continue;
        }
        break;
    }
}

static int ident_char(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c >= 0x80 || c == '\\'; }

// an identifier (escapes kept simple: "\:" and the like become the character)
static const char *read_ident(cur_t *c, int lower)
{
    char b[128];
    int n = 0;
    while (c->p < c->end && ident_char((unsigned char)*c->p)) {
        char ch = *c->p++;
        if (ch == '\\' && c->p < c->end) {
            ch = *c->p++;
            // a hex escape: up to 6 digits and a space
            if ((ch >= '0' && ch <= '9') || (lc(ch) >= 'a' && lc(ch) <= 'f')) {
                uint32_t v = 0; int k = 0;
                c->p--;
                while (c->p < c->end && k < 6 && ((*c->p >= '0' && *c->p <= '9') || (lc(*c->p) >= 'a' && lc(*c->p) <= 'f'))) {
                    int h = *c->p >= '0' && *c->p <= '9' ? *c->p - '0' : lc(*c->p) - 'a' + 10;
                    v = v * 16 + h; c->p++; k++;
                }
                if (c->p < c->end && *c->p == ' ') c->p++;
                char u[4];
                int l = utf8_put(u, v);
                for (int i = 0; i < l && n < (int)sizeof(b) - 1; i++) b[n++] = u[i];
                continue;
            }
        }
        if (n < (int)sizeof(b) - 1) b[n++] = lower ? lc((unsigned char)ch) : ch;
    }
    return n ? ar_strndup(&c->d->ar, b, n) : NULL;
}

static int parse_nth(const char *s, int *a, int *b)
{
    while (ws_char(*s)) s++;
    if (web_strnieq(s, "odd", 3)) { *a = 2; *b = 1; return 1; }
    if (web_strnieq(s, "even", 4)) { *a = 2; *b = 0; return 1; }
    int sign = 1, A = 0, B = 0, hasn = 0;
    const char *p = s;
    if (*p == '-' || *p == '+') { if (*p == '-') sign = -1; p++; }
    int num = 0, digits = 0;
    while (*p >= '0' && *p <= '9') { num = num * 10 + (*p++ - '0'); digits++; }
    if (*p == 'n' || *p == 'N') {
        hasn = 1;
        A = sign * (digits ? num : 1);
        p++;
        while (ws_char(*p)) p++;
        if (*p == '+' || *p == '-') {
            int s2 = *p == '-' ? -1 : 1;
            p++;
            while (ws_char(*p)) p++;
            int v = 0;
            while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
            B = s2 * v;
        }
    } else {
        if (!digits) return 0;
        B = sign * num;
    }
    (void)hasn;
    *a = A; *b = B;
    return 1;
}

static sel_t *parse_complex(cur_t *c, uint32_t *spec, uint8_t *pseudo, int *ok);

// a list of selectors inside :not( ) or :is( ), up to the closing parenthesis
static int parse_sel_list(cur_t *c, sel_t ***out, int *nout, uint32_t *max_spec)
{
    sel_t *tmp[16];
    int n = 0, ok = 1;
    *max_spec = 0;
    for (;;) {
        skip_ws(c);
        uint32_t sp = 0;
        uint8_t pe = 0;
        int ok1 = 1;
        sel_t *s = parse_complex(c, &sp, &pe, &ok1);
        if (s && ok1 && !pe && n < 16) { tmp[n++] = s; if (sp > *max_spec) *max_spec = sp; }
        skip_ws(c);
        if (c->p < c->end && *c->p == ',') { c->p++; continue; }
        break;
    }
    if (c->p < c->end && *c->p == ')') c->p++; else ok = 0;
    *out = ar_alloc(&c->d->ar, sizeof(sel_t *) * (n ? n : 1));
    if (*out) memcpy(*out, tmp, sizeof(sel_t *) * n);
    *nout = n;
    return ok && n > 0;
}

static sel_t *parse_compound(cur_t *c, uint32_t *spec, uint8_t *pseudo, int *ok)
{
    sel_t *s = ar_alloc(&c->d->ar, sizeof(sel_t));
    simple_t tmp[12];
    int ns = 0, any = 0;
    if (!s) { *ok = 0; return NULL; }
    if (c->p < c->end && *c->p == '*') { c->p++; any = 1; }
    else if (c->p < c->end && ident_char((unsigned char)*c->p)) {
        const char *name = read_ident(c, 1);
        if (name) { s->tag = web_tag_id(name, strlen(name)); s->tag_name = name; *spec += 1; any = 1; }
    }
    // a namespace prefix ("svg|a", "*|*") is ignored
    if (c->p < c->end && *c->p == '|') { c->p++; if (c->p < c->end && *c->p == '*') c->p++; else { const char *nm = read_ident(c, 1); if (nm) { s->tag = web_tag_id(nm, strlen(nm)); s->tag_name = nm; } } }
    while (c->p < c->end && ns < 12) {
        char ch = *c->p;
        simple_t *x = &tmp[ns];
        memset(x, 0, sizeof(*x));
        if (ch == '#') {
            c->p++;
            x->type = S_ID; x->name = read_ident(c, 0);
            if (!x->name) { *ok = 0; break; }
            *spec += 1 << 16; ns++; any = 1;
        } else if (ch == '.') {
            c->p++;
            x->type = S_CLASS; x->name = read_ident(c, 0);
            if (!x->name) { *ok = 0; break; }
            *spec += 1 << 8; ns++; any = 1;
        } else if (ch == '[') {
            c->p++;
            skip_ws(c);
            x->type = S_ATTR; x->name = read_ident(c, 1);
            skip_ws(c);
            if (c->p < c->end && *c->p == '|' && c->p + 1 < c->end && c->p[1] != '=') { c->p++; x->name = read_ident(c, 1); skip_ws(c); }
            x->op = A_EXISTS;
            if (c->p < c->end && *c->p != ']') {
                char o = *c->p;
                if (o == '=') { x->op = A_EQ; c->p++; }
                else if (c->p + 1 < c->end && c->p[1] == '=') {
                    x->op = o == '~' ? A_WORD : o == '|' ? A_DASH : o == '^' ? A_PREFIX : o == '$' ? A_SUFFIX : o == '*' ? A_SUBSTR : 255;
                    c->p += 2;
                    if (x->op == 255) { *ok = 0; }
                } else *ok = 0;
                skip_ws(c);
                if (c->p < c->end && (*c->p == '"' || *c->p == '\'')) {
                    char q = *c->p++;
                    const char *vs = c->p;
                    while (c->p < c->end && *c->p != q) { if (*c->p == '\\') c->p++; c->p++; }
                    x->val = ar_strndup(&c->d->ar, vs, c->p - vs);
                    if (c->p < c->end) c->p++;
                } else x->val = read_ident(c, 0);
                if (!x->val) x->val = "";
                skip_ws(c);
                if (c->p < c->end && (*c->p == 'i' || *c->p == 'I' || *c->p == 's')) { x->ci = *c->p != 's'; c->p++; skip_ws(c); }
            }
            if (c->p < c->end && *c->p == ']') c->p++; else *ok = 0;
            if (!x->name) *ok = 0;
            *spec += 1 << 8; ns++; any = 1;
        } else if (ch == ':') {
            c->p++;
            int elem = 0;
            if (c->p < c->end && *c->p == ':') { c->p++; elem = 1; }
            const char *name = read_ident(c, 1);
            if (!name) { *ok = 0; break; }
            any = 1;
            if (!strcmp(name, "before") || !strcmp(name, "after")) { *pseudo = name[0] == 'b' ? PE_BEFORE : PE_AFTER; *spec += 1; continue; }
            if (elem && (!strcmp(name, "-webkit-slider-thumb") || !strcmp(name, "-moz-range-thumb"))) { *pseudo = PE_THUMB; *spec += 1; continue; }
            if (elem) { *ok = 0; break; }      // ::marker, ::placeholder, ::selection...: not drawn
            x->type = S_PSEUDO;
            *spec += 1 << 8;
            int fn = c->p < c->end && *c->p == '(';
            if (fn) {
                c->p++;
                if (!strcmp(name, "not") || !strcmp(name, "is") || !strcmp(name, "where") || !strcmp(name, "matches") ||
                    !strcmp(name, "-webkit-any") || !strcmp(name, "-moz-any")) {
                    uint32_t ms;
                    x->op = name[0] == 'n' ? PC_NOT : PC_IS;
                    if (!parse_sel_list(c, &x->list, &x->nlist, &ms)) {
                        // :is() forgives what it does not know; :not() with nothing known never applies
                        if (x->op == PC_NOT || !x->nlist) { *ok = 0; break; }
                    }
                    *spec -= 1 << 8;
                    if (strcmp(name, "where")) *spec += ms;
                } else {
                    const char *as = c->p;
                    int depth = 1;
                    while (c->p < c->end && depth) { if (*c->p == '(') depth++; else if (*c->p == ')') depth--; c->p++; }
                    char arg[64];
                    int al = (int)(c->p - 1 - as);
                    if (al >= (int)sizeof(arg)) al = sizeof(arg) - 1;
                    memcpy(arg, as, al > 0 ? al : 0);
                    arg[al > 0 ? al : 0] = 0;
                    if (!strcmp(name, "nth-child")) x->op = PC_NTH_CHILD;
                    else if (!strcmp(name, "nth-last-child")) x->op = PC_NTH_LAST_CHILD;
                    else if (!strcmp(name, "nth-of-type")) x->op = PC_NTH_OF_TYPE;
                    else if (!strcmp(name, "nth-last-of-type")) x->op = PC_NTH_LAST_OF_TYPE;
                    else { *ok = 0; break; }    // :lang(), :has() and the rest
                    if (!parse_nth(arg, &x->a, &x->b)) { *ok = 0; break; }
                }
            } else {
                static const struct { const char *n; uint8_t op; } pcs[] = {
                    {"first-child", PC_FIRST_CHILD}, {"last-child", PC_LAST_CHILD}, {"only-child", PC_ONLY_CHILD},
                    {"first-of-type", PC_FIRST_OF_TYPE}, {"last-of-type", PC_LAST_OF_TYPE}, {"only-of-type", PC_ONLY_OF_TYPE},
                    {"root", PC_ROOT}, {"empty", PC_EMPTY}, {"link", PC_LINK}, {"any-link", PC_LINK}, {"checked", PC_CHECKED},
                    {"disabled", PC_DISABLED}, {"enabled", PC_ENABLED}, {"visited", PC_NEVER}, {"hover", PC_NEVER},
                    {"active", PC_NEVER}, {"focus", PC_HAS_FOCUS}, {"focus-visible", PC_HAS_FOCUS}, {"focus-within", PC_NEVER},
                    {"target", PC_NEVER}, {"placeholder-shown", PC_NEVER}, {"indeterminate", PC_NEVER}, {"invalid", PC_NEVER},
                    {"valid", PC_ENABLED}, {"required", PC_NEVER}, {"optional", PC_ENABLED}, {"read-only", PC_NEVER},
                    {"read-write", PC_ENABLED}, {"defined", PC_ENABLED}, {"scope", PC_ROOT},
                };
                int found = 0;
                for (unsigned i = 0; i < sizeof(pcs) / sizeof(pcs[0]); i++) if (!strcmp(name, pcs[i].n)) { x->op = pcs[i].op; found = 1; break; }
                if (!found) { *ok = 0; break; }
            }
            ns++;
        } else break;
    }
    if (!any) { *ok = 0; return NULL; }
    if (ns) {
        s->s = ar_alloc(&c->d->ar, sizeof(simple_t) * ns);
        if (s->s) memcpy(s->s, tmp, sizeof(simple_t) * ns);
        s->ns = s->s ? ns : 0;
    }
    return s;
}

static sel_t *parse_complex(cur_t *c, uint32_t *spec, uint8_t *pseudo, int *ok)
{
    sel_t *right = NULL;
    skip_ws(c);
    for (;;) {
        uint8_t comb = ' ';
        if (right) {
            const char *before = c->p;
            skip_ws(c);
            if (c->p >= c->end || *c->p == ',' || *c->p == '{' || *c->p == ')') break;
            if (*c->p == '>' || *c->p == '+' || *c->p == '~') { comb = *c->p++; skip_ws(c); }
            else if (c->p == before) { *ok = 0; break; }
        }
        if (*pseudo) { *ok = 0; break; }        // nothing may follow ::before
        sel_t *s = parse_compound(c, spec, pseudo, ok);
        if (!s || !*ok) { *ok = 0; break; }
        s->left = right;
        s->comb = right ? comb : 0;
        right = s;
    }
    return right;
}

// ================================================================ matching

static int has_word(const char *list, const char *w, int ci)
{
    if (!list) return 0;
    int n = strlen(w);
    const char *p = list;
    while (*p) {
        while (*p && ws_char(*p)) p++;
        const char *s = p;
        while (*p && !ws_char(*p)) p++;
        if (p - s == n && (ci ? web_strnieq(s, w, n) : !memcmp(s, w, n))) return 1;
    }
    return 0;
}

static int nth_ok(int a, int b, int idx)     // idx counts from 1
{
    if (!a) return idx == b;
    int k = idx - b;
    return k % a == 0 && k / a >= 0;
}

static int sibling_index(const web_node_t *n, int of_type, int from_end)
{
    int i = 1;
    for (const web_node_t *s = from_end ? n->next : n->prev; s; s = from_end ? s->next : s->prev)
        if (s->type == N_ELEM && (!of_type || (s->tag == n->tag && (n->tag || !strcmp(s->name, n->name))))) i++;
    return i;
}

static int match_sel(web_doc_t *d, const sel_t *s, const web_node_t *n);

static int match_compound(web_doc_t *d, const sel_t *s, const web_node_t *n)
{
    if (n->type != N_ELEM) return 0;
    if (s->tag && s->tag != n->tag) return 0;
    if (s->tag_name && !s->tag && strcmp(s->tag_name, n->name)) return 0;
    for (int i = 0; i < s->ns; i++) {
        const simple_t *x = &s->s[i];
        switch (x->type) {
        case S_ID: if (!n->id || strcmp(n->id, x->name)) return 0; break;
        case S_CLASS: if (!has_word(n->cls, x->name, 0)) return 0; break;
        case S_ATTR: {
            const char *v = dom_attr(n, x->name);
            if (!v) return 0;
            int vl = strlen(v), xl = x->val ? strlen(x->val) : 0;
            switch (x->op) {
            case A_EXISTS: break;
            case A_EQ: if (x->ci ? !web_strieq(v, x->val) : strcmp(v, x->val)) return 0; break;
            case A_WORD: if (!has_word(v, x->val, x->ci)) return 0; break;
            case A_DASH: if (!(vl >= xl && web_strnieq(v, x->val, xl) && (vl == xl || v[xl] == '-'))) return 0; break;
            case A_PREFIX: if (!xl || vl < xl || (x->ci ? !web_strnieq(v, x->val, xl) : memcmp(v, x->val, xl))) return 0; break;
            case A_SUFFIX: if (!xl || vl < xl || (x->ci ? !web_strnieq(v + vl - xl, x->val, xl) : memcmp(v + vl - xl, x->val, xl))) return 0; break;
            case A_SUBSTR: if (!xl || !strstr(v, x->val)) return 0; break;
            }
            break;
        }
        case S_PSEUDO:
            switch (x->op) {
            case PC_FIRST_CHILD: if (sibling_index(n, 0, 0) != 1) return 0; break;
            case PC_LAST_CHILD: if (sibling_index(n, 0, 1) != 1) return 0; break;
            case PC_ONLY_CHILD: if (sibling_index(n, 0, 0) != 1 || sibling_index(n, 0, 1) != 1) return 0; break;
            case PC_FIRST_OF_TYPE: if (sibling_index(n, 1, 0) != 1) return 0; break;
            case PC_LAST_OF_TYPE: if (sibling_index(n, 1, 1) != 1) return 0; break;
            case PC_ONLY_OF_TYPE: if (sibling_index(n, 1, 0) != 1 || sibling_index(n, 1, 1) != 1) return 0; break;
            case PC_NTH_CHILD: if (!nth_ok(x->a, x->b, sibling_index(n, 0, 0))) return 0; break;
            case PC_NTH_LAST_CHILD: if (!nth_ok(x->a, x->b, sibling_index(n, 0, 1))) return 0; break;
            case PC_NTH_OF_TYPE: if (!nth_ok(x->a, x->b, sibling_index(n, 1, 0))) return 0; break;
            case PC_NTH_LAST_OF_TYPE: if (!nth_ok(x->a, x->b, sibling_index(n, 1, 1))) return 0; break;
            case PC_ROOT: if (n != d->html) return 0; break;
            case PC_EMPTY:
                for (web_node_t *c = n->first; c; c = c->next) if (c->type == N_ELEM || (c->type == N_TEXT && c->text_len)) return 0;
                break;
            case PC_LINK: if (!((n->tag == T_a || n->tag == T_area) && dom_attr(n, "href"))) return 0; break;
            case PC_CHECKED: {
                int on = n->checked >= 0 ? n->checked : dom_attr(n, "checked") != NULL;
                if (n->tag == T_option) on = dom_attr(n, "selected") != NULL;
                if (!on) return 0;
                break;
            }
            case PC_DISABLED: if (!dom_attr(n, "disabled")) return 0; break;
            case PC_ENABLED: if (dom_attr(n, "disabled")) return 0; break;
            case PC_HAS_FOCUS: if (d->focus != n) return 0; break;
            case PC_NOT:
                for (int k = 0; k < x->nlist; k++) if (match_sel(d, x->list[k], n)) return 0;
                break;
            case PC_IS: {
                int any = 0;
                for (int k = 0; k < x->nlist && !any; k++) any = match_sel(d, x->list[k], n);
                if (!any) return 0;
                break;
            }
            default: return 0;
            }
            break;
        }
    }
    return 1;
}

static int match_sel(web_doc_t *d, const sel_t *s, const web_node_t *n)
{
    if (!match_compound(d, s, n)) return 0;
    if (!s->left) return 1;
    const sel_t *l = s->left;
    switch (s->comb) {
    case '>': return n->parent && match_sel(d, l, n->parent);
    case '+': {
        const web_node_t *p = n->prev;
        while (p && p->type != N_ELEM) p = p->prev;
        return p && match_sel(d, l, p);
    }
    case '~':
        for (const web_node_t *p = n->prev; p; p = p->prev) if (p->type == N_ELEM && match_sel(d, l, p)) return 1;
        return 0;
    default:
        for (const web_node_t *p = n->parent; p && p->type == N_ELEM; p = p->parent) if (match_sel(d, l, p)) return 1;
        return 0;
    }
}

// ================================================================ selectors for scripts

struct sel_list { const char *text; struct sel_list *next; int n; sel_t *s[16]; };

sel_list_t *css_parse_selectors(web_doc_t *d, const char *text)
{
    // scripts ask for the same few selectors again and again: each is parsed once per document
    for (sel_list_t *l = d->sel_cache; l; l = l->next) if (!strcmp(l->text, text)) return l->n ? l : NULL;
    sel_list_t *l = ar_alloc(&d->ar, sizeof(sel_list_t));
    if (!l || !(l->text = ar_strndup(&d->ar, text, strlen(text)))) return NULL;
    cur_t c = {d, text, text + strlen(text), NULL};
    for (;;) {
        skip_ws(&c);
        uint32_t sp = 0;
        uint8_t pe = 0;
        int ok = 1;
        sel_t *s = parse_complex(&c, &sp, &pe, &ok);
        if (!s || !ok || pe || l->n == 16) { l->n = 0; break; }
        l->s[l->n++] = s;
        skip_ws(&c);
        if (c.p < c.end && *c.p == ',') { c.p++; continue; }
        if (c.p < c.end) l->n = 0;
        break;
    }
    l->next = d->sel_cache;
    d->sel_cache = l;
    return l->n ? l : NULL;
}

int css_matches(web_doc_t *d, const sel_list_t *l, const web_node_t *n)
{
    if (!l || !n || n->type != N_ELEM) return 0;
    for (int i = 0; i < l->n; i++) if (match_sel(d, l->s[i], n)) return 1;
    return 0;
}

// ================================================================ sheets

static void sheet_add(sheet_t *sh, rule_t *r)
{
    if (sh->nrules == sh->cap) {
        int nc = sh->cap ? sh->cap * 2 : 64;
        rule_t **nr = realloc(sh->rules, nc * sizeof(rule_t *));
        if (!nr) return;
        sh->rules = nr;
        sh->cap = nc;
    }
    sh->rules[sh->nrules++] = r;
}

// the declarations of a block (or a style attribute), up to '}' or the end
static decl_t *parse_decls(cur_t *c, int *count)
{
    decl_t tmp[96];
    int n = 0;
    for (;;) {
        skip_ws(c);
        if (c->p >= c->end) break;
        if (*c->p == '}') break;
        if (*c->p == ';') { c->p++; continue; }
        const char *ns = c->p;
        while (c->p < c->end && *c->p != ':' && *c->p != ';' && *c->p != '}' && !ws_char(*c->p)) c->p++;
        int nlen = (int)(c->p - ns);
        skip_ws(c);
        if (c->p >= c->end || *c->p != ':') {
            // not a declaration (a nested rule, a typo): skip to the next ';' or past a block
            int depth = 0;
            while (c->p < c->end) {
                if (*c->p == '{') depth++;
                else if (*c->p == '}') { if (!depth) break; if (!--depth) { c->p++; break; } }
                else if (*c->p == ';' && !depth) { c->p++; break; }
                c->p++;
            }
            continue;
        }
        c->p++;
        skip_ws(c);
        const char *vs = c->p;
        int depth = 0;
        char q = 0;
        while (c->p < c->end) {
            char ch = *c->p;
            if (q) { if (ch == '\\') c->p++; else if (ch == q) q = 0; }
            else if (ch == '"' || ch == '\'') q = ch;
            else if (ch == '(') depth++;
            else if (ch == ')') { if (depth) depth--; }
            else if ((ch == ';' || ch == '}') && !depth) break;
            c->p++;
        }
        const char *ve = c->p;
        while (ve > vs && ws_char(ve[-1])) ve--;
        int important = 0;
        // "!important" at the end
        const char *bang = ve;
        while (bang > vs && bang[-1] != '!') bang--;
        if (bang > vs && web_strnieq(bang, "important", 9) && ve - bang == 9) { important = 1; ve = bang - 1; while (ve > vs && ws_char(ve[-1])) ve--; }
        if (n >= (int)(sizeof(tmp) / sizeof(tmp[0]))) continue;
        decl_t *dc = &tmp[n];
        if (nlen > 2 && ns[0] == '-' && ns[1] == '-') {
            // "name\0value"
            char *v = ar_alloc(&c->d->ar, nlen + (ve - vs) + 2);
            if (!v) continue;
            memcpy(v, ns, nlen);
            v[nlen] = 0;
            memcpy(v + nlen + 1, vs, ve - vs);
            dc->prop = PR_VAR;
            dc->value = v;
        } else {
            int id = prop_id(ns, nlen);
            if (id < 0) continue;
            dc->prop = id;
            if (c->base && ve - vs > 4 && strstr(ar_strndup(&c->d->ar, vs, ve - vs), "url(")) dc->value = abs_urls(c->d, c->base, vs, (int)(ve - vs));
            else dc->value = ar_strndup(&c->d->ar, vs, ve - vs);
            if (!dc->value) continue;
        }
        dc->important = important;
        n++;
    }
    *count = n;
    if (!n) return NULL;
    decl_t *out = ar_alloc(&c->d->ar, sizeof(decl_t) * n);
    if (out) memcpy(out, tmp, sizeof(decl_t) * n);
    else *count = 0;
    return out;
}

static void skip_block(cur_t *c)
{
    // from just after '{' to just after its '}'
    int depth = 1;
    char q = 0;
    while (c->p < c->end && depth) {
        char ch = *c->p++;
        if (q) { if (ch == '\\') c->p++; else if (ch == q) q = 0; }
        else if (ch == '"' || ch == '\'') q = ch;
        else if (ch == '/' && c->p < c->end && *c->p == '*') { c->p--; skip_ws(c); }
        else if (ch == '{') depth++;
        else if (ch == '}') depth--;
    }
}

static void parse_rules(cur_t *c, sheet_t *sh, const char *media, int nested);

static void parse_rules(cur_t *c, sheet_t *sh, const char *media, int nested)
{
    web_doc_t *d = c->d;
    for (;;) {
        skip_ws(c);
        if (c->p >= c->end) return;
        if (*c->p == '}') { if (nested) { c->p++; return; } c->p++; continue; }
        if (c->p + 4 <= c->end && (!memcmp(c->p, "<!--", 4))) { c->p += 4; continue; }
        if (c->p + 3 <= c->end && (!memcmp(c->p, "-->", 3))) { c->p += 3; continue; }
        if (*c->p == '@') {
            c->p++;
            const char *name = read_ident(c, 1);
            const char *ps = c->p;
            while (c->p < c->end && *c->p != '{' && *c->p != ';') c->p++;
            const char *pe = c->p;
            if (c->p >= c->end) return;
            if (*c->p == ';') {                         // @import, @charset, @namespace
                c->p++;
                if (name && !strcmp(name, "import") && !nested) {
                    // url("x") or "x", perhaps with media (not looked at)
                    while (ps < pe && ws_char(*ps)) ps++;
                    if (pe - ps > 4 && web_strnieq(ps, "url(", 4)) ps += 4;
                    while (ps < pe && ws_char(*ps)) ps++;
                    char q = ps < pe && (*ps == '"' || *ps == '\'') ? *ps++ : 0;
                    const char *ue = ps;
                    while (ue < pe && (q ? *ue != q : *ue != ')' && !ws_char(*ue))) ue++;
                    char raw[512], u[1024];
                    int ul = ue - ps < (int)sizeof(raw) - 1 ? (int)(ue - ps) : (int)sizeof(raw) - 1;
                    memcpy(raw, ps, ul);
                    raw[ul] = 0;
                    if (ul) {
                        url_resolve(c->base ? c->base : d->base ? d->base : d->url, raw, u, sizeof(u));
                        if (u[0]) css_import(d, sh, u);
                    }
                }
                continue;
            }
            c->p++;
            if (name && (!strcmp(name, "media") || !strcmp(name, "supports") || !strcmp(name, "layer") ||
                         !strcmp(name, "document") || !strcmp(name, "-moz-document") || !strcmp(name, "container"))) {
                const char *m = media;
                if (!strcmp(name, "media")) {
                    while (ps < pe && ws_char(*ps)) ps++;
                    while (pe > ps && ws_char(pe[-1])) pe--;
                    if (media) {
                        // nested @media: both must hold
                        int l1 = strlen(media);
                        char *mm = ar_alloc(&d->ar, l1 + (pe - ps) + 8);
                        if (mm) { memcpy(mm, media, l1); memcpy(mm + l1, " and ", 5); memcpy(mm + l1 + 5, ps, pe - ps); }
                        m = mm;
                    } else m = ar_strndup(&d->ar, ps, pe - ps);
                } else if (!strcmp(name, "supports")) {
                    // "not (...)" blocks are for browsers without the feature: assume we are not one
                    const char *q = ps;
                    while (q < pe && ws_char(*q)) q++;
                    if (pe - q >= 3 && web_strnieq(q, "not", 3)) { skip_block(c); continue; }
                    if (strstr(ar_strndup(&d->ar, ps, pe - ps), "display: grid") || strstr(ar_strndup(&d->ar, ps, pe - ps), "display:grid")) { skip_block(c); continue; }
                } else if (!strcmp(name, "container")) { skip_block(c); continue; }
                parse_rules(c, sh, m, 1);
            } else skip_block(c);               // @font-face, @keyframes, @page...
            continue;
        }
        // a rule: its selectors, then its declarations
        const char *ss = c->p;
        while (c->p < c->end && *c->p != '{') {
            if (*c->p == '"' || *c->p == '\'') { char q = *c->p++; while (c->p < c->end && *c->p != q) c->p++; }
            if (*c->p == '}') break;
            c->p++;
        }
        if (c->p >= c->end) return;
        if (*c->p == '}') { c->p++; continue; }
        const char *se = c->p;
        c->p++;
        int ndecls;
        decl_t *decls = parse_decls(c, &ndecls);
        if (c->p < c->end && *c->p == '}') c->p++;
        if (!ndecls) continue;
        cur_t sc = {d, ss, se, NULL};
        for (;;) {
            uint32_t spec = 0;
            uint8_t pseudo = 0;
            int ok = 1;
            sel_t *s = parse_complex(&sc, &spec, &pseudo, &ok);
            skip_ws(&sc);
            if (ok && s && (sc.p >= sc.end || *sc.p == ',')) {
                rule_t *r = ar_alloc(&d->ar, sizeof(rule_t));
                if (r) {
                    r->sel = s;
                    r->decls = decls;
                    r->ndecls = ndecls;
                    r->media = media;
                    r->spec = spec;
                    r->order = ++d->rule_order;
                    r->pseudo = pseudo;
                    sheet_add(sh, r);
                }
            }
            // on to the next selector of the list
            int depth = 0;
            while (sc.p < sc.end && (*sc.p != ',' || depth)) { if (*sc.p == '(') depth++; else if (*sc.p == ')') depth--; sc.p++; }
            if (sc.p >= sc.end) break;
            sc.p++;
        }
    }
}

void css_parse_sheet(web_doc_t *d, sheet_t *sh, const char *css, int len, const char *base_url, const char *media)
{
    cur_t c = {d, css, css + len, base_url && *base_url ? base_url : NULL};
    if (media && *media) sh->media = ar_strndup(&d->ar, media, strlen(media));
    parse_rules(&c, sh, NULL, 0);
}

// ================================================================ media queries

static int eval_media_one(web_doc_t *d, const char *s, const char *e)
{
    int neg = 0, ok = 1;
    const char *p = s;
    while (p < e && ws_char(*p)) p++;
    if (e - p >= 4 && web_strnieq(p, "not ", 4)) { neg = 1; p += 4; }
    if (e - p >= 5 && web_strnieq(p, "only ", 5)) p += 5;
    while (p < e) {
        while (p < e && ws_char(*p)) p++;
        if (p >= e) break;
        if (e - p >= 4 && web_strnieq(p, "and ", 4)) { p += 4; continue; }
        if (*p == '(') {
            const char *q = p + 1;
            int depth = 1;
            const char *close = q;
            while (close < e && depth) { if (*close == '(') depth++; else if (*close == ')') depth--; if (depth) close++; }
            char f[96];
            int fl = (int)(close - q);
            if (fl >= (int)sizeof(f)) fl = sizeof(f) - 1;
            int k = 0;
            for (int i = 0; i < fl; i++) if (!ws_char(q[i])) f[k++] = lc((unsigned char)q[i]);
            f[k] = 0;
            p = close < e ? close + 1 : e;
            const char *colon = strchr(f, ':');
            float v = 0;
            if (colon) {
                v = (float)atof(colon + 1);
                if (strstr(colon, "em")) v *= 16;
            }
            if (!strncmp(f, "max-width:", 10)) ok &= d->media_w <= v;
            else if (!strncmp(f, "min-width:", 10)) ok &= d->media_w >= v;
            else if (!strncmp(f, "max-height:", 11)) ok &= d->media_h <= v;
            else if (!strncmp(f, "min-height:", 11)) ok &= d->media_h >= v;
            else if (!strncmp(f, "max-device-width:", 17)) ok &= d->media_w <= v;
            else if (!strncmp(f, "min-device-width:", 17)) ok &= d->media_w >= v;
            else if (!strncmp(f, "orientation:", 12)) ok &= !strcmp(colon + 1, d->media_w >= d->media_h ? "landscape" : "portrait");
            else if (!strncmp(f, "prefers-color-scheme:", 21)) ok &= !strcmp(colon + 1, "light");
            else if (!strncmp(f, "prefers-reduced-motion:", 23)) ok &= !strcmp(colon + 1, "reduce");
            else if (!strncmp(f, "hover:", 6) || !strncmp(f, "any-hover:", 10)) ok &= !strcmp(colon + 1, "hover");
            else if (!strncmp(f, "pointer:", 8) || !strncmp(f, "any-pointer:", 12)) ok &= !strcmp(colon + 1, "fine");
            else if (!strncmp(f, "width>=", 7) || !strncmp(f, "min-width>=", 11)) ok &= d->media_w >= atof(strchr(f, '=') + 1);
            else if (!strncmp(f, "width<=", 7)) ok &= d->media_w <= atof(strchr(f, '=') + 1);
            else if (!strncmp(f, "width<", 6)) ok &= d->media_w < atof(f + 6);
            else if (!strncmp(f, "width>", 6)) ok &= d->media_w > atof(f + 6);
            else if (!strncmp(f, "min-resolution:", 15) || !strncmp(f, "-webkit-min-device-pixel-ratio:", 31)) ok &= v <= 1.0f || strstr(f, "dpi") != NULL;
            else if (!strncmp(f, "color", 5) || !strncmp(f, "monochrome", 10) || !strncmp(f, "grid", 4)) ok &= f[0] == 'c';
            else ok = 0;
            continue;
        }
        const char *ws = p;
        while (p < e && !ws_char(*p) && *p != '(') p++;
        int wl = (int)(p - ws);
        if ((wl == 6 && web_strnieq(ws, "screen", 6)) || (wl == 3 && web_strnieq(ws, "all", 3))) continue;
        ok = 0;     // print, speech, tv...
    }
    return neg ? !ok : ok;
}

static int eval_media(web_doc_t *d, const char *m)
{
    if (!m || !*m) return 1;
    const char *p = m;
    for (;;) {
        const char *c = p;
        int depth = 0;
        while (*c && (*c != ',' || depth)) { if (*c == '(') depth++; else if (*c == ')') depth--; c++; }
        if (eval_media_one(d, p, c)) return 1;
        if (!*c) return 0;
        p = c + 1;
    }
}

// ================================================================ values

#define CURRENT_COLOR 0x00010203u

static const struct { const char *n; uint32_t c; } s_colors[] = {
    {"black", 0x000000}, {"white", 0xFFFFFF}, {"red", 0xFF0000}, {"green", 0x008000}, {"blue", 0x0000FF},
    {"yellow", 0xFFFF00}, {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xC0C0C0}, {"maroon", 0x800000},
    {"purple", 0x800080}, {"fuchsia", 0xFF00FF}, {"magenta", 0xFF00FF}, {"lime", 0x00FF00}, {"olive", 0x808000},
    {"navy", 0x000080}, {"teal", 0x008080}, {"aqua", 0x00FFFF}, {"cyan", 0x00FFFF}, {"orange", 0xFFA500},
    {"aliceblue", 0xF0F8FF}, {"antiquewhite", 0xFAEBD7}, {"aquamarine", 0x7FFFD4}, {"azure", 0xF0FFFF},
    {"beige", 0xF5F5DC}, {"bisque", 0xFFE4C4}, {"blanchedalmond", 0xFFEBCD}, {"blueviolet", 0x8A2BE2},
    {"brown", 0xA52A2A}, {"burlywood", 0xDEB887}, {"cadetblue", 0x5F9EA0}, {"chartreuse", 0x7FFF00},
    {"chocolate", 0xD2691E}, {"coral", 0xFF7F50}, {"cornflowerblue", 0x6495ED}, {"cornsilk", 0xFFF8DC},
    {"crimson", 0xDC143C}, {"darkblue", 0x00008B}, {"darkcyan", 0x008B8B}, {"darkgoldenrod", 0xB8860B},
    {"darkgray", 0xA9A9A9}, {"darkgrey", 0xA9A9A9}, {"darkgreen", 0x006400}, {"darkkhaki", 0xBDB76B},
    {"darkmagenta", 0x8B008B}, {"darkolivegreen", 0x556B2F}, {"darkorange", 0xFF8C00}, {"darkorchid", 0x9932CC},
    {"darkred", 0x8B0000}, {"darksalmon", 0xE9967A}, {"darkseagreen", 0x8FBC8F}, {"darkslateblue", 0x483D8B},
    {"darkslategray", 0x2F4F4F}, {"darkslategrey", 0x2F4F4F}, {"darkturquoise", 0x00CED1}, {"darkviolet", 0x9400D3},
    {"deeppink", 0xFF1493}, {"deepskyblue", 0x00BFFF}, {"dimgray", 0x696969}, {"dimgrey", 0x696969},
    {"dodgerblue", 0x1E90FF}, {"firebrick", 0xB22222}, {"floralwhite", 0xFFFAF0}, {"forestgreen", 0x228B22},
    {"gainsboro", 0xDCDCDC}, {"ghostwhite", 0xF8F8FF}, {"gold", 0xFFD700}, {"goldenrod", 0xDAA520},
    {"greenyellow", 0xADFF2F}, {"honeydew", 0xF0FFF0}, {"hotpink", 0xFF69B4}, {"indianred", 0xCD5C5C},
    {"indigo", 0x4B0082}, {"ivory", 0xFFFFF0}, {"khaki", 0xF0E68C}, {"lavender", 0xE6E6FA},
    {"lavenderblush", 0xFFF0F5}, {"lawngreen", 0x7CFC00}, {"lemonchiffon", 0xFFFACD}, {"lightblue", 0xADD8E6},
    {"lightcoral", 0xF08080}, {"lightcyan", 0xE0FFFF}, {"lightgoldenrodyellow", 0xFAFAD2}, {"lightgray", 0xD3D3D3},
    {"lightgrey", 0xD3D3D3}, {"lightgreen", 0x90EE90}, {"lightpink", 0xFFB6C1}, {"lightsalmon", 0xFFA07A},
    {"lightseagreen", 0x20B2AA}, {"lightskyblue", 0x87CEFA}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899},
    {"lightsteelblue", 0xB0C4DE}, {"lightyellow", 0xFFFFE0}, {"limegreen", 0x32CD32}, {"linen", 0xFAF0E6},
    {"mediumaquamarine", 0x66CDAA}, {"mediumblue", 0x0000CD}, {"mediumorchid", 0xBA55D3}, {"mediumpurple", 0x9370DB},
    {"mediumseagreen", 0x3CB371}, {"mediumslateblue", 0x7B68EE}, {"mediumspringgreen", 0x00FA9A},
    {"mediumturquoise", 0x48D1CC}, {"mediumvioletred", 0xC71585}, {"midnightblue", 0x191970}, {"mintcream", 0xF5FFFA},
    {"mistyrose", 0xFFE4E1}, {"moccasin", 0xFFE4B5}, {"navajowhite", 0xFFDEAD}, {"oldlace", 0xFDF5E6},
    {"olivedrab", 0x6B8E23}, {"orangered", 0xFF4500}, {"orchid", 0xDA70D6}, {"palegoldenrod", 0xEEE8AA},
    {"palegreen", 0x98FB98}, {"paleturquoise", 0xAFEEEE}, {"palevioletred", 0xDB7093}, {"papayawhip", 0xFFEFD5},
    {"peachpuff", 0xFFDAB9}, {"peru", 0xCD853F}, {"pink", 0xFFC0CB}, {"plum", 0xDDA0DD}, {"powderblue", 0xB0E0E6},
    {"rebeccapurple", 0x663399}, {"rosybrown", 0xBC8F8F}, {"royalblue", 0x4169E1}, {"saddlebrown", 0x8B4513},
    {"salmon", 0xFA8072}, {"sandybrown", 0xF4A460}, {"seagreen", 0x2E8B57}, {"seashell", 0xFFF5EE},
    {"sienna", 0xA0522D}, {"skyblue", 0x87CEEB}, {"slateblue", 0x6A5ACD}, {"slategray", 0x708090},
    {"slategrey", 0x708090}, {"snow", 0xFFFAFA}, {"springgreen", 0x00FF7F}, {"steelblue", 0x4682B4},
    {"tan", 0xD2B48C}, {"thistle", 0xD8BFD8}, {"tomato", 0xFF6347}, {"turquoise", 0x40E0D0}, {"violet", 0xEE82EE},
    {"wheat", 0xF5DEB3}, {"whitesmoke", 0xF5F5F5}, {"yellowgreen", 0x9ACD32},
    // system colours
    {"canvas", 0xFFFFFF}, {"canvastext", 0x000000}, {"buttonface", 0xDDDDDD}, {"buttontext", 0x000000},
    {"linktext", 0x0000EE}, {"graytext", 0x808080}, {"field", 0xFFFFFF}, {"fieldtext", 0x000000},
    {"highlight", 0x3399FF}, {"highlighttext", 0xFFFFFF}, {"window", 0xFFFFFF}, {"windowtext", 0x000000},
};

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

static float num_at(const char **pp, int *pct)
{
    const char *p = *pp;
    while (ws_char(*p) || *p == ',') p++;
    float v = 0, frac = 0.1f;
    int sign = 1, any = 0;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * frac; frac *= 0.1f; any = 1; } }
    if ((*p == 'e' || *p == 'E') && (p[1] == '-' || p[1] == '+' || (p[1] >= '0' && p[1] <= '9'))) {
        p++;
        int es = 1, ev = 0;
        if (*p == '-') { es = -1; p++; } else if (*p == '+') p++;
        while (*p >= '0' && *p <= '9') ev = ev * 10 + (*p++ - '0');
        while (ev--) v = es > 0 ? v * 10 : v / 10;
    }
    if (pct) *pct = 0;
    if (*p == '%') { if (pct) *pct = 1; p++; }
    else if (web_strnieq(p, "deg", 3)) p += 3;
    else if (web_strnieq(p, "turn", 4)) { v *= 360; p += 4; }
    while (ws_char(*p)) p++;
    *pp = any ? p : *pp;
    return sign * v;
}

static uint32_t hsl_rgb(float h, float s, float l)
{
    h = h - 360 * web_floor(h / 360);
    s /= 100; l /= 100;
    float t = 2 * l - 1;
    float c = (1 - (t < 0 ? -t : t)) * s;
    float hp = h / 60, m2 = hp - 2 * web_floor(hp / 2) - 1;
    float x = c * (1 - (m2 < 0 ? -m2 : m2));
    float r = 0, g = 0, b = 0;
    if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
    else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
    float m = l - c / 2;
    int R = (int)((r + m) * 255 + 0.5f), G = (int)((g + m) * 255 + 0.5f), B = (int)((b + m) * 255 + 0.5f);
    R = R < 0 ? 0 : R > 255 ? 255 : R; G = G < 0 ? 0 : G > 255 ? 255 : G; B = B < 0 ? 0 : B > 255 ? 255 : B;
    return R << 16 | G << 8 | B;
}

// a colour at the start of s; returns its length (0 if none). currentColor gives CURRENT_COLOR.
static int parse_color_at(const char *s, uint32_t *out)
{
    const char *p = s;
    if (*p == '#') {
        p++;
        int n = 0;
        while (hexv((unsigned char)p[n]) >= 0) n++;
        uint32_t v = 0;
        if (n == 3 || n == 4) {
            int r = hexv(p[0]), g = hexv(p[1]), b = hexv(p[2]), a = n == 4 ? hexv(p[3]) : 15;
            v = (uint32_t)(a * 17) << 24 | (r * 17) << 16 | (g * 17) << 8 | (b * 17);
        } else if (n == 6 || n == 8) {
            for (int i = 0; i < 6; i++) v = v << 4 | hexv(p[i]);
            int a = n == 8 ? hexv(p[6]) * 16 + hexv(p[7]) : 255;
            v |= (uint32_t)a << 24;
        } else return 0;
        *out = v;
        return 1 + n;
    }
    if (web_strnieq(p, "rgb", 3) || web_strnieq(p, "hsl", 3)) {
        int hsl = lc(*p) == 'h';
        p += 3;
        if (lc(*p) == 'a') p++;
        if (*p != '(') return 0;
        p++;
        float v[4] = {0, 0, 0, 1};
        int k = 0;
        while (*p && *p != ')' && k < 4) {
            while (ws_char(*p) || *p == ',' || *p == '/') p++;
            if (*p == ')') break;
            int pct;
            const char *before = p;
            float x = num_at(&p, &pct);
            if (p == before) { while (*p && *p != ')' && !ws_char(*p) && *p != ',') p++; continue; }   // "none", var leftovers
            if (k == 3) v[3] = pct ? x / 100 : x;
            else if (!hsl && pct) v[k] = x * 2.55f;
            else v[k] = x;
            k++;
        }
        if (*p == ')') p++;
        uint32_t rgb;
        if (hsl) rgb = hsl_rgb(v[0], v[1], v[2]);
        else {
            int r = (int)(v[0] + 0.5f), g = (int)(v[1] + 0.5f), b = (int)(v[2] + 0.5f);
            r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
            rgb = r << 16 | g << 8 | b;
        }
        int a = (int)(v[3] * 255 + 0.5f);
        a = a < 0 ? 0 : a > 255 ? 255 : a;
        *out = (uint32_t)a << 24 | rgb;
        return (int)(p - s);
    }
    int n = 0;
    while ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z')) n++;
    if (!n) return 0;
    if (n == 11 && web_strnieq(s, "transparent", 11)) { *out = 0; return n; }
    if (n == 12 && web_strnieq(s, "currentcolor", 12)) { *out = CURRENT_COLOR; return n; }
    for (unsigned i = 0; i < sizeof(s_colors) / sizeof(s_colors[0]); i++)
        if ((int)strlen(s_colors[i].n) == n && web_strnieq(s, s_colors[i].n, n)) { *out = 0xFF000000u | s_colors[i].c; return n; }
    return 0;
}

int css_parse_color(const char *s, uint32_t *out)
{
    while (ws_char(*s)) s++;
    return parse_color_at(s, out) > 0;
}

// lengths: the context they are computed in
typedef struct { float em, rem, vw, vh; } units_t;

static int parse_len_at(const char **pp, const units_t *u, len_t *out);

// calc(), min(), max(), clamp(): a sum of terms px + pct%
static int parse_calc(const char **pp, const units_t *u, len_t *out, int fn)
{
    const char *p = *pp;
    len_t acc = {0, 0, LK_LEN}, vals[3];
    int nv = 0;
    float sign = 1;
    for (;;) {
        while (ws_char(*p)) p++;
        if (*p == ')' || !*p) { if (*p) p++; break; }
        if (*p == ',') { if (fn && nv < 3) vals[nv++] = acc; acc.px = acc.pct = 0; sign = 1; p++; continue; }
        if (*p == '+') { sign = 1; p++; continue; }
        if (*p == '-' && ws_char(p[1])) { sign = -1; p++; continue; }
        len_t t;
        if (*p == '(') { p++; if (!parse_calc(&p, u, &t, 0)) return 0; }
        else if (!parse_len_at(&p, u, &t)) return 0;
        while (ws_char(*p)) p++;
        // products and quotients with plain numbers
        while (*p == '*' || *p == '/') {
            char op = *p++;
            while (ws_char(*p)) p++;
            int pct;
            const char *b = p;
            float f = num_at(&p, &pct);
            if (p == b) {
                len_t t2;
                if (*p == '(') { p++; if (!parse_calc(&p, u, &t2, 0)) return 0; }
                else if (!parse_len_at(&p, u, &t2)) return 0;
                if (op == '*') { float k = t.px; t = t2; t.px *= k; t.pct *= k; }   // number * length
                continue;
            }
            if (op == '*' && pct) { t.pct = t.px * f; t.px = 0; }     // a number times a percentage
            else if (op == '*') { t.px *= f; t.pct *= f; } else if (f) { t.px /= f; t.pct /= f; }
            while (ws_char(*p)) p++;
        }
        acc.px += sign * t.px;
        acc.pct += sign * t.pct;
        sign = 1;
    }
    *pp = p;
    if (fn && nv < 3) vals[nv++] = acc;
    if (fn == 1 || fn == 2) {       // min / max: pick by pixels when no percentages are involved
        *out = vals[0];
        for (int i = 1; i < nv; i++) {
            int pure = !vals[i].pct && !out->pct;
            if (pure ? (fn == 1 ? vals[i].px < out->px : vals[i].px > out->px) : (out->pct && !vals[i].pct && fn == 2))
                *out = vals[i];
        }
        return 1;
    }
    if (fn == 3) {                  // clamp(min, val, max)
        *out = nv > 1 ? vals[1] : vals[0];
        if (nv == 3 && !out->pct) {
            if (!vals[0].pct && out->px < vals[0].px) *out = vals[0];
            if (!vals[2].pct && out->px > vals[2].px) *out = vals[2];
        }
        return 1;
    }
    *out = acc;
    return 1;
}

static int parse_len_at(const char **pp, const units_t *u, len_t *out)
{
    const char *p = *pp;
    while (ws_char(*p)) p++;
    out->kind = LK_LEN;
    out->px = out->pct = 0;
    if (web_strnieq(p, "calc(", 5) || web_strnieq(p, "-webkit-calc(", 13)) { p = strchr(p, '(') + 1; if (!parse_calc(&p, u, out, 0)) return 0; *pp = p; return 1; }
    if (web_strnieq(p, "min(", 4)) { p += 4; if (!parse_calc(&p, u, out, 1)) return 0; *pp = p; return 1; }
    if (web_strnieq(p, "max(", 4)) { p += 4; if (!parse_calc(&p, u, out, 2)) return 0; *pp = p; return 1; }
    if (web_strnieq(p, "clamp(", 6)) { p += 6; if (!parse_calc(&p, u, out, 3)) return 0; *pp = p; return 1; }
    if (web_strnieq(p, "auto", 4) && !ident_char((unsigned char)p[4])) { out->kind = LK_AUTO; *pp = p + 4; return 1; }
    if (web_strnieq(p, "none", 4) && !ident_char((unsigned char)p[4])) { out->kind = LK_NONE; *pp = p + 4; return 1; }
    if (web_strnieq(p, "fit-content", 11) || web_strnieq(p, "max-content", 11) || web_strnieq(p, "min-content", 11)) {
        out->kind = LK_CONTENT; *pp = p + 11; return 1;
    }
    const char *s = p;
    float v = 0, frac = 0.1f;
    int sign = 1, any = 0;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * frac; frac *= 0.1f; any = 1; } }
    if (!any) { *pp = s; return 0; }
    if ((*p == 'e' || *p == 'E') && p[1] >= '0' && p[1] <= '9') { p++; int ev = 0; while (*p >= '0' && *p <= '9') ev = ev * 10 + (*p++ - '0'); while (ev--) v *= 10; }
    v *= sign;
    char unit[8];
    int n = 0;
    while (((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '%') && n < 7) unit[n++] = lc(*p++);
    unit[n] = 0;
    if (!n) out->px = v;                          // unitless (0, or a quirk)
    else if (!strcmp(unit, "px")) out->px = v;
    else if (!strcmp(unit, "%")) out->pct = v;
    else if (!strcmp(unit, "em")) out->px = v * u->em;
    else if (!strcmp(unit, "rem")) out->px = v * u->rem;
    else if (!strcmp(unit, "ex") || !strcmp(unit, "ch")) out->px = v * u->em * 0.5f;
    else if (!strcmp(unit, "vw")) out->px = v * u->vw / 100;
    else if (!strcmp(unit, "vh")) out->px = v * u->vh / 100;
    else if (!strcmp(unit, "vmin")) out->px = v * (u->vw < u->vh ? u->vw : u->vh) / 100;
    else if (!strcmp(unit, "vmax")) out->px = v * (u->vw > u->vh ? u->vw : u->vh) / 100;
    else if (!strcmp(unit, "dvh") || !strcmp(unit, "svh") || !strcmp(unit, "lvh")) out->px = v * u->vh / 100;
    else if (!strcmp(unit, "dvw") || !strcmp(unit, "svw") || !strcmp(unit, "lvw")) out->px = v * u->vw / 100;
    else if (!strcmp(unit, "pt")) out->px = v * 4 / 3;
    else if (!strcmp(unit, "pc")) out->px = v * 16;
    else if (!strcmp(unit, "in")) out->px = v * 96;
    else if (!strcmp(unit, "cm")) out->px = v * 96 / 2.54f;
    else if (!strcmp(unit, "mm")) out->px = v * 96 / 25.4f;
    else if (!strcmp(unit, "q")) out->px = v * 96 / 101.6f;
    else if (!strcmp(unit, "fr")) out->px = 0;
    else { *pp = s; return 0; }
    *pp = p;
    return 1;
}

static int parse_len(const char *v, const units_t *u, len_t *out)
{
    const char *p = v;
    if (!parse_len_at(&p, u, out)) return 0;
    while (ws_char(*p)) p++;
    return !*p || *p == '!';
}

static float len_px(len_t l, float ref) { return l.px + l.pct * ref / 100; }

// a keyword from a list "a|b|c" -> its index, -1
static int kw(const char *v, const char *list)
{
    int vl = 0;
    while (v[vl] && !ws_char(v[vl])) vl++;
    int idx = 0;
    const char *p = list;
    while (*p) {
        const char *e = p;
        while (*e && *e != '|') e++;
        if (e - p == vl && web_strnieq(p, v, vl)) return idx;
        idx++;
        p = *e ? e + 1 : e;
    }
    return -1;
}

static const char *next_word(const char *p)
{
    int depth = 0;
    while (*p && (depth || !ws_char(*p))) { if (*p == '(') depth++; else if (*p == ')') depth--; p++; }
    while (ws_char(*p)) p++;
    return p;
}

// ================================================================ applying declarations

typedef struct {
    web_doc_t *d;
    style_t *s;
    const style_t *parent;
    units_t u;
    web_node_t *n;
    const char *base;       // the address url() values are relative to
} ctx_t;

static const style_t *s_initial;

static void set_bg_image(ctx_t *c, const char *v)
{
    const char *u = v;
    while (*u && !web_strnieq(u, "url(", 4)) u++;
    if (!*u) return;
    u += 4;
    while (ws_char(*u)) u++;
    char q = 0;
    if (*u == '"' || *u == '\'') q = *u++;
    const char *e = u;
    while (*e && (q ? *e != q : (*e != ')' && !ws_char(*e)))) e++;
    char raw[1024], abs_[1024];
    int n = (int)(e - u) < (int)sizeof(raw) - 1 ? (int)(e - u) : (int)sizeof(raw) - 1;
    memcpy(raw, u, n);
    raw[n] = 0;
    url_resolve(c->base, raw, abs_, sizeof(abs_));
    if (abs_[0]) c->s->bg_image = ar_strndup(&c->d->ar, abs_, strlen(abs_));
}

// an angle at p (deg, turn, rad, grad; a bare 0): 1 and the degrees
static int angle_at(const char **pp, float *deg)
{
    const char *p = *pp;
    while (ws_char(*p)) p++;
    float v = 0, frac = 0.1f;
    int sign = 1, any = 0;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * frac; frac *= 0.1f; any = 1; } }
    if (!any) return 0;
    if (web_strnieq(p, "deg", 3)) p += 3;
    else if (web_strnieq(p, "turn", 4)) { v *= 360; p += 4; }
    else if (web_strnieq(p, "grad", 4)) { v *= 0.9f; p += 4; }
    else if (web_strnieq(p, "rad", 3)) { v *= 57.29578f; p += 3; }
    else if (v != 0 || ident_char((unsigned char)*p) || *p == '%') return 0;
    while (ws_char(*p)) p++;
    *deg = sign * v;
    *pp = p;
    return 1;
}

// a position (at ...): x then y, keywords or lengths
static void position_at(ctx_t *c, const char *p, const char *end, len_t *x, len_t *y)
{
    x->kind = y->kind = LK_LEN;
    x->px = y->px = 0;
    x->pct = y->pct = 50;
    int axis = 0;
    while (p < end && *p) {
        while (ws_char(*p)) p++;
        if (p >= end) break;
        int k = kw(p, "left|right|top|bottom|center");
        if (k >= 0) {
            if (k == 0 || k == 1) { x->px = 0; x->pct = k ? 100 : 0; axis = 1; }
            else if (k == 2 || k == 3) { y->px = 0; y->pct = k == 3 ? 100 : 0; axis = 1; }
            else axis++;
            p = next_word(p);
            continue;
        }
        len_t l;
        if (!parse_len_at(&p, &c->u, &l)) break;
        if (axis == 0) *x = l; else *y = l;
        axis++;
    }
}

// background(-image): the first gradient in v (linear, radial or conic, repeating or not)
static void set_gradient(ctx_t *c, const char *v)
{
    style_t *s = c->s;
    const char *g = v;
    int kind = -1, rep = 0;
    for (; *g; g++) {
        rep = web_strnieq(g, "repeating-", 10);
        const char *h = rep ? g + 10 : g;
        if (web_strnieq(h, "linear-gradient(", 16)) { kind = GR_LINEAR; g = h + 16; break; }
        if (web_strnieq(h, "radial-gradient(", 16)) { kind = GR_RADIAL; g = h + 16; break; }
        if (web_strnieq(h, "conic-gradient(", 15)) { kind = GR_CONIC; g = h + 15; break; }
    }
    if (kind < 0) return;
    grad_t *gr = ar_alloc(&c->d->ar, sizeof(grad_t));
    if (!gr) return;
    gr->kind = kind;
    gr->repeating = rep;
    gr->angle = kind == GR_LINEAR ? 180 : 0;
    gr->cx.kind = gr->cy.kind = LK_LEN;
    gr->cx.pct = gr->cy.pct = 50;
    const char *p = g;
    for (int arg = 0; *p && *p != ')'; arg++) {
        while (ws_char(*p) || *p == ',') p++;
        // this argument's end
        const char *e = p;
        for (int depth = 0; *e && (depth || (*e != ',' && *e != ')')); e++) { if (*e == '(') depth++; else if (*e == ')') depth--; }
        uint32_t col;
        int k = parse_color_at(p, &col);
        if (!k && arg == 0) {
            // the shape and direction (a copy of the argument, so that words end where it does)
            char buf[160];
            int bl = (int)(e - p) < (int)sizeof(buf) - 1 ? (int)(e - p) : (int)sizeof(buf) - 1;
            memcpy(buf, p, bl);
            buf[bl] = 0;
            const char *q = buf, *qe = buf + bl;
            p = e;
            e = qe;
            while (q < e) {
                while (ws_char(*q)) q++;
                if (q >= e) break;
                float deg;
                if (web_strnieq(q, "to ", 3)) {
                    q += 3;
                    int h = 0, vv = 0;
                    for (int i = 0; i < 2 && q < e; i++) {
                        while (ws_char(*q)) q++;
                        int w = kw(q, "top|right|bottom|left");
                        if (w == 0) vv = -1; else if (w == 2) vv = 1; else if (w == 1) h = 1; else if (w == 3) h = -1;
                        q = next_word(q);
                    }
                    gr->angle = h == 0 ? (vv < 0 ? 0 : 180) : vv == 0 ? (h > 0 ? 90 : 270) : h > 0 ? (vv < 0 ? 45 : 135) : (vv < 0 ? 315 : 225);
                } else if (web_strnieq(q, "from ", 5)) {
                    q += 5;
                    if (angle_at(&q, &deg)) gr->angle = deg;
                } else if (web_strnieq(q, "at ", 3)) {
                    position_at(c, q + 3, e, &gr->cx, &gr->cy);
                    q = e;
                } else if (kind == GR_LINEAR && angle_at(&q, &deg)) gr->angle = deg;
                else {
                    int w = kw(q, "circle|ellipse|closest-side|closest-corner|farthest-side|farthest-corner|contain|cover");
                    if (w == 0) gr->circle = 1;
                    else if (w == 2 || w == 6) gr->size = GS_CLOSEST_SIDE;
                    else if (w == 3) gr->size = GS_CLOSEST_CORNER;
                    else if (w == 4) gr->size = GS_FARTHEST_SIDE;
                    else if (w == 5 || w == 7) gr->size = GS_FARTHEST_CORNER;
                    q = next_word(q);
                }
            }
            continue;
        }
        if (!k) {
            // a position alone (a colour hint): taken as a stop of the colour before it
            p = e;
            continue;
        }
        if (col == CURRENT_COLOR) col = s->color;
        const char *q = p + k;
        len_t pos[2];
        int np = 0;
        while (q < e && np < 2) {
            while (ws_char(*q)) q++;
            if (q >= e) break;
            float deg;
            const char *q0 = q;
            if (kind == GR_CONIC && angle_at(&q, &deg) && q != q0) { pos[np].kind = LK_LEN; pos[np].px = 0; pos[np].pct = deg / 3.6f; np++; continue; }
            if (!parse_len_at(&q, &c->u, &pos[np]) || q == q0) break;
            np++;
        }
        for (int i = 0; i < (np ? np : 1) && gr->n < GRAD_STOPS; i++) {
            gr->col[gr->n] = col;
            if (np) gr->pos[gr->n] = pos[i]; else gr->pos[gr->n].kind = LK_AUTO;
            gr->n++;
        }
        p = e;
    }
    if (gr->n == 1) { s->bg_color = gr->col[0]; return; }
    if (gr->n < 2) return;
    s->grad = gr;
    s->has_grad = 1;
}

static void set_border_side(ctx_t *c, int side, const char *v)
{
    style_t *s = c->s;
    float w = 3;    // medium
    int style = BS_NONE;
    uint32_t col = CURRENT_COLOR;
    for (const char *p = v; *p; p = next_word(p)) {
        int k;
        len_t l;
        uint32_t cc;
        if ((k = kw(p, "none|solid|dashed|dotted|double|inset|outset|groove|ridge|hidden")) >= 0)
            style = k == 0 ? BS_NONE : k == 1 ? BS_SOLID : k == 2 ? BS_DASHED : k == 3 ? BS_DOTTED : k == 4 ? BS_DOUBLE :
                    k == 5 ? BS_INSET : k == 6 ? BS_OUTSET : k == 7 ? BS_GROOVE : k == 8 ? BS_RIDGE : BS_HIDDEN;
        else if ((k = kw(p, "thin|medium|thick")) >= 0) w = k == 0 ? 1 : k == 1 ? 3 : 5;
        else if (parse_color_at(p, &cc)) col = cc;
        else { const char *q = p; if (parse_len_at(&q, &c->u, &l)) w = l.px; }
    }
    s->border_w[side] = w;
    s->border_style[side] = style;
    s->border_color[side] = col;
}

// 1-4 values to top, right, bottom, left
static int four(const char *v, const units_t *u, len_t out[4])
{
    len_t l[4];
    int n = 0;
    const char *p = v;
    while (*p && n < 4) {
        while (ws_char(*p)) p++;
        if (!*p) break;
        if (!parse_len_at(&p, u, &l[n])) return 0;
        n++;
    }
    if (!n) return 0;
    out[0] = l[0];
    out[1] = n > 1 ? l[1] : l[0];
    out[2] = n > 2 ? l[2] : l[0];
    out[3] = n > 3 ? l[3] : n > 1 ? l[1] : l[0];
    return 1;
}

static void set_font_size(ctx_t *c, const char *v)
{
    float ps = c->parent ? c->parent->font_size : 16;
    int k = kw(v, "xx-small|x-small|small|medium|large|x-large|xx-large|xxx-large|smaller|larger");
    static const float sizes[] = {9, 10, 13, 16, 18, 24, 32, 48};
    if (k >= 0 && k < 8) c->s->font_size = sizes[k];
    else if (k == 8) c->s->font_size = ps / 1.2f;
    else if (k == 9) c->s->font_size = ps * 1.2f;
    else {
        units_t u = c->u;
        u.em = ps;
        len_t l;
        if (parse_len(v, &u, &l) && l.kind == LK_LEN) c->s->font_size = l.px + l.pct * ps / 100;
    }
    if (c->s->font_size < 1) c->s->font_size = 1;
    if (c->s->font_size > 200) c->s->font_size = 200;
    c->u.em = c->s->font_size;
}

static void set_family(ctx_t *c, const char *v)
{
    c->s->font_family = v;
    // the first family we can tell: monospace or not
    char low[160];
    int n = 0;
    for (; v[n] && n < (int)sizeof(low) - 1; n++) low[n] = lc((unsigned char)v[n]);
    low[n] = 0;
    char *first = low;
    char *comma = strchr(first, ',');
    if (comma) *comma = 0;
    int mono = strstr(first, "mono") || strstr(first, "courier") || strstr(first, "consol") || strstr(first, "menlo") ||
               strstr(first, "monaco") || strstr(first, "fixed") || strstr(first, "lucida console") || strstr(first, "code");
    // a family list that ends in monospace without a known family first (as "SFMono-Regular, ..., monospace")
    if (!mono && comma && strstr(comma + 1, "monospace") && !strstr(first, "sans") && !strstr(first, "serif") &&
        !strstr(first, "system") && !strstr(first, "apple") && !strstr(first, "arial") && !strstr(first, "helvetica"))
        mono = strstr(first, "sf") != NULL;
    c->s->font_face = mono ? FACE_MONO : FACE_SANS;
}

static void set_weight(ctx_t *c, const char *v)
{
    int k = kw(v, "normal|bold|bolder|lighter");
    int pw = c->parent ? c->parent->font_weight : 400;
    if (k == 0) c->s->font_weight = 400;
    else if (k == 1) c->s->font_weight = 700;
    else if (k == 2) c->s->font_weight = pw >= 600 ? 900 : 700;
    else if (k == 3) c->s->font_weight = pw >= 600 ? 400 : 100;
    else if (v[0] >= '1' && v[0] <= '9') c->s->font_weight = atoi(v);
}

static void set_line_height(ctx_t *c, const char *v)
{
    if (web_strnieq(v, "normal", 6)) { c->s->line_height = -1.2f; return; }
    const char *p = v;
    len_t l;
    // a plain number is a factor, inherited as such
    int unitless = 1;
    for (const char *q = v; *q && !ws_char(*q); q++) if ((*q >= 'a' && *q <= 'z') || *q == '%' || *q == '(') unitless = 0;
    if (unitless) { int pct; float f = num_at(&p, &pct); if (p != v) c->s->line_height = -f; return; }
    if (parse_len(v, &c->u, &l) && l.kind == LK_LEN) c->s->line_height = l.px + l.pct * c->s->font_size / 100;
}

static void set_font(ctx_t *c, const char *v, int size_only)
{
    // [style] [variant] [weight] size[/line-height] family
    if (kw(v, "caption|icon|menu|message-box|small-caption|status-bar|inherit|initial") >= 0) return;
    const char *p = v;
    int italic = 0;
    const char *weight = NULL;
    for (;;) {
        while (ws_char(*p)) p++;
        int k = kw(p, "italic|oblique|normal|small-caps|bold|bolder|lighter|100|200|300|400|500|600|700|800|900");
        if (k < 0) break;
        if (k <= 1) italic = 1;
        else if (k >= 4) weight = p;
        p = next_word(p);
    }
    // size
    const char *sz = p;
    char sb[32];
    int n = 0;
    while (*p && !ws_char(*p) && *p != '/' && n < 31) sb[n++] = *p++;
    sb[n] = 0;
    if (!n) return;
    set_font_size(c, sb);
    if (size_only) return;
    (void)sz;
    c->s->font_italic = italic;
    c->s->font_weight = 400;
    if (weight) set_weight(c, weight);
    c->s->line_height = -1.2f;
    while (ws_char(*p)) p++;
    if (*p == '/') {
        p++;
        while (ws_char(*p)) p++;
        char lb[32];
        n = 0;
        while (*p && !ws_char(*p) && n < 31) lb[n++] = *p++;
        lb[n] = 0;
        set_line_height(c, lb);
    }
    while (ws_char(*p)) p++;
    if (*p) set_family(c, p);
}

static void set_flex(ctx_t *c, const char *v)
{
    style_t *s = c->s;
    int k = kw(v, "none|auto|initial");
    if (k == 0) { s->flex_grow = 0; s->flex_shrink = 0; s->flex_basis.kind = LK_AUTO; return; }
    if (k == 1) { s->flex_grow = 1; s->flex_shrink = 1; s->flex_basis.kind = LK_AUTO; return; }
    if (k == 2) { s->flex_grow = 0; s->flex_shrink = 1; s->flex_basis.kind = LK_AUTO; return; }
    // <grow> [<shrink>] [<basis>]: a lone number makes the basis 0
    int nums = 0;
    s->flex_basis.kind = LK_LEN; s->flex_basis.px = 0; s->flex_basis.pct = 0;
    s->flex_shrink = 1;
    for (const char *p = v; *p; p = next_word(p)) {
        int is_num = 1;
        for (const char *q = p; *q && !ws_char(*q); q++) if (!((*q >= '0' && *q <= '9') || *q == '.')) is_num = 0;
        if (is_num && nums < 2) {
            float f = (float)atof(p);
            if (nums == 0) s->flex_grow = f; else s->flex_shrink = f;
            nums++;
        } else {
            len_t l;
            const char *q = p;
            if (web_strnieq(p, "content", 7)) s->flex_basis.kind = LK_AUTO;
            else if (parse_len_at(&q, &c->u, &l)) s->flex_basis = l;
        }
    }
}

static int align_kw(const char *v)
{
    while (ws_char(*v)) v++;
    if (web_strnieq(v, "safe ", 5) || web_strnieq(v, "unsafe ", 7)) v = next_word(v);
    int k = kw(v, "flex-start|start|self-start|left|flex-end|end|self-end|right|center|space-between|space-around|space-evenly|stretch|baseline|normal|auto|first|last");
    if (k < 0) return -1;
    if (k <= 3) return JC_START;
    if (k <= 7) return JC_END;
    if (k == 8) return JC_CENTER;
    if (k == 9) return JC_BETWEEN;
    if (k == 10) return JC_AROUND;
    if (k == 11) return JC_EVENLY;
    if (k == 12) return JC_STRETCH;
    if (k == 13 || k >= 16) return JC_BASELINE;
    if (k == 15) return JC_AUTO;
    return JC_STRETCH;      // normal
}

static void copy_prop(style_t *s, const style_t *from, int prop);

// transform: the translations add up; a scale to 0 hides the box; rotations and the rest are left out
static void transform(ctx_t *c, const char *v)
{
    style_t *s = c->s;
    s->tr = 0;
    memset(&s->tr_x, 0, sizeof(s->tr_x));
    memset(&s->tr_y, 0, sizeof(s->tr_y));
    for (const char *p = v; *p; ) {
        while (ws_char(*p)) p++;
        const char *name = p;
        while (ident_char((unsigned char)*p)) p++;
        int nl = (int)(p - name);
        if (*p != '(') break;
        p++;
        len_t a[3];
        int na = 0;
        for (;;) {
            while (ws_char(*p) || *p == ',') p++;
            if (!*p || *p == ')') { if (*p) p++; break; }
            len_t l;
            if (na < 3 && parse_len_at(&p, &c->u, &l)) a[na++] = l;
            else { while (*p && *p != ',' && *p != ')' && !ws_char(*p)) p++; }   // angles and the like
        }
        if (nl == 9 && web_strnieq(name, "translate", 9) && na) {
            s->tr_x.px += a[0].px; s->tr_x.pct += a[0].pct;
            if (na > 1) { s->tr_y.px += a[1].px; s->tr_y.pct += a[1].pct; }
            s->tr |= TR_MOVE;
        } else if (nl == 11 && web_strnieq(name, "translate3d", 11) && na > 1) {
            s->tr_x.px += a[0].px; s->tr_x.pct += a[0].pct; s->tr_y.px += a[1].px; s->tr_y.pct += a[1].pct;
            s->tr |= TR_MOVE;
        } else if (nl == 10 && web_strnieq(name, "translateX", 10) && na) {
            s->tr_x.px += a[0].px; s->tr_x.pct += a[0].pct; s->tr |= TR_MOVE;
        } else if (nl == 10 && web_strnieq(name, "translateY", 10) && na) {
            s->tr_y.px += a[0].px; s->tr_y.pct += a[0].pct; s->tr |= TR_MOVE;
        } else if (nl >= 5 && web_strnieq(name, "scale", 5) && na) {
            for (int i = 0; i < na; i++) if (!a[i].px && !a[i].pct) s->tr |= TR_GONE;
        }
    }
}

static void apply(ctx_t *c, int prop, const char *v)
{
    style_t *s = c->s;
    // the keywords that work everywhere
    int g = kw(v, "inherit|initial|unset|revert|revert-layer");
    if (g >= 0) {
        // unset and revert inherit (close enough for the properties pages reset this way)
        const style_t *src = g == 1 || !c->parent ? s_initial : c->parent;
        copy_prop(s, src, prop);
        return;
    }
    len_t l, q[4];
    uint32_t col;
    int k;
    switch (prop) {
    case PR_display: {
        k = kw(v, "inline|block|list-item|inline-block|flex|inline-flex|table|inline-table|table-row|table-cell|"
                  "table-row-group|table-header-group|table-footer-group|table-column|table-column-group|table-caption|"
                  "none|contents|grid|inline-grid|flow-root|-webkit-box|-webkit-flex|-ms-flexbox|run-in|ruby|ruby-text");
        // the two-value syntax: "block flex", "inline flow-root"...
        if (web_strnieq(v, "block flex", 10)) k = 4;
        else if (web_strnieq(v, "inline flex", 11)) k = 5;
        else if (web_strnieq(v, "inline flow-root", 16) || web_strnieq(v, "inline block", 12)) k = 3;
        else if (web_strnieq(v, "block flow-root", 15)) k = 20;
        else if (web_strnieq(v, "inline table", 12)) k = 7;
        else if (web_strnieq(v, "block table", 11)) k = 6;
        if (k < 0) return;
        static const uint8_t map[] = {D_INLINE, D_BLOCK, D_LIST_ITEM, D_INLINE_BLOCK, D_FLEX, D_INLINE_FLEX, D_TABLE,
            D_INLINE_TABLE, D_TABLE_ROW, D_TABLE_CELL, D_TABLE_ROW_GROUP, D_TABLE_HEADER_GROUP, D_TABLE_FOOTER_GROUP,
            D_TABLE_COLUMN, D_TABLE_COLUMN_GROUP, D_TABLE_CAPTION, D_NONE, D_CONTENTS, D_GRID, D_INLINE_GRID, D_BLOCK,
            D_FLEX, D_FLEX, D_FLEX, D_BLOCK, D_INLINE, D_INLINE};
        s->display = map[k];
        s->display_outer = k == 20;     // flow-root
        break;
    }
    case PR_position: if ((k = kw(v, "static|relative|absolute|fixed|sticky|-webkit-sticky")) >= 0) s->position = k == 5 ? P_STICKY : k; break;
    case PR_float: if ((k = kw(v, "none|left|right|inline-start|inline-end")) >= 0) s->float_ = k == 3 ? FL_LEFT : k == 4 ? FL_RIGHT : k; break;
    case PR_clear: if ((k = kw(v, "none|left|right|both|inline-start|inline-end")) >= 0) s->clear = k == 4 ? CL_LEFT : k == 5 ? CL_RIGHT : k; break;
    case PR_top: if (parse_len(v, &c->u, &l)) s->inset[0] = l; break;
    case PR_right: if (parse_len(v, &c->u, &l)) s->inset[1] = l; break;
    case PR_bottom: if (parse_len(v, &c->u, &l)) s->inset[2] = l; break;
    case PR_left: if (parse_len(v, &c->u, &l)) s->inset[3] = l; break;
    case PR_inset: if (four(v, &c->u, q)) memcpy(s->inset, q, sizeof(q)); break;
    case PR_width: if (parse_len(v, &c->u, &l) && l.kind != LK_NONE) s->width = l; break;
    case PR_height: if (parse_len(v, &c->u, &l) && l.kind != LK_NONE) s->height = l; break;
    case PR_min_width: if (parse_len(v, &c->u, &l)) { if (l.kind != LK_LEN && l.kind != LK_CONTENT) l.px = l.pct = 0, l.kind = LK_LEN; s->min_w = l; } break;
    case PR_min_height: if (parse_len(v, &c->u, &l)) { if (l.kind != LK_LEN) l.px = l.pct = 0, l.kind = LK_LEN; s->min_h = l; } break;
    case PR_max_width: if (parse_len(v, &c->u, &l)) { if (l.kind == LK_AUTO) l.kind = LK_NONE; s->max_w = l; } break;
    case PR_max_height: if (parse_len(v, &c->u, &l)) { if (l.kind == LK_AUTO || l.kind == LK_CONTENT) l.kind = LK_NONE; s->max_h = l; } break;
    case PR_margin: if (four(v, &c->u, q)) memcpy(s->margin, q, sizeof(q)); break;
    case PR_margin_top: case PR_margin_block_start: if (parse_len(v, &c->u, &l)) s->margin[0] = l; break;
    case PR_margin_right: case PR_margin_inline_end: if (parse_len(v, &c->u, &l)) s->margin[1] = l; break;
    case PR_margin_bottom: case PR_margin_block_end: if (parse_len(v, &c->u, &l)) s->margin[2] = l; break;
    case PR_margin_left: case PR_margin_inline_start: if (parse_len(v, &c->u, &l)) s->margin[3] = l; break;
    case PR_margin_block: if (four(v, &c->u, q)) { s->margin[0] = q[0]; s->margin[2] = *next_word(v) ? q[1] : q[0]; } break;
    case PR_margin_inline: if (four(v, &c->u, q)) { s->margin[3] = q[0]; s->margin[1] = *next_word(v) ? q[1] : q[0]; } break;
    case PR_padding: if (four(v, &c->u, q)) memcpy(s->padding, q, sizeof(q)); break;
    case PR_padding_top: case PR_padding_block_start: if (parse_len(v, &c->u, &l)) s->padding[0] = l; break;
    case PR_padding_right: case PR_padding_inline_end: if (parse_len(v, &c->u, &l)) s->padding[1] = l; break;
    case PR_padding_bottom: case PR_padding_block_end: if (parse_len(v, &c->u, &l)) s->padding[2] = l; break;
    case PR_padding_left: case PR_padding_inline_start: if (parse_len(v, &c->u, &l)) s->padding[3] = l; break;
    case PR_padding_block: if (four(v, &c->u, q)) { s->padding[0] = q[0]; s->padding[2] = *next_word(v) ? q[1] : q[0]; } break;
    case PR_padding_inline: if (four(v, &c->u, q)) { s->padding[3] = q[0]; s->padding[1] = *next_word(v) ? q[1] : q[0]; } break;
    case PR_border: for (int i = 0; i < 4; i++) set_border_side(c, i, v); break;
    case PR_border_top: case PR_border_block_start: set_border_side(c, 0, v); break;
    case PR_border_right: case PR_border_inline_end: set_border_side(c, 1, v); break;
    case PR_border_bottom: case PR_border_block_end: set_border_side(c, 2, v); break;
    case PR_border_left: case PR_border_inline_start: set_border_side(c, 3, v); break;
    case PR_border_block: set_border_side(c, 0, v); set_border_side(c, 2, v); break;
    case PR_border_inline: set_border_side(c, 1, v); set_border_side(c, 3, v); break;
    case PR_border_width: {
        char b[96]; int n = 0;
        for (const char *p = v; *p && n < 90; p++) b[n++] = *p;
        b[n] = 0;
        // thin/medium/thick as lengths
        len_t w[4];
        const char *p = b;
        int cnt = 0;
        while (*p && cnt < 4) {
            while (ws_char(*p)) p++;
            if (!*p) break;
            int kk = kw(p, "thin|medium|thick");
            if (kk >= 0) { w[cnt].px = kk == 0 ? 1 : kk == 1 ? 3 : 5; w[cnt].pct = 0; w[cnt].kind = LK_LEN; cnt++; p = next_word(p); continue; }
            if (!parse_len_at(&p, &c->u, &w[cnt])) break;
            cnt++;
        }
        if (!cnt) break;
        float t = w[0].px, r = cnt > 1 ? w[1].px : t, bo = cnt > 2 ? w[2].px : t, le = cnt > 3 ? w[3].px : r;
        s->border_w[0] = t; s->border_w[1] = r; s->border_w[2] = bo; s->border_w[3] = le;
        break;
    }
    case PR_border_style: {
        int st[4], cnt = 0;
        for (const char *p = v; *p && cnt < 4; p = next_word(p)) {
            k = kw(p, "none|solid|dashed|dotted|double|inset|outset|groove|ridge|hidden");
            if (k < 0) return;
            st[cnt++] = k == 0 ? BS_NONE : k == 1 ? BS_SOLID : k == 2 ? BS_DASHED : k == 3 ? BS_DOTTED : k == 4 ? BS_DOUBLE :
                        k == 5 ? BS_INSET : k == 6 ? BS_OUTSET : k == 7 ? BS_GROOVE : k == 8 ? BS_RIDGE : BS_HIDDEN;
        }
        if (!cnt) break;
        s->border_style[0] = st[0]; s->border_style[1] = cnt > 1 ? st[1] : st[0];
        s->border_style[2] = cnt > 2 ? st[2] : st[0]; s->border_style[3] = cnt > 3 ? st[3] : cnt > 1 ? st[1] : st[0];
        break;
    }
    case PR_border_color: {
        uint32_t cs[4];
        int cnt = 0;
        for (const char *p = v; *p && cnt < 4; p = next_word(p)) { if (!parse_color_at(p, &cs[cnt])) return; cnt++; }
        if (!cnt) break;
        s->border_color[0] = cs[0]; s->border_color[1] = cnt > 1 ? cs[1] : cs[0];
        s->border_color[2] = cnt > 2 ? cs[2] : cs[0]; s->border_color[3] = cnt > 3 ? cs[3] : cnt > 1 ? cs[1] : cs[0];
        break;
    }
    case PR_border_top_width: case PR_border_right_width: case PR_border_bottom_width: case PR_border_left_width: {
        int side = prop - PR_border_top_width;
        k = kw(v, "thin|medium|thick");
        if (k >= 0) s->border_w[side] = k == 0 ? 1 : k == 1 ? 3 : 5;
        else if (parse_len(v, &c->u, &l)) s->border_w[side] = l.px;
        break;
    }
    case PR_border_top_style: case PR_border_right_style: case PR_border_bottom_style: case PR_border_left_style: {
        int side = prop - PR_border_top_style;
        k = kw(v, "none|solid|dashed|dotted|double|inset|outset|groove|ridge|hidden");
        if (k >= 0) s->border_style[side] = k == 0 ? BS_NONE : k == 1 ? BS_SOLID : k == 2 ? BS_DASHED : k == 3 ? BS_DOTTED :
                                            k == 4 ? BS_DOUBLE : k == 5 ? BS_INSET : k == 6 ? BS_OUTSET : k == 7 ? BS_GROOVE :
                                            k == 8 ? BS_RIDGE : BS_HIDDEN;
        break;
    }
    case PR_border_top_color: case PR_border_right_color: case PR_border_bottom_color: case PR_border_left_color:
        if (parse_color_at(v, &col)) s->border_color[prop - PR_border_top_color] = col;
        break;
    case PR_border_radius: case PR_border_top_left_radius: case PR_border_top_right_radius:
    case PR_border_bottom_left_radius: case PR_border_bottom_right_radius: {
        const char *p = v;
        if (parse_len_at(&p, &c->u, &l)) {
            float r = l.px + (l.pct ? l.pct * 0.01f * 1000 : 0);     // percentages: "round" (clamped when drawn)
            if (prop == PR_border_radius || r > s->radius) s->radius = r;
        }
        break;
    }
    case PR_box_sizing: if ((k = kw(v, "content-box|border-box")) >= 0) s->box_sizing = k; break;
    case PR_color: if (parse_color_at(v, &col)) s->color = col == CURRENT_COLOR ? (c->parent ? c->parent->color : 0xFF000000) : col; break;
    case PR_background_color: if (parse_color_at(v, &col)) s->bg_color = col; break;
    case PR_background: {
        s->bg_color = 0;
        s->bg_image = NULL;
        s->has_grad = 0;
        s->bg_repeat = BR_REPEAT;
        s->bg_size = BZ_AUTO;
        s->bg_x.kind = s->bg_y.kind = LK_LEN; s->bg_x.px = s->bg_x.pct = s->bg_y.px = s->bg_y.pct = 0;
        if (kw(v, "none") >= 0) break;
        // the colour is in the last layer
        const char *last = v;
        int depth = 0;
        for (const char *p = v; *p; p++) { if (*p == '(') depth++; else if (*p == ')') depth--; else if (*p == ',' && !depth) last = p + 1; }
        for (const char *p = last; *p; p = next_word(p)) {
            while (ws_char(*p)) p++;
            if (parse_color_at(p, &col) && !web_strnieq(p, "url(", 4)) s->bg_color = col;
        }
        if (strstr(v, "url(")) set_bg_image(c, v);
        else if (strstr(v, "gradient(")) set_gradient(c, v);
        for (const char *p = v; *p; p = next_word(p)) {
            k = kw(p, "repeat|no-repeat|repeat-x|repeat-y|space|round");
            if (k >= 0 && k < 4) s->bg_repeat = k;
            if (kw(p, "center") >= 0) { s->bg_x.pct = 50; s->bg_y.pct = 50; }
        }
        const char *sl = strchr(v, '/');
        if (sl && !strstr(v, "url(")) {
            const char *p = sl + 1;
            while (ws_char(*p)) p++;
            k = kw(p, "cover|contain");
            if (k >= 0) s->bg_size = k == 0 ? BZ_COVER : BZ_CONTAIN;
        }
        break;
    }
    case PR_background_image:
        s->bg_image = NULL; s->has_grad = 0;
        if (strstr(v, "url(")) set_bg_image(c, v);
        else if (strstr(v, "gradient(")) set_gradient(c, v);
        break;
    case PR_background_repeat: if ((k = kw(v, "repeat|no-repeat|repeat-x|repeat-y|space|round")) >= 0) s->bg_repeat = k < 4 ? k : BR_REPEAT; break;
    case PR_background_size:
        if ((k = kw(v, "cover|contain|auto")) >= 0) s->bg_size = k == 0 ? BZ_COVER : k == 1 ? BZ_CONTAIN : BZ_AUTO;
        else {
            const char *p = v;
            if (parse_len_at(&p, &c->u, &s->bg_w)) {
                s->bg_size = BZ_LEN;
                while (ws_char(*p)) p++;
                if (!*p || !parse_len_at(&p, &c->u, &s->bg_h)) s->bg_h.kind = LK_AUTO;
            }
        }
        break;
    case PR_background_position: {
        len_t xy[2] = {{0, 0, LK_LEN}, {0, 0, LK_LEN}};
        int i = 0;
        for (const char *p = v; *p && i < 2; p = next_word(p)) {
            k = kw(p, "left|center|right|top|bottom");
            if (k == 0) xy[0].pct = 0;
            else if (k == 2) xy[0].pct = 100;
            else if (k == 3) { xy[1].pct = 0; continue; }
            else if (k == 4) { xy[1].pct = 100; continue; }
            else if (k == 1) { if (i == 0) xy[0].pct = 50; xy[1].pct = 50; }
            else { const char *q2 = p; if (!parse_len_at(&q2, &c->u, &xy[i])) break; }
            i++;
        }
        s->bg_x = xy[0];
        s->bg_y = xy[1];
        break;
    }
    case PR_font: set_font(c, v, 0); break;
    case PR_font_family: set_family(c, v); break;
    case PR_font_size: set_font_size(c, v); break;
    case PR_font_weight: set_weight(c, v); break;
    case PR_font_style: if ((k = kw(v, "normal|italic|oblique")) >= 0) s->font_italic = k > 0; break;
    case PR_line_height: set_line_height(c, v); break;
    case PR_text_align: case PR_text_align_last:
        if (prop == PR_text_align && (k = kw(v, "left|right|center|justify|start|end|-webkit-center|-moz-center|-webkit-left|-webkit-right|match-parent")) >= 0)
            s->text_align = k == 4 ? TA_LEFT : k == 5 ? TA_RIGHT : k == 6 || k == 7 ? TA_WCENTER : k == 8 ? TA_LEFT : k == 9 ? TA_RIGHT :
                            k == 10 ? s->text_align : k;
        break;
    case PR_text_decoration: case PR_text_decoration_line: {
        int dec = 0, any = 0;
        for (const char *p = v; *p; p = next_word(p)) {
            k = kw(p, "none|underline|line-through|overline");
            if (k == 0) any = 1;
            else if (k > 0) { dec |= k == 1 ? TD_UNDERLINE : k == 2 ? TD_LINE_THROUGH : TD_OVERLINE; any = 1; }
        }
        if (any) s->decoration = dec;
        break;
    }
    case PR_text_transform: if ((k = kw(v, "none|uppercase|lowercase|capitalize")) >= 0) s->text_transform = k; break;
    case PR_text_indent: if (parse_len(v, &c->u, &l)) s->text_indent = l.px; break;
    case PR_white_space: if ((k = kw(v, "normal|nowrap|pre|pre-wrap|pre-line|break-spaces")) >= 0) s->white_space = k == 5 ? WS_PRE_WRAP : k; break;
    case PR_text_wrap: if (kw(v, "nowrap") >= 0) s->white_space = WS_NOWRAP; break;
    case PR_vertical_align:
        if ((k = kw(v, "baseline|middle|top|bottom|text-top|text-bottom|sub|super")) >= 0) { s->vertical_align = k; s->has_vert_len = 0; }
        else if (parse_len(v, &c->u, &l)) { s->vertical_align = VA_BASELINE; s->vert_len = l; s->has_vert_len = 1; }
        break;
    case PR_visibility: if ((k = kw(v, "visible|hidden|collapse")) >= 0) s->visibility = k > 0; break;
    case PR_overflow: case PR_overflow_x: case PR_overflow_y:
        if ((k = kw(v, "visible|hidden|auto|scroll|clip|overlay")) >= 0) {
            int o = k == 5 ? OV_AUTO : k;
            // the two axes are kept as one: clipping on either clips; which ones scroll is apart
            if (prop == PR_overflow || o != OV_VISIBLE) s->overflow = o;
            else if (prop == PR_overflow_y) s->overflow = o;
            int sc = o == OV_AUTO || o == OV_SCROLL, bits = prop == PR_overflow ? 3 : prop == PR_overflow_x ? 1 : 2;
            s->ov_scroll = sc ? s->ov_scroll | bits : s->ov_scroll & ~bits;
            if (s->overflow == OV_VISIBLE) s->ov_scroll = 0;
        }
        break;
    case PR_opacity: { int pct; const char *p = v; float o = num_at(&p, &pct); if (p != v) s->opacity = pct ? o / 100 : o; break; }
    case PR_z_index: if (kw(v, "auto") >= 0) s->z_auto = 1; else { s->z_index = atoi(v); s->z_auto = 0; } break;
    case PR_transform: transform(c, v); break;
    case PR_fill: case PR_stroke: {
        uint32_t *to = prop == PR_fill ? &s->fill : &s->stroke;
        if (kw(v, "none") >= 0) *to = 0;
        else if (!parse_color_at(v, to)) break;
        s->svg_own |= prop == PR_fill ? 1 : 2;
        break;
    }
    case PR_stroke_width: if (parse_len(v, &c->u, &l) && l.kind == LK_LEN) { s->stroke_w = l.px; s->svg_own |= 4; } break;
    case PR_appearance: s->appearance_none = kw(v, "none") >= 0; break;
    case PR_list_style: case PR_list_style_type: case PR_list_style_position:
        for (const char *p = v; *p; p = next_word(p)) {
            k = kw(p, "disc|circle|square|decimal|lower-alpha|upper-alpha|lower-roman|upper-roman|none|decimal-leading-zero|lower-latin|upper-latin");
            if (k >= 0) s->list_style = k == 10 ? LS_LOWER_ALPHA : k == 11 ? LS_UPPER_ALPHA : k;
            k = kw(p, "inside|outside");
            if (k >= 0) s->list_inside = k == 0;
        }
        break;
    case PR_flex: set_flex(c, v); break;
    case PR_flex_direction: if ((k = kw(v, "row|row-reverse|column|column-reverse")) >= 0) s->flex_dir = k; break;
    case PR_flex_wrap: if ((k = kw(v, "nowrap|wrap|wrap-reverse")) >= 0) s->flex_wrap = k > 0; break;
    case PR_flex_flow:
        for (const char *p = v; *p; p = next_word(p)) {
            if ((k = kw(p, "row|row-reverse|column|column-reverse")) >= 0) s->flex_dir = k;
            if ((k = kw(p, "nowrap|wrap|wrap-reverse")) >= 0) s->flex_wrap = k > 0;
        }
        break;
    case PR_flex_grow: s->flex_grow = (float)atof(v); break;
    case PR_flex_shrink: s->flex_shrink = (float)atof(v); break;
    case PR_flex_basis:
        if (web_strnieq(v, "content", 7)) s->flex_basis.kind = LK_AUTO;
        else if (parse_len(v, &c->u, &l)) s->flex_basis = l;
        break;
    case PR_justify_content: if ((k = align_kw(v)) >= 0) s->justify = k == JC_STRETCH || k == JC_BASELINE || k == JC_AUTO ? JC_START : k; break;
    case PR_align_items: if ((k = align_kw(v)) >= 0) s->align_items = k == JC_AUTO ? JC_STRETCH : k; break;
    case PR_align_self: if ((k = align_kw(v)) >= 0) s->align_self = k; break;
    case PR_align_content: if ((k = align_kw(v)) >= 0) s->align_content = k; break;
    case PR_place_items: if ((k = align_kw(v)) >= 0) s->align_items = k == JC_AUTO ? JC_STRETCH : k; break;
    case PR_place_content: if ((k = align_kw(v)) >= 0) { s->align_content = k; s->justify = k == JC_STRETCH ? JC_START : k; } break;
    case PR_order: s->order = atoi(v); break;
    case PR_gap: case PR_grid_gap: {
        const char *p = v;
        if (parse_len_at(&p, &c->u, &l)) {
            s->row_gap = s->col_gap = l.px;
            while (ws_char(*p)) p++;
            if (*p && parse_len_at(&p, &c->u, &l)) s->col_gap = l.px;
        }
        break;
    }
    case PR_row_gap: if (parse_len(v, &c->u, &l)) s->row_gap = l.px; break;
    case PR_column_gap: if (parse_len(v, &c->u, &l)) s->col_gap = l.px; break;
    case PR_content: {
        if (kw(v, "none|normal") >= 0) { s->content = NULL; break; }
        // strings (and attr()), joined
        char out[256];
        int n = 0;
        const char *p = v;
        while (*p && n < 250) {
            if (*p == '"' || *p == '\'') {
                char qq = *p++;
                while (*p && *p != qq && n < 250) {
                    if (*p == '\\' && p[1]) {
                        p++;
                        if (hexv((unsigned char)*p) >= 0) {
                            uint32_t cp = 0; int kk = 0;
                            while (kk < 6 && hexv((unsigned char)*p) >= 0) { cp = cp * 16 + hexv((unsigned char)*p); p++; kk++; }
                            if (*p == ' ') p++;
                            n += utf8_put(out + n, cp);
                            continue;
                        }
                    }
                    out[n++] = *p++;
                }
                if (*p) p++;
            } else if (web_strnieq(p, "attr(", 5)) {
                p += 5;
                char an[32]; int al = 0;
                while (*p && *p != ')' && al < 31) { if (!ws_char(*p)) an[al++] = lc(*p); p++; }
                an[al] = 0;
                if (*p) p++;
                const char *av = c->n ? dom_attr(c->n, an) : NULL;
                while (av && *av && n < 250) out[n++] = *av++;
            } else p++;
        }
        out[n] = 0;
        s->content = ar_strndup(&c->d->ar, out, n);
        break;
    }
    case PR_border_collapse: if ((k = kw(v, "separate|collapse")) >= 0) s->collapse = k; break;
    case PR_border_spacing: if (parse_len_at(&v, &c->u, &l)) s->border_spacing = l.px; break;
    case PR_word_wrap: case PR_overflow_wrap: if ((k = kw(v, "normal|break-word|anywhere")) >= 0) s->word_break = k > 0; break;
    case PR_word_break: if ((k = kw(v, "normal|break-all|keep-all|break-word")) >= 0) s->word_break = k == 1 || k == 3; break;
    case PR_cursor: s->pointer = kw(v, "pointer") >= 0; break;
    case PR_pointer_events: s->no_pointer = kw(v, "none") >= 0; break;
    case PR_mask_image: case PR_mask: s->masked = kw(v, "none") < 0; break;
    }
}

static void copy_prop(style_t *s, const style_t *f, int prop)
{
    switch (prop) {
    case PR_display: s->display = f->display; break;
    case PR_position: s->position = f->position; break;
    case PR_float: s->float_ = f->float_; break;
    case PR_clear: s->clear = f->clear; break;
    case PR_top: case PR_right: case PR_bottom: case PR_left: s->inset[prop - PR_top] = f->inset[prop - PR_top]; break;
    case PR_inset: memcpy(s->inset, f->inset, sizeof(s->inset)); break;
    case PR_width: s->width = f->width; break;
    case PR_height: s->height = f->height; break;
    case PR_min_width: s->min_w = f->min_w; break;
    case PR_min_height: s->min_h = f->min_h; break;
    case PR_max_width: s->max_w = f->max_w; break;
    case PR_max_height: s->max_h = f->max_h; break;
    case PR_margin: memcpy(s->margin, f->margin, sizeof(s->margin)); break;
    case PR_margin_top: case PR_margin_right: case PR_margin_bottom: case PR_margin_left:
        s->margin[prop - PR_margin_top] = f->margin[prop - PR_margin_top]; break;
    case PR_padding: memcpy(s->padding, f->padding, sizeof(s->padding)); break;
    case PR_padding_top: case PR_padding_right: case PR_padding_bottom: case PR_padding_left:
        s->padding[prop - PR_padding_top] = f->padding[prop - PR_padding_top]; break;
    case PR_border: case PR_border_width: case PR_border_style: case PR_border_color:
        memcpy(s->border_w, f->border_w, sizeof(s->border_w)); memcpy(s->border_style, f->border_style, sizeof(s->border_style));
        memcpy(s->border_color, f->border_color, sizeof(s->border_color)); break;
    case PR_border_top_color: case PR_border_right_color: case PR_border_bottom_color: case PR_border_left_color:
        s->border_color[prop - PR_border_top_color] = f->border_color[prop - PR_border_top_color]; break;
    case PR_color: s->color = f->color; break;
    case PR_background: case PR_background_color: s->bg_color = f->bg_color; if (prop == PR_background) { s->bg_image = f->bg_image; s->has_grad = f->has_grad; s->grad = f->grad; } break;
    case PR_background_image: s->bg_image = f->bg_image; s->has_grad = f->has_grad; s->grad = f->grad; break;
    case PR_font: s->font_size = f->font_size; s->font_weight = f->font_weight; s->font_italic = f->font_italic;
        s->font_face = f->font_face; s->line_height = f->line_height; s->font_family = f->font_family; break;
    case PR_font_family: s->font_face = f->font_face; s->font_family = f->font_family; break;
    case PR_font_size: s->font_size = f->font_size; break;
    case PR_font_weight: s->font_weight = f->font_weight; break;
    case PR_font_style: s->font_italic = f->font_italic; break;
    case PR_line_height: s->line_height = f->line_height; break;
    case PR_text_align: s->text_align = f->text_align; break;
    case PR_text_decoration: case PR_text_decoration_line: s->decoration = f->decoration; break;
    case PR_text_transform: s->text_transform = f->text_transform; break;
    case PR_white_space: s->white_space = f->white_space; break;
    case PR_vertical_align: s->vertical_align = f->vertical_align; break;
    case PR_visibility: s->visibility = f->visibility; break;
    case PR_overflow: case PR_overflow_x: case PR_overflow_y: s->overflow = f->overflow; s->ov_scroll = f->ov_scroll; break;
    case PR_opacity: s->opacity = f->opacity; break;
    case PR_transform: s->tr = f->tr; s->tr_x = f->tr_x; s->tr_y = f->tr_y; break;
    case PR_fill: s->fill = f->fill; s->svg_own |= 1; break;
    case PR_stroke: s->stroke = f->stroke; s->svg_own |= 2; break;
    case PR_stroke_width: s->stroke_w = f->stroke_w; s->svg_own |= 4; break;
    case PR_appearance: s->appearance_none = f->appearance_none; break;
    case PR_pointer_events: s->no_pointer = f->no_pointer; break;
    case PR_list_style: case PR_list_style_type: s->list_style = f->list_style; break;
    case PR_flex_direction: s->flex_dir = f->flex_dir; break;
    case PR_flex_grow: s->flex_grow = f->flex_grow; break;
    case PR_flex_shrink: s->flex_shrink = f->flex_shrink; break;
    case PR_flex_basis: s->flex_basis = f->flex_basis; break;
    case PR_justify_content: s->justify = f->justify; break;
    case PR_align_items: s->align_items = f->align_items; break;
    case PR_box_sizing: s->box_sizing = f->box_sizing; break;
    case PR_content: s->content = f->content; break;
    case PR_border_radius: s->radius = f->radius; break;
    }
}

// ================================================================ var()

static const char *var_lookup(const style_t *s, const char *name, int n)
{
    for (cvar_t *v = s->vars; v; v = v->next) if ((int)strlen(v->name) == n && !memcmp(v->name, name, n)) return v->value;
    return NULL;
}

// v with its var() references replaced (into out); returns 0 if one is missing and has no fallback
static int subst_vars(const style_t *s, const char *v, char *out, int size, int depth)
{
    int o = 0;
    const char *p = v;
    while (*p && o < size - 1) {
        if (!web_strnieq(p, "var(", 4)) { out[o++] = *p++; continue; }
        p += 4;
        while (ws_char(*p)) p++;
        const char *ns = p;
        while (*p && *p != ',' && *p != ')' && !ws_char(*p)) p++;
        int nl = (int)(p - ns);
        while (ws_char(*p)) p++;
        const char *fb = NULL, *fe = NULL;
        if (*p == ',') {
            p++;
            fb = p;
            int dd = 0;
            while (*p && (dd || *p != ')')) { if (*p == '(') dd++; else if (*p == ')') dd--; p++; }
            fe = p;
        }
        if (*p == ')') p++;
        const char *val = var_lookup(s, ns, nl);
        char tmp[512];
        if (!val && fb) {
            int fl = (int)(fe - fb) < (int)sizeof(tmp) - 1 ? (int)(fe - fb) : (int)sizeof(tmp) - 1;
            memcpy(tmp, fb, fl);
            tmp[fl] = 0;
            val = tmp;
        }
        if (!val) return 0;
        char sub[512];
        if (depth < 8 && strstr(val, "var(")) { if (!subst_vars(s, val, sub, sizeof(sub), depth + 1)) return 0; val = sub; }
        while (ws_char(*val)) val++;
        while (*val && o < size - 1) out[o++] = *val++;
        while (o > 0 && ws_char(out[o - 1])) o--;
    }
    out[o] = 0;
    return 1;
}

static void apply_decl(ctx_t *c, const decl_t *dc)
{
    if (dc->prop == PR_VAR) return;
    const char *v = dc->value;
    char buf[1024];
    if (strstr(v, "var(")) {
        if (!subst_vars(c->s, v, buf, sizeof(buf), 0)) {
            // an invalid variable makes the property "unset"
            copy_prop(c->s, c->parent ? c->parent : s_initial, dc->prop);
            return;
        }
        v = buf;
    }
    while (ws_char(*v)) v++;
    apply(c, dc->prop, v);
}

// ================================================================ the cascade

typedef struct { const decl_t *decls; int n; uint32_t spec, order; uint8_t level; } match_t;

static int match_cmp(const void *a, const void *b)
{
    const match_t *x = a, *y = b;
    if (x->level != y->level) return x->level < y->level ? -1 : 1;
    if (x->spec != y->spec) return x->spec < y->spec ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

// a rule index: buckets by the rightmost compound's id, first class, or tag
typedef struct bucket { const char *key; uint16_t tag; uint8_t kind; rule_t **r; int n, cap; } bucket_t;
typedef struct {
    bucket_t *b; int size;
    rule_t **any; int nany, capany;
} index_t;

static unsigned hstr(const char *s) { unsigned h = 5381; while (*s) h = h * 33 + (unsigned char)*s++; return h; }

static void list_add(rule_t ***arr, int *n, int *cap, rule_t *r)
{
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 8;
        rule_t **na = realloc(*arr, nc * sizeof(rule_t *));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*n)++] = r;
}

static bucket_t *bucket_get(index_t *ix, uint8_t kind, const char *key, uint16_t tag, int create)
{
    unsigned h = (kind == 2 ? tag * 2654435761u : hstr(key)) ^ kind;
    for (int i = 0; i < ix->size; i++) {
        bucket_t *b = &ix->b[(h + i) & (ix->size - 1)];
        if (!b->kind) {
            if (!create) return NULL;
            b->kind = kind; b->key = key; b->tag = tag;
            return b;
        }
        if (b->kind == kind && (kind == 2 ? b->tag == tag : !strcmp(b->key, key))) return b;
    }
    return NULL;
}

static void index_rule(index_t *ix, rule_t *r)
{
    const sel_t *s = r->sel;
    for (int i = 0; i < s->ns; i++) if (s->s[i].type == S_ID) { bucket_t *b = bucket_get(ix, 1, s->s[i].name, 0, 1); if (b) list_add(&b->r, &b->n, &b->cap, r); return; }
    for (int i = 0; i < s->ns; i++) if (s->s[i].type == S_CLASS) { bucket_t *b = bucket_get(ix, 3, s->s[i].name, 0, 1); if (b) list_add(&b->r, &b->n, &b->cap, r); return; }
    if (s->tag) { bucket_t *b = bucket_get(ix, 2, NULL, s->tag, 1); if (b) list_add(&b->r, &b->n, &b->cap, r); return; }
    list_add(&ix->any, &ix->nany, &ix->capany, r);
}

static void init_style(style_t *s)
{
    memset(s, 0, sizeof(*s));
    s->display = D_INLINE;
    s->font_size = 16;
    s->font_weight = 400;
    s->line_height = -1.2f;
    s->color = 0xFF000000;
    s->width.kind = s->height.kind = LK_AUTO;
    s->max_w.kind = s->max_h.kind = LK_NONE;
    s->flex_basis.kind = LK_AUTO;
    for (int i = 0; i < 4; i++) { s->inset[i].kind = LK_AUTO; s->border_color[i] = CURRENT_COLOR; s->border_w[i] = 3; }
    s->flex_shrink = 1;
    s->opacity = 1;
    s->z_auto = 1;
    s->align_items = JC_STRETCH;
    s->align_self = JC_AUTO;
    s->align_content = JC_STRETCH;
    s->bg_x.kind = s->bg_y.kind = LK_LEN;
    s->fill = 0xFF000000u;
    s->stroke_w = 1;
}

static void inherit_style(style_t *s, const style_t *p)
{
    s->color = p->color;
    s->font_size = p->font_size;
    s->font_weight = p->font_weight;
    s->font_italic = p->font_italic;
    s->font_face = p->font_face;
    s->font_family = p->font_family;
    s->line_height = p->line_height;
    s->text_align = p->text_align;
    s->text_transform = p->text_transform;
    s->text_indent = p->text_indent;
    s->white_space = p->white_space;
    s->visibility = p->visibility;
    s->list_style = p->list_style;
    s->list_inside = p->list_inside;
    s->collapse = p->collapse;
    s->border_spacing = p->border_spacing;
    s->word_break = p->word_break;
    s->pointer = p->pointer;
    s->no_pointer = p->no_pointer;
    s->decoration = p->decoration;      // (propagated to the text inside, as browsers draw it)
    s->vars = p->vars;
    s->fill = p->fill;
    s->stroke = p->stroke;
    s->stroke_w = p->stroke_w;
    s->svg_inh = p->svg_own | p->svg_inh;
}

// presentational attributes (bgcolor, align, width...) as declarations
static int pres_hints(web_doc_t *d, web_node_t *n, decl_t *out, char *buf, int bufsize)
{
    int k = 0, used = 0;
    #define HINT(prop_, ...) do { if (k < 12 && used < bufsize - 64) { int l_ = snprintf(buf + used, bufsize - used, __VA_ARGS__); \
        out[k].prop = prop_; out[k].important = 0; out[k].value = buf + used; used += l_ + 1; k++; } } while (0)
    const char *a;
    int t = n->tag;
    if ((a = dom_attr(n, "bgcolor")) && *a) HINT(PR_background_color, "%s%s", (a[0] != '#' && strlen(a) == 6 && hexv(a[0]) >= 0 && hexv(a[5]) >= 0) ? "#" : "", a);
    if ((t == T_body || t == T_font) && (a = dom_attr(n, t == T_body ? "text" : "color")) && *a) HINT(PR_color, "%s%s", (a[0] != '#' && strlen(a) == 6 && hexv(a[0]) >= 0) ? "#" : "", a);
    if (t == T_body) {
        if ((a = dom_attr(n, "background")) && *a) HINT(PR_background_image, "url(\"%s\")", a);
        if ((a = dom_attr(n, "leftmargin")) || (a = dom_attr(n, "marginwidth"))) HINT(PR_margin_left, "%dpx", atoi(a));
        if ((a = dom_attr(n, "leftmargin")) || (a = dom_attr(n, "marginwidth"))) HINT(PR_margin_right, "%dpx", atoi(a));
        if ((a = dom_attr(n, "topmargin")) || (a = dom_attr(n, "marginheight"))) HINT(PR_margin_top, "%dpx", atoi(a));
    }
    if ((t == T_td || t == T_th || t == T_table) && (a = dom_attr(n, "background")) && *a) HINT(PR_background_image, "url(\"%s\")", a);
    if ((a = dom_attr(n, "align"))) {
        if (t == T_img || t == T_table || t == T_iframe || t == T_object || t == T_embed) {
            if (web_strieq(a, "left") || web_strieq(a, "right")) { if (t != T_table) HINT(PR_float, "%s", a); else HINT(PR_float, "%s", a); }
            else if (t == T_table && web_strieq(a, "center")) { HINT(PR_margin_left, "auto"); HINT(PR_margin_right, "auto"); }
            else if (t == T_img && (web_strieq(a, "middle") || web_strieq(a, "absmiddle") || web_strieq(a, "center"))) HINT(PR_vertical_align, "middle");
            else if (t == T_img && (web_strieq(a, "top") || web_strieq(a, "texttop"))) HINT(PR_vertical_align, "top");
        } else if (t == T_hr) {
            if (web_strieq(a, "left")) HINT(PR_margin_right, "auto");
            else if (web_strieq(a, "right")) HINT(PR_margin_left, "auto");
        } else if (t != T_caption && t != T_legend) HINT(PR_text_align, "%s", web_strieq(a, "middle") || web_strieq(a, "center") ? "-webkit-center" : a);
    }
    if ((t == T_td || t == T_th || t == T_tr || t == T_tbody) && (a = dom_attr(n, "valign"))) HINT(PR_vertical_align, "%s", a);
    if ((t == T_td || t == T_th) && dom_attr(n, "nowrap")) HINT(PR_white_space, "nowrap");
    if (t == T_img || t == T_table || t == T_td || t == T_th || t == T_hr || t == T_iframe || t == T_canvas || t == T_video ||
        t == T_embed || t == T_object || t == T_col || t == T_svg || t == T_input) {
        if ((a = dom_attr(n, "width")) && *a && (t != T_input || web_strieq(dom_attr(n, "type") ? dom_attr(n, "type") : "", "image")))
            HINT(PR_width, "%d%s", atoi(a), strchr(a, '%') ? "%" : "px");
        if ((a = dom_attr(n, "height")) && *a && t != T_table && t != T_hr && t != T_input) HINT(PR_height, "%d%s", atoi(a), strchr(a, '%') ? "%" : "px");
        if (t == T_hr && (a = dom_attr(n, "size")) && *a) HINT(PR_height, "%dpx", atoi(a) > 2 ? atoi(a) - 2 : 0);
        if (t == T_hr && dom_attr(n, "noshade")) { HINT(PR_border_style, "solid"); HINT(PR_background_color, "gray"); }
    }
    if (t == T_img || t == T_object) {
        if ((a = dom_attr(n, "hspace"))) { HINT(PR_margin_left, "%dpx", atoi(a)); HINT(PR_margin_right, "%dpx", atoi(a)); }
        if ((a = dom_attr(n, "vspace"))) { HINT(PR_margin_top, "%dpx", atoi(a)); HINT(PR_margin_bottom, "%dpx", atoi(a)); }
        if ((a = dom_attr(n, "border"))) HINT(PR_border, "%dpx solid", atoi(a));
    }
    if (t == T_table) {
        if ((a = dom_attr(n, "border")) && atoi(a) > 0) HINT(PR_border, "%dpx outset", atoi(a));
        if ((a = dom_attr(n, "cellspacing"))) HINT(PR_border_spacing, "%dpx", atoi(a));
    }
    if (t == T_td || t == T_th) {
        // the table's cellpadding and border
        web_node_t *tb = n->parent;
        while (tb && tb->tag != T_table) tb = tb->parent;
        if (tb) {
            if ((a = dom_attr(tb, "cellpadding"))) HINT(PR_padding, "%dpx", atoi(a));
            if ((a = dom_attr(tb, "border")) && atoi(a) > 0) HINT(PR_border, "1px inset");
        }
    }
    if (t == T_font) {
        if ((a = dom_attr(n, "size")) && *a) {
            int sz = atoi(a);
            if (*a == '+' || *a == '-') sz = 3 + sz;
            static const char *const sizes[] = {"x-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large"};
            sz = sz < 1 ? 1 : sz > 7 ? 7 : sz;
            HINT(PR_font_size, "%s", sizes[sz]);
        }
        if ((a = dom_attr(n, "face")) && *a) HINT(PR_font_family, "%s", a);
    }
    if ((t == T_ul || t == T_ol || t == T_li) && (a = dom_attr(n, "type")) && *a) {
        const char *ls = !strcmp(a, "1") ? "decimal" : !strcmp(a, "a") ? "lower-alpha" : !strcmp(a, "A") ? "upper-alpha" :
                         !strcmp(a, "i") ? "lower-roman" : !strcmp(a, "I") ? "upper-roman" : a;
        HINT(PR_list_style_type, "%s", ls);
    }
    if (dom_attr(n, "hidden") && t != T_input) HINT(PR_display, "none");
    return k;
    #undef HINT
}

typedef struct {
    web_doc_t *d;
    index_t ix, ixp;        // the rules, and those for ::before and ::after (few)
    match_t *m; int nm, capm;
    float root_font;
    const char *last_media; int last_media_ok;
    int sib;                // some rule has a + or ~: a change can restyle the elements after it
    int count;              // elements styled
    int again;              // a restyle (css_restyle): new styles are copied over the old ones
} cascade_t;

static void add_match(cascade_t *C, const decl_t *decls, int n, uint32_t spec, uint32_t order, int level)
{
    if (C->nm == C->capm) {
        int nc = C->capm ? C->capm * 2 : 64;
        match_t *nm = realloc(C->m, nc * sizeof(match_t));
        if (!nm) return;
        C->m = nm;
        C->capm = nc;
    }
    match_t *m = &C->m[C->nm++];
    m->decls = decls; m->n = n; m->spec = spec; m->order = order; m->level = level;
}

static void try_rules(cascade_t *C, rule_t **r, int n, web_node_t *e, int pseudo)
{
    for (int i = 0; i < n; i++) {
        rule_t *x = r[i];
        if (x->pseudo != pseudo) continue;      // (rules for other media are not in the index)
        if (!match_sel(C->d, x->sel, e)) continue;
        // the sheet a rule is in decides its level: the engine's (0) or the page's (1)
        add_match(C, x->decls, x->ndecls, x->spec, x->order, x->order >= 0x40000000u ? 0 : 1);
    }
}

static void collect(cascade_t *C, web_node_t *e, int pseudo)
{
    C->nm = 0;
    index_t *ix = pseudo ? &C->ixp : &C->ix;
    if (!ix->b) return;
    if (e->id) { bucket_t *b = bucket_get(ix, 1, e->id, 0, 0); if (b) try_rules(C, b->r, b->n, e, pseudo); }
    if (e->cls) {
        const char *p = e->cls;
        char word[96];
        while (*p) {
            while (*p && ws_char(*p)) p++;
            int n = 0;
            while (*p && !ws_char(*p)) { if (n < 95) word[n++] = *p; p++; }
            word[n] = 0;
            if (!n) continue;
            // the same class written twice must not match twice
            int dup = 0;
            for (const char *q = e->cls; q < p - n; ) {
                while (*q && ws_char(*q)) q++;
                const char *s = q;
                while (*q && !ws_char(*q)) q++;
                if (q - s == n && !memcmp(s, word, n) && q <= p - n) { dup = 1; break; }
            }
            if (dup) continue;
            bucket_t *b = bucket_get(ix, 3, word, 0, 0);
            if (b) try_rules(C, b->r, b->n, e, pseudo);
        }
    }
    { bucket_t *b = bucket_get(ix, 2, NULL, e->tag, 0); if (b && e->tag) try_rules(C, b->r, b->n, e, pseudo); }
    try_rules(C, ix->any, ix->nany, e, pseudo);
}

static void compute(cascade_t *C, web_node_t *e, style_t *s, const style_t *parent, int pseudo, decl_t *inl, int ninl)
{
    web_doc_t *d = C->d;
    init_style(s);
    if (parent) inherit_style(s, parent);
    collect(C, e, pseudo);
    // the matched rules, then the hints and the style attribute, in cascade order
    decl_t hints[12];
    char hbuf[640];
    int nh = pseudo ? 0 : pres_hints(d, e, hints, hbuf, sizeof(hbuf));
    if (nh) add_match(C, hints, nh, 0, 0, 1);
    if (ninl) add_match(C, inl, ninl, 0xFFFFFFFFu, 0, 2);
    web_sort(C->m, C->nm, sizeof(match_t), match_cmp);
    ctx_t c = {d, s, parent, {16, C->root_font, (float)d->media_w, (float)d->media_h}, e, d->base ? d->base : d->url};
    if (parent) c.u.em = parent->font_size;
    // custom properties first, then font-size (em depends on it), then everything else; !important last
    for (int imp = 0; imp < 2; imp++)
        for (int i = 0; i < C->nm; i++)
            for (int j = 0; j < C->m[i].n; j++) {
                const decl_t *dc = &C->m[i].decls[j];
                if (dc->prop != PR_VAR || dc->important != imp) continue;
                cvar_t *v = ar_alloc(&d->ar, sizeof(cvar_t));
                if (!v) continue;
                v->name = dc->value;
                v->value = dc->value + strlen(dc->value) + 1;
                while (ws_char(*v->value)) v->value++;
                v->next = s->vars;
                s->vars = v;
            }
    for (int imp = 0; imp < 2; imp++)
        for (int i = 0; i < C->nm; i++)
            for (int j = 0; j < C->m[i].n; j++) {
                const decl_t *dc = &C->m[i].decls[j];
                if ((dc->prop == PR_font_size || dc->prop == PR_font) && dc->important == imp) {
                    const char *v = dc->value;
                    char buf[512];
                    if (strstr(v, "var(") && subst_vars(s, v, buf, sizeof(buf), 0)) v = buf;
                    while (ws_char(*v)) v++;
                    if (dc->prop == PR_font) set_font(&c, v, 1);
                    else if (kw(v, "inherit|initial|unset") < 0) set_font_size(&c, v);
                }
            }
    c.u.em = s->font_size;
    if (e == d->html) { C->root_font = s->font_size; c.u.rem = s->font_size; }
    for (int imp = 0; imp < 2; imp++)
        for (int i = 0; i < C->nm; i++)
            for (int j = 0; j < C->m[i].n; j++) {
                const decl_t *dc = &C->m[i].decls[j];
                if (dc->important != imp || dc->prop == PR_font_size) continue;
                apply_decl(&c, dc);
            }
    // currentColor, and what some values mean in context
    for (int i = 0; i < 4; i++) {
        if (s->border_color[i] == CURRENT_COLOR) s->border_color[i] = s->color;
        if (s->border_style[i] == BS_NONE || s->border_style[i] == BS_HIDDEN) s->border_w[i] = 0;
    }
    if (s->bg_color == CURRENT_COLOR) s->bg_color = s->color;
    if (s->fill == CURRENT_COLOR) s->fill = s->color;
    if (s->stroke == CURRENT_COLOR) s->stroke = s->color;
    if (s->position == P_ABSOLUTE || s->position == P_FIXED || s->float_ != FL_NONE || e == d->html) {
        // these are blocks, whatever their display says
        if (s->position == P_ABSOLUTE || s->position == P_FIXED) s->float_ = FL_NONE;
        switch (s->display) {
        case D_INLINE: case D_INLINE_BLOCK: case D_TABLE_ROW: case D_TABLE_CELL: case D_TABLE_ROW_GROUP:
        case D_TABLE_HEADER_GROUP: case D_TABLE_FOOTER_GROUP: case D_TABLE_CAPTION: case D_TABLE_COLUMN:
        case D_TABLE_COLUMN_GROUP: s->display = D_BLOCK; break;
        case D_INLINE_FLEX: s->display = D_FLEX; break;
        case D_INLINE_TABLE: s->display = D_TABLE; break;
        case D_INLINE_GRID: s->display = D_GRID; break;
        }
    }
    if (parent && (parent->display == D_FLEX || parent->display == D_INLINE_FLEX) && s->display != D_NONE &&
        s->position != P_ABSOLUTE && s->position != P_FIXED) {
        if (s->display == D_INLINE || s->display == D_INLINE_BLOCK) s->display = D_BLOCK;
        else if (s->display == D_INLINE_FLEX) s->display = D_FLEX;
        else if (s->display == D_INLINE_TABLE) s->display = D_TABLE;
    }
    if (s->display == D_GRID) s->display = D_BLOCK;          // grids are laid out as blocks
    if (s->display == D_INLINE_GRID) s->display = D_INLINE_BLOCK;
    if (s->font_weight < 100) s->font_weight = 400;
}

static int parse_inline_style(web_doc_t *d, web_node_t *e, decl_t **out)
{
    const char *st = dom_attr(e, "style");
    if (!st || !*st) return 0;
    cur_t c = {d, st, st + strlen(st), NULL};
    int n;
    *out = parse_decls(&c, &n);
    return n;
}

// lengths with their padding bytes zeroed (copies through temporaries leave anything there)
static void norm_len(len_t *l, int n)
{
    for (int i = 0; i < n; i++) {
        float px = l[i].px, pct = l[i].pct;
        uint8_t k = l[i].kind;
        memset(&l[i], 0, sizeof(len_t));
        l[i].px = px; l[i].pct = pct; l[i].kind = k;
    }
}

// what only painting reads, cleared: two styles the same but for that need no new layout
static void paint_only(style_t *s)
{
    norm_len(s->margin, 4); norm_len(s->padding, 4); norm_len(s->inset, 4);
    norm_len(&s->width, 1); norm_len(&s->height, 1); norm_len(&s->min_w, 1); norm_len(&s->min_h, 1);
    norm_len(&s->max_w, 1); norm_len(&s->max_h, 1); norm_len(&s->flex_basis, 1); norm_len(&s->vert_len, 1);
    s->color = 0;
    s->bg_color = s->bg_color >> 24 ? 1 : 0;        // an inline element with a background is laid out with its own box
    memset(s->border_color, 0, sizeof(s->border_color));
    s->bg_repeat = s->bg_size = 0;
    memset(&s->bg_w, 0, sizeof(len_t)); memset(&s->bg_h, 0, sizeof(len_t));
    memset(&s->bg_x, 0, sizeof(len_t)); memset(&s->bg_y, 0, sizeof(len_t));
    s->bg_image = NULL; s->grad = NULL; s->content = NULL; s->font_family = NULL; s->vars = NULL;
    s->masked = s->no_pointer = s->appearance_none = s->decoration = s->visibility = s->pointer = 0;
    s->opacity = s->radius = 0;
    s->z_index = 0; s->z_auto = 0;
    s->tr = 0;
    memset(&s->tr_x, 0, sizeof(len_t)); memset(&s->tr_y, 0, sizeof(len_t));
    s->fill = s->stroke = 0; s->stroke_w = 0; s->svg_own = s->svg_inh = 0;
}

static int str_same(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }

static int layout_same(const style_t *a, const style_t *b)
{
    if (!a || !b) return a == b;
    if (!str_same(a->content, b->content) || !str_same(a->font_family, b->font_family)) return 0;
    style_t x, y;
    memcpy(&x, a, sizeof(x));
    memcpy(&y, b, sizeof(y));
    paint_only(&x);
    paint_only(&y);
    return !memcmp(&x, &y, sizeof(x));
}

// a restyled element's new style into its old one's place (what the layout points at), noting whether the layout needs doing again
static style_t *keep_place(cascade_t *C, web_node_t *e, style_t *old, style_t *now)
{
    // (the box itself moved or changed size: what holds it is laid out again)
    if (!old || !now) { if (old != now) layout_mark(C->d, e->parent); return now; }
    if (!layout_same(old, now)) layout_mark(C->d, e->parent);
    memcpy(old, now, sizeof(style_t));
    return old;
}

static void cascade_node(cascade_t *C, web_node_t *e, const style_t *parent)
{
    web_doc_t *d = C->d;
    C->count++;
    style_t *old = e->st, *old_b = e->st_before, *old_a = e->st_after, *old_t = e->st_thumb;
    e->st = ar_alloc(&d->ar, sizeof(style_t));      // the style arena of this pass (css_cascade)
    if (!e->st) return;
    decl_t *inl = NULL;
    int ninl = parse_inline_style(d, e, &inl);
    compute(C, e, e->st, parent, 0, inl, ninl);
    if (e->tag == T_noscript && d->scripting) e->st->display = D_NONE;     // the page's scripts run
    e->st_before = e->st_after = e->st_thumb = NULL;
    if (e->st->display != D_NONE && e->tag == T_input && web_strieq(dom_attr(e, "type") ? dom_attr(e, "type") : "", "range")) {
        collect(C, e, PE_THUMB);
        if (C->nm) {
            style_t *ps = ar_alloc(&d->ar, sizeof(style_t));
            if (ps) { compute(C, e, ps, e->st, PE_THUMB, NULL, 0); e->st_thumb = ps; }
        }
    }
    if (e->st->display != D_NONE) {
        for (int pe = PE_BEFORE; pe <= PE_AFTER; pe++) {
            collect(C, e, pe);
            if (!C->nm) continue;
            style_t tmp;
            compute(C, e, &tmp, e->st, pe, NULL, 0);
            if (!tmp.content || tmp.display == D_NONE) continue;
            style_t *ps = ar_alloc(&d->ar, sizeof(style_t));
            if (!ps) continue;
            *ps = tmp;
            if (pe == PE_BEFORE) e->st_before = ps; else e->st_after = ps;
        }
    }
    if (C->again) {
        e->st = keep_place(C, e, old, e->st);
        e->st_before = keep_place(C, e, old_b, e->st_before);
        e->st_after = keep_place(C, e, old_a, e->st_after);
        e->st_thumb = keep_place(C, e, old_t, e->st_thumb);
    }
    for (web_node_t *ch = e->first; ch; ch = ch->next)
        if (ch->type == N_ELEM) cascade_node(C, ch, e->st);
}

static void cascade_all(web_doc_t *d);
static void cascade_end(cascade_t *C);

void css_free_cache(web_doc_t *d)
{
    if (!d->cas) return;
    cascade_end(d->cas);
    free(d->cas);
    d->cas = NULL;
}

// Everything a pass allocates (the styles, a style attribute's declarations, custom properties) goes
// into the style arena, which the next pass frees: scripts that restyle the page often do not make it
// grow. Elements out of the tree keep a stale style pointer, which nothing reads; they get a new one
// when they are put back.
void css_cascade(web_doc_t *d)
{
    css_free_cache(d);
    d->ndirty = 0;
    d->restyled = 0;
    d->dmg_full = 1;
    ar_free(&d->sar);
    arena_t keep = d->ar;
    d->ar = d->sar;
    cascade_all(d);
    d->sar = d->ar;
    d->ar = keep;
}

static void page_bg(web_doc_t *d)
{
    // the page's background: the root's, else the body's
    uint32_t bg = 0;
    if (d->html && d->html->st) bg = d->html->st->bg_color;
    if (!(bg >> 24) && d->body && d->body->st) bg = d->body->st->bg_color;
    d->bg = (bg >> 24) ? bg & 0xFFFFFF : 0xFFFFFF;
}

static void restyle_tree(cascade_t *C, web_node_t *n)
{
    const style_t *p = n->parent && n->parent->type == N_ELEM ? n->parent->st : NULL;
    cascade_node(C, n, p);
}

// Styles again for what changed since the last pass (dom_restyle): each changed element's subtree, from
// its parent's style, and the elements after it when the sheets have sibling selectors. The new styles
// go into the style arena with the old; when that has grown by about the page's size, a full pass.
void css_restyle(web_doc_t *d)
{
    cascade_t *C = d->cas;
    if (!C || d->restyled > d->styled_nodes + 64) { css_cascade(d); return; }
    arena_t keep = d->ar;
    d->ar = d->sar;
    C->count = 0;
    C->again = 1;
    if (d->html && d->html->st) C->root_font = d->html->st->font_size;
    for (int i = 0; i < d->ndirty; i++) {
        web_node_t *n = d->dirty[i];
        if (!dom_is_ancestor(d->root, n)) continue;     // taken out since
        int under = 0;                                  // below another one: done with it
        for (int j = 0; j < d->ndirty && !under; j++)
            if (j != i && d->dirty[j] != n && dom_is_ancestor(d->dirty[j], n) && dom_is_ancestor(d->root, d->dirty[j])) under = 1;
        if (under) continue;
        // drawn again where it was and where it is (the same place, unless a transform moved it)
        dmg_node(d, n);
        if (C->sib) for (web_node_t *x = n->next; x; x = x->next) if (x->type == N_ELEM) dmg_node(d, x);
        restyle_tree(C, n);
        if (C->sib) for (web_node_t *x = n->next; x; x = x->next) if (x->type == N_ELEM) restyle_tree(C, x);
        dmg_node(d, n);
        if (C->sib) for (web_node_t *x = n->next; x; x = x->next) if (x->type == N_ELEM) dmg_node(d, x);
    }
    d->ndirty = 0;
    d->restyled += C->count;
    C->again = 0;
    d->sar = d->ar;
    d->ar = keep;
    page_bg(d);
}

// a rule into the cascade's index: its @media is settled here, once per pass (not for every element)
static void cascade_index(cascade_t *C, rule_t *r)
{
    if (r->media) {
        if (r->media != C->last_media) { C->last_media = r->media; C->last_media_ok = eval_media(C->d, r->media); }
        if (!C->last_media_ok) return;
    }
    for (const sel_t *s = r->sel; s; s = s->left) if (s->comb == '+' || s->comb == '~') C->sib = 1;
    if (!r->pseudo) { index_rule(&C->ix, r); return; }
    if (!C->ixp.b) {
        C->ixp.size = C->ix.size;
        if (!(C->ixp.b = calloc(C->ixp.size, sizeof(bucket_t)))) return;
    }
    index_rule(&C->ixp, r);
}

// the cascade's state: every rule of every sheet in the index, with the engine's own marked by a high order number
static int cascade_begin(web_doc_t *d, cascade_t *C)
{
    static style_t initial;
    init_style(&initial);
    s_initial = &initial;
    memset(C, 0, sizeof(*C));
    C->d = d;
    C->root_font = 16;
    int total = d->ua.nrules;
    for (int i = 0; i < d->nsheets; i++) total += d->sheets[i].nrules;
    C->ix.size = 64;
    while (C->ix.size < total * 2) C->ix.size *= 2;
    C->ix.b = calloc(C->ix.size, sizeof(bucket_t));
    if (!C->ix.b) return 0;
    for (int i = 0; i < d->ua.nrules; i++) {
        rule_t *r = d->ua.rules[i];
        if (r->order < 0x40000000u) r->order += 0x40000000u;
        cascade_index(C, r);
    }
    // the page's rules rank in document order (sheets come in as they are fetched, @import-ed ones later
    // still, and a rule's place in its sheet can change, so they are numbered here)
    uint32_t k = 0;
    for (int i = 0; i < d->nsheets; i++) {
        sheet_t *sh = &d->sheets[i];
        for (int j = 0; j < sh->nrules; j++) sh->rules[j]->order = ++k;
        if (sh->media && !eval_media(d, sh->media)) continue;
        for (int j = 0; j < sh->nrules; j++) cascade_index(C, sh->rules[j]);
    }
    return 1;
}

static void cascade_end(cascade_t *C)
{
    for (int k = 0; k < 2; k++) {
        index_t *ix = k ? &C->ixp : &C->ix;
        for (int i = 0; i < ix->size && ix->b; i++) free(ix->b[i].r);
        free(ix->b);
        free(ix->any);
    }
    free(C->m);
}

// The style of one element worked out alone (and its ancestors', for what it inherits), when the page's
// styles are out of date: scripts asking getComputedStyle between changes need no full pass. In the style
// arena, freed by the next css_cascade. NULL if it cannot be done.
static const style_t *style_alone(web_doc_t *d, web_node_t *n)
{
    web_node_t *chain[80];
    int k = 0;
    for (web_node_t *p = n; p && p->type == N_ELEM; p = p->parent) { if (k == 80) return NULL; chain[k++] = p; }
    if (!k) return NULL;
    cascade_t C;
    if (!cascade_begin(d, &C)) return NULL;
    arena_t keep = d->ar;
    d->ar = d->sar;
    const style_t *parent = NULL;
    style_t *s = NULL;
    for (int i = k - 1; i >= 0; i--) {
        s = ar_alloc(&d->ar, sizeof(style_t));
        if (!s) break;
        decl_t *inl = NULL;
        int ninl = parse_inline_style(d, chain[i], &inl);
        compute(&C, chain[i], s, parent, 0, inl, ninl);
        if (chain[i]->tag == T_noscript && d->scripting) s->display = D_NONE;
        parent = s;
    }
    d->sar = d->ar;
    d->ar = keep;
    cascade_end(&C);
    return s;
}

static void cascade_all(web_doc_t *d)
{
    cascade_t *C = malloc(sizeof(cascade_t));
    if (!C) return;
    if (!cascade_begin(d, C)) { free(C); return; }
    for (web_node_t *e = d->root->first; e; e = e->next)
        if (e->type == N_ELEM) cascade_node(C, e, NULL);
    d->styled_nodes = C->count;
    d->cas = C;             // kept for restyles until the next full pass
    page_bg(d);
    d->styled = 1;
}

// ================================================================ the engine's own style sheet

const char web_ua_css[] =
    "html,address,blockquote,body,dd,div,dl,dt,fieldset,form,frame,frameset,h1,h2,h3,h4,h5,h6,noframes,ol,p,ul,center,"
    "dir,hr,menu,pre,header,footer,nav,article,section,aside,main,figure,figcaption,details,summary,legend,hgroup,search,"
    "dialog[open],listing,xmp,plaintext,optgroup{display:block}"
    "li{display:list-item}"
    "head,script,style,title,meta,link,base,template,datalist,param,area,map,[hidden],input[type=hidden],noembed,rp,"
    "source,track,dialog:not([open]),option,optgroup{display:none}"
    "table{display:table;border-spacing:2px;border-collapse:separate;box-sizing:border-box;text-indent:0}"
    "caption{display:table-caption;text-align:center}"
    "thead{display:table-header-group;vertical-align:middle}tbody{display:table-row-group;vertical-align:middle}"
    "tfoot{display:table-footer-group;vertical-align:middle}tr{display:table-row;vertical-align:inherit}"
    "col{display:table-column}colgroup{display:table-column-group}"
    "td,th{display:table-cell;padding:1px;vertical-align:inherit}th{font-weight:bold;text-align:-webkit-center}"
    "body{margin:8px;line-height:normal}"
    "p,dl,multicol,blockquote,figure{margin:1em 0}blockquote,figure{margin-left:40px;margin-right:40px}"
    "h1{font-size:2em;margin:.67em 0;font-weight:bold}h2{font-size:1.5em;margin:.83em 0;font-weight:bold}"
    "h3{font-size:1.17em;margin:1em 0;font-weight:bold}h4{margin:1.33em 0;font-weight:bold}"
    "h5{font-size:.83em;margin:1.67em 0;font-weight:bold}h6{font-size:.67em;margin:2.33em 0;font-weight:bold}"
    "article h1,aside h1,nav h1,section h1{font-size:1.5em;margin:.83em 0}"
    "ul,menu,dir{list-style-type:disc;margin:1em 0;padding-left:40px}ol{list-style-type:decimal;margin:1em 0;padding-left:40px}"
    "ul ul,ol ul,menu ul,dir ul{list-style-type:circle}ul ul ul,ul ol ul,ol ul ul,ol ol ul{list-style-type:square}"
    "ul ul,ul ol,ol ol,ol ul,menu ul,dir ul{margin-top:0;margin-bottom:0}"
    "dd{margin-left:40px}"
    "pre,xmp,listing,plaintext{white-space:pre;margin:1em 0}"
    "pre,code,kbd,samp,tt,xmp,listing,plaintext{font-family:monospace;font-size:.8125em}pre code,pre tt,pre kbd,pre samp{font-size:1em}"
    "b,strong{font-weight:bold}i,cite,em,var,dfn,address{font-style:italic}"
    "u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
    "big{font-size:larger}small{font-size:smaller}"
    "sub{vertical-align:sub;font-size:smaller}sup{vertical-align:super;font-size:smaller}"
    "center{text-align:-webkit-center}"
    "a:link,a:visited{color:#0000EE;text-decoration:underline;cursor:pointer}"
    "mark{background-color:yellow;color:black}"
    "hr{border:1px inset #999;margin:.5em auto;color:gray;height:0}"
    "nobr{white-space:nowrap}"
    "q:before{content:'\\201C'}q:after{content:'\\201D'}"
    "abbr[title]{text-decoration:underline dotted}"
    "fieldset{margin:0 2px;padding:.35em .75em .625em;border:2px groove #c0c0c0}legend{padding:0 2px}"
    "img,svg,video,canvas,iframe,embed,object{display:inline-block}"
    "iframe{border:2px inset #999}"
    "input,select,button,textarea{display:inline-block;font-size:13.33px;font-family:sans-serif;color:black;"
    "letter-spacing:normal;text-align:start;line-height:normal}"
    "input,textarea{border:2px inset #ccc;background-color:white;padding:1px 2px}"
    "select{border:1px solid #777;background-color:#f4f4f4;padding:1px 2px;border-radius:3px}"
    "button,input[type=submit],input[type=button],input[type=reset]{border:2px outset #ccc;background-color:#e6e6e6;"
    "padding:1px 6px;text-align:center}"
    "input[type=checkbox],input[type=radio]{border:none;padding:0;margin:3px 3px 3px 4px;background-color:transparent}"
    "input[type=image]{border:none;padding:0}input[type=range]{border:none;padding:0;margin:2px;background-color:transparent}"
    "textarea{white-space:pre-wrap;vertical-align:text-bottom;font-family:monospace}"
    "summary{display:block}details:not([open])>:not(summary){display:none}"
    "ruby{display:inline}rt{font-size:50%}"
    "progress,meter{display:inline-block;width:10em;height:1em;background-color:#ddd}"
    "frameset,frame{display:block}";

// ================================================================ computed values for scripts

static void rgba_str(uint32_t c, char *buf, int size)
{
    unsigned a = c >> 24, r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    if (a == 255) snprintf(buf, size, "rgb(%u, %u, %u)", r, g, b);
    else snprintf(buf, size, "rgba(%u, %u, %u, %g)", r, g, b, a / 255.0f);
}

void css_computed(web_doc_t *d, web_node_t *n, const char *prop, char *buf, int size)
{
    static const char *const disp[] = {"inline", "block", "list-item", "inline-block", "flex", "inline-flex", "table",
        "inline-table", "table-row", "table-cell", "table-row-group", "table-header-group", "table-footer-group",
        "table-column", "table-column-group", "table-caption", "none", "contents", "grid", "inline-grid"};
    static const char *const pos[] = {"static", "relative", "absolute", "fixed", "sticky"};
    buf[0] = 0;
    if (size < 2) return;
    // sizes need the layout (the caller saw to it); the rest only this element's style
    int sized = !strcmp(prop, "width") || !strcmp(prop, "height");
    if (d->styled && d->ndirty) css_restyle(d);
    const style_t *s = sized || (d->styled && n->st) ? n->st : style_alone(d, n);
    if (!s) return;
    if (prop[0] == '-' && prop[1] == '-') {
        const char *v = var_lookup(s, prop, (int)strlen(prop));
        if (v) snprintf(buf, size, "%s", v);
        return;
    }
    if (!strcmp(prop, "display")) snprintf(buf, size, "%s", s->display < sizeof(disp) / sizeof(disp[0]) ? disp[s->display] : "block");
    else if (!strcmp(prop, "position")) snprintf(buf, size, "%s", s->position < 5 ? pos[s->position] : "static");
    else if (!strcmp(prop, "visibility")) snprintf(buf, size, "%s", s->visibility ? "hidden" : "visible");
    else if (!strcmp(prop, "color")) rgba_str(s->color, buf, size);
    else if (!strcmp(prop, "background-color")) rgba_str(s->bg_color, buf, size);
    else if (!strcmp(prop, "font-size")) snprintf(buf, size, "%gpx", s->font_size);
    else if (!strcmp(prop, "opacity")) snprintf(buf, size, "%g", s->opacity);
    else if (!strcmp(prop, "width") || !strcmp(prop, "height")) {
        int x, y, w, h;
        if (web_rect(d, n, &x, &y, &w, &h)) snprintf(buf, size, "%dpx", prop[0] == 'w' ? w : h);
        else snprintf(buf, size, "auto");
    } else if (!strcmp(prop, "text-shadow") || !strcmp(prop, "box-shadow") || !strcmp(prop, "transform") ||
               !strcmp(prop, "filter") || !strcmp(prop, "background-image")) snprintf(buf, size, "none");
}
