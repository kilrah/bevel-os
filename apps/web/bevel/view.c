// A web view (web_view.h): a page in a part of a program's window. What it does with the pointer and
// the keys follows the Browser (apps/Browser.c), which does the same around the engine with its own
// toolbar and loading thread.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "web_view.h"

extern const bevel_api_t *web_os;      // lib.c
#define os web_os

#define URL_MAX 512
#define HIST_MAX 8
#define SCRIPT_STACK (512 * 1024)       // as the Browser's: QuickJS recurses deeply
#define BAR_W 6                         // the scroll bar, over the page's right edge
#define FONT_DIR "/disk/System/Fonts"

enum { M_NONE, M_PAGE, M_ENGINE };

struct web_view {
    web_view_host_t h;
    web_doc_t *doc;
    char url[URL_MAX];
    char title[96];
    char *hist[HIST_MAX];               // the pages before, oldest first
    int nhist;
    int x, y, w, hh;                    // where it is in the canvas
    int scroll, scroll_x, doc_h, doc_w;
    int relayout;
    int ver;                            // bumped when the page's picture changes other than by scrolling
    int full;                           // paint all of it next time
    uintptr_t last[10];                 // what was painted last (see draw)
    int mdrag, press_x, press_y, last_x, last_y, dragged;
    web_node_t *press_node, *hover;
    int keys;                           // the keys are the view's (the last press was in it)
};

static web_host_t s_host;
static int s_fonts = -1;                // web_init: 0 done, -1 not yet or failed

static void scpy(char *d, const char *s, int n) { snprintf(d, n, "%s", s ? s : ""); }
static char *sdup(const char *s)
{
    char *d = malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

// ================================================================ the scripts' host

static int on_stack(void (*fn)(void *), void *arg) { return os->big_stack_call(fn, arg, SCRIPT_STACK); }
static void js_log(const char *s) { os->log(s); }
static int dialog(int kind, const char *text, char *buf, int size)
{
    if (kind == 0) { os->msgbox("Message from the page", text, BV_MB_OK); return 1; }
    if (kind == 1) return os->msgbox("Question from the page", text, BV_MB_YESNO) == BV_ID_YES;
    return os->input_box("Question from the page", text, buf, size);
}

// ================================================================ requests

static int has_gzip(const char *headers)
{
    for (const char *l = headers; l && *l;) {
        if (!strncasecmp(l, "content-encoding:", 17)) {
            const char *e = strchr(l, '\n');
            for (const char *c = l + 17; *c && c != e; c++) if (!strncasecmp(c, "gzip", 4)) return 1;
            return 0;
        }
        l = strchr(l, '\n');
        if (l) l++;
    }
    return 0;
}

// a request, answered by the program or fetched: the status
static int get(web_view_t *v, const char *url, const char *method, const char *headers, const char *body, int len,
               web_answer_t *a, int max_bytes)
{
    memset(a, 0, sizeof(*a));
    if (!v->h.fetch || !v->h.fetch(v->h.ctx, url, method, headers ? headers : "", body, len, a)) {
        if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) { a->status = BV_NET_UNREACHABLE; return a->status; }
        bv_fetch_t f = {.method = method, .url = url, .headers = headers && *headers ? headers : NULL, .body = body,
                        .body_len = len, .max_bytes = max_bytes};
        bv_fetch_result_t r;
        os->fetch(&f, &r);
        a->status = r.status;
        scpy(a->type, r.type, sizeof(a->type));
        a->headers = r.headers;
        a->body = r.body;
        a->len = r.len;
    }
    if (a->body && a->headers && has_gzip(a->headers)) {
        int n;
        char *z = web_gunzip(a->body, a->len, &n);
        if (z) { free(a->body); a->body = z; a->len = n; }
    }
    return a->status;
}

