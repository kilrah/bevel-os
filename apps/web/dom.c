// The document: memory, the element tree, the HTML parser (a forgiving subset of the HTML5 rules:
// implied html/head/body, end tags implied by the next start tag, raw text in script and style,
// character references) and the document-level calls of web.h.
#include <stdio.h>
#include "web_int.h"

static int s_mem;
int web_mem_used(void) { return s_mem; }

// ================================================================ arena

#define BLK_MIN (64 * 1024)

void *ar_alloc(arena_t *a, size_t n)
{
    n = (n + 7) & ~(size_t)7;
    arena_blk_t *b = a->head;
    if (!b || b->used + n > b->size) {
        size_t sz = n > BLK_MIN / 2 ? n : BLK_MIN - sizeof(arena_blk_t);
        b = malloc(sizeof(arena_blk_t) + sz);
        if (!b) return NULL;
        s_mem += (int)(sizeof(arena_blk_t) + sz);
        b->size = sz;
        b->used = 0;
        // a big block goes behind the current one, so the current one's free space is still used
        if (a->head && n > BLK_MIN / 2) { b->next = a->head->next; a->head->next = b; }
        else { b->next = a->head; a->head = b; }
    }
    void *p = (char *)(b + 1) + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}

char *ar_strndup(arena_t *a, const char *s, size_t n)
{
    char *p = ar_alloc(a, n + 1);
    if (p) { memcpy(p, s, n); p[n] = 0; }
    return p;
}

void ar_free(arena_t *a)
{
    while (a->head) {
        arena_blk_t *n = a->head->next;
        s_mem -= (int)(sizeof(arena_blk_t) + a->head->size);
        free(a->head);
        a->head = n;
    }
}

// ================================================================ small helpers

int web_strieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (lc((unsigned char)*a) != lc((unsigned char)*b)) return 0;
    return *a == *b;
}

int web_strnieq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (lc((unsigned char)a[i]) != lc((unsigned char)b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

float web_floor(float v) { int i = (int)v; return (float)(v < i ? i - 1 : i); }
float web_ceil(float v) { int i = (int)v; return (float)(v > i ? i + 1 : i); }

// a stable merge sort (there is no qsort in the program's C library)
void web_sort(void *base, int n, int size, int (*cmp)(const void *, const void *))
{
    if (n < 2) return;
    char *a = base, *tmp = n > 16 && size <= 64 ? malloc((size_t)n * size) : NULL;
    if (!tmp) {     // insertion sort, in place: short lists (most), or no memory
        char t[64];
        if (size > (int)sizeof(t)) return;
        for (int i = 1; i < n; i++)
            for (int j = i; j > 0 && cmp(a + (j - 1) * size, a + j * size) > 0; j--) {
                memcpy(t, a + j * size, size); memcpy(a + j * size, a + (j - 1) * size, size); memcpy(a + (j - 1) * size, t, size);
            }
        return;
    }
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (cmp(a + j * size, a + i * size) < 0) memcpy(tmp + k++ * size, a + j++ * size, size);
                else memcpy(tmp + k++ * size, a + i++ * size, size);
            }
            while (i < mid) memcpy(tmp + k++ * size, a + i++ * size, size);
            while (j < hi) memcpy(tmp + k++ * size, a + j++ * size, size);
        }
        memcpy(a, tmp, (size_t)n * size);
    }
    free(tmp);
}

uint32_t utf8_next(const char **pp, const char *end)
{
    const unsigned char *p = (const unsigned char *)*pp;
    uint32_t c = *p++;
    if (c >= 0x80) {
        int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (!n || (const char *)p + n > end) { *pp = (const char *)p; return 0xFFFD; }
        c &= 0x3F >> n;
        for (int i = 0; i < n; i++) {
            if ((*p & 0xC0) != 0x80) { *pp = (const char *)p; return 0xFFFD; }
            c = c << 6 | (*p++ & 0x3F);
        }
    }
    *pp = (const char *)p;
    return c;
}

int utf8_put(char *o, uint32_t c)
{
    if (c < 0x80) { o[0] = c; return 1; }
    if (c < 0x800) { o[0] = 0xC0 | c >> 6; o[1] = 0x80 | (c & 63); return 2; }
    if (c < 0x10000) { o[0] = 0xE0 | c >> 12; o[1] = 0x80 | (c >> 6 & 63); o[2] = 0x80 | (c & 63); return 3; }
    o[0] = 0xF0 | c >> 18; o[1] = 0x80 | (c >> 12 & 63); o[2] = 0x80 | (c >> 6 & 63); o[3] = 0x80 | (c & 63);
    return 4;
}

// ================================================================ tags and nodes

const char *const web_tag_names[T_COUNT] = {
    "",
#define X(n) #n,
    WEB_TAGS(X)
#undef X
};

int web_tag_id(const char *name, int len)
{
    // a tiny hash table, built on first use
    static uint8_t table[512];
    static int built;
    if (!built) {
        for (int t = 1; t < T_COUNT; t++) {
            const char *s = web_tag_names[t];
            unsigned h = 0;
            for (; *s; s++) h = h * 31 + (unsigned char)*s;
            h &= 511;
            while (table[h]) h = (h + 1) & 511;
            table[h] = t;
        }
        built = 1;
    }
    unsigned h = 0;
    for (int i = 0; i < len; i++) h = h * 31 + (unsigned char)name[i];
    h &= 511;
    while (table[h]) {
        const char *s = web_tag_names[table[h]];
        if ((int)strlen(s) == len && !memcmp(s, name, len)) return table[h];
        h = (h + 1) & 511;
    }
    return T_OTHER;
}

web_node_t *dom_new(web_doc_t *d, int type)
{
    web_node_t *n = ar_alloc(&d->ar, sizeof(web_node_t));
    if (!n) return NULL;
    n->type = type;
    n->serial = ++d->serial;
    n->checked = -1;
    n->selected = -1;
    n->frag_first = n->frag_last = -1;
    n->img = -1;
    return n;
}

void dom_append(web_node_t *p, web_node_t *c)
{
    c->parent = p;
    c->prev = p->last;
    c->next = NULL;
    if (p->last) p->last->next = c; else p->first = c;
    p->last = c;
}

const char *dom_attr(const web_node_t *n, const char *name)
{
    if (!n || n->type != N_ELEM) return NULL;
    for (attr_t *a = n->attrs; a; a = a->next) if (!strcmp(a->name, name)) return a->value;
    return NULL;
}

void dom_set_attr(web_doc_t *d, web_node_t *n, const char *name, const char *value)
{
    for (attr_t *a = n->attrs; a; a = a->next)
        if (!strcmp(a->name, name)) { a->value = ar_strndup(&d->ar, value, strlen(value)); goto cache; }
    attr_t *a = ar_alloc(&d->ar, sizeof(attr_t));
    if (!a) return;
    a->name = ar_strndup(&d->ar, name, strlen(name));
    a->value = ar_strndup(&d->ar, value, strlen(value));
    // keep the attributes in source order
    attr_t **pp = &n->attrs;
    while (*pp) pp = &(*pp)->next;
    *pp = a;
cache:
    if (!strcmp(name, "id")) n->id = dom_attr(n, "id");
    else if (!strcmp(name, "class")) n->cls = dom_attr(n, "class");
}

int dom_is_ancestor(const web_node_t *a, const web_node_t *n)
{
    for (; n; n = n->parent) if (n == a) return 1;
    return 0;
}

web_node_t *dom_next(web_node_t *n, web_node_t *root)
{
    if (n->first) return n->first;
    while (n && n != root) {
        if (n->next) return n->next;
        n = n->parent;
    }
    return NULL;
}

