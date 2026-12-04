// The web engine's insides, shared by its source files (not for programs: see web.h)
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

// ---------------------------------------------------------------- memory: one arena per document

typedef struct arena_blk { struct arena_blk *next; size_t used, size; } arena_blk_t;
typedef struct { arena_blk_t *head; } arena_t;
void *ar_alloc(arena_t *a, size_t n);           // zeroed, 8-byte aligned; NULL if out of memory
char *ar_strndup(arena_t *a, const char *s, size_t n);
void ar_free(arena_t *a);

// ---------------------------------------------------------------- the document tree

enum { N_DOC, N_ELEM, N_TEXT, N_COMMENT };

// tags the engine knows (anything else keeps its name and is T_OTHER)
#define WEB_TAGS(X) X(html) X(head) X(body) X(title) X(meta) X(link) X(style) X(script) X(base) X(noscript) \
    X(template) X(div) X(span) X(p) X(a) X(b) X(i) X(u) X(s) X(em) X(strong) X(small) X(big) X(code) X(pre) X(tt) \
    X(kbd) X(samp) X(var) X(sub) X(sup) X(br) X(hr) X(img) X(h1) X(h2) X(h3) X(h4) X(h5) X(h6) X(ul) X(ol) X(li) \
    X(dl) X(dt) X(dd) X(table) X(caption) X(colgroup) X(col) X(thead) X(tbody) X(tfoot) X(tr) X(td) X(th) \
    X(form) X(input) X(button) X(select) X(option) X(optgroup) X(textarea) X(label) X(fieldset) X(legend) \
    X(blockquote) X(center) X(font) X(address) X(article) X(aside) X(footer) X(header) X(nav) X(main) \
    X(section) X(figure) X(figcaption) X(details) X(summary) X(menu) X(dir) X(iframe) X(frame) X(frameset) \
    X(noframes) X(object) X(embed) X(param) X(video) X(audio) X(source) X(track) X(canvas) X(svg) X(map) \
    X(area) X(wbr) X(nobr) X(abbr) X(cite) X(dfn) X(q) X(mark) X(del) X(ins) X(strike) X(time) X(picture) \
    X(datalist) X(output) X(progress) X(meter) X(hgroup) X(search) X(dialog) X(data) X(ruby) X(rt) X(rp) X(xmp) \
    X(listing) X(plaintext) X(math)
enum {
    T_OTHER = 0,
#define X(n) T_##n,
    WEB_TAGS(X)
#undef X
    T_COUNT
};
extern const char *const web_tag_names[T_COUNT];
int web_tag_id(const char *name, int len);      // lower-case name -> T_*

typedef struct attr { struct attr *next; const char *name, *value; } attr_t;

struct style;
struct frag;

struct web_node {
    uint8_t type;           // N_*
    uint16_t tag;           // T_* (elements)
    const char *name;       // lower-case tag name (elements)
    web_node_t *parent, *first, *last, *next, *prev;
    attr_t *attrs;
    const char *id, *cls;   // the id and class attributes, or NULL
    char *text;             // text and comments (UTF-8)
    int text_len;
    uint32_t serial;        // document order
    // style
    struct style *st;       // computed (elements; a text node uses its parent's)
    struct style *st_before, *st_after;
    // form state
    char *value;            // a text control's current value (NULL: the value attribute)
    int8_t checked;         // -1: the attribute decides
    int16_t selected;       // a select's option index, -1: the attributes decide
    // layout: the border box, relative to the layout container (lc)
    float x, y, w, h;
    float m[4];             // the used margins: top, right, bottom, left
    float base;             // the baseline of its last line, from its top (0: none)
    web_node_t *lc;         // the box this one's position is relative to
    int32_t frag_first, frag_last;   // the line fragments this box owns (indexes into doc->frags), -1
    web_node_t *abs_first, *abs_next;  // absolutely positioned descendants this box contains
    web_node_t *float_next;            // floats this box's block formatting context placed
    uint16_t lflags;        // LF_*
    uint16_t list_index;    // its number in a list
    int16_t img;            // index into doc->images, -1
    float imin, imax;       // min-content and max-content widths of the margin box
    uint32_t igen;          // the layout pass they were measured in
    void *js;               // its script object (js.c), or NULL
    uint8_t jsf;            // JSF_*
};
enum { JSF_RUN = 1, JSF_QUEUED = 2 };   // a <script> that has run, or is waiting to