// what the page wants: answered at once. 1 if there was anything.
static int pump(web_view_t *v)
{
    int any = 0;
    for (int guard = 0; v->doc && guard < 32; guard++) {
        int id, kind;
        char u[URL_MAX];
        if (!web_next_request(v->doc, &id, u, sizeof(u), &kind)) break;
        any = 1;
        const char *m = "GET", *hd = "", *b = NULL;
        int bl = 0;
        if (kind == WEB_RES_FETCH) web_request_info(v->doc, id, &m, &hd, &b, &bl);
        web_answer_t a;
        get(v, u, m, hd, b, bl, &a, kind == WEB_RES_CSS ? 1024 * 1024 : 4 * 1024 * 1024);
        int ok = a.status >= 200 && a.status < 300 && a.body;
        if (kind == WEB_RES_FETCH) web_resource_answer(v->doc, id, a.status, a.type, a.headers ? a.headers : "", a.body, a.len);
        else if (kind == WEB_RES_IMAGE) web_resource_image(v->doc, id, ok ? web_image_decode(a.body, a.len) : NULL);
        else web_resource_text(v->doc, id, ok ? a.body : NULL, ok ? a.len : 0);
        if (kind != WEB_RES_FETCH) v->relayout = 1;
        free(a.body);
        free(a.headers);
    }
    return any;
}

// ================================================================ the page

static void clamp(web_view_t *v)
{
    int my = v->doc_h - v->hh, mx = v->doc_w - v->w;
    if (v->scroll > my) v->scroll = my;
    if (v->scroll < 0) v->scroll = 0;
    if (v->scroll_x > mx) v->scroll_x = mx;
    if (v->scroll_x < 0) v->scroll_x = 0;
}

static void layout(web_view_t *v)
{
    if (!v->doc || v->w <= 0 || v->hh <= 0) return;
    v->doc_h = web_layout(v->doc, v->w, v->hh);
    v->doc_w = web_doc_width(v->doc);
    clamp(v);
}

static void set_title(web_view_t *v)
{
    const char *t = v->doc ? web_title(v->doc) : NULL;
    if (!t) t = "";
    if (!strcmp(t, v->title)) return;
    scpy(v->title, t, sizeof(v->title));
    if (v->h.title) v->h.title(v->h.ctx, v->title);
}

static void status(web_view_t *v, const char *s) { if (v->h.status) v->h.status(v->h.ctx, s ? s : ""); }

// a link to a part of the page (url#part): that part at the top
static int scroll_to(web_view_t *v, const char *u)
{
    const char *hs = strchr(u, '#');
    web_node_t *n = hs && v->doc ? web_by_id(v->doc, hs + 1) : NULL;
    int x, y, w, h;
    if (!n || !web_rect(v->doc, n, &x, &y, &w, &h)) return 0;
    v->scroll = y - 4;
    clamp(v);
    return 1;
}

static void set_doc(web_view_t *v, web_doc_t *d)
{
    if (v->doc) web_free(v->doc);
    v->doc = d;
    v->press_node = v->hover = NULL;
    v->mdrag = M_NONE;
    v->scroll = v->scroll_x = v->doc_h = v->doc_w = 0;
    v->relayout = 0;
    v->full = 1;
    v->ver++;
}

static int open_url(web_view_t *v, const char *url, const char *post, int post_len, int push)
{
    char u[URL_MAX];
    scpy(u, url, sizeof(u));
    web_answer_t a;
    os->busy(1);
    int st = get(v, u, post ? "POST" : "GET", post ? "Content-Type: application/x-www-form-urlencoded\r\n" : "", post,
                 post ? post_len : 0, &a, 4 * 1024 * 1024);
    os->busy(0);
    if (push && v->doc && v->url[0]) {
        if (v->nhist == HIST_MAX) { free(v->hist[0]); memmove(v->hist, v->hist + 1, (HIST_MAX - 1) * sizeof(char *)); v->nhist--; }
        v->hist[v->nhist] = sdup(v->url);
        if (v->hist[v->nhist]) v->nhist++;
    }
    scpy(v->url, u, sizeof(v->url));
    web_doc_t *d = NULL;
    if (a.body) {
        int plain = !strncasecmp(a.type, "text/plain", 10);
        d = web_load(a.body, a.len, u, a.type[0] ? a.type : NULL, plain);
    } else {
        char page[700];
        char why[40];
        snprintf(why, sizeof(why), "HTTP %d", st);
        int n = snprintf(page, sizeof(page), "<title>Not opened</title><body style=\"font-family:sans-serif;padding:12px\">"
                         "<h3>The page could not be opened</h3><p>%s</p><p style=\"color:#666\">%s</p>",
                         st < 0 ? os->net_error(st) : why, u);
        d = web_load(page, n, u, "text/html", 0);
    }
    free(a.body);
    free(a.headers);
    set_doc(v, d);
    set_title(v);
    layout(v);
    scroll_to(v, u);
    return st >= 200 && st < 400 ? 0 : st;
}