static void text_collect(const web_node_t *n, char *buf, int size, int *len, int *space)
{
    for (const web_node_t *c = n->first; c; c = c->next) {
        if (c->type == N_TEXT) {
            for (int i = 0; i < c->text_len; i++) {
                char ch = c->text[i];
                if (ws_char(ch)) { *space = 1; continue; }
                if (*space && *len > 0 && *len < size - 1) buf[(*len)++] = ' ';
                *space = 0;
                if (*len < size - 1) buf[(*len)++] = ch;
            }
        } else if (c->type == N_ELEM && c->tag != T_script && c->tag != T_style) text_collect(c, buf, size, len, space);
    }
}

void dom_text_content(const web_node_t *n, char *buf, int size)
{
    int len = 0, space = 0;
    if (size <= 0) return;
    text_collect(n, buf, size, &len, &space);
    buf[len] = 0;
}

// ================================================================ character references

static const struct { const char *name; uint16_t cp; } s_ents[] = {
    {"nbsp", 160}, {"iexcl", 161}, {"cent", 162}, {"pound", 163}, {"curren", 164}, {"yen", 165}, {"brvbar", 166},
    {"sect", 167}, {"uml", 168}, {"copy", 169}, {"ordf", 170}, {"laquo", 171}, {"not", 172}, {"shy", 173},
    {"reg", 174}, {"macr", 175}, {"deg", 176}, {"plusmn", 177}, {"sup2", 178}, {"sup3", 179}, {"acute", 180},
    {"micro", 181}, {"para", 182}, {"middot", 183}, {"cedil", 184}, {"sup1", 185}, {"ordm", 186}, {"raquo", 187},
    {"frac14", 188}, {"frac12", 189}, {"frac34", 190}, {"iquest", 191}, {"Agrave", 192}, {"Aacute", 193},
    {"Acirc", 194}, {"Atilde", 195}, {"Auml", 196}, {"Aring", 197}, {"AElig", 198}, {"Ccedil", 199},
    {"Egrave", 200}, {"Eacute", 201}, {"Ecirc", 202}, {"Euml", 203}, {"Igrave", 204}, {"Iacute", 205},
    {"Icirc", 206}, {"Iuml", 207}, {"ETH", 208}, {"Ntilde", 209}, {"Ograve", 210}, {"Oacute", 211}, {"Ocirc", 212},
    {"Otilde", 213}, {"Ouml", 214}, {"times", 215}, {"Oslash", 216}, {"Ugrave", 217}, {"Uacute", 218},
    {"Ucirc", 219}, {"Uuml", 220}, {"Yacute", 221}, {"THORN", 222}, {"szlig", 223}, {"agrave", 224},
    {"aacute", 225}, {"acirc", 226}, {"atilde", 227}, {"auml", 228}, {"aring", 229}, {"aelig", 230},
    {"ccedil", 231}, {"egrave", 232}, {"eacute", 233}, {"ecirc", 234}, {"euml", 235}, {"igrave", 236},
    {"iacute", 237}, {"icirc", 238}, {"iuml", 239}, {"eth", 240}, {"ntilde", 241}, {"ograve", 242},
    {"oacute", 243}, {"ocirc", 244}, {"otilde", 245}, {"ouml", 246}, {"divide", 247}, {"oslash", 248},
    {"ugrave", 249}, {"uacute", 250}, {"ucirc", 251}, {"uuml", 252}, {"yacute", 253}, {"thorn", 254},
    {"yuml", 255}, {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"OElig", 338},
    {"oelig", 339}, {"Scaron", 352}, {"scaron", 353}, {"Yuml", 376}, {"fnof", 402}, {"circ", 710}, {"tilde", 732},
    {"ensp", 8194}, {"emsp", 8195}, {"thinsp", 8201}, {"zwnj", 8204}, {"zwj", 8205}, {"lrm", 8206}, {"rlm", 8207},
    {"ndash", 8211}, {"mdash", 8212}, {"lsquo", 8216}, {"rsquo", 8217}, {"sbquo", 8218}, {"ldquo", 8220},
    {"rdquo", 8221}, {"bdquo", 8222}, {"dagger", 8224}, {"Dagger", 8225}, {"bull", 8226}, {"hellip", 8230},
    {"permil", 8240}, {"prime", 8242}, {"Prime", 8243}, {"lsaquo", 8249}, {"rsaquo", 8250}, {"oline", 8254},
    {"frasl", 8260}, {"euro", 8364}, {"trade", 8482}, {"larr", 8592}, {"uarr", 8593}, {"rarr", 8594},
    {"darr", 8595}, {"harr", 8596}, {"crarr", 8629}, {"lArr", 8656}, {"rArr", 8658}, {"hArr", 8660},
    {"minus", 8722}, {"lowast", 8727}, {"radic", 8730}, {"infin", 8734}, {"ne", 8800}, {"le", 8804}, {"ge", 8805},
    {"equiv", 8801}, {"asymp", 8776}, {"sum", 8721}, {"prod", 8719}, {"part", 8706}, {"loz", 9674},
    {"spades", 9824}, {"clubs", 9827}, {"hearts", 9829}, {"diams", 9830}, {"check", 10003}, {"star", 9734},
    {"starf", 9733}, {"alpha", 945}, {"beta", 946}, {"gamma", 947}, {"delta", 948}, {"pi", 960}, {"mu", 956},
    {"Omega", 937}, {"omega", 969}, {"sigma", 963}, {"lambda", 955}, {"theta", 952}, {"epsilon", 949},
    {"half", 189}, {"nbhy", 8209}, {"NewLine", 10}, {"Tab", 9}, {"colon", ':'}, {"comma", ','}, {"period", '.'},
    {"excl", '!'}, {"quest", '?'}, {"num", '#'}, {"dollar", '$'}, {"percnt", '%'}, {"lpar", '('}, {"rpar", ')'},
    {"ast", '*'}, {"plus", '+'}, {"sol", '/'}, {"semi", ';'}, {"equals", '='}, {"lsqb", '['}, {"rsqb", ']'},
    {"bsol", '\\'}, {"lowbar", '_'}, {"grave", '`'}, {"lcub", '{'}, {"rcub", '}'}, {"verbar", '|'}, {"vert", '|'},
    {"hyphen", 8208}, {"dash", 8208}, {"middot", 183}, {"centerdot", 183}, {"ldquor", 8222}, {"rdquor", 8221},
};