// changing the tree (scripts): these mark the document for a new style pass and layout
void dom_detach(web_node_t *c);
void dom_insert(web_doc_t *d, web_node_t *parent, web_node_t *c, web_node_t *before);   // before NULL: at the end
void dom_remove_attr(web_doc_t *d, web_node_t *n, const char *name);
void dom_changed(web_doc_t *d);
// HTML into a new list of nodes put into parent before 'before' (NULL: at the end), as innerHTML does
void dom_parse_fragment(web_doc_t *d, web_node_t *parent, web_node_t *before, const char *s, int len);
// the HTML of a node (outer) or of its children; allocated, NUL-terminated
char *dom_serialize(const web_node_t *n, int outer, int *len);
// all the text under n as it is (textContent); allocated
char *dom_text_raw(const web_node_t *n, int *len);
web_node_t *dom_clone(web_doc_t *d, const web_node_t *n, int deep);

enum { LF_BOX = 1, LF_ABS = 2, LF_FLOAT = 4, LF_INLINE_BOX = 8, LF_HIDDEN = 16, LF_REPLACED = 32, LF_IN_RUN = 64,
       LF_MEASURED = 128 };

web_node_t *dom_new(web_doc_t *d, int type);
void dom_append(web_node_t *parent, web_node_t *child);
const char *dom_attr(const web_node_t *n, const char *name);
void dom_set_attr(web_doc_t *d, web_node_t *n, const char *name, const char *value);
void dom_text_content(const web_node_t *n, char *buf, int size);   // all text under n, whitespace collapsed
int  dom_is_ancestor(const web_node_t *a, const web_node_t *n);     // a is n or above it
web_node_t *dom_next(web_node_t *n, web_node_t *root);              // pre-order walk

// ---------------------------------------------------------------- CSS

// selectors for scripts (querySelector, matches): a parsed list, kept in the document's arena
typedef struct sel_list sel_list_t;
sel_list_t *css_parse_selectors(web_doc_t *d, const char *text);    // NULL if it is not valid
int css_matches(web_doc_t *d, const sel_list_t *l, const web_node_t *n);
// a computed value as scripts see it (getComputedStyle): "display", "--name"...; "" if not known
void css_computed(web_doc_t *d, web_node_t *n, const char *prop, char *buf, int size);

// a length: px + pct% of the reference, or auto/none
enum { LK_LEN = 0, LK_AUTO, LK_NONE, LK_CONTENT };
typedef struct { float px, pct; uint8_t kind; } len_t;

enum { D_INLINE, D_BLOCK, D_LIST_ITEM, D_INLINE_BLOCK, D_FLEX, D_INLINE_FLEX, D_TABLE, D_INLINE_TABLE, D_TABLE_ROW,
       D_TABLE_CELL, D_TABLE_ROW_GROUP, D_TABLE_HEADER_GROUP, D_TABLE_FOOTER_GROUP, D_TABLE_COLUMN,
       D_TABLE_COLUMN_GROUP, D_TABLE_CAPTION, D_NONE, D_CONTENTS, D_GRID, D_INLINE_GRID };
enum { P_STATIC, P_RELATIVE, P_ABSOLUTE, P_FIXED, P_STICKY };
enum { FL_NONE, FL_LEFT, FL_RIGHT };
enum { CL_NONE = 0, CL_LEFT = 1, CL_RIGHT = 2, CL_BOTH = 3 };
enum { WS_NORMAL, WS_NOWRAP, WS_PRE, WS_PRE_WRAP, WS_PRE_LINE };
enum { TA_LEFT, TA_RIGHT, TA_CENTER, TA_JUSTIFY, TA_START, TA_END, TA_WCENTER };   // WCENTER: <center>, centres blocks too
enum { VA_BASELINE, VA_MIDDLE, VA_TOP, VA_BOTTOM, VA_TEXT_TOP, VA_TEXT_BOTTOM, VA_SUB, VA_SUPER };
enum { BS_NONE, BS_SOLID, BS_DASHED, BS_DOTTED, BS_DOUBLE, BS_INSET, BS_OUTSET, BS_GROOVE, BS_RIDGE, BS_HIDDEN };
enum { OV_VISIBLE, OV_HIDDEN, OV_AUTO, OV_SCROLL, OV_CLIP };
enum { LS_DISC, LS_CIRCLE, LS_SQUARE, LS_DECIMAL, LS_LOWER_ALPHA, LS_UPPER_ALPHA, LS_LOWER_ROMAN, LS_UPPER_ROMAN,
       LS_NONE, LS_DECIMAL_ZERO };
