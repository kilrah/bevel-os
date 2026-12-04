// The user's pointer and keys on a page: what a browser does with them. Presses, moves and releases
// go to the page's scripts with their place; range sliders follow the pointer; a text field takes its
// typing in place, with a caret; a <select> opens its list over the page.
#include <stdio.h>
#include "web_int.h"

static const char *input_type(const web_node_t *n)
{
    const char *t = dom_attr(n, "type");
    return t && *t ? t : "text";
}

static int is_range(const web_node_t *n) { return n && n->tag == T_input && web_strieq(input_type(n), "range"); }

int dom_text_field(const web_node_t *n)
{
    if (!n || n->type != N_ELEM || dom_attr(n, "disabled") || dom_attr(n, "readonly")) return 0;
    if (n->tag == T_textarea) return 2;
    if (n->tag != T_input) return 0;
    const char *t = input_type(n);
    static const char *const not_text[] = {"checkbox", "radio", "submit", "button", "reset", "image", "hidden", "range",
                                           "color", "file"};
    for (unsigned i = 0; i < sizeof(not_text) / sizeof(not_text[0]); i++) if (web_strieq(t, not_text[i])) return 0;
    return 1;
}

// ================================================================ focus, and the text being typed

// The focused field's text lives in d->ed_buf while it is typed in (its value points there); it goes
// back into the document's memory when the focus moves on.
static void ed_commit(web_doc_t *d)
{
    web_node_t *n = d->ed_node;
    if (n && n->value == d->ed_buf && d->ed_buf) n->value = ar_strndup(&d->ar, d->ed_buf, strlen(d->ed_buf));
    d->ed_node = NULL;
}

// the field's text, ready to change (room for at least more bytes), or NULL
static char *ed_text(web_doc_t *d, web_node_t *n, int more)
{
    if (d->ed_node != n || n->value != d->ed_buf) {
        // a new field, or a script set its value: start from what it holds
        const char *v = web_control_value(d, n);
        int len = (int)strlen(v);
        char *tmp = malloc(len + 1);
        if (!tmp) return NULL;
        memcpy(tmp, v, len + 1);
        ed_commit(d);
        if (len + 1 + more > d->ed_cap) {
            int cap = (len + 1 + more) * 2 + 32;
            char *b = realloc(d->ed_buf, cap);
            if (!b) { free(tmp); return NULL; }
            d->ed_buf = b;
            d->ed_cap = cap;
        }
        memcpy(d->ed_buf, tmp, len + 1);
        free(tmp);
        d->ed_node = n;
        n->value = d->ed_buf;
        if (d->caret > len) d->caret = len;
    }
    int len = (int)strlen(d->ed_buf);
    if (len + 1 + more > d->ed_cap) {
        int cap = (len + 1 + more) * 2 + 32;
        char *b = realloc(d->ed_buf, cap);
        if (!b) return NULL;
        d->ed_buf = b;
        d->ed_cap = cap;
        n->value = b;
    }
    return d->ed_buf;
}

static void changed_event(web_doc_t *d)
{
    if (d->focus && d->ed_changed) { d->ed_changed = 0; js_event(d, d->focus, "change", NULL); }
}

void dom_focus(web_doc_t *d, web_node_t *n)
{
    if (d->focus == n) return;
    ed_commit(d);
    if (d->focus) dom_restyle_paint(d, d->focus);     // :focus
    if (n) dom_restyle_paint(d, n);
    d->focus = n;
    d->sel_all = 0;
    d->ed_scroll = 0;
    d->ed_changed = 0;
    d->caret = n && dom_text_field(n) ? (int)strlen(web_control_value(d, n)) : 0;
}

void web_set_focus(web_doc_t *d, web_node_t *n)
{
    if (!d || d->focus == n) return;
    changed_event(d);
    web_node_t *old = d->focus;
    if (old) dmg_node(d, old);
    if (n) dmg_node(d, n);
    dom_focus(d, n);
    if (old) js_event(d, old, "blur", NULL);
    if (n) js_event(d, n, "focus", NULL);
}

// ================================================================ range sliders

static float attr_num(const web_node_t *n, const char *name, float def)
{
    const char *v = dom_attr(n, name);
    return v && *v ? (float)atof(v) : def;
}