// decodes the reference at s (after '&'); returns the length used (0 if it is not one)
static int entity(const char *s, const char *end, uint32_t *cp)
{
    if (s < end && *s == '#') {
        const char *p = s + 1;
        uint32_t v = 0;
        int hex = p < end && (*p == 'x' || *p == 'X'), digits = 0;
        if (hex) p++;
        for (; p < end && digits < 8; p++, digits++) {
            int c = *p, dv;
            if (c >= '0' && c <= '9') dv = c - '0';
            else if (hex && c >= 'a' && c <= 'f') dv = c - 'a' + 10;
            else if (hex && c >= 'A' && c <= 'F') dv = c - 'A' + 10;
            else break;
            v = v * (hex ? 16 : 10) + dv;
        }
        if (!digits) return 0;
        if (p < end && *p == ';') p++;
        // the Windows-1252 characters pages write as &#150; and the like
        static const uint16_t w1252[32] = {8364, 129, 8218, 402, 8222, 8230, 8224, 8225, 710, 8240, 352, 8249, 338, 141, 381,
            143, 144, 8216, 8217, 8220, 8221, 8226, 8211, 8212, 732, 8482, 353, 8250, 339, 157, 382, 376};
        if (v >= 0x80 && v < 0xA0) v = w1252[v - 0x80];
        if (!v || v > 0x10FFFF) v = 0xFFFD;
        *cp = v;
        return (int)(p - s);
    }
    int n = 0;
    while (s + n < end && n < 10 && ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9'))) n++;
    // the longest name that matches (a few old pages write "&copy2024")
    for (int len = n; len >= 2; len--) {
        for (unsigned i = 0; i < sizeof(s_ents) / sizeof(s_ents[0]); i++) {
            if ((int)strlen(s_ents[i].name) == len && !memcmp(s_ents[i].name, s, len)) {
                if (len < n && s[len] != ';' && len < 4) continue;
                *cp = s_ents[i].cp;
                return len + (s + len < end && s[len] == ';');
            }
        }
    }
    return 0;
}

// text with character references decoded, into the arena
static char *decode_text(web_doc_t *d, const char *s, int n, int *out_len, int attr)
{
    if (!memchr(s, '&', n) && !memchr(s, 0, n)) { if (out_len) *out_len = n; return ar_strndup(&d->ar, s, n); }
    char *o = ar_alloc(&d->ar, n + 1), *q = o;
    if (!o) return NULL;
    const char *end = s + n;
    while (s < end) {
        if (*s == '&') {
            uint32_t cp;
            int k = entity(s + 1, end, &cp);
            // in attributes, "&name=" without ';' stays as it is (it is a query string)
            if (k && attr && s[k] != ';' && s + 1 + k < end && (s[1 + k] == '=' || ((s[1 + k] | 32) >= 'a' && (s[1 + k] | 32) <= 'z'))) k = 0;
            if (k && 1 + k <= 1 + 10 + 1 && utf8_put(q, cp) <= k + 1) { q += utf8_put(q, cp); s += 1 + k; continue; }
        }
        *q++ = *s ? *s : ' ';
        s++;
    }
    *q = 0;
    if (out_len) *out_len = (int)(q - o);
    return o;
}

// ================================================================ the parser

typedef struct {
    web_doc_t *d;
    const char *s, *end;
    web_node_t *stack[256];
    int sp;
    int in_body;
} parser_t;

static web_node_t *cur(parser_t *P) { return P->stack[P->sp - 1]; }

static int is_void(int t)
{
    switch (t) {
    case T_area: case T_base: case T_br: case T_col: case T_embed: case T_hr: case T_img: case T_input: case T_link:
    case T_meta: case T_param: case T_source: case T_track: case T_wbr: case T_frame: return 1;
    }
    return 0;
}

// elements whose start closes an open <p>
static int closes_p(int t)
{
    switch (t) {
    case T_address: case T_article: case T_aside: case T_blockquote: case T_center: case T_details: case T_dialog:
    case T_dir: case T_div: case T_dl: case T_fieldset: case T_figcaption: case T_figure: case T_footer: case T_form:
    case T_h1: case T_h2: case T_h3: case T_h4: case T_h5: case T_h6: case T_header: case T_hgroup: case T_hr:
    case T_main: case T_menu: case T_nav: case T_ol: case T_p: case T_pre: case T_section: case T_summary:
    case T_table: case T_ul: case T_listing: case T_xmp: case T_search: return 1;
    }
    return 0;
}

static int head_tag(int t)
{
    return t == T_title || t == T_meta || t == T_link || t == T_style || t == T_script || t == T_base || t == T_noscript ||
           t == T_template;
}

// index of the nearest open element with tag t, stopping at any of the "scope" tags; -1
static int in_scope(parser_t *P, int t, int table_scope)
{
    for (int i = P->sp - 1; i > 0; i--) {
        int u = P->stack[i]->tag;
        if (u == t) return i;
        if (u == T_table || u == T_html || u == T_template) return -1;
        if (!table_scope && (u == T_td || u == T_th || u == T_caption || u == T_object || u == T_button || u == T_svg))
            return -1;
        if (table_scope && (t == T_td || t == T_th) && u == T_tr) return -1;
    }
    return -1;
}

static void pop_to(parser_t *P, int idx) { if (idx > 0) P->sp = idx; }

static void close_if_open(parser_t *P, int t)
{
    int i = in_scope(P, t, 0);
    if (i > 0) pop_to(P, i);
}

static void ensure_body(parser_t *P)
{
    if (P->in_body) return;
    P->in_body = 1;
    web_doc_t *d = P->d;
    if (!d->body) {
        d->body = dom_new(d, N_ELEM);
        d->body->tag = T_body;
        d->body->name = "body";
        dom_append(d->html, d->body);
    }
    P->sp = 2;
    P->stack[P->sp++] = d->body;
}

static web_node_t *insert_elem(parser_t *P, int tag, const char *name, int nlen)
{
    web_doc_t *d = P->d;
    web_node_t *n = dom_new(d, N_ELEM);
    if (!n) return NULL;
    n->tag = tag;
    n->name = tag ? web_tag_names[tag] : ar_strndup(&d->ar, name, nlen);
    dom_append(cur(P), n);
    return n;
}

static void add_text(parser_t *P, const char *s, int n, int raw)
{
    if (n <= 0) return;
    web_doc_t *d = P->d;
    if (!P->in_body) {
        int only_ws = 1;
        for (int i = 0; i < n; i++) if (!ws_char(s[i])) { only_ws = 0; break; }
        if (only_ws && cur(P)->tag != T_title && cur(P)->tag != T_style && cur(P)->tag != T_script) return;
        if (!only_ws && (cur(P) == d->head || cur(P) == d->html)) ensure_body(P);
    }
    web_node_t *p = cur(P);
    // text directly in a table goes before it (a common mistake); whitespace there is dropped
    if (p->tag == T_table || p->tag == T_tbody || p->tag == T_thead || p->tag == T_tfoot || p->tag == T_tr) {
        int only_ws = 1;
        for (int i = 0; i < n; i++) if (!ws_char(s[i])) { only_ws = 0; break; }
        if (only_ws) return;
    }
    int len;
    char *t = raw ? ar_strndup(&d->ar, s, n) : decode_text(d, s, n, &len, 0);
    if (!t) return;
    if (raw) len = n;
    // joined to the text before it
    if (p->last && p->last->type == N_TEXT) {
        web_node_t *prev = p->last;
        char *j = ar_alloc(&d->ar, prev->text_len + len + 1);
        if (!j) return;
        memcpy(j, prev->text, prev->text_len);
        memcpy(j + prev->text_len, t, len);
        prev->text = j;
        prev->text_len += len;
        return;
    }
    web_node_t *tn = dom_new(d, N_TEXT);
    if (!tn) return;
    tn->text = t;
    tn->text_len = len;
    dom_append(p, tn);
}

static void push(parser_t *P, web_node_t *n)
{
    if (P->sp < (int)(sizeof(P->stack) / sizeof(P->stack[0]))) P->stack[P->sp++] = n;
}

// a start tag (its attributes already on n's prototype list); returns the element
static web_node_t *start_tag(parser_t *P, int tag, const char *name, int nlen, attr_t *attrs, int self_closing)
{
    web_doc_t *d = P->d;
    if (tag == T_html) {     // the attributes of a second <html> go on the first
        if (!d->html->attrs) d->html->attrs = attrs;
        return NULL;
    }
    if (tag == T_head) return NULL;
    if (tag == T_body) {
        if (P->in_body) { if (d->body && !d->body->attrs) d->body->attrs = attrs; return NULL; }
        d->body = dom_new(d, N_ELEM);
        d->body->tag = T_body;
        d->body->name = "body";
        d->body->attrs = attrs;
        dom_append(d->html, d->body);
        ensure_body(P);
        return d->body;
    }
    if (!P->in_body) {
        if (head_tag(tag) && cur(P) == d->head) {
            web_node_t *n = insert_elem(P, tag, name, nlen);
            if (n) n->attrs = attrs;
            if (n && !is_void(tag)) push(P, n);
            return n;
        }
        ensure_body(P);
    }
    // what the new element closes
    if (closes_p(tag)) close_if_open(P, T_p);
    if (tag == T_li) {
        for (int i = P->sp - 1; i > 1; i--) {
            int u = P->stack[i]->tag;
            if (u == T_li) { pop_to(P, i); break; }
            if (u == T_ul || u == T_ol || u == T_menu || u == T_dir || u == T_table) break;
        }
        close_if_open(P, T_p);
    } else if (tag == T_dt || tag == T_dd) {
        for (int i = P->sp - 1; i > 1; i--) {
            int u = P->stack[i]->tag;
            if (u == T_dt || u == T_dd) { pop_to(P, i); break; }
            if (u == T_dl || u == T_table) break;
        }
        close_if_open(P, T_p);
    } else if (tag == T_option) {
        if (cur(P)->tag == T_option) P->sp--;
    } else if (tag == T_optgroup) {
        if (cur(P)->tag == T_option) P->sp--;
        if (cur(P)->tag == T_optgroup) P->sp--;
    } else if (tag == T_tr) {
        int i = in_scope(P, T_tr, 1);
        if (i > 0) pop_to(P, i);
    } else if (tag == T_td || tag == T_th) {
        int i = in_scope(P, T_td, 1);
        if (i < 0) i = in_scope(P, T_th, 1);
        if (i > 0) pop_to(P, i);
        // a cell straight in a table gets its row
        int c = cur(P)->tag;
        if (c == T_table || c == T_tbody || c == T_thead || c == T_tfoot) {
            web_node_t *tr = insert_elem(P, T_tr, NULL, 0);
            if (tr) push(P, tr);
        }
    } else if (tag == T_thead || tag == T_tbody || tag == T_tfoot) {
        for (int i = P->sp - 1; i > 1; i--) {
            int u = P->stack[i]->tag;
            if (u == T_thead || u == T_tbody || u == T_tfoot) { pop_to(P, i); break; }
            if (u == T_table) break;
        }
    } else if (tag == T_table) {
        // a table inside a table's row or body but not in a cell closes the outer one
    } else if (tag == T_h1 || tag == T_h2 || tag == T_h3 || tag == T_h4 || tag == T_h5 || tag == T_h6) {
        int c = cur(P)->tag;
        if (c >= T_h1 && c <= T_h6) P->sp--;
    } else if (tag == T_a) {
        close_if_open(P, T_a);   // links do not nest
    } else if (tag == T_form) {
        // forms do not nest either: a second one is dropped (its fields join the first)
        if (in_scope(P, T_form, 0) > 0) return NULL;
    } else if (tag == T_button) {
        close_if_open(P, T_button);
    } else if (tag == T_nobr) {
        close_if_open(P, T_nobr);
    }
    web_node_t *n = insert_elem(P, tag, name, nlen);
    if (!n) return NULL;
    n->attrs = attrs;
    if (!is_void(tag) && !(self_closing && (tag == T_OTHER || cur(P)->tag == T_svg || tag == T_svg))) push(P, n);
    return n;
}

static void end_tag(parser_t *P, int tag, const char *name, int nlen)
{
    web_doc_t *d = P->d;
    if (tag == T_head) { if (!P->in_body && cur(P) == d->head) P->sp = 2; return; }
    if (tag == T_body || tag == T_html) return;   // the rest of the page still goes into the body
    if (tag == T_br) { ensure_body(P); web_node_t *n = insert_elem(P, T_br, NULL, 0); (void)n; return; }
    if (tag == T_p) {
        int i = in_scope(P, T_p, 0);
        if (i > 0) pop_to(P, i);
        return;
    }
    for (int i = P->sp - 1; i > 1; i--) {
        web_node_t *n = P->stack[i];
        if (n->tag == tag && (tag != T_OTHER || ((int)strlen(n->name) == nlen && !memcmp(n->name, name, nlen)))) {
            pop_to(P, i);
            return;
        }
        // an end tag does not close a table, cell or the like it is inside of
        if (tag != T_table && (n->tag == T_table || ((n->tag == T_td || n->tag == T_th) && tag != T_td && tag != T_th && tag != T_tr &&
                                                        tag != T_tbody && tag != T_thead && tag != T_tfoot)))
            return;
    }
}

static int name_char(int c) { return c && !ws_char(c) && c != '/' && c != '>' && c != '='; }

// parses the attributes of a tag; returns the position after '>' (or end)
static const char *parse_attrs(parser_t *P, const char *p, attr_t **out, int *self_closing)
{
    const char *end = P->end;
    attr_t *head = NULL, **tail = &head;
    *self_closing = 0;
    while (p < end) {
        while (p < end && (ws_char(*p) || *p == '/')) { if (*p == '/' && p + 1 < end && p[1] == '>') *self_closing = 1; p++; }
        if (p >= end) break;
        if (*p == '>') { p++; break; }
        const char *ns = p;
        while (p < end && name_char(*p)) p++;
        if (p == ns) { p++; continue; }
        int nlen = (int)(p - ns);
        const char *vs = NULL;
        int vlen = 0;
        while (p < end && ws_char(*p)) p++;
        if (p < end && *p == '=') {
            p++;
            while (p < end && ws_char(*p)) p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                vs = p;
                while (p < end && *p != q) p++;
                vlen = (int)(p - vs);
                if (p < end) p++;
            } else {
                vs = p;
                while (p < end && !ws_char(*p) && *p != '>') p++;
                vlen = (int)(p - vs);
            }
        }
        // a repeated attribute keeps its first value
        char lname[48];
        if (nlen >= (int)sizeof(lname)) nlen = sizeof(lname) - 1;
        for (int i = 0; i < nlen; i++) lname[i] = lc((unsigned char)ns[i]);
        lname[nlen] = 0;
        int dup = 0;
        for (attr_t *a = head; a; a = a->next) if (!strcmp(a->name, lname)) dup = 1;
        if (dup) continue;
        attr_t *a = ar_alloc(&P->d->ar, sizeof(attr_t));
        if (!a) break;
        a->name = ar_strndup(&P->d->ar, lname, nlen);
        a->value = vs ? decode_text(P->d, vs, vlen, NULL, 1) : "";
        *tail = a;
        tail = &a->next;
    }
    *out = head;
    return p;
}