int web_view_open(web_view_t *v, const char *url, const char *post, int post_len)
{
    return v && url ? open_url(v, url, post, post_len, 1) : -1;
}

int web_view_back(web_view_t *v)
{
    if (!v || !v->nhist) return 0;
    char *u = v->hist[--v->nhist];
    open_url(v, u, NULL, 0, 0);
    free(u);
    return 1;
}

// leave for another page (a link, a form, a script): the program's, or opened here
static void go(web_view_t *v, const char *u, const char *post, int post_len)
{
    if (!post && v->h.navigate && v->h.navigate(v->h.ctx, u)) return;
    // another part of this page: no need to load it again
    const char *hs = strchr(u, '#'), *uh = strchr(v->url, '#');
    int base = uh ? (int)(uh - v->url) : (int)strlen(v->url);
    if (!post && hs && (int)(hs - u) == base && !strncmp(u, v->url, base)) {
        scpy(v->url, u, sizeof(v->url));
        scroll_to(v, u);
        return;
    }
    open_url(v, u, post, post_len, 1);
}

// what the scripts did: a page to load, a place to scroll to, a page that changed
static void after_scripts(web_view_t *v)
{
    if (!v->doc) return;
    char u[URL_MAX], *body;
    int blen;
    if (web_navigation(v->doc, u, sizeof(u), &body, &blen)) {
        go(v, u, body, blen);
        free(body);
        return;
    }
    if (web_changed(v->doc)) {
        layout(v);
        v->ver++;
        set_title(v);
    }
    int x, y;
    if (web_scroll_request(v->doc, &x, &y)) {
        layout(v);
        v->scroll_x = x; v->scroll = y;
        clamp(v);
    }
}

// ================================================================ painting

static void paint_part(web_view_t *v, uint16_t *fb, int stride, int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > v->w) x1 = v->w;
    if (y1 > v->hh) y1 = v->hh;
    if (x1 <= x0 || y1 <= y0) return;
    web_paint(v->doc, fb, stride, v->x + x0, v->y + y0, x1 - x0, y1 - y0, v->scroll_x + x0, v->scroll + y0);
    os->flush16_rect(v->x + x0, v->y + y0, x1 - x0, y1 - y0);
}

// the scroll bar of a page taller than the view: a thumb over its right edge, with the page under it
static void draw_bar(web_view_t *v, uint16_t *fb, int stride)
{
    if (v->doc_h <= v->hh) return;
    int bx = v->w - BAR_W;
    web_paint(v->doc, fb, stride, v->x + bx, v->y, BAR_W, v->hh, v->scroll_x + bx, v->scroll);
    int th = v->hh * v->hh / v->doc_h, track = v->hh - 4;
    if (th < 24) th = 24;
    if (th > track) th = track;
    int ty = 2 + (track - th) * v->scroll / (v->doc_h - v->hh);
    for (int y = ty; y < ty + th; y++) {
        uint16_t *p = fb + (v->y + y) * stride + v->x + bx + 1;
        for (int x = 0; x < BAR_W - 2; x++) {
            // half way to mid grey, so it shows on dark pages and light ones
            uint16_t c = p[x];
            p[x] = (uint16_t)(((c >> 1) & 0x7BEF) + 0x4208);
        }
    }
    os->flush16_rect(v->x + bx, v->y, BAR_W, v->hh);
}