// the value at document x along a slider; 1 if it changed
static int range_set(web_doc_t *d, web_node_t *n, float to_x, int step_by)
{
    float lo = attr_num(n, "min", 0), hi = attr_num(n, "max", 100), step = attr_num(n, "step", 1);
    const char *sa = dom_attr(n, "step");
    int any = sa && web_strieq(sa, "any");
    if (hi < lo) hi = lo;
    if (step <= 0) step = 1;
    float v;
    if (step_by) {
        const char *cur = web_control_value(d, n);
        v = *cur ? (float)atof(cur) : lo + (hi - lo) / 2;
        v += step_by * (any ? (hi - lo) / 100 : step);
    } else {
        int x, y, w, h;
        if (!web_rect(d, n, &x, &y, &w, &h) || w <= 0) return 0;
        // the thumb's middle follows the pointer
        float thumb = 14;
        if (n->st_thumb && n->st_thumb->width.kind == LK_LEN) thumb = n->st_thumb->width.px;
        float k = (to_x - x - thumb / 2) / (w - thumb > 1 ? w - thumb : 1);
        k = k < 0 ? 0 : k > 1 ? 1 : k;
        v = lo + k * (hi - lo);
    }
    if (!any) v = lo + step * (float)(int)((v - lo) / step + 0.5f);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    char buf[32];
    if (any) snprintf(buf, sizeof(buf), "%g", v);
    else snprintf(buf, sizeof(buf), "%g", (float)(int)(v * 1000 + (v >= 0 ? 0.5f : -0.5f)) / 1000);
    const char *old = web_control_value(d, n);
    if (n->value && !strcmp(old, buf)) return 0;
    if (!n->value && dom_attr(n, "value") && !strcmp(old, buf)) return 0;
    web_control_set(d, n, buf);
    return 1;
}

// ================================================================ the list of a <select>

static int option_count(web_node_t *sel)
{
    int k = 0;
    for (web_node_t *o = sel->first; o; o = dom_next(o, sel)) if (o->type == N_ELEM && o->tag == T_option) k++;
    return k;
}

void web_select_open(web_doc_t *d, web_node_t *sel)
{
    if (!d || !sel || sel->tag != T_select || dom_attr(sel, "disabled")) return;
    dmg_all(d);
    char tmp[4];
    int n = option_count(sel);
    if (!n) return;
    d->popup = sel;
    d->popup_n = n;
    d->popup_hover = web_select_options(d, sel, tmp, sizeof(tmp));
    if (d->popup_hover < 0) d->popup_hover = 0;
    d->popup_top = 0;
    d->popup_press = 0;
    // where it goes is worked out when it is drawn (popup_geom)
}

int web_popup_open(web_doc_t *d) { return d && d->popup; }

static void popup_close(web_doc_t *d) { d->popup = NULL; dmg_all(d); }

static void popup_choose(web_doc_t *d, int i)
{
    web_node_t *sel = d->popup;
    popup_close(d);
    char tmp[4];
    if (i < 0 || i == web_select_options(d, sel, tmp, sizeof(tmp))) return;
    web_select_set(d, sel, i);
    d->changed = 1;
    js_event(d, sel, "input", NULL);
    js_event(d, sel, "change", NULL);
}

// the item at a point of the document, -1 if it is not in the list, -2 if it is the list's edge
static int popup_item(web_doc_t *d, float x, float y)
{
    float px, py, pw, ph, ih;
    int first, shown;
    if (!popup_geom(d, &px, &py, &pw, &ph, &ih, &first, &shown)) return -1;
    if (x < px || x >= px + pw || y < py || y >= py + ph) return -1;
    int i = (int)((y - py - 2) / ih);
    if (i < 0 || i >= shown) return -2;
    return first + i;
}

static void popup_scroll(web_doc_t *d, int by)
{
    float px, py, pw, ph, ih;
    int first, shown;
    if (!popup_geom(d, &px, &py, &pw, &ph, &ih, &first, &shown)) return;
    int top = d->popup_top + by;
    if (top > d->popup_n - shown) top = d->popup_n - shown;
    if (top < 0) top = 0;
    d->popup_top = top;
}

