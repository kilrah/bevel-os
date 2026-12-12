// Calculator: a four-function desk calculator with memory, driven by the keypad on screen, the keyboard
// or the numeric keypad. Operators apply from left to right as they are pressed, without precedence.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wm.h"
#include "apps.h"

// ================================================================ Arithmetic (no user interface)

#define CALC_DIGITS 15          // what a double holds reliably; more cannot be typed and is not shown

typedef struct {
    char entry[CALC_DIGITS + 4];    // the number being typed: digits, sign, point
    bool entering;
    bool have;                  // an operand was given since the last operator
    double val;                 // the number shown when none is being typed
    double acc;                 // left operand of the pending operator
    char op;                    // pending operator, 0 = none
    char rep_op;                // what = repeats when pressed again
    double rep;
    double mem;
    const char *err;            // shown instead of the number until cleared
} calc_t;

static void calc_clear(calc_t *c)
{
    double mem = c->mem;
    memset(c, 0, sizeof(*c));
    c->mem = mem;
}

static double calc_value(const calc_t *c) { return c->entering ? strtod(c->entry, NULL) : c->val; }

static void calc_set(calc_t *c, double v)
{
    c->entering = false;
    c->have = true;
    if (!isfinite(v)) { c->err = "Number too large"; v = 0; }
    c->val = v == 0 ? 0 : v;    // no negative zero
}

static void calc_text(const calc_t *c, char *out, int n)
{
    if (c->err) snprintf(out, n, "%s", c->err);
    else if (c->entering) snprintf(out, n, "%s", c->entry);
    else snprintf(out, n, "%.*g", CALC_DIGITS, c->val);
}

// A sum is only as exact as its larger operand. Dropping the digits below that keeps 1000.1 - 1000
// at 0.1 instead of 0.100000000000023.
static double calc_sum(double a, double b)
{
    double r = a + b, big = fmax(fabs(a), fabs(b));
    if (big == 0 || !isfinite(r)) return r;
    int decimals = CALC_DIGITS - 1 - (int)floor(log10(big));
    if (decimals < 0 || decimals > 40) return r;
    char t[72];
    snprintf(t, sizeof(t), "%.*f", decimals, r);
    return strtod(t, NULL);
}

static void calc_apply(calc_t *c, double a, char op, double b)
{
    if (op == '/' && b == 0) { calc_set(c, 0); c->err = "Cannot divide by zero"; return; }
    calc_set(c, op == '+' ? calc_sum(a, b) : op == '-' ? calc_sum(a, -b) : op == '*' ? a * b : a / b);
}

static void calc_digit(calc_t *c, char ch)
{
    if (!c->entering) { strcpy(c->entry, "0"); c->entering = true; }
    c->have = true;
    int n = strlen(c->entry), digits = 0;
    for (int i = 0; i < n; i++) digits += c->entry[i] >= '0' && c->entry[i] <= '9';
    if (ch == '.') {
        if (strchr(c->entry, '.')) return;
    } else {
        if (n && c->entry[n - 1] == '0' && digits == 1 && !strchr(c->entry, '.')) n--;  // replaces the lone 0
        else if (digits >= CALC_DIGITS) return;
    }
    c->entry[n] = ch;
    c->entry[n + 1] = 0;
}