static void draw(web_view_t *v)
{
    int w16, h16;
    uint16_t *fb = os->canvas16(&w16, &h16);
    if (!fb || v->w <= 0 || v->hh <= 0 || v->x < 0 || v->y < 0 || v->x + v->w > w16 || v->y + v->hh > h16) return;
    if (!v->doc) {
        if (!v->full) return;
        v->full = 0;
        for (int y = v->y; y < v->y + v->hh; y++) for (int x = v->x; x < v->x + v->w; x++) fb[y * w16 + x] = 0xFFFF;
        os->flush16_rect(v->x, v->y, v->w, v->hh);
        return;
    }
    layout(v);          // nothing to do unless something changed
    uintptr_t now[10] = {(uintptr_t)v->doc, v->scroll, v->scroll_x, v->x, v->y, v->w, v->hh, v->doc_h, v->ver,
                         (uintptr_t)web_focus(v->doc)};
    int dx = 0, dy = 0, dw = 0, dh = 0, bar = 0;
    int part = web_damage(v->doc, &dx, &dy, &dw, &dh);
    if (v->full || memcmp(now, v->last, sizeof(now))) {
        // the same page in the same place, perhaps scrolled up or down
        int same = !v->full && now[0] == v->last[0] && now[2] == v->last[2] && !memcmp(&now[3], &v->last[3], 5 * sizeof(uintptr_t));
        int sdy = v->scroll - (int)(intptr_t)v->last[1];
        memcpy(v->last, now, sizeof(now));
        v->full = 0;
        if (same && part && sdy > -v->hh && sdy < v->hh) {
            // scrolled: what stays in view moves, only what comes into it is painted
            if (sdy > 0) {
                for (int y = 0; y < v->hh - sdy; y++)
                    memmove(fb + (v->y + y) * w16 + v->x, fb + (v->y + y + sdy) * w16 + v->x, v->w * 2);
                paint_part(v, fb, w16, 0, v->hh - sdy, v->w, v->hh);
            } else if (sdy < 0) {
                for (int y = v->hh - 1; y >= -sdy; y--)
                    memmove(fb + (v->y + y) * w16 + v->x, fb + (v->y + y + sdy) * w16 + v->x, v->w * 2);
                paint_part(v, fb, w16, 0, 0, v->w, -sdy);
            }
            if (dw > 0) paint_part(v, fb, w16, dx - v->scroll_x, dy - v->scroll, dx - v->scroll_x + dw, dy - v->scroll + dh);
            if (sdy) os->flush16_rect(v->x, v->y, v->w, v->hh);
            bar = sdy || (dw > 0 && dx - v->scroll_x + dw > v->w - BAR_W);
        } else {
            paint_part(v, fb, w16, 0, 0, v->w, v->hh);
            bar = 1;
        }
    } else if (part && dw > 0) {
        paint_part(v, fb, w16, dx - v->scroll_x, dy - v->scroll, dx - v->scroll_x + dw, dy - v->scroll + dh);
        bar = dx - v->scroll_x + dw > v->w - BAR_W;
    }
    if (bar) draw_bar(v, fb, w16);
}

// ================================================================ the pointer and the keys

static int inside(web_view_t *v, int x, int y) { return x >= v->x && x < v->x + v->w && y >= v->y && y < v->y + v->hh; }
static int doc_x(web_view_t *v, int x) { return x - v->x + v->scroll_x; }
static int doc_y(web_view_t *v, int y) { return y - v->y + v->scroll; }
static web_node_t *node_at(web_view_t *v, int x, int y)
{
    return v->doc && inside(v, x, y) ? web_hit(v->doc, doc_x(v, x), doc_y(v, y)) : NULL;
}

static void hover(web_view_t *v, int x, int y)
{
    web_node_t *n = node_at(v, x, y);
    if (n == v->hover) return;
    v->hover = n;
    char u[URL_MAX];
    status(v, n && web_link(v->doc, n, u, sizeof(u)) ? u : "");
}

static void submit(web_view_t *v, web_node_t *ctl)
{
    char u[URL_MAX], *body = NULL;
    int len = 0;
    if (web_submit_event(v->doc, ctl)) return;     // a script took care of it
    int m = web_form_submit(v->doc, ctl, u, sizeof(u), &body, &len);
    if (m == WEB_POST) go(v, u, body ? body : "", len);
    else if (m == WEB_GET) go(v, u, NULL, 0);
    free(body);
}