static void popup_hover_to(web_doc_t *d, int i)
{
    if (i < 0) i = 0;
    if (i >= d->popup_n) i = d->popup_n - 1;
    d->popup_hover = i;
    float px, py, pw, ph, ih;
    int first, shown;
    if (!popup_geom(d, &px, &py, &pw, &ph, &ih, &first, &shown)) return;
    if (i < d->popup_top) d->popup_top = i;
    if (i >= d->popup_top + shown) d->popup_top = i - shown + 1;
}

// ================================================================ the pointer

static void pointer_event(web_doc_t *d, web_node_t *n, const char *type, int x, int y, int *prevented)
{
    char xy[32];
    snprintf(xy, sizeof(xy), "%d,%d", x, y);
    if (js_event(d, n, type, xy) && prevented) *prevented = 1;
}

// what the user's input may have changed in the picture: the list, the field or slider in use
typedef struct { web_node_t *popup, *focus, *drag; } was_t;

static was_t was(web_doc_t *d) { was_t w = {d->popup, d->focus, d->drag}; return w; }

static int damage(web_doc_t *d, was_t w, int r)
{
    if (w.popup || d->popup) dmg_all(d);
    if (w.focus) dmg_node(d, w.focus);
    if (d->focus && d->focus != w.focus) dmg_node(d, d->focus);
    if (w.drag && w.drag != w.focus) dmg_node(d, w.drag);
    if (d->drag && d->drag != w.drag && d->drag != d->focus) dmg_node(d, d->drag);
    return r;
}

static int pointer(web_doc_t *d, int what, int x, int y);

int web_pointer(web_doc_t *d, int what, int x, int y)
{
    if (!d) return 0;
    was_t w = was(d);
    return damage(d, w, pointer(d, what, x, y));
}

static int pointer(web_doc_t *d, int what, int x, int y)
{
    if (!d || !d->laid) return 0;
    if (what == WEB_PTR_DOWN) {
        if (d->popup) {
            int i = popup_item(d, (float)x, (float)y);
            if (i == -1) { popup_close(d); return WEB_PTR_TAKEN | WEB_PTR_PAINT; }
            d->popup_press = 1;
            if (i >= 0) d->popup_hover = i;
            return WEB_PTR_TAKEN | WEB_PTR_PAINT;
        }
        web_node_t *n = web_hit(d, x, y);
        d->press = n;
        d->drag = NULL;
        int r = 0, prevented = 0;
        web_node_t *ctl = NULL;
        int k = n ? web_control(d, n, &ctl) : WEB_CTL_NONE;
        // the focus: a control pressed takes it; pressing elsewhere takes it from a text field
        if (k != WEB_CTL_NONE && ctl) {
            if (d->focus != ctl) { web_set_focus(d, ctl); r |= WEB_PTR_PAINT; }
            if (dom_text_field(ctl) && dom_is_ancestor(ctl, n)) {
                d->caret = field_caret_at(d, ctl, (float)x, (float)y);
                d->sel_all = 0;
                r |= WEB_PTR_PAINT;
            }
        } else if (d->focus && dom_text_field(d->focus)) { web_set_focus(d, NULL); r |= WEB_PTR_PAINT; }
        if (n) pointer_event(d, n, "mousedown", x, y, &prevented);
        if (prevented) r |= WEB_PTR_TAKEN;
        if (k == WEB_CTL_RANGE && ctl == n && !dom_attr(ctl, "disabled") && d->press) {
            d->drag = ctl;
            if (range_set(d, ctl, (float)x, 0)) { d->changed = 1; js_event(d, ctl, "input", NULL); }
            r |= WEB_PTR_TAKEN | WEB_PTR_PAINT;
        }
        return r;
    }
    if (what == WEB_PTR_MOVE) {
        if (d->popup) {
            int i = popup_item(d, (float)x, (float)y);
            if (i >= 0 && i != d->popup_hover) { d->popup_hover = i; return WEB_PTR_PAINT; }
            return 0;
        }
        if (d->drag) {
            if (range_set(d, d->drag, (float)x, 0)) { d->changed = 1; js_event(d, d->drag, "input", NULL); return WEB_PTR_PAINT; }
            return 0;
        }
        if (d->press) {
            web_node_t *n = web_hit(d, x, y);
            if (n) pointer_event(d, n, "mousemove", x, y, NULL);
        }
        return 0;
    }
    // released
    if (d->popup) {
        if (!d->popup_press) return 0;      // the press that opened it
        d->popup_press = 0;
        int i = popup_item(d, (float)x, (float)y);
        if (i >= 0) popup_choose(d, i);
        return WEB_PTR_TAKEN | WEB_PTR_PAINT;
    }
    int r = 0;
    if (d->drag) {
        js_event(d, d->drag, "change", NULL);
        d->drag = NULL;
        r = WEB_PTR_TAKEN | WEB_PTR_PAINT;
    }
    if (d->press) {
        web_node_t *n = web_hit(d, x, y);
        if (!n) n = d->press;
        pointer_event(d, n, "mouseup", x, y, NULL);
        d->press = NULL;
    }
    return r;
}