static const char *find_ci(const char *p, const char *end, const char *what)
{
    int n = (int)strlen(what);
    for (; p + n <= end; p++) if (web_strnieq(p, what, n)) return p;
    return NULL;
}

static void parse_run(parser_t *P, const char *s, int len)
{
    web_doc_t *d = P->d;
    P->s = s;
    P->end = s + len;
    const char *p = s, *end = s + len, *text = p;
    while (p < end) {
        if (*p != '<') { p++; continue; }
        const char *q = p + 1;
        if (q >= end) break;
        if (*q == '!' || *q == '?') {
            add_text(P, text, (int)(p - text), 0);
            if (q + 2 < end && q[1] == '-' && q[2] == '-') {
                const char *e = find_ci(q + 3, end, "-->");
                p = e ? e + 3 : end;
            } else if (end - q > 8 && !memcmp(q, "![CDATA[", 8)) {
                const char *e = find_ci(q + 8, end, "]]>");
                add_text(P, q + 8, (int)((e ? e : end) - (q + 8)), 1);
                p = e ? e + 3 : end;
            } else {
                const char *e = memchr(q, '>', end - q);
                p = e ? e + 1 : end;
            }
            text = p;
            continue;
        }
        int closing = *q == '/';
        if (closing) q++;
        if (q >= end || !((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z'))) {
            if (closing && q < end && *q == '>') { add_text(P, text, (int)(p - text), 0); p = q + 1; text = p; continue; }
            p++;      // a lone '<' is text
            continue;
        }
        add_text(P, text, (int)(p - text), 0);
        const char *ns = q;
        while (q < end && name_char(*q)) q++;
        char name[48];
        int nlen = (int)(q - ns);
        if (nlen >= (int)sizeof(name)) nlen = sizeof(name) - 1;
        for (int i = 0; i < nlen; i++) name[i] = lc((unsigned char)ns[i]);
        name[nlen] = 0;
        int tag = web_tag_id(name, nlen);
        if (closing) {
            const char *e = memchr(q, '>', end - q);
            p = e ? e + 1 : end;
            end_tag(P, tag, name, nlen);
            text = p;
            continue;
        }
        attr_t *attrs;
        int self_closing;
        p = parse_attrs(P, q, &attrs, &self_closing);
        text = p;
        web_node_t *n = start_tag(P, tag, name, nlen, attrs, self_closing);
        if (n) {
            for (attr_t *a = attrs; a; a = a->next) {
                if (!strcmp(a->name, "id")) n->id = a->value;
                else if (!strcmp(a->name, "class")) n->cls = a->value;
            }
        }
        // elements whose content is not markup
        int raw = tag == T_script || tag == T_style || tag == T_xmp || tag == T_textarea || tag == T_title ||
                  tag == T_plaintext || (tag == T_noscript && d->scripting) || tag == T_iframe || tag == T_noframes;
        if (raw && !self_closing) {
            if (tag == T_plaintext) { add_text(P, p, (int)(end - p), 1); p = text = end; break; }
            char close[24];
            snprintf(close, sizeof(close), "</%s", name);
            const char *e = find_ci(p, end, close);
            if (!e) e = end;
            int decode = tag == T_textarea || tag == T_title;
            if (n) {
                // straight into the element (whatever the stack says)
                int save = P->sp;
                push(P, n);
                add_text(P, p, (int)(e - p), !decode);
                P->sp = save;
                if (P->sp > 0 && cur(P) == n) P->sp--;
            }
            const char *gt = e < end ? memchr(e, '>', end - e) : NULL;
            p = text = gt ? gt + 1 : end;
        }
    }
    add_text(P, text, (int)(p - text), 0);
}

static void parse_html(web_doc_t *d, const char *s, int len)
{
    parser_t *P = calloc(1, sizeof(parser_t));
    if (!P) return;
    P->d = d;
    d->html = dom_new(d, N_ELEM);
    d->html->tag = T_html;
    d->html->name = "html";
    dom_append(d->root, d->html);
    d->head = dom_new(d, N_ELEM);
    d->head->tag = T_head;
    d->head->name = "head";
    dom_append(d->html, d->head);
    P->stack[0] = d->root;
    P->stack[1] = d->html;
    P->stack[2] = d->head;
    P->sp = 3;
    parse_run(P, s, len);
    ensure_body(P);
    free(P);
}

void dom_parse_fragment(web_doc_t *d, web_node_t *parent, web_node_t *before, const char *s, int len)
{
    parser_t *P = calloc(1, sizeof(parser_t));
    if (!P) return;
    // parsed into a stand-in for the parent (the same tag, so a <tr> goes into a table as it would there)
    web_node_t *tmp = dom_new(d, N_ELEM);
    if (!tmp) { free(P); return; }
    tmp->tag = parent->type == N_ELEM ? parent->tag : T_div;
    tmp->name = parent->type == N_ELEM ? parent->name : "div";
    P->d = d;
    P->in_body = 1;
    P->stack[0] = P->stack[1] = P->stack[2] = tmp;
    P->sp = 3;
    parse_run(P, s, len);
    free(P);
    for (web_node_t *n = tmp; n; n = dom_next(n, tmp))
        if (n->type == N_ELEM) {
            for (attr_t *a = n->attrs; a; a = a->next) {
                if (!strcmp(a->name, "id")) n->id = a->value;
                else if (!strcmp(a->name, "class")) n->cls = a->value;
            }
            if (n->tag == T_script) n->jsf |= JSF_RUN;     // scripts put in with innerHTML do not run
        }
    while (tmp->first) dom_insert(d, parent, tmp->first, before);
}

// ================================================================ changing the tree

void dom_changed(web_doc_t *d)
{
    d->styled = 0;
    d->laid = 0;
    d->changed = 1;
}

void dom_restyle_paint(web_doc_t *d, web_node_t *n)
{
    d->changed = 1;
    if (!d->styled) return;
    if (n && n->type != N_ELEM && n->type != N_DOC) n = n->parent;
    if (!n || !dom_is_ancestor(d->root, n)) return;     // out of the page: styled when it is put in
    if (n->type != N_ELEM) { d->styled = 0; return; }
    for (int i = 0; i < d->ndirty; i++) if (d->dirty[i] == n) return;
    if (d->ndirty == DIRTY_MAX) { d->styled = 0; return; }
    d->dirty[d->ndirty++] = n;
}

void dom_restyle(web_doc_t *d, web_node_t *n)
{
    layout_mark(d, n && n->type != N_ELEM ? n->parent : n);
    dom_restyle_paint(d, n);
}

static int in_svg(const web_node_t *n)
{
    for (; n && n->type == N_ELEM; n = n->parent) if (n->tag == T_svg) return 1;
    return 0;
}

// an attribute changed: the ones that matter only through the styles (which see what the layout needs)
void dom_restyle_attr(web_doc_t *d, web_node_t *n, const char *name)
{
    if (!strcmp(name, "class") || !strcmp(name, "style") || !strcmp(name, "id") || !strncmp(name, "data-", 5) ||
        !strncmp(name, "aria-", 5)) dom_restyle_paint(d, n);
    else if (n->parent && n->parent->type == N_ELEM && in_svg(n->parent)) dom_restyle_paint(d, n);
    else { d->laid = 0; dom_restyle_paint(d, n); }      // (colspan, src, a button's value: more than its inside)
}

void dom_detach(web_node_t *c)
{
    web_node_t *p = c->parent;
    if (!p) return;
    if (c->prev) c->prev->next = c->next; else p->first = c->next;
    if (c->next) c->next->prev = c->prev; else p->last = c->prev;
    c->parent = c->prev = c->next = NULL;
}

void dom_insert(web_doc_t *d, web_node_t *p, web_node_t *c, web_node_t *before)
{
    if (before && before->parent != p) before = NULL;
    if (before == c || dom_is_ancestor(c, p)) return;     // not into itself
    dom_detach(c);
    if (!before) dom_append(p, c);
    else {
        c->parent = p;
        c->next = before;
        c->prev = before->prev;
        if (before->prev) before->prev->next = c; else p->first = c;
        before->prev = c;
    }
    dom_restyle(d, p);
    if (d->js && dom_is_ancestor(d->root, c))
        for (web_node_t *x = c; x; x = dom_next(x, c))
            if (x->type == N_ELEM && x->tag == T_script && !(x->jsf & (JSF_RUN | JSF_QUEUED))) js_script_inserted(d, x);
}

void dom_remove_attr(web_doc_t *d, web_node_t *n, const char *name)
{
    for (attr_t **pp = &n->attrs; *pp; pp = &(*pp)->next)
        if (!strcmp((*pp)->name, name)) { *pp = (*pp)->next; break; }
    if (!strcmp(name, "id")) n->id = NULL;
    else if (!strcmp(name, "class")) n->cls = NULL;
    dom_restyle_attr(d, n, name);
}

web_node_t *dom_clone(web_doc_t *d, const web_node_t *n, int deep)
{
    web_node_t *c = dom_new(d, n->type);
    if (!c) return NULL;
    c->tag = n->tag;
    c->name = n->name;
    if (n->text) { c->text = ar_strndup(&d->ar, n->text, n->text_len); c->text_len = n->text_len; }
    for (attr_t *a = n->attrs; a; a = a->next) dom_set_attr(d, c, a->name, a->value);
    c->value = n->value;
    c->checked = n->checked;
    c->selected = n->selected;
    c->jsf = n->jsf & JSF_RUN;
    if (deep)
        for (web_node_t *k = n->first; k; k = k->next) {
            web_node_t *kc = dom_clone(d, k, 1);
            if (kc) dom_append(c, kc);
        }
    return c;
}

// ================================================================ serializing

typedef struct { char *b; int n, cap, fail; } sbuf_t;

static void sb_put(sbuf_t *sb, const char *s, int n)
{
    if (sb->fail || n < 0) return;
    if (sb->n + n + 1 > sb->cap) {
        int nc = sb->cap ? sb->cap * 2 : 256;
        while (nc < sb->n + n + 1) nc *= 2;
        char *nb = realloc(sb->b, nc);
        if (!nb) { sb->fail = 1; return; }
        sb->b = nb;
        sb->cap = nc;
    }
    memcpy(sb->b + sb->n, s, n);
    sb->n += n;
    sb->b[sb->n] = 0;
}
static void sb_str(sbuf_t *sb, const char *s) { sb_put(sb, s, (int)strlen(s)); }

static void sb_esc(sbuf_t *sb, const char *s, int n, int attr)
{
    int run = 0;
    for (int i = 0; i < n; i++) {
        const char *e = NULL;
        switch (s[i]) {
        case '&': e = "&amp;"; break;
        case '<': if (!attr) e = "&lt;"; break;
        case '>': if (!attr) e = "&gt;"; break;
        case '"': if (attr) e = "&quot;"; break;
        }
        if (!e) continue;
        sb_put(sb, s + run, i - run);
        sb_str(sb, e);
        run = i + 1;
    }
    sb_put(sb, s + run, n - run);
}

static int raw_text_tag(int t) { return t == T_script || t == T_style || t == T_xmp || t == T_plaintext || t == T_iframe || t == T_noscript; }

static void ser_children(sbuf_t *sb, const web_node_t *n);

static void ser_node(sbuf_t *sb, const web_node_t *n)
{
    switch (n->type) {
    case N_TEXT:
        if (n->parent && n->parent->type == N_ELEM && raw_text_tag(n->parent->tag)) sb_put(sb, n->text, n->text_len);
        else sb_esc(sb, n->text, n->text_len, 0);
        return;
    case N_COMMENT:
        sb_str(sb, "<!--");
        sb_put(sb, n->text, n->text_len);
        sb_str(sb, "-->");
        return;
    case N_DOC:
        ser_children(sb, n);
        return;
    }
    sb_str(sb, "<");
    sb_str(sb, n->name);
    for (attr_t *a = n->attrs; a; a = a->next) {
        sb_str(sb, " ");
        sb_str(sb, a->name);
        sb_str(sb, "=\"");
        sb_esc(sb, a->value, (int)strlen(a->value), 1);
        sb_str(sb, "\"");
    }
    sb_str(sb, ">");
    if (is_void(n->tag)) return;
    ser_children(sb, n);
    sb_str(sb, "</");
    sb_str(sb, n->name);
    sb_str(sb, ">");
}

static void ser_children(sbuf_t *sb, const web_node_t *n)
{
    for (const web_node_t *c = n->first; c; c = c->next) ser_node(sb, c);
}

char *dom_serialize(const web_node_t *n, int outer, int *len)
{
    sbuf_t sb = {0};
    sb_put(&sb, "", 0);
    if (outer) ser_node(&sb, n); else ser_children(&sb, n);
    if (!sb.b) sb.b = calloc(1, 1);
    if (len) *len = sb.b ? sb.n : 0;
    return sb.b;
}

static void text_raw(sbuf_t *sb, const web_node_t *n)
{
    for (const web_node_t *c = n->first; c; c = c->next) {
        if (c->type == N_TEXT) sb_put(sb, c->text, c->text_len);
        else if (c->type == N_ELEM) text_raw(sb, c);
    }
}

char *dom_text_raw(const web_node_t *n, int *len)
{
    sbuf_t sb = {0};
    sb_put(&sb, "", 0);
    if (n->type == N_TEXT || n->type == N_COMMENT) sb_put(&sb, n->text, n->text_len);
    else text_raw(&sb, n);
    if (!sb.b) sb.b = calloc(1, 1);
    if (len) *len = sb.b ? sb.n : 0;
    return sb.b;
}

// ================================================================ the document

static web_node_t *find_tag(web_node_t *root, int tag)
{
    for (web_node_t *n = root; n; n = dom_next(n, root)) if (n->type == N_ELEM && n->tag == tag) return n;
    return NULL;
}

// Latin-1 / Windows-1252 text to UTF-8
static char *to_utf8(const char *s, int len, int *out_len)
{
    static const uint16_t w1252[32] = {8364, 129, 8218, 402, 8222, 8230, 8224, 8225, 710, 8240, 352, 8249, 338, 141, 381,
        143, 144, 8216, 8217, 8220, 8221, 8226, 8211, 8212, 732, 8482, 353, 8250, 339, 157, 382, 376};
    char *o = malloc((size_t)len * 3 + 1);
    if (!o) return NULL;
    int n = 0;
    for (int i = 0; i < len; i++) {
        unsigned char c = s[i];
        uint32_t cp = c >= 0x80 && c < 0xA0 ? w1252[c - 0x80] : c;
        n += utf8_put(o + n, cp);
    }
    o[n] = 0;
    *out_len = n;
    return o;
}

static int charset_is_latin(const char *cs)
{
    return web_strnieq(cs, "iso-8859-1", 10) || web_strnieq(cs, "windows-1252", 12) || web_strnieq(cs, "latin1", 6) ||
           web_strnieq(cs, "iso-8859-15", 11) || web_strnieq(cs, "us-ascii", 8) || web_strnieq(cs, "cp1252", 6);
}

static const char *charset_in(const char *s, const char *end)
{
    const char *c = find_ci(s, end, "charset=");
    if (!c) return NULL;
    c += 8;
    while (c < end && (*c == '"' || *c == '\'' || *c == ' ')) c++;
    return c;
}

// is the text valid UTF-8 (in its first part)?
static int looks_utf8(const char *s, int len)
{
    const char *p = s, *end = s + (len > 65536 ? 65536 : len);
    while (p < end) {
        if ((unsigned char)*p < 0x80) { p++; continue; }
        const char *q = p;
        if (utf8_next(&p, s + len) == 0xFFFD && !(p - q == 3 && (unsigned char)q[0] == 0xEF)) return 0;
    }
    return 1;
}

static void meta_scan(web_doc_t *d)
{
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root)) {
        if (n->type != N_ELEM) continue;
        if (n->tag == T_base && !d->base) {
            const char *h = dom_attr(n, "href");
            if (h && *h) {
                char u[1024];
                url_resolve(d->url, h, u, sizeof(u));
                if (u[0]) d->base = ar_strndup(&d->ar, u, strlen(u));
            }
        } else if (n->tag == T_meta && !d->refresh) {
            const char *he = dom_attr(n, "http-equiv"), *c = dom_attr(n, "content");
            if (he && c && web_strieq(he, "refresh")) {
                d->refresh_s = atoi(c);
                const char *u = find_ci(c, c + strlen(c), "url=");
                if (u) {
                    u += 4;
                    while (*u == '\'' || *u == '"' || *u == ' ') u++;
                    char raw[1024], abs_[1024];
                    int k = 0;
                    while (u[k] && u[k] != '\'' && u[k] != '"' && k < (int)sizeof(raw) - 1) { raw[k] = u[k]; k++; }
                    raw[k] = 0;
                    url_resolve(d->base ? d->base : d->url, raw, abs_, sizeof(abs_));
                    if (abs_[0]) d->refresh = ar_strndup(&d->ar, abs_, strlen(abs_));
                }
            }
        }
    }
}