// a click on an element (by_key: Enter on the focused one)
static void activate(web_view_t *v, web_node_t *n, int by_key)
{
    if (!v->doc || !n) return;
    web_node_t *ctl;
    int k = web_control(v->doc, n, &ctl);
    if (k != WEB_CTL_NONE) { web_set_focus(v->doc, ctl); v->ver++; }
    // Enter in a field of one line sends its form (its scripts saw the key already)
    if (by_key && (k == WEB_CTL_TEXT || k == WEB_CTL_PASSWORD)) { submit(v, ctl); return; }
    // the page's scripts see the click first: 1 they cancelled it, 2 they had a checkbox or radio button change
    int sc = web_click(v->doc, n);
    if (sc == 1 || !v->doc) return;
    switch (k) {
    case WEB_CTL_TEXT: case WEB_CTL_PASSWORD: case WEB_CTL_TEXTAREA: case WEB_CTL_RANGE:
        v->ver++;
        return;
    case WEB_CTL_SELECT:
        web_select_open(v->doc, ctl);
        v->ver++;
        return;
    case WEB_CTL_CHECK: case WEB_CTL_RADIO:
        if (sc != 2) { web_control_click(v->doc, ctl); web_input_event(v->doc, ctl); }
        v->ver++;
        return;
    case WEB_CTL_SUBMIT: submit(v, ctl); return;
    case WEB_CTL_BUTTON: case WEB_CTL_RESET: return;
    }
    char u[URL_MAX];
    if (!web_link(v->doc, n, u, sizeof(u))) return;
    if (!strncasecmp(u, "javascript:", 11)) {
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
        web_eval(v->doc, code);
        return;
    }
    if (!strncasecmp(u, "mailto:", 7)) return;
    go(v, u, NULL, 0);
}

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

static int key_event(web_view_t *v, const bv_event_t *e, int down)
{
    char one[2];
    int mods = (e->mods & BV_MOD_CTRL ? 1 : 0) | (e->mods & BV_MOD_SHIFT ? 2 : 0) | (e->mods & BV_MOD_ALT ? 4 : 0);
    return v->doc ? web_key_event(v->doc, down, key_name(e, one), e->key, mods) : 0;
}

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
static int field_key(web_view_t *v, const bv_event_t *e)
{
    int ctrl = e->mods & BV_MOD_CTRL;
    if (e->mods & BV_MOD_ALT) return 0;
    if (web_popup_open(v->doc)) {
        int k = edit_code(e);
        if (k) web_edit_key(v->doc, k);
        v->ver++;
        return 1;
    }
    web_node_t *f = web_focus(v->doc), *ctl;
    int kind = f ? web_control(v->doc, f, &ctl) : WEB_CTL_NONE;
    int text = kind == WEB_CTL_TEXT || kind == WEB_CTL_PASSWORD || kind == WEB_CTL_TEXTAREA;
    if (!text && kind != WEB_CTL_RANGE) return 0;
    if (key_event(v, e, 1)) return 1;       // a script took it
    int used = 0;
    if (ctrl) {
        if (!text) return 2;
        if (e->key == BV_K_A) used = web_edit_key(v->doc, WEB_KEY_SELECT_ALL);
        else if (e->key == BV_K_C || e->key == BV_K_X) {
            char b[URL_MAX];
            int n = web_edit_selection(v->doc, b, sizeof(b));
            if (n) { os->clip_set(b, n); if (e->key == BV_K_X) web_edit_key(v->doc, WEB_KEY_DELETE); }
            used = 1;
        } else if (e->key == BV_K_V) {
            char clip[URL_MAX];
            os->clip_get(clip, sizeof(clip));
            used = web_edit_text(v->doc, clip);
        } else return 2;
    } else if (e->key == BV_K_ESC && text) {
        web_set_focus(v->doc, NULL);        // done typing: the keys are the page's again
        used = 1;
    } else {
        int k = edit_code(e);
        used = k ? web_edit_key(v->doc, k) : 0;
        if (!used && text && (unsigned char)e->ch >= 32 && e->ch != 127) {
            unsigned c = (unsigned char)e->ch;      // the character, as UTF-8 (Latin-1 above 127)
            char u[3] = {(char)c, 0, 0};
            if (c >= 0x80) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 63)); }
            used = web_edit_text(v->doc, u);
        }
    }
    if (!used) return 2;
    v->ver++;
    return 1;
}