// One key. 0-9 . + - * / = as printed; the others:
//   B backspace   E clear entry   C clear   N change sign   Q square root   % percent   I 1/x
//   L memory clear   R memory recall   S memory store   P memory add   M memory subtract
static void calc_key(calc_t *c, char k)
{
    bool digit = (k >= '0' && k <= '9') || k == '.';
    if (c->err) {
        // the failed calculation is over: a number starts a new one, anything else waits for a clear
        if (digit || k == 'C' || k == 'E') calc_clear(c);
        else if (k != 'L') return;
    }
    if (digit) { calc_digit(c, k); return; }
    double v = calc_value(c);
    switch (k) {
    case '+': case '-': case '*': case '/':
        if (c->op && c->have) calc_apply(c, c->acc, c->op, v);
        else calc_set(c, v);
        c->acc = c->val;
        c->op = k;
        c->have = false;
        break;
    case '=':
        if (c->op) {
            c->rep_op = c->op;      // "5 + =" adds 5 to itself: the display is the second operand
            c->rep = v;
            calc_apply(c, c->acc, c->op, v);
            c->op = 0;
        } else if (c->rep_op) {
            calc_apply(c, v, c->rep_op, c->rep);
        } else {
            calc_set(c, v);
        }
        break;
    case '%':   // of the left operand in a sum ("80 + 10 %" is 80 + 8), else a hundredth
        calc_set(c, c->op == '+' || c->op == '-' ? c->acc * v / 100 : v / 100);
        break;
    case 'N':
        if (!c->entering) { calc_set(c, -v); break; }
        if (c->entry[0] == '-') memmove(c->entry, c->entry + 1, strlen(c->entry));
        else if (strcmp(c->entry, "0")) {
            memmove(c->entry + 1, c->entry, strlen(c->entry) + 1);
            c->entry[0] = '-';
        }
        break;
    case 'Q':
        if (v < 0) { calc_set(c, 0); c->err = "Not a real number"; }
        else calc_set(c, sqrt(v));
        break;
    case 'I': calc_apply(c, 1, '/', v); break;
    case 'B':
        if (!c->entering) break;    // a result is not edited
        c->entry[strlen(c->entry) - 1] = 0;
        if (!c->entry[0] || !strcmp(c->entry, "-") || !strcmp(c->entry, "-0")) strcpy(c->entry, "0");
        break;
    case 'E': calc_set(c, 0); break;
    case 'C': calc_clear(c); break;
    case 'L': c->mem = 0; break;
    case 'R': calc_set(c, c->mem); break;
    case 'S': c->mem = v; c->entering = false; c->val = v; break;
    case 'P': case 'M': {
        double m = calc_sum(c->mem, k == 'P' ? v : -v);
        c->entering = false;        // the next digit starts a new number
        c->val = v;
        if (isfinite(m)) c->mem = m; else c->err = "Number too large";
        break;
    }
    }
}

static bool calc_paste(calc_t *c, const char *s, int len)
{
    char t[64];
    while (len > 0 && strchr(" \t\r\n", *s)) { s++; len--; }
    while (len > 0 && strchr(" \t\r\n", s[len - 1])) len--;
    if (len <= 0 || len >= (int)sizeof(t)) return false;
    memcpy(t, s, len);
    t[len] = 0;
    if (strspn(t, "0123456789.+-eE") != (size_t)len) return false;     // strtod also takes hex, "inf", "nan"
    char *end;
    double v = strtod(t, &end);
    if (*end || !isfinite(v)) return false;
    if (c->err) calc_clear(c);
    calc_set(c, v);
    return true;
}

// ================================================================ Window

#define KEY_W 44
#define KEY_H 32
#define GAP 4
#define MARGIN 8
#define MEM_GAP 6               // sets the memory column apart
#define DISP_H 52
#define COLS 6
#define ROWS 5
#define WIN_W (2 * MARGIN + COLS * KEY_W + (COLS - 1) * GAP + MEM_GAP)
#define WIN_H (3 * MARGIN + DISP_H + ROWS * KEY_H + (ROWS - 1) * GAP)

enum { CC_COPY = 1, CC_PASTE, CC_EXIT };