// ================================================================ keys

static int utf8_back(const char *s, int i) { do i--; while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80); return i < 0 ? 0 : i; }
static int utf8_fwd(const char *s, int i) { if (!s[i]) return i; do i++; while (((unsigned char)s[i] & 0xC0) == 0x80); return i; }

static int line_start(const char *s, int i) { while (i > 0 && s[i - 1] != '\n') i--; return i; }
static int line_end(const char *s, int i) { while (s[i] && s[i] != '\n') i++; return i; }

// the caret's column (in characters) moved to another line
static int to_column(const char *s, int from, int col)
{
    int i = from;
    while (col-- > 0 && s[i] && s[i] != '\n') i = utf8_fwd(s, i);
    return i;
}

static int column(const char *s, int i)
{
    int c = 0;
    for (int j = line_start(s, i); j < i; j = utf8_fwd(s, j)) c++;
    return c;
}

static void edited(web_doc_t *d, const char *how)
{
    d->ed_changed = 1;
    d->changed = 1;
    js_event(d, d->focus, "input", how);
}

static int char_count(const char *s) { int k = 0; for (; *s; s++) k += ((unsigned char)*s & 0xC0) != 0x80; return k; }

static int edit_text(web_doc_t *d, const char *text);

int web_edit_text(web_doc_t *d, const char *text)
{
    if (!d) return 0;
    was_t w = was(d);
    return damage(d, w, edit_text(d, text));
}

static int edit_text(web_doc_t *d, const char *text)
{
    if (!d || !text || !*text) return 0;
    web_node_t *n = d->focus;
    int kind = dom_text_field(n);
    if (!kind) return 0;
    int add = (int)strlen(text);
    char *s = ed_text(d, n, add);
    if (!s) return 0;
    if (d->sel_all) { s[0] = 0; d->caret = 0; d->sel_all = 0; }
    int len = (int)strlen(s), max = (int)attr_num(n, "maxlength", -1);
    // a field of one line takes no line breaks; maxlength counts characters
    char *ins = malloc(add + 1);
    if (!ins) return 0;
    int k = 0;
    for (const char *p = text; *p; p++) {
        if ((*p == '\n' || *p == '\r') && kind == 1) continue;
        if (*p == '\r') continue;
        ins[k++] = *p;
    }
    ins[k] = 0;
    if (max >= 0) {
        int room = max - char_count(s);
        int i = 0, c = 0;
        while (ins[i] && c < room) { i = utf8_fwd(ins, i); c++; }
        ins[i] = 0;
        k = i;
    }
    if (!k) { free(ins); return 1; }
    if (d->caret > len) d->caret = len;
    memmove(s + d->caret + k, s + d->caret, len - d->caret + 1);
    memcpy(s + d->caret, ins, k);
    d->caret += k;
    free(ins);
    edited(d, "insertText");
    return 1;
}

static int range_key(web_doc_t *d, web_node_t *n, int key)
{
    int by = key == WEB_KEY_LEFT || key == WEB_KEY_DOWN ? -1 : key == WEB_KEY_RIGHT || key == WEB_KEY_UP ? 1 :
             key == WEB_KEY_PGDN ? -10 : key == WEB_KEY_PGUP ? 10 : key == WEB_KEY_HOME ? -1000000 : key == WEB_KEY_END ? 1000000 : 0;
    if (!by) return 0;
    if (range_set(d, n, 0, by)) {
        d->changed = 1;
        js_event(d, n, "input", NULL);
        js_event(d, n, "change", NULL);
    }
    return 1;
}

static int edit_key(web_doc_t *d, int key);