enum { FD_ROW, FD_ROW_REV, FD_COL, FD_COL_REV };
enum { JC_START, JC_END, JC_CENTER, JC_BETWEEN, JC_AROUND, JC_EVENLY, JC_STRETCH, JC_BASELINE, JC_AUTO };
enum { TT_NONE, TT_UPPER, TT_LOWER, TT_CAPITALIZE };
enum { TD_UNDERLINE = 1, TD_LINE_THROUGH = 2, TD_OVERLINE = 4 };
enum { BR_REPEAT, BR_NO_REPEAT, BR_REPEAT_X, BR_REPEAT_Y };
enum { BZ_AUTO, BZ_COVER, BZ_CONTAIN, BZ_LEN };
enum { FACE_SANS, FACE_MONO };

// custom properties (--name: value), inherited: a list that shares its tail with the parent's
typedef struct cvar { struct cvar *next; const char *name, *value; } cvar_t;

typedef struct style {
    uint8_t display, position, float_, clear, box_sizing, white_space, text_align, vertical_align;
    uint8_t font_face, font_italic, text_transform, decoration, visibility, overflow, list_style, list_inside;
    uint8_t flex_dir, flex_wrap, justify, align_items, align_self, align_content, bg_repeat, bg_size;
    uint8_t border_style[4], collapse, word_break, pointer, display_outer;
    uint16_t font_weight;
    int16_t z_index; uint8_t z_auto;
    int16_t order;
    float font_size, line_height;       // px; line_height < 0: normal
    uint32_t color, bg_color;           // 0xAARRGGBB
    uint32_t border_color[4];           // top, right, bottom, left
    float border_w[4];
    len_t margin[4], padding[4], inset[4];
    len_t width, height, min_w, min_h, max_w, max_h, flex_basis;
    len_t bg_w, bg_h, bg_x, bg_y;       // background-size and -position
    len_t vert_len;                     // vertical-align: <length>
    float flex_grow, flex_shrink, opacity, radius, row_gap, col_gap, text_indent, border_spacing;
    const char *bg_image;               // url(...) of the background, resolved, or NULL
    uint32_t grad[4]; uint8_t grad_n, grad_angle;   // a linear gradient: colours, direction (0 down, 1 right, 2 up, 3 left)
    const char *content;                // ::before/::after text
    const char *font_family;
    cvar_t *vars;
    uint8_t has_vert_len, has_grad;
    uint8_t masked;                     // a mask-image (icons): its background is not drawn
    uint8_t tr;                         // transform: TR_MOVE (translate by tr_x, tr_y), TR_GONE (scaled to nothing)
    len_t tr_x, tr_y;                   // percentages of the box's own size
} style_t;
enum { TR_MOVE = 1, TR_GONE = 2 };
// where a transform moves a box (only translations are done)
static inline float tr_dx(const web_node_t *n) { const style_t *s = n->st; return s && (s->tr & TR_MOVE) ? s->tr_x.px + s->tr_x.pct * n->w / 100 : 0; }
static inline float tr_dy(const web_node_t *n) { const style_t *s = n->st; return s && (s->tr & TR_MOVE) ? s->tr_y.px + s->tr_y.pct * n->h / 100 : 0; }

// a parsed style sheet
typedef struct sel sel_t;
typedef struct decl { uint16_t prop; uint8_t important; const char *value; } decl_t;
typedef struct rule {
    sel_t *sel;             // one compound-selector chain (a rule with a list gets one rule per selector)
    decl_t *decls; int ndecls;
    const char *media;      // its @media condition, or NULL
    uint32_t spec, order;
    uint8_t pseudo;         // 0, PE_BEFORE, PE_AFTER
} rule_t;
enum { PE_NONE, PE_BEFORE, PE_AFTER };
typedef struct sheet {
    rule_t **rules; int nrules, cap;
    const char *media;      // the media it is for (<link media=...>), or NULL
    uint8_t origin;         // 0 the engine's, 1 the page's
} sheet_t;

void css_parse_sheet(web_doc_t *d, sheet_t *sh, const char *css, int len, const char *base_url, const char *media);
void css_cascade(web_doc_t *d);                 // computes every element's style
int  css_parse_color(const char *s, uint32_t *out);
extern const char web_ua_css[];

// ---------------------------------------------------------------- fonts

typedef struct font font_t;
font_t *font_get(int face, int bold, int px);   // face FACE_*, px the font size
float font_ascent(font_t *f);                    // px above the baseline
float font_descent(font_t *f);                   // px below (positive)
float font_width(font_t *f, const char *s, int len);
float font_cp_width(font_t *f, uint32_t cp);
// draws one string with its baseline at y; returns the advance. italic: slanted
float font_draw(font_t *f, uint16_t *fb, int stride, int cx0, int cy0, int cx1, int cy1, float x, int y,
                const char *s, int len, uint32_t color, int italic);