// The page's style sheets, in document order: <style> and <link rel=stylesheet>. Called again when
// scripts add or change a <style>: a <link> whose file was asked for keeps its sheet.
void dom_styles(web_doc_t *d)
{
    int count = 0;
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root))
        if (n->type == N_ELEM && (n->tag == T_style || n->tag == T_link)) count++;
    sheet_t *old = d->sheets;
    int nold = d->nsheets;
    sheet_t *sheets = calloc(count + 1, sizeof(sheet_t));
    if (!sheets) return;
    int ns = 0;
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root)) {
        if (n->type != N_ELEM) continue;
        const char *media = dom_attr(n, "media");
        if (n->tag == T_style) {
            const char *ty = dom_attr(n, "type");
            if (ty && *ty && !web_strieq(ty, "text/css")) continue;
            sheet_t *sh = &sheets[ns++];
            sh->origin = 1;
            int tl;
            char *t = dom_text_raw(n, &tl);
            d->css_sheet = ns - 1;
            if (t) { css_parse_sheet(d, sh, t, tl, NULL, media); free(t); }
            d->css_sheet = -1;
        } else if (n->tag == T_link) {
            const char *rel = dom_attr(n, "rel"), *href = dom_attr(n, "href");
            if (!rel || !href || !*href) continue;
            // "stylesheet" among the words of rel, and not an alternate one
            char r[64];
            snprintf(r, sizeof(r), " %s ", rel);
            for (char *c = r; *c; c++) *c = lc((unsigned char)*c);
            if (!strstr(r, " stylesheet ") || strstr(r, " alternate ")) continue;
            if (media && (strstr(media, "print") && !strstr(media, "screen") && !strstr(media, "all"))) continue;
            char u[1024];
            url_resolve(d->base ? d->base : d->url, href, u, sizeof(u));
            if (!u[0]) continue;
            int sh = ns++;
            sheets[sh].origin = 1;
            sheets[sh].media = media;
            int r_ = web_res_add(d, u, WEB_RES_CSS);
            if (r_ < 0) continue;
            // the sheet it had: its rules move over
            if (d->res[r_].sheet >= 0 && d->res[r_].sheet < nold) {
                sheet_t *o = &old[d->res[r_].sheet];
                sheets[sh].rules = o->rules; sheets[sh].nrules = o->nrules; sheets[sh].cap = o->cap;
                o->rules = NULL;
            }
            d->res[r_].sheet = sh;
        }
    }
    for (int i = 0; i < nold; i++) free(old[i].rules);
    free(old);
    d->sheets = sheets;
    d->nsheets = ns;
    d->styled = 0;
    d->laid = 0;
}