static void scroll_by(web_view_t *v, int dx, int dy) { v->scroll += dy; v->scroll_x += dx; clamp(v); }

static int key(web_view_t *v, const bv_event_t *e)
{
    int ctrl = e->mods & BV_MOD_CTRL, alt = e->mods & BV_MOD_ALT, shift = e->mods & BV_MOD_SHIFT;
    int r = field_key(v, e);
    if (r == 1) return 1;
    if (ctrl || alt) return 0;
    if (r != 2 && key_event(v, e, 1)) return 1;    // a script took the key
    if (!v->doc) return 1;
    int page = v->hh - 30;
    switch (e->key) {
    case BV_K_TAB: {
        web_node_t *n = web_focus_next(v->doc, shift ? -1 : 1, v->scroll, v->scroll + v->hh);
        if (!n) return 1;
        web_set_focus(v->doc, n);
        int x, y, w, h;
        if (web_rect(v->doc, n, &x, &y, &w, &h)) {
            if (y < v->scroll + 4 || y + h > v->scroll + v->hh - 4) v->scroll = y - v->hh / 3;
            if (x < v->scroll_x || x + w > v->scroll_x + v->w) v->scroll_x = x - 8;
            clamp(v);
        }
        return 1;
    }
    case BV_K_ENTER: case BV_K_KP_ENTER: activate(v, web_focus(v->doc), 1); return 1;
    case BV_K_LEFT: scroll_by(v, -40, 0); return 1;
    case BV_K_RIGHT: scroll_by(v, 40, 0); return 1;
    case BV_K_UP: scroll_by(v, 0, -30); return 1;
    case BV_K_DOWN: scroll_by(v, 0, 30); return 1;
    case BV_K_PGUP: scroll_by(v, 0, -page); return 1;
    case BV_K_PGDN: scroll_by(v, 0, page); return 1;
    case BV_K_SPACE: scroll_by(v, 0, shift ? -page : page); return 1;
    case BV_K_HOME: v->scroll = 0; return 1;
    case BV_K_END: v->scroll = v->doc_h; clamp(v); return 1;
    case BV_K_BACKSPACE: return web_view_back(v);
    }
    return 0;
}