uint32_t utf8_next(const char **p, const char *end);
int utf8_put(char *out, uint32_t cp);

// ---------------------------------------------------------------- images

struct web_image {
    int w, h;
    uint16_t *px;           // RGB565
    uint8_t *alpha;         // NULL if opaque
};

typedef struct {
    char *url;
    uint8_t state;          // IMG_*
    uint8_t kind;           // WEB_RES_*
    int16_t sheet;          // for a style sheet: its index in doc->sheets
    web_image_t *img;
    char *text; int len;    // a script's text (WEB_RES_SCRIPT)
    // a script's request (WEB_RES_FETCH): method, headers, body
    char *method, *headers, *body; int body_len;
} res_t;
enum { RS_WAIT, RS_ASKED, RS_DONE, RS_FAILED };

// ---------------------------------------------------------------- layout

enum { FR_TEXT, FR_BOX, FR_IMG, FR_MARKER, FR_SPACER };
typedef struct frag {
    float x, y, w, h;       // relative to the owner box
    float base;             // the baseline, from the fragment's top
    web_node_t *node;       // the text node or element it shows
    web_node_t *el;         // the element whose style it uses
    web_node_t *bg;         // an inline element whose background or border is drawn behind it, or NULL
    const struct style *st; // the style it is drawn with
    uint32_t off;           // text: in doc->ltext
    uint16_t len;
    uint8_t kind;
    uint8_t flt;            // a float (FR_BOX)
    uint8_t open;           // FR_SPACER: the start of its element (else the end)
    int32_t next;           // the owner's next fragment, -1
} frag_t;

struct web_doc {
    arena_t ar;
    web_node_t *root;       // the N_DOC node
    web_node_t *html, *body, *head;
    char *url, *base;
    char title[160];
    char *refresh; int refresh_s;
    uint32_t serial;
    int scripting;          // 0: <noscript> shows
    int quirks;             // no <!DOCTYPE html>: old pages' rules
    // style
    sheet_t ua, *sheets; int nsheets;
    sheet_t inline_sheet;
    uint32_t rule_order;
    int styled;             // css_cascade done for the current sheets and width
    int media_w, media_h;
    // resources
    res_t *res; int nres;
    int16_t *img_of;        // unused
    // layout
    frag_t *frags; int nfrags, cap_frags;
    char *ltext; int nltext, cap_ltext;
    int lay_w, lay_h, laid;
    int doc_w, doc_h;
    uint32_t bg;
    web_node_t *focus;
    int measuring;
    arena_t sar;            // what a style pass allocates (styles, a style attribute's declarations): freed by the next
    int changed;            // scripts changed the page since web_changed() last said so
    struct js *js;          // the scripts' state (js.c), or NULL
    int view_x, view_y;     // the part of the page in view (web_set_view), for scripts
    struct sel_list *sel_cache;     // selectors scripts used (css_parse_selectors)
};

int  layout_doc(web_doc_t *d, int width, int height);
void layout_now(web_doc_t *d);        // lay out again now, if something changed, at the last size (scripts measuring)
void paint_doc(web_doc_t *d, uint16_t *fb, int stride, int x, int y, int w, int h, int sx, int sy);
int  node_abs_pos(web_node_t *n, float *x, float *y);   // a box's border box in document coordinates
int  web_res_add(web_doc_t *d, const char *url, int kind);
int  web_res_new(web_doc_t *d, const char *url, int kind);     // always a new one (a script's request)
void dom_styles(web_doc_t *d);                   // the page's style sheets (again, after scripts changed them)
char *web_data_url(const char *url, int *len);   // the index of a resource (added once)

// scripts (js.c)
void js_doc_loaded(web_doc_t *d);                // after parsing: queue the page's scripts
void js_doc_free(web_doc_t *d);
void js_script_inserted(web_doc_t *d, web_node_t *n);   // a <script> went into the document
void js_resource_done(web_doc_t *d, int id);     // a script's file or a fetch answer arrived
void url_resolve(const char *base, const char *href, char *out, int n);

// small helpers
static inline int ws_char(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static inline int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int web_strieq(const char *a, const char *b);
int web_strnieq(const char *a, const char *b, int n);
float web_floor(float v);
float web_ceil(float v);
static inline float fmaxf_(float a, float b) { return a > b ? a : b; }
static inline float fminf_(float a, float b) { return a < b ? a : b; }
void web_sort(void *base, int n, int size, int (*cmp)(const void *, const void *));