web_doc_t *web_load(const char *data, int len, const char *url, const char *ctype, int plain_text)
{
    web_doc_t *d = calloc(1, sizeof(web_doc_t));
    if (!d) return NULL;
    s_mem += sizeof(web_doc_t);
    d->url = ar_strndup(&d->ar, url ? url : "", url ? strlen(url) : 0);
    d->root = dom_new(d, N_DOC);
    d->bg = 0xFFFFFF;
    d->scripting = web_scripts_on();
    d->css_sheet = -1;
    if (!d->url || !d->root) { web_free(d); return NULL; }
    // the character set: the server's word, else a <meta> near the top, else a guess
    char *conv = NULL;
    int latin = 0;
    const char *cs = ctype ? charset_in(ctype, ctype + strlen(ctype)) : NULL;
    if (cs) latin = charset_is_latin(cs);
    else if (!plain_text) {
        const char *m = charset_in(data, data + (len < 2048 ? len : 2048));
        if (m) latin = charset_is_latin(m);
        else latin = !looks_utf8(data, len);
    } else latin = !looks_utf8(data, len);
    if (latin) {
        int n;
        conv = to_utf8(data, len, &n);
        if (conv) { data = conv; len = n; }
    }
    if (len >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF) { data += 3; len -= 3; }
    if (plain_text) {
        parse_html(d, "", 0);
        web_node_t *pre = dom_new(d, N_ELEM);
        pre->tag = T_pre;
        pre->name = "pre";
        dom_set_attr(d, pre, "style", "white-space:pre-wrap;word-wrap:break-word;margin:8px");
        dom_append(d->body, pre);
        web_node_t *t = dom_new(d, N_TEXT);
        t->text = ar_strndup(&d->ar, data, len);
        t->text_len = len;
        dom_append(pre, t);
    } else {
        // a page without the HTML5 doctype is laid out as old browsers did ("quirks mode")
        const char *p = data, *e = data + (len < 1024 ? len : 1024);
        while (p < e && (ws_char(*p) || *p == '\0')) p++;
        d->quirks = !(e - p > 14 && web_strnieq(p, "<!doctype html", 14) && (p[14] == '>' || ws_char(p[14])) &&
                      !find_ci(p, e, "transitional") && !find_ci(p, e, "frameset"));
        if (e - p > 14 && web_strnieq(p, "<!doctype html", 14) && find_ci(p, e, "strict")) d->quirks = 0;
        parse_html(d, data, len);
    }
    free(conv);
    web_node_t *t = find_tag(d->head, T_title);
    if (!t) t = find_tag(d->root, T_title);
    if (t) dom_text_content(t, d->title, sizeof(d->title));
    meta_scan(d);
    // the style sheets, in document order: the engine's own, then <style> and <link>
    css_parse_sheet(d, &d->ua, web_ua_css, (int)strlen(web_ua_css), "", NULL);
    if (d->quirks) {
        static const char q[] = "table{text-align:left;font-size:medium;font-weight:normal;font-style:normal;white-space:normal;line-height:normal}"
                                "img{vertical-align:bottom}";
        css_parse_sheet(d, &d->ua, q, sizeof(q) - 1, "", NULL);
    }
    d->ua.origin = 0;
    dom_styles(d);
    if (d->scripting) js_doc_loaded(d);
    return d;
}