static const struct { const char *label; char key; uint8_t col, row, span; } s_keys[] = {
    {"MC", 'L', 0, 0, 1}, {"Backspace", 'B', 1, 0, 3}, {"CE", 'E', 4, 0, 1}, {"C", 'C', 5, 0, 1},
    {"MR", 'R', 0, 1, 1}, {"7", '7', 1, 1, 1}, {"8", '8', 2, 1, 1}, {"9", '9', 3, 1, 1}, {"\xC3\xB7", '/', 4, 1, 1}, {"sqrt", 'Q', 5, 1, 1},
    {"MS", 'S', 0, 2, 1}, {"4", '4', 1, 2, 1}, {"5", '5', 2, 2, 1}, {"6", '6', 3, 2, 1}, {"\xC3\x97", '*', 4, 2, 1}, {"%", '%', 5, 2, 1},
    {"M+", 'P', 0, 3, 1}, {"1", '1', 1, 3, 1}, {"2", '2', 2, 3, 1}, {"3", '3', 3, 3, 1}, {"-", '-', 4, 3, 1}, {"1/x", 'I', 5, 3, 1},
    {"M-", 'M', 0, 4, 1}, {"0", '0', 1, 4, 1}, {"+/-", 'N', 2, 4, 1}, {".", '.', 3, 4, 1}, {"+", '+', 4, 4, 1}, {"=", '=', 5, 4, 1},
};

static window_t *s_win;
static widget_t *s_disp;
static calc_t s_calc;

// The 8x16 font at twice its size
static void big_text(gfx_t *g, int x, int y, const char *s, pixel_t c)
{
    for (; *s; s++, x += 16) {
        const uint8_t *rows = font_mono[(uint8_t)*s - 32];
        for (int r = 0; r < 16; r++) {
            for (int b = 0; b < 8; b++) if (rows[r] & (0x80 >> b)) gfx_fill(g, x + b * 2, y + r * 2, 2, 2, c);
        }
    }
}

static void disp_paint(widget_t *w, gfx_t *g)
{
    char t[48];
    int right = w->r.w - 6;
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_FIELD);
    ui_draw_sunken(g, 0, 0, w->r.w, w->r.h);
    if (s_calc.mem != 0) gfx_text(g, 6, 5, "M", -1, FONT_UI_BOLD, C_NAVY);
    if (s_calc.op && !s_calc.err) {
        // the calculation so far, above the number
        const char *op = s_calc.op == '*' ? "\xC3\x97" : s_calc.op == '/' ? "\xC3\xB7" : s_calc.op == '+' ? "+" : "-";
        snprintf(t, sizeof(t), "%.*g %s", CALC_DIGITS, s_calc.acc, op);
        gfx_text(g, right - gfx_text_w(t, -1, FONT_UI), 5, t, -1, FONT_UI, C_DKGREY);
    }
    calc_text(&s_calc, t, sizeof(t));
    int len = strlen(t);
    if (s_calc.err) gfx_text(g, right - gfx_text_w(t, -1, FONT_MONO), 25, t, -1, FONT_MONO, C_DKRED);
    else if (len * 16 <= w->r.w - 12) big_text(g, right - len * 16, 17, t, C_TEXT);
    else gfx_text(g, right - len * 8, 25, t, -1, FONT_MONO, C_TEXT);   // long exponents
}
static const canvas_ops_t disp_ops = {disp_paint, NULL, NULL};

static void press(char k)
{
    calc_key(&s_calc, k);
    ui_invalidate(s_disp);
}

static void key_click(widget_t *b, int code) { press((char)b->id); }

static void on_command(window_t *w, int cmd)
{
    if (cmd == CC_COPY && !s_calc.err) {
        char t[48];
        calc_text(&s_calc, t, sizeof(t));
        clip_set(t, strlen(t));
    } else if (cmd == CC_PASTE) {
        int len;
        const char *s = clip_get(&len);
        if (calc_paste(&s_calc, s, len)) ui_invalidate(s_disp);
        else msgbox(w, "Calculator", "The clipboard does not hold a number.", MB_INFO, MB_OK);
    } else if (cmd == CC_EXIT) {
        wm_close(w);
    }
}