int web_edit_key(web_doc_t *d, int key)
{
    if (!d) return 0;
    was_t w = was(d);
    return damage(d, w, edit_key(d, key));
}

static int edit_key(web_doc_t *d, int key)
{
    if (!d) return 0;
    if (d->popup) {
        switch (key) {
        case WEB_KEY_UP: popup_hover_to(d, d->popup_hover - 1); return 1;
        case WEB_KEY_DOWN: popup_hover_to(d, d->popup_hover + 1); return 1;
        case WEB_KEY_PGUP: popup_hover_to(d, d->popup_hover - 8); return 1;
        case WEB_KEY_PGDN: popup_hover_to(d, d->popup_hover + 8); return 1;
        case WEB_KEY_HOME: popup_hover_to(d, 0); return 1;
        case WEB_KEY_END: popup_hover_to(d, d->popup_n - 1); return 1;
        case WEB_KEY_ENTER: popup_choose(d, d->popup_hover); return 1;
        case WEB_KEY_ESC: case WEB_KEY_TAB: popup_close(d); return 1;
        }
        return 1;       // the list has the keys while it is open
    }
    web_node_t *n = d->focus;
    if (is_range(n)) return range_key(d, n, key);
    int kind = dom_text_field(n);
    if (!kind) return 0;
    if (key == WEB_KEY_ENTER && kind == 1) { changed_event(d); return 0; }   // the program decides (sending the form)
    if (key == WEB_KEY_ENTER) return web_edit_text(d, "\n");
    if (key == WEB_KEY_TAB || key == WEB_KEY_ESC) return 0;
    char *s = ed_text(d, n, 0);
    if (!s) return 0;
    int len = (int)strlen(s), c = d->caret > len ? len : d->caret;
    if (key == WEB_KEY_SELECT_ALL) { d->sel_all = 1; d->caret = len; return 1; }
    int all = d->sel_all;
    d->sel_all = 0;
    switch (key) {
    case WEB_KEY_BACKSPACE: case WEB_KEY_DELETE:
        if (all) { if (!len) return 1; s[0] = 0; d->caret = 0; edited(d, "deleteContentBackward"); return 1; }
        if (key == WEB_KEY_BACKSPACE) {
            if (!c) return 1;
            int p = utf8_back(s, c);
            memmove(s + p, s + c, len - c + 1);
            d->caret = p;
        } else {
            if (c >= len) return 1;
            int q = utf8_fwd(s, c);
            memmove(s + c, s + q, len - q + 1);
        }
        edited(d, key == WEB_KEY_BACKSPACE ? "deleteContentBackward" : "deleteContentForward");
        return 1;
    case WEB_KEY_LEFT: d->caret = all ? 0 : utf8_back(s, c); return 1;
    case WEB_KEY_RIGHT: d->caret = all ? len : utf8_fwd(s, c); return 1;
    case WEB_KEY_HOME: d->caret = kind == 2 ? line_start(s, c) : 0; return 1;
    case WEB_KEY_END: d->caret = kind == 2 ? line_end(s, c) : len; return 1;
    case WEB_KEY_UP: case WEB_KEY_DOWN:
        if (kind != 2) return 0;
        {
            int col = column(s, c), ls = line_start(s, c);
            if (key == WEB_KEY_UP) { if (!ls) { d->caret = 0; return 1; } d->caret = to_column(s, line_start(s, ls - 1), col); }
            else { int le = line_end(s, c); if (!s[le]) { d->caret = le; return 1; } d->caret = to_column(s, le + 1, col); }
        }
        return 1;
    }
    return 0;
}

int web_edit_selection(web_doc_t *d, char *buf, int size)
{
    if (!d || !buf || size <= 0) return 0;
    buf[0] = 0;
    if (!d->focus || !dom_text_field(d->focus) || !d->sel_all) return 0;
    snprintf(buf, size, "%s", web_control_value(d, d->focus));
    return (int)strlen(buf);
}

// ================================================================ wheel and drag scrolling over the list

int web_popup_scroll(web_doc_t *d, int x, int y, int dy)
{
    if (!d || !d->popup) return 0;
    if (popup_item(d, (float)x, (float)y) == -1) return 0;
    popup_scroll(d, dy > 0 ? 3 : -3);
    dmg_all(d);
    return 1;
}