void web_free(web_doc_t *d)
{
    if (!d) return;
    js_doc_free(d);
    for (int i = 0; i < d->nres; i++) {
        res_t *r = &d->res[i];
        free(r->url);
        web_image_free(r->img);
        free(r->text);
        free(r->method);
        free(r->headers);
        free(r->body);
    }
    free(d->res);
    s_mem -= d->nres * (int)sizeof(res_t);
    for (int i = 0; i < d->nsheets; i++) free(d->sheets[i].rules);
    free(d->sheets);
    free(d->ua.rules);
    free(d->inline_sheet.rules);
    free(d->frags);
    free(d->ltext);
    free(d->ed_buf);
    css_free_cache(d);
    free(d->absr);
    ar_free(&d->sar);
    ar_free(&d->ar);
    s_mem -= sizeof(web_doc_t);
    free(d);
}

const char *web_title(web_doc_t *d) { return d ? d->title : ""; }
const char *web_url(web_doc_t *d) { return d ? d->url : ""; }
const char *web_refresh(web_doc_t *d, int *delay) { if (delay) *delay = d->refresh_s; return d->refresh; }

// ================================================================ resources

int web_res_add(web_doc_t *d, const char *url, int kind)
{
    if (!url || !*url) return -1;
    for (int i = 0; i < d->nres; i++) if (d->res[i].kind == kind && !strcmp(d->res[i].url, url)) return i;
    return web_res_new(d, url, kind);
}

int web_res_new(web_doc_t *d, const char *url, int kind)
{
    if (!url || !*url) return -1;
    if ((d->nres & 15) == 0) {
        res_t *r = realloc(d->res, (d->nres + 16) * sizeof(res_t));
        if (!r) return -1;
        d->res = r;
    }
    res_t *r = &d->res[d->nres];
    memset(r, 0, sizeof(*r));
    r->url = strdup(url);
    if (!r->url) return -1;
    r->kind = kind;
    r->sheet = -1;
    s_mem += sizeof(res_t);
    return d->nres++;
}

int web_next_request(web_doc_t *d, int *id, char *url, int size, int *kind)
{
    if (!d) return 0;
    // style sheets, scripts and the scripts' requests first: the page waits for them
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < d->nres; i++) {
            res_t *r = &d->res[i];
            if (r->state != RS_WAIT || (pass == 0 && r->kind == WEB_RES_IMAGE)) continue;
            if (web_strnieq(r->url, "data:", 5) && r->kind != WEB_RES_FETCH) {
                // in the address itself
                int len = 0;
                char *data = web_data_url(r->url, &len);
                r->state = RS_ASKED;
                if (r->kind != WEB_RES_IMAGE) web_resource_text(d, i, data, len);
                else web_resource_image(d, i, data ? web_image_decode(data, len) : NULL);
                free(data);
                r = &d->res[i];
                continue;
            }
            r->state = RS_ASKED;
            *id = i;
            *kind = r->kind;
            snprintf(url, size, "%s", r->url);
            return 1;
        }
    return 0;
}