// Arrow keys follow the keypad's rows and columns instead of the tab order
static void move_focus(window_t *w, int dx, int dy)
{
    widget_t *f = w->focus, *best = NULL;
    if (!f) return;
    int fx = f->r.x + f->r.w / 2, fy = f->r.y + f->r.h / 2, best_d = 0;
    for (widget_t *b = w->widgets; b; b = b->next) {
        if (b == f || !(b->flags & WF_TABSTOP)) continue;
        int x = b->r.x + b->r.w / 2 - fx, y = b->r.y + b->r.h / 2 - fy;
        if (dx ? (y != 0 || x * dx <= 0) : y * dy <= 0) continue;
        int d = dx ? abs(x) : abs(y) * 16 + abs(x);     // the next row first, then the nearest in it
        if (!best || d < best_d) { best = b; best_d = d; }
    }
    if (best) ui_focus(best);
}

static bool on_key(window_t *w, const event_t *e)
{
    if (e->mods & (MOD_ALT | MOD_GUI)) return false;
    if (e->mods & MOD_CTRL) {
        switch (e->key) {
        case K_C: on_command(w, CC_COPY); return true;
        case K_V: on_command(w, CC_PASTE); return true;
        case K_L: press('L'); return true;
        case K_R: press('R'); return true;
        case K_M: press('S'); return true;
        case K_P: press('P'); return true;
        case K_Q: press('M'); return true;
        }
        return false;
    }
    switch (e->key) {
    case K_ENTER: case K_KP_ENTER: press('='); return true;
    case K_BKSP: press('B'); return true;
    case K_DEL: press('E'); return true;
    case K_ESC: press('C'); return true;
    case K_F9: press('N'); return true;
    case K_LEFT: move_focus(w, -1, 0); return true;
    case K_RIGHT: move_focus(w, 1, 0); return true;
    case K_UP: move_focus(w, 0, -1); return true;
    case K_DOWN: move_focus(w, 0, 1); return true;
    }
    char ch = e->ch;
    if (ch == ',') ch = '.';        // the decimal key of some layouts
    else if (ch == 'r' || ch == 'R') ch = 'I';
    else if (ch == '@') ch = 'Q';
    else if (!ch || !strchr("0123456789.+-*/=%", ch)) return false;
    press(ch);
    return true;
}

static int on_menu_state(window_t *w, int cmd)
{
    int len;
    if (cmd == CC_COPY) return s_calc.err ? MI_DISABLED : 0;
    if (cmd == CC_PASTE) { clip_get(&len); return len ? 0 : MI_DISABLED; }
    return 0;
}

static void on_destroy(window_t *w) { s_win = NULL; }

static const menu_item_t m_edit[] = {
    {"&Copy\tCtrl+C", CC_COPY, NULL, NULL, 0},
    {"&Paste\tCtrl+V", CC_PASTE, NULL, NULL, 0},
    {"-", 0, NULL, NULL, 0},
    {"E&xit\tAlt+F4", CC_EXIT, NULL, NULL, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_bar[] = {{"&Edit", 0, m_edit, NULL, 0}, {NULL, 0, NULL, NULL, 0}};

void app_calc(const char *arg)
{
    if (s_win) { wm_activate(s_win); return; }
    window_t *w = wm_create("Calculator", WIN_W, WIN_H, 0);
    if (!w) return;
    memset(&s_calc, 0, sizeof(s_calc));
    w->icon = &icon16_calc;
    s_disp = ui_canvas(w, MARGIN, MARGIN, WIN_W - 2 * MARGIN, DISP_H, &disp_ops, false);
    for (int i = 0; i < (int)(sizeof(s_keys) / sizeof(s_keys[0])); i++) {
        int col = s_keys[i].col, span = s_keys[i].span;
        widget_t *b = ui_button(w, MARGIN + col * (KEY_W + GAP) + (col ? MEM_GAP : 0),
                                2 * MARGIN + DISP_H + s_keys[i].row * (KEY_H + GAP),
                                span * KEY_W + (span - 1) * GAP, KEY_H, s_keys[i].label, key_click);
        if (!b) continue;
        b->id = s_keys[i].key;
        if (s_keys[i].key == '=') w->focus = b;
    }
    wm_set_menubar(w, m_bar);
    w->on_command = on_command;
    w->on_menu_state = on_menu_state;
    w->on_key = on_key;
    w->on_destroy = on_destroy;
    s_win = w;
    wm_show(w);
}