int web_view_event(web_view_t *v, const bv_event_t *e)
{
    if (!v || !e || !v->doc) return 0;
    int in = inside(v, e->x, e->y);
    switch (e->type) {
    case BV_MOUSE_DOWN: {
        v->keys = in;
        if (!in) {      // a press outside the page closes a list open on it
            if (web_popup_open(v->doc)) { web_edit_key(v->doc, WEB_KEY_ESC); v->ver++; }
            return 0;
        }
        if (!(e->button & 1)) return 1;
        v->mdrag = M_PAGE;
        v->press_x = v->last_x = e->x;
        v->press_y = v->last_y = e->y;
        v->dragged = 0;
        v->press_node = node_at(v, e->x, e->y);
        // the page's own first: scripts, sliders, an open list
        int had_list = web_popup_open(v->doc);
        int r = web_pointer(v->doc, WEB_PTR_DOWN, doc_x(v, e->x), doc_y(v, e->y));
        if (r & WEB_PTR_PAINT) v->ver++;
        if (had_list) v->press_node = NULL;
        if (r & WEB_PTR_TAKEN) v->mdrag = M_ENGINE;
        return 1;
    }
    case BV_MOUSE_MOVE:
        if (v->mdrag == M_NONE) {
            if (!in) return 0;
            if (!e->button) hover(v, e->x, e->y);
            return 1;
        }
        if (!v->dragged && (abs(e->y - v->press_y) > 8 || abs(e->x - v->press_x) > 8)) v->dragged = 1;
        if (web_pointer(v->doc, WEB_PTR_MOVE, doc_x(v, e->x), doc_y(v, e->y)) & WEB_PTR_PAINT) v->ver++;
        if (v->mdrag == M_PAGE && v->dragged) {
            // a box with its own scrolling under the press moves first, then the page
            int dx = v->last_x - e->x, dy = v->last_y - e->y;
            v->last_x = e->x; v->last_y = e->y;
            if (web_scroll_box(v->doc, doc_x(v, v->press_x), doc_y(v, v->press_y), dx, dy)) v->ver++;
            else scroll_by(v, dx, dy);
        }
        return 1;
    case BV_MOUSE_UP: {
        if (v->mdrag == M_NONE) return 0;
        if (web_pointer(v->doc, WEB_PTR_UP, doc_x(v, e->x), doc_y(v, e->y)) & WEB_PTR_PAINT) v->ver++;
        web_node_t *n = !v->dragged && v->press_node && v->press_node == node_at(v, e->x, e->y) ? v->press_node : NULL;
        v->mdrag = M_NONE;
        v->press_node = NULL;
        if (n) activate(v, n, 0);
        return 1;
    }
    case BV_WHEEL: {
        if (!in) return 0;
        // an open list, or a box with its own scrolling, before the page
        int st = -BV_WHEEL_STEPS(e), sh = e->mods & BV_MOD_SHIFT;
        if (web_popup_scroll(v->doc, doc_x(v, e->x), doc_y(v, e->y), st) ||
            web_scroll_box(v->doc, doc_x(v, e->x), doc_y(v, e->y), sh ? st * 45 : 0, sh ? 0 : st * 45)) { v->ver++; return 1; }
        if (sh) scroll_by(v, st * 45, 0); else scroll_by(v, 0, st * 45);
        return 1;
    }
    case BV_KEY_DOWN: return v->keys ? key(v, e) : 0;
    case BV_KEY_UP:
        if (!v->keys || (e->mods & (BV_MOD_CTRL | BV_MOD_ALT))) return 0;
        key_event(v, e, 0);
        return 1;
    }
    return 0;
}

// ================================================================ the view

web_view_t *web_view_new(const web_view_host_t *h)
{
    if (!h) return NULL;
    if (s_fonts < 0) s_fonts = web_init(FONT_DIR);
    if (s_fonts < 0) return NULL;
    web_view_t *v = calloc(1, sizeof(web_view_t));
    if (!v) return NULL;
    v->h = *h;
    v->full = 1;
    v->keys = 1;
    s_host.scripts = h->scripts;
    s_host.now_ms = os->ticks_ms;
    s_host.log = js_log;
    s_host.dialog = dialog;
    s_host.storage_dir = h->storage_dir;
    s_host.on_stack = on_stack;
    s_host.stack_size = SCRIPT_STACK - 128 * 1024;    // the rest for the engine's own calls (layout...)
    web_set_host(&s_host);
    return v;
}

void web_view_free(web_view_t *v)
{
    if (!v) return;
    if (v->doc) web_free(v->doc);
    for (int i = 0; i < v->nhist; i++) free(v->hist[i]);
    free(v);
}

void web_view_place(web_view_t *v, int x, int y, int w, int h)
{
    if (!v) return;
    v->x = x; v->y = y; v->w = w; v->hh = h;
    v->full = 1;
    layout(v);
}

void web_view_repaint(web_view_t *v) { if (v) v->full = 1; }
web_doc_t *web_view_doc(web_view_t *v) { return v ? v->doc : NULL; }
const char *web_view_url(web_view_t *v) { return v ? v->url : ""; }

int web_view_update(web_view_t *v)
{
    if (!v) return -1;
    int next = -1;
    // answers, then the scripts with them, while they keep asking (a page's first requests come in turns)
    for (int round = 0; v->doc; round++) {
        int asked = pump(v);
        if (v->relayout) { v->relayout = 0; layout(v); v->ver++; }
        if (!v->doc) break;
        web_set_view(v->doc, v->scroll_x, v->scroll);
        next = web_run(v->doc);
        after_scripts(v);
        if (!asked) break;
        if (round == 3) { next = 0; break; }
    }
    draw(v);
    return next;
}