// an @import-ed sheet's rules (resource id) put in front of sh's (d->sheets[ix], or one being made)
static void import_rules(web_doc_t *d, sheet_t *sh, int ix, int id)
{
    res_t *r = &d->res[id];
    if (!r->text || d->import_depth > 4) return;
    sheet_t tmp = {0};
    int was = d->css_sheet;
    d->css_sheet = ix;
    d->import_depth++;
    css_parse_sheet(d, &tmp, r->text, r->len, r->url, NULL);
    d->import_depth--;
    d->css_sheet = was;
    if (!tmp.nrules) { free(tmp.rules); return; }
    rule_t **all = malloc((tmp.nrules + sh->nrules) * sizeof(rule_t *));
    if (!all) { free(tmp.rules); return; }
    memcpy(all, tmp.rules, tmp.nrules * sizeof(rule_t *));
    if (sh->nrules) memcpy(all + tmp.nrules, sh->rules, sh->nrules * sizeof(rule_t *));
    free(sh->rules);
    free(tmp.rules);
    sh->rules = all;
    sh->nrules = sh->cap = tmp.nrules + sh->nrules;
    d->styled = 0;
    d->laid = 0;
}

void css_import(web_doc_t *d, sheet_t *sh, const char *url)
{
    if (d->css_sheet < 0) return;
    int id = web_res_add(d, url, WEB_RES_CSS);
    if (id < 0) return;
    res_t *r = &d->res[id];
    if (!r->import && r->sheet >= 0) return;        // a <link>ed sheet of its own
    r->import = 1;
    r->sheet = d->css_sheet;
    if (r->state == RS_DONE) import_rules(d, sh, d->css_sheet, id);
}

void web_resource_text(web_doc_t *d, int id, const char *text, int len)
{
    if (!d || id < 0 || id >= d->nres) return;
    res_t *r = &d->res[id];
    if (r->kind == WEB_RES_FETCH) { web_resource_answer(d, id, text ? 200 : -2, "", "", text, len); return; }
    r->state = text ? RS_DONE : RS_FAILED;
    if (r->kind == WEB_RES_SCRIPT) {
        if (text && (r->text = malloc(len + 1)) != NULL) { memcpy(r->text, text, len); r->text[len] = 0; r->len = len; }
        js_resource_done(d, id);
        return;
    }
    if (text && r->import) {
        // kept: an inline sheet is parsed again by dom_styles, and its @import with it
        free(r->text);
        if ((r->text = malloc(len + 1)) != NULL) { memcpy(r->text, text, len); r->text[len] = 0; r->len = len; }
        if (r->sheet >= 0 && r->sheet < d->nsheets) import_rules(d, &d->sheets[r->sheet], r->sheet, id);
        return;
    }
    if (text && r->sheet >= 0 && r->sheet < d->nsheets) {
        d->css_sheet = r->sheet;
        css_parse_sheet(d, &d->sheets[r->sheet], text, len, r->url, d->sheets[r->sheet].media);
        d->css_sheet = -1;
        d->styled = 0;
        d->laid = 0;
    }
}

void web_resource_image(web_doc_t *d, int id, web_image_t *img)
{
    if (!d || id < 0 || id >= d->nres) { web_image_free(img); return; }
    res_t *r = &d->res[id];
    r->state = img ? RS_DONE : RS_FAILED;
    web_image_free(r->img);
    r->img = img;
    d->laid = 0;
}

// ================================================================ addresses

static void scpy(char *d, const char *s, int n) { if (n <= 0) return; int i = 0; for (; s[i] && i < n - 1; i++) d[i] = s[i]; d[i] = 0; }

void url_resolve(const char *base, const char *href, char *out, int n)
{
    while (ws_char(*href)) href++;
    char h[1024];
    scpy(h, href, sizeof(h));
    for (int i = (int)strlen(h) - 1; i >= 0 && ws_char(h[i]); i--) h[i] = 0;
    href = h;
    if (!*href) { scpy(out, base, n); goto strip; }
    if (web_strnieq(href, "http://", 7) || web_strnieq(href, "https://", 8) || web_strnieq(href, "file:", 5) ||
        web_strnieq(href, "about:", 6)) { scpy(out, href, n); goto strip; }
    if (web_strnieq(href, "data:", 5)) { scpy(out, href, n); return; }
    {
        const char *colon = strchr(href, ':'), *slash = strchr(href, '/');
        if (colon && colon < href + 12 && (!slash || colon < slash)) { out[0] = 0; return; }  // mailto:, javascript:, tel:
    }
    {
        const char *p = strstr(base, "://");
        const char *host = p ? p + 3 : base;
        const char *path = strchr(host, '/');
        int scheme_len = p ? (int)(p - base) + 1 : 0;
        int origin_len = path ? (int)(path - base) : (int)strlen(base);
        if (href[0] == '/' && href[1] == '/') snprintf(out, n, "%.*s%s", scheme_len, base, href);
        else if (href[0] == '/') snprintf(out, n, "%.*s%s", origin_len, base, href);
        else if (href[0] == '#') { snprintf(out, n, "%s", base); return; }
        else {
            char dir[1024];
            scpy(dir, base, sizeof(dir));
            for (char *q = dir + (origin_len < (int)sizeof(dir) ? origin_len : 0); *q; q++) if (*q == '?' || *q == '#') { *q = 0; break; }
            if (href[0] == '?') snprintf(out, n, "%s%s", dir, href);
            else {
                char *sl = strrchr(dir + (origin_len < (int)sizeof(dir) ? origin_len : 0), '/');
                if (sl) sl[1] = 0;
                else { int l = strlen(dir); if (l < (int)sizeof(dir) - 1) { dir[l] = '/'; dir[l + 1] = 0; } }
                snprintf(out, n, "%s%s", dir, href);
            }
        }
    }
strip:
    { char *hh = strchr(out, '#'); if (hh) *hh = 0; }
    char *p = strstr(out, "://");
    char *path = p ? strchr(p + 3, '/') : NULL;
    if (path) {
        char *q = strchr(path, '?');
        char tail[1024] = "";
        if (q) { scpy(tail, q, sizeof(tail)); *q = 0; }
        char *r;
        while ((r = strstr(path, "/./")) != NULL) memmove(r, r + 2, strlen(r + 2) + 1);
        while ((r = strstr(path, "/../")) != NULL) {
            char *prev = r;
            while (prev > path && *--prev != '/') { }
            memmove(prev, r + 3, strlen(r + 3) + 1);
        }
        int l = strlen(path);
        if (l >= 3 && !strcmp(path + l - 3, "/..")) { char *prev = path + l - 3; while (prev > path && *--prev != '/') { } prev[1] = 0; }
        int ol = strlen(out);
        scpy(out + ol, tail, n - ol);
    }
    // spaces are not allowed in a request line
    char tmp[1024];
    int o = 0;
    for (const char *c = out; *c && o < (int)sizeof(tmp) - 4; c++) {
        if (*c == ' ') { tmp[o++] = '%'; tmp[o++] = '2'; tmp[o++] = '0'; }
        else tmp[o++] = *c;
    }
    tmp[o] = 0;
    scpy(out, tmp, n);
}

web_node_t *web_by_id(web_doc_t *d, const char *id)
{
    if (!d || !id || !*id) return NULL;
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root)) {
        if (n->type != N_ELEM) continue;
        if (n->id && !strcmp(n->id, id)) return n;
        if (n->tag == T_a) { const char *nm = dom_attr(n, "name"); if (nm && !strcmp(nm, id)) return n; }
    }
    return NULL;
}
