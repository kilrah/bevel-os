// Painting the laid-out document into an RGB565 frame, and what the program asks about it: what is
// at a point, where an element is, the focus, and form controls.
#include <stdio.h>
#include <math.h>
#include "web_int.h"

typedef struct {
    web_doc_t *d;
    uint16_t *fb;
    int stride;
    int cx0, cy0, cx1, cy1;     // the clip rectangle (frame pixels)
    float ox, oy;               // where the document's origin is in the frame
} P_t;

static inline uint16_t to565(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F)); }

static inline uint16_t blend(uint16_t d, uint16_t c, int a)     // a 0..256
{
    if (a >= 256) return c;
    uint32_t x = (d | (uint32_t)d << 16) & 0x07E0F81Fu, y = (c | (uint32_t)c << 16) & 0x07E0F81Fu;
    int a5 = a >> 3;
    x = ((((y - x) * a5) >> 5) + x) & 0x07E0F81Fu;
    return (uint16_t)(x | x >> 16);
}

static uint32_t shade(uint32_t c, int pct)      // pct < 100 darker, > 100 lighter
{
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    if (pct < 100) { r = r * pct / 100; g = g * pct / 100; b = b * pct / 100; }
    else { r += (255 - r) * (pct - 100) / 100; g += (255 - g) * (pct - 100) / 100; b += (255 - b) * (pct - 100) / 100; }
    return (c & 0xFF000000u) | r << 16 | g << 8 | b;
}

static void fill(P_t *P, float fx, float fy, float fw, float fh, uint32_t c)
{
    int a = c >> 24;
    if (!a) return;
    int x0 = (int)web_floor(fx + 0.5f), y0 = (int)web_floor(fy + 0.5f), x1 = (int)web_floor(fx + fw + 0.5f), y1 = (int)web_floor(fy + fh + 0.5f);
    if (x0 < P->cx0) x0 = P->cx0;
    if (y0 < P->cy0) y0 = P->cy0;
    if (x1 > P->cx1) x1 = P->cx1;
    if (y1 > P->cy1) y1 = P->cy1;
    if (x0 >= x1 || y0 >= y1) return;
    uint16_t v = to565(c);
    for (int y = y0; y < y1; y++) {
        uint16_t *row = P->fb + y * P->stride;
        if (a == 255) for (int x = x0; x < x1; x++) row[x] = v;
        else for (int x = x0; x < x1; x++) row[x] = blend(row[x], v, a + 1);
    }
}

// a rectangle with rounded corners (radius r)
static void fill_round(P_t *P, float fx, float fy, float fw, float fh, float r, uint32_t c)
{
    if (r <= 0.5f) { fill(P, fx, fy, fw, fh, c); return; }
    if (r > fw / 2) r = fw / 2;
    if (r > fh / 2) r = fh / 2;
    int a = c >> 24;
    if (!a) return;
    uint16_t v = to565(c);
    int y0 = (int)web_floor(fy + 0.5f), y1 = (int)web_floor(fy + fh + 0.5f);
    for (int y = y0; y < y1; y++) {
        if (y < P->cy0 || y >= P->cy1) continue;
        float cy = y + 0.5f, inset = 0;
        if (cy < fy + r) { float dy = fy + r - cy; inset = r - sqrtf(r * r - dy * dy > 0 ? r * r - dy * dy : 0); }
        else if (cy > fy + fh - r) { float dy = cy - (fy + fh - r); inset = r - sqrtf(r * r - dy * dy > 0 ? r * r - dy * dy : 0); }
        float lx = fx + inset, rx = fx + fw - inset;
        int x0 = (int)web_floor(lx), x1 = (int)web_ceil(rx);
        uint16_t *row = P->fb + y * P->stride;
        for (int x = x0; x < x1; x++) {
            if (x < P->cx0 || x >= P->cx1) continue;
            // the edge pixels are partly covered
            float cov = 1;
            if (x < lx) cov = (x + 1) - lx;
            if (x + 1 > rx) cov = rx - x;
            if (cov <= 0) continue;
            int aa = (int)(cov * (a + 1));
            row[x] = aa >= 256 ? v : blend(row[x], v, aa);
        }
    }
}

static void fill_gradient(P_t *P, float fx, float fy, float fw, float fh, const style_t *s, float r)
{
    int n = s->grad_n;
    if (n < 2) return;
    int vertical = s->grad_angle == 0 || s->grad_angle == 2;
    int len = (int)(vertical ? fh : fw);
    if (len <= 0) return;
    for (int i = 0; i < len; i++) {
        float t = (float)i / (len > 1 ? len - 1 : 1);
        if (s->grad_angle == 2 || s->grad_angle == 3) t = 1 - t;
        float seg = t * (n - 1);
        int k = (int)seg;
        if (k >= n - 1) k = n - 2;
        float u = seg - k;
        uint32_t a = s->grad[k], b = s->grad[k + 1];
        uint32_t c = 0;
        for (int sh = 0; sh < 32; sh += 8) {
            int ca = (a >> sh) & 255, cb = (b >> sh) & 255;
            c |= (uint32_t)(int)(ca + (cb - ca) * u) << sh;
        }
        if (vertical) {
            if (r > 0 && (i < r || i > len - r)) fill_round(P, fx, fy + i, fw, 1, 0, c);
            else fill(P, fx, fy + i, fw, 1, c);
        } else fill(P, fx + i, fy, 1, fh, c);
    }
}

static void draw_image(P_t *P, const web_image_t *img, float fx, float fy, float fw, float fh)
{
    if (!img || fw < 1 || fh < 1) return;
    int x0 = (int)(fx + 0.5f), y0 = (int)(fy + 0.5f), w = (int)(fw + 0.5f), h = (int)(fh + 0.5f);
    int sx0 = x0 < P->cx0 ? P->cx0 : x0, sy0 = y0 < P->cy0 ? P->cy0 : y0;
    int sx1 = x0 + w > P->cx1 ? P->cx1 : x0 + w, sy1 = y0 + h > P->cy1 ? P->cy1 : y0 + h;
    if (sx0 >= sx1 || sy0 >= sy1) return;
    uint32_t stepx = (uint32_t)(((uint64_t)img->w << 16) / (uint32_t)w), stepy = (uint32_t)(((uint64_t)img->h << 16) / (uint32_t)h);
    for (int y = sy0; y < sy1; y++) {
        int iy = (int)(((uint32_t)(y - y0) * stepy) >> 16);
        if (iy >= img->h) iy = img->h - 1;
        const uint16_t *src = img->px + iy * img->w;
        const uint8_t *al = img->alpha ? img->alpha + iy * img->w : NULL;
        uint16_t *row = P->fb + y * P->stride;
        uint32_t ix16 = (uint32_t)(sx0 - x0) * stepx;
        for (int x = sx0; x < sx1; x++, ix16 += stepx) {
            int ix = (int)(ix16 >> 16);
            if (ix >= img->w) ix = img->w - 1;
            if (!al) row[x] = src[ix];
            else if (al[ix]) row[x] = blend(row[x], src[ix], al[ix] + 1);
        }
    }
}

static web_image_t *image_for(web_doc_t *d, const char *url)
{
    if (!url) return NULL;
    int r = web_res_add(d, url, WEB_RES_IMAGE);
    return r >= 0 ? d->res[r].img : NULL;
}

// A picture repeated across the clip area (sideways, downwards or both), each tile iw x ih with one at
// (px, py): one pass over the pixels shown, however small the tiles.
static void draw_tiled(P_t *P, const web_image_t *img, float px, float py, float iw, float ih, int rx, int ry)
{
    int ox = (int)(px + 0.5f), oy = (int)(py + 0.5f), tw = (int)(iw + 0.5f), th = (int)(ih + 0.5f);
    if (tw < 1 || th < 1) return;
    int x0 = P->cx0, x1 = P->cx1, y0 = P->cy0, y1 = P->cy1;
    if (!rx) { if (ox > x0) x0 = ox; if (ox + tw < x1) x1 = ox + tw; }
    if (!ry) { if (oy > y0) y0 = oy; if (oy + th < y1) y1 = oy + th; }
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t stepx = (uint32_t)(((uint64_t)img->w << 16) / (uint32_t)tw), stepy = (uint32_t)(((uint64_t)img->h << 16) / (uint32_t)th);
    int tx0 = ((x0 - ox) % tw + tw) % tw, ty = ((y0 - oy) % th + th) % th;
    for (int y = y0; y < y1; y++) {
        int iy = (int)(((uint32_t)ty * stepy) >> 16);
        if (iy >= img->h) iy = img->h - 1;
        const uint16_t *src = img->px + iy * img->w;
        const uint8_t *al = img->alpha ? img->alpha + iy * img->w : NULL;
        uint16_t *row = P->fb + y * P->stride;
        int tx = tx0;
        for (int x = x0; x < x1; x++) {
            int ix = (int)(((uint32_t)tx * stepx) >> 16);
            if (ix >= img->w) ix = img->w - 1;
            if (!al) row[x] = src[ix];
            else if (al[ix]) row[x] = blend(row[x], src[ix], al[ix] + 1);
            if (++tx == tw) tx = 0;
        }
        if (++ty == th) ty = 0;
    }
}

static void draw_bg_image(P_t *P, const style_t *s, web_image_t *img, float x, float y, float w, float h)
{
    float iw = img->w, ih = img->h;
    if (s->bg_size == BZ_COVER || s->bg_size == BZ_CONTAIN) {
        float sx = w / iw, sy = h / ih;
        float k = s->bg_size == BZ_COVER ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
        iw *= k; ih *= k;
    } else if (s->bg_size == BZ_LEN) {
        float nw = s->bg_w.kind == LK_LEN ? s->bg_w.px + s->bg_w.pct * w / 100 : -1;
        float nh = s->bg_h.kind == LK_LEN ? s->bg_h.px + s->bg_h.pct * h / 100 : -1;
        if (nw > 0 && nh < 0) { nh = ih * nw / iw; }
        else if (nh > 0 && nw < 0) { nw = iw * nh / ih; }
        if (nw > 0) iw = nw;
        if (nh > 0) ih = nh;
    }
    if (iw < 1 || ih < 1) return;
    float px = x + s->bg_x.px + s->bg_x.pct * (w - iw) / 100, py = y + s->bg_y.px + s->bg_y.pct * (h - ih) / 100;
    // the box clips it
    int sc0 = P->cx0, sc1 = P->cy0, sc2 = P->cx1, sc3 = P->cy1;
    if (x > P->cx0) P->cx0 = (int)x;
    if (y > P->cy0) P->cy0 = (int)y;
    if (x + w < P->cx1) P->cx1 = (int)(x + w);
    if (y + h < P->cy1) P->cy1 = (int)(y + h);
    int rx = s->bg_repeat == BR_REPEAT || s->bg_repeat == BR_REPEAT_X, ry = s->bg_repeat == BR_REPEAT || s->bg_repeat == BR_REPEAT_Y;
    if (rx || ry) draw_tiled(P, img, px, py, iw, ih, rx, ry);
    else draw_image(P, img, px, py, iw, ih);
    P->cx0 = sc0; P->cy0 = sc1; P->cx1 = sc2; P->cy1 = sc3;
}

static void draw_borders(P_t *P, const style_t *s, float x, float y, float w, float h)
{
    const float *bw = s->border_w;
    if (!(bw[0] > 0 || bw[1] > 0 || bw[2] > 0 || bw[3] > 0)) return;
    // a uniform rounded border: an outer rounded shape with the inner one drawn over in the background
    for (int side = 0; side < 4; side++) {
        float t = bw[side];
        if (t <= 0) continue;
        uint32_t c = s->border_color[side];
        int st = s->border_style[side];
        if (st == BS_INSET || st == BS_GROOVE) c = shade(c, side == 0 || side == 3 ? 60 : 130);
        else if (st == BS_OUTSET || st == BS_RIDGE) c = shade(c, side == 0 || side == 3 ? 130 : 60);
        float rx, ry, rw, rh;
        switch (side) {
        case 0: rx = x; ry = y; rw = w; rh = t; break;
        case 1: rx = x + w - t; ry = y; rw = t; rh = h; break;
        case 2: rx = x; ry = y + h - t; rw = w; rh = t; break;
        default: rx = x; ry = y; rw = t; rh = h;
        }
        if (s->radius > 0.5f && (side == 0 || side == 2)) { rx += s->radius * 0.6f; rw -= s->radius * 1.2f; }
        if (s->radius > 0.5f && (side == 1 || side == 3)) { ry += s->radius * 0.6f; rh -= s->radius * 1.2f; }
        if (st == BS_DASHED || st == BS_DOTTED) {
            float dash = st == BS_DOTTED ? t : t * 3 > 6 ? t * 3 : 6;
            if (side == 0 || side == 2) for (float p = 0; p < rw; p += dash * 2) fill(P, rx + p, ry, p + dash > rw ? rw - p : dash, rh, c);
            else for (float p = 0; p < rh; p += dash * 2) fill(P, rx, ry + p, rw, p + dash > rh ? rh - p : dash, c);
        } else if (st == BS_DOUBLE && t >= 3) {
            float third = t / 3;
            if (side == 0 || side == 2) { fill(P, rx, ry, rw, third, c); fill(P, rx, ry + rh - third, rw, third, c); }
            else { fill(P, rx, ry, third, rh, c); fill(P, rx + rw - third, ry, third, rh, c); }
        } else fill(P, rx, ry, rw, rh, c);
    }
    // the corners of a rounded border
    if (s->radius > 0.5f && bw[0] > 0 && s->border_style[0] != BS_DASHED && s->border_style[0] != BS_DOTTED) {
        float r = s->radius;
        if (r > w / 2) r = w / 2;
        if (r > h / 2) r = h / 2;
        uint32_t c = s->border_color[0];
        float t = bw[0];
        for (int corner = 0; corner < 4; corner++) {
            float ccx = corner & 1 ? x + w - r : x + r, ccy = corner & 2 ? y + h - r : y + r;
            int ys = (int)(corner & 2 ? ccy : ccy - r), ye = (int)(corner & 2 ? ccy + r : ccy);
            for (int py = ys; py < ye; py++) {
                if (py < P->cy0 || py >= P->cy1) continue;
                float dy = py + 0.5f - ccy;
                int xs = (int)(corner & 1 ? ccx : ccx - r), xe = (int)(corner & 1 ? ccx + r : ccx);
                for (int px = xs; px <= xe; px++) {
                    if (px < P->cx0 || px >= P->cx1) continue;
                    float dx = px + 0.5f - ccx;
                    float dist = sqrtf(dx * dx + dy * dy);
                    float cov = 0;
                    if (dist <= r + 0.5f && dist >= r - t - 0.5f) {
                        cov = 1;
                        if (dist > r - 0.5f) cov = r + 0.5f - dist;
                        else if (dist < r - t + 0.5f) cov = dist - (r - t - 0.5f);
                    }
                    if (cov > 0) {
                        uint16_t *pp = P->fb + py * P->stride + px;
                        *pp = blend(*pp, to565(c), (int)(cov * ((c >> 24) + 1)));
                    }
                }
            }
        }
    }
}

// ================================================================ text

static font_t *font_of(const style_t *s) { return font_get(s->font_face, s->font_weight >= 600, (int)(s->font_size + 0.5f)); }

static void draw_text(P_t *P, const style_t *s, float x, float y_base, const char *t, int len, uint32_t color)
{
    font_t *f = font_of(s);
    float w = font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x, (int)(y_base + 0.5f), t, len, color, s->font_italic);
    if (s->decoration) {
        float th = s->font_size / 14 < 1 ? 1 : s->font_size / 14;
        if (s->decoration & TD_UNDERLINE) fill(P, x, (int)(y_base + 0.5f) + 1 + (s->font_size > 20 ? 1 : 0), w, th, color);
        if (s->decoration & TD_LINE_THROUGH) fill(P, x, y_base - font_ascent(f) * 0.32f, w, th, color);
        if (s->decoration & TD_OVERLINE) fill(P, x, y_base - font_ascent(f), w, th, color);
    }
}

// ================================================================ form controls

static const char *input_type(const web_node_t *n)
{
    const char *t = dom_attr(n, "type");
    return t && *t ? t : "text";
}

static int is_checked(const web_node_t *n)
{
    return n->checked >= 0 ? n->checked : dom_attr(n, "checked") != NULL;
}

static web_node_t *selected_option(web_node_t *sel, int *index)
{
    web_node_t *first = NULL, *chosen = NULL;
    int i = 0, ci = 0;
    for (web_node_t *o = sel->first; o; o = dom_next(o, sel)) {
        if (o->type != N_ELEM || o->tag != T_option) continue;
        if (!first) first = o;
        if (sel->selected >= 0 ? i == sel->selected : dom_attr(o, "selected") != NULL) { if (!chosen || sel->selected >= 0) { chosen = o; ci = i; } }
        i++;
    }
    if (!chosen) { chosen = first; ci = 0; }
    if (index) *index = chosen ? ci : -1;
    return chosen;
}

const char *web_control_value(web_doc_t *d, web_node_t *n)
{
    (void)d;
    if (!n) return "";
    if (n->value) return n->value;
    if (n->tag == T_textarea) {
        static char buf[2048];
        buf[0] = 0;
        int o = 0;
        for (web_node_t *c = n->first; c; c = c->next)
            if (c->type == N_TEXT) { int k = c->text_len < (int)sizeof(buf) - 1 - o ? c->text_len : (int)sizeof(buf) - 1 - o; memcpy(buf + o, c->text, k); o += k; }
        buf[o] = 0;
        return buf[0] == '\n' ? buf + 1 : buf;
    }
    if (n->tag == T_select) {
        web_node_t *o = selected_option(n, NULL);
        if (!o) return "";
        const char *v = dom_attr(o, "value");
        if (v) return v;
        static char t[256];
        dom_text_content(o, t, sizeof(t));
        return t;
    }
    const char *v = dom_attr(n, "value");
    return v ? v : "";
}

static void paint_control(P_t *P, web_node_t *n, float bx, float by)
{
    const style_t *s = n->st;
    float x0 = bx + s->border_w[3] + s->padding[3].px, y0 = by + s->border_w[0] + s->padding[0].px;
    float cw = n->w - s->border_w[1] - s->border_w[3] - s->padding[1].px - s->padding[3].px;
    float ch = n->h - s->border_w[0] - s->border_w[2] - s->padding[0].px - s->padding[2].px;
    font_t *f = font_of(s);
    float base = y0 + (ch - font_ascent(f) - font_descent(f)) / 2 + font_ascent(f);
    int sc[4] = {P->cx0, P->cy0, P->cx1, P->cy1};
    if (n->tag == T_input) {
        const char *t = input_type(n);
        if (web_strieq(t, "checkbox") || web_strieq(t, "radio")) {
            int radio = web_strieq(t, "radio");
            float sz = n->w < n->h ? n->w : n->h;
            fill_round(P, bx, by, sz, sz, radio ? sz / 2 : 2, 0xFF767676u);
            fill_round(P, bx + 1, by + 1, sz - 2, sz - 2, radio ? sz / 2 - 1 : 1, is_checked(n) && !radio ? 0xFF0075FFu : 0xFFFFFFFFu);
            if (is_checked(n)) {
                if (radio) fill_round(P, bx + sz / 2 - sz / 4, by + sz / 2 - sz / 4, sz / 2, sz / 2, sz / 4, 0xFF0075FFu);
                else {
                    // a tick
                    for (int i = 0; i < (int)(sz * 0.25f); i++) fill(P, bx + sz * 0.22f + i, by + sz * 0.5f + i, 2, 2, 0xFFFFFFFFu);
                    for (int i = 0; i < (int)(sz * 0.45f); i++) fill(P, bx + sz * 0.22f + sz * 0.25f + i, by + sz * 0.5f + sz * 0.25f - i, 2, 2, 0xFFFFFFFFu);
                }
            }
            return;
        }
        if (web_strieq(t, "range")) {
            fill_round(P, bx, by + n->h / 2 - 2, n->w, 4, 2, 0xFFCCCCCCu);
            const char *v = dom_attr(n, "value"), *mn = dom_attr(n, "min"), *mx = dom_attr(n, "max");
            float lo = mn ? (float)atof(mn) : 0, hi = mx ? (float)atof(mx) : 100, val = n->value ? (float)atof(n->value) : v ? (float)atof(v) : (lo + hi) / 2;
            float k = hi > lo ? (val - lo) / (hi - lo) : 0;
            if (k < 0) k = 0;
            if (k > 1) k = 1;
            fill_round(P, bx + k * (n->w - 14), by + n->h / 2 - 7, 14, 14, 7, 0xFF0075FFu);
            return;
        }
        if (web_strieq(t, "color")) {
            uint32_t c = 0xFF000000u;
            css_parse_color(web_control_value(P->d, n), &c);
            fill(P, x0 + 2, y0 + 2, cw - 4, ch - 4, c | 0xFF000000u);
            return;
        }
        if (web_strieq(t, "image")) {
            web_doc_t *d = P->d;
            if (n->img >= 0 && d->res[n->img].img) draw_image(P, d->res[n->img].img, x0, y0, cw, ch);
            return;
        }
        int button = web_strieq(t, "submit") || web_strieq(t, "button") || web_strieq(t, "reset");
        const char *v = web_control_value(P->d, n);
        if (button && !dom_attr(n, "value")) v = web_strieq(t, "reset") ? "Reset" : web_strieq(t, "submit") ? "Submit" : "";
        char shown[256];
        uint32_t color = s->color;
        if (!*v && !button) {
            const char *ph = dom_attr(n, "placeholder");
            if (ph) { v = ph; color = 0xFF757575u; }
        } else if (web_strieq(t, "password")) {
            int k = 0;
            for (const char *p = v; *p && k < 60; p++) if (((unsigned char)*p & 0xC0) != 0x80) { memcpy(shown + k, "\xE2\x80\xA2", 3); k += 3; }
            shown[k] = 0;
            v = shown;
        }
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (x0 + cw < P->cx1) P->cx1 = (int)(x0 + cw);
        float tw = font_width(f, v, strlen(v));
        float tx = button ? x0 + (cw - tw) / 2 : x0;
        // a long value shows its end, as when typing
        if (!button && tw > cw && n == P->d->focus) tx = x0 + cw - tw;
        font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, tx, (int)(base + 0.5f), v, strlen(v), color, 0);
        P->cx0 = sc[0]; P->cx1 = sc[2];
        return;
    }
    if (n->tag == T_select) {
        web_node_t *o = selected_option(n, NULL);
        char t[256] = "";
        if (o) dom_text_content(o, t, sizeof(t));
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (x0 + cw - 14 < P->cx1) P->cx1 = (int)(x0 + cw - 14);
        font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0, (int)(base + 0.5f), t, strlen(t), s->color, 0);
        P->cx0 = sc[0]; P->cx1 = sc[2];
        // the arrow
        float ax = x0 + cw - 10, ay = by + n->h / 2 - 2;
        for (int i = 0; i < 4; i++) fill(P, ax + i, ay + i, 8 - 2 * i, 1, s->color);
        return;
    }
    if (n->tag == T_textarea) {
        const char *v = web_control_value(P->d, n);
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (y0 > P->cy0) P->cy0 = (int)y0;
        if (x0 + cw < P->cx1) P->cx1 = (int)(x0 + cw);
        if (y0 + ch < P->cy1) P->cy1 = (int)(y0 + ch);
        float lh = s->line_height >= 0 ? s->line_height : -s->line_height * s->font_size;
        float y = y0 + font_ascent(f);
        const char *p = v;
        while (*p && y < y0 + ch + lh) {
            const char *e = strchr(p, '\n');
            int len = e ? (int)(e - p) : (int)strlen(p);
            font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0, (int)y, p, len, s->color, 0);
            y += lh;
            p += len + (e ? 1 : 0);
        }
        P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3];
        return;
    }
    if (n->tag == T_progress || n->tag == T_meter) {
        const char *v = dom_attr(n, "value"), *mx = dom_attr(n, "max");
        float k = v ? (float)atof(v) / (mx ? (float)atof(mx) : 1) : 0;
        if (k > 1) k = 1;
        if (k < 0) k = 0;
        fill_round(P, bx, by, n->w, n->h, 3, 0xFFDDDDDDu);
        fill_round(P, bx, by, n->w * k, n->h, 3, n->tag == T_meter ? 0xFF3CB371u : 0xFF0075FFu);
        return;
    }
    if (n->tag == T_iframe || n->tag == T_video || n->tag == T_object || n->tag == T_embed || n->tag == T_canvas) {
        if (n->tag != T_canvas) fill(P, x0, y0, cw, ch, 0xFFEEEEEEu);
        return;
    }
}

// ================================================================ boxes

static void paint_box(P_t *P, web_node_t *n, float bx, float by, int depth);

static int is_stacked(const web_node_t *c)
{
    return c->st && (c->st->position == P_RELATIVE || c->st->position == P_STICKY) && !(c->lflags & (LF_ABS | LF_FLOAT | LF_INLINE_BOX));
}

static void paint_children(P_t *P, web_node_t *n, web_node_t *parent, float bx, float by, int depth, int positioned)
{
    for (web_node_t *c = parent->first; c; c = c->next) {
        if (c->type != N_ELEM || !c->st || c->st->display == D_NONE) continue;
        if (c->lflags & LF_BOX) {
            if (c->lc != n || (c->lflags & (LF_ABS | LF_FLOAT | LF_INLINE_BOX))) continue;
            if (is_stacked(c) != positioned) continue;
            paint_box(P, c, bx + c->x, by + c->y, depth + 1);
        } else paint_children(P, n, c, bx, by, depth, positioned);    // rows, row groups
    }
}

// the background of an inline element behind its fragments on one line
static void paint_inline_bg(P_t *P, web_node_t *el, float x0, float x1, float y, float h, int open, int close)
{
    const style_t *s = el->st;
    float pt = s->padding[0].px + s->border_w[0], pb = s->padding[2].px + s->border_w[2];
    float top = y - pt, bot = y + h + pb;
    if (s->bg_color >> 24) fill_round(P, x0, top, x1 - x0, bot - top, s->radius, s->bg_color);
    if (s->border_w[0] > 0) fill(P, x0, top, x1 - x0, s->border_w[0], s->border_color[0]);
    if (s->border_w[2] > 0) fill(P, x0, bot - s->border_w[2], x1 - x0, s->border_w[2], s->border_color[2]);
    if (open && s->border_w[3] > 0) fill(P, x0, top, s->border_w[3], bot - top, s->border_color[3]);
    if (close && s->border_w[1] > 0) fill(P, x1 - s->border_w[1], top, s->border_w[1], bot - top, s->border_color[1]);
}

static void paint_frags(P_t *P, web_node_t *n, float bx, float by, int depth)
{
    web_doc_t *d = P->d;
    // backgrounds of inline elements, joined along each line
    web_node_t *bg = NULL;
    float bx0 = 0, bx1 = 0, by0 = 0, bh = 0;
    int bopen = 0, bclose = 0;
    for (int32_t i = n->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        if (f->kind == FR_MARKER || (f->kind == FR_BOX && f->flt)) continue;
        float fx = bx + f->x, fy = by + f->y;
        if (f->bg && bg == f->bg && fy == by0 && fx >= bx1 - 1 && fx - bx1 < 40) {
            bx1 = fx + f->w;
            if (f->kind == FR_SPACER && !f->open) bclose = 1;
            continue;
        }
        if (bg) paint_inline_bg(P, bg, bx0, bx1, by0, bh, bopen, bclose);
        bg = NULL;
        if (f->bg && f->bg->st && f->kind != FR_BOX) {
            bg = f->bg; bx0 = fx; bx1 = fx + f->w; by0 = fy; bh = f->h;
            bopen = f->kind == FR_SPACER && f->open;
            bclose = f->kind == FR_SPACER && !f->open;
        }
    }
    if (bg) paint_inline_bg(P, bg, bx0, bx1, by0, bh, bopen, bclose);
    for (int32_t i = n->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        float fx = bx + f->x, fy = by + f->y;
        if (f->kind == FR_BOX) {
            if (fy > P->cy1 + 2000 || fy + f->h < P->cy0 - 2000) continue;
            paint_box(P, f->node, bx + f->node->x, by + f->node->y, depth + 1);
            continue;
        }
        if (f->kind == FR_SPACER) continue;
        if (fy > P->cy1 || fy + f->h < P->cy0 || fx > P->cx1 || fx + f->w < P->cx0) continue;
        const style_t *s = f->st;
        if (!s || s->visibility) continue;
        draw_text(P, s, fx, fy + f->base, d->ltext + f->off, f->len, s->color);
    }
}

static int z_of(const web_node_t *n) { return n->st->z_auto ? 0 : n->st->z_index; }

static void paint_box(P_t *P, web_node_t *n, float bx, float by, int depth)
{
    web_doc_t *d = P->d;
    const style_t *s = n->st;
    if (!s || depth > 150 || s->display == D_NONE) return;
    if (s->opacity < 0.05f || (s->tr & TR_GONE)) return;
    bx += tr_dx(n);
    by += tr_dy(n);
    int visible = !s->visibility;
    if (visible && n != d->html && !(n == d->body && d->html->st && !(d->html->st->bg_color >> 24))) {
        // the root's background (or the body's, carried up to it) is the page's, painted by web_paint
        uint32_t bgc = s->bg_color;
        // a cell shows its row's (or row group's) background
        if (s->display == D_TABLE_CELL && !(bgc >> 24)) {
            for (web_node_t *p = n->parent; p && p->st && (p->st->display == D_TABLE_ROW || p->st->display == D_TABLE_ROW_GROUP ||
                                                            p->st->display == D_TABLE_HEADER_GROUP || p->st->display == D_TABLE_FOOTER_GROUP); p = p->parent)
                if (p->st->bg_color >> 24) { bgc = p->st->bg_color; break; }
        }
        if (s->masked) bgc = 0;
        if (bgc >> 24) fill_round(P, bx, by, n->w, n->h, s->radius, bgc);
        if (s->has_grad) fill_gradient(P, bx, by, n->w, n->h, s, s->radius);
        if (s->bg_image && !s->masked) {
            web_image_t *img = image_for(d, s->bg_image);
            if (img) draw_bg_image(P, s, img, bx, by, n->w, n->h);
        }
        draw_borders(P, s, bx, by, n->w, n->h);
    }
    if (n->lflags & LF_REPLACED) {
        if (!visible) return;
        if (n->tag == T_img) {
            float x0 = bx + s->border_w[3] + s->padding[3].px, y0 = by + s->border_w[0] + s->padding[0].px;
            float cw = n->w - s->border_w[1] - s->border_w[3] - s->padding[1].px - s->padding[3].px;
            float ch = n->h - s->border_w[0] - s->border_w[2] - s->padding[0].px - s->padding[2].px;
            if (n->img >= 0 && n->img < d->nres && d->res[n->img].img) draw_image(P, d->res[n->img].img, x0, y0, cw, ch);
            else if (n->img >= 0 && n->img < d->nres && d->res[n->img].state == RS_FAILED) {
                const char *alt = dom_attr(n, "alt");
                if (alt && *alt) {
                    font_t *f = font_of(s);
                    int sc2 = P->cx1;
                    if (x0 + cw < P->cx1) P->cx1 = (int)(x0 + cw);
                    font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0 + 2, (int)(y0 + font_ascent(f)), alt, strlen(alt), 0xFF555555u, 0);
                    P->cx1 = sc2;
                }
            }
        } else paint_control(P, n, bx, by);
        if (d->focus == n) {
            uint32_t c = 0xFF1A73E8u;
            fill(P, bx - 2, by - 2, n->w + 4, 2, c); fill(P, bx - 2, by + n->h, n->w + 4, 2, c);
            fill(P, bx - 2, by, 2, n->h, c); fill(P, bx + n->w, by, 2, n->h, c);
        }
        return;
    }
    int sc[4] = {P->cx0, P->cy0, P->cx1, P->cy1};
    if (s->overflow != OV_VISIBLE && n != d->html && n != d->body) {
        float x0 = bx + s->border_w[3], y0 = by + s->border_w[0];
        float x1 = bx + n->w - s->border_w[1], y1 = by + n->h - s->border_w[2];
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (y0 > P->cy0) P->cy0 = (int)y0;
        if (x1 < P->cx1) P->cx1 = (int)(x1 + 0.5f);
        if (y1 < P->cy1) P->cy1 = (int)(y1 + 0.5f);
        if (P->cx0 >= P->cx1 || P->cy0 >= P->cy1) { P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3]; return; }
    }
    paint_children(P, n, n, bx, by, depth, 0);
    // list markers
    for (int32_t i = n->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        if (f->kind == FR_MARKER && visible) draw_text(P, f->st, bx + f->x, by + f->y + f->base, d->ltext + f->off, f->len, f->st->color);
    }
    // floats, then the lines
    for (int32_t i = n->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        if (f->kind == FR_BOX && f->flt) paint_box(P, f->node, bx + f->node->x, by + f->node->y, depth + 1);
    }
    paint_frags(P, n, bx, by, depth);
    // positioned children, and then the absolutely positioned boxes by z-index
    paint_children(P, n, n, bx, by, depth, 1);
    if (n->abs_first) {
        web_node_t *list[64];
        int k = 0;
        for (web_node_t *a = n->abs_first; a && k < 64; a = a->abs_next) list[k++] = a;
        for (int i = 1; i < k; i++) for (int j = i; j > 0 && z_of(list[j - 1]) > z_of(list[j]); j--) { web_node_t *t = list[j]; list[j] = list[j - 1]; list[j - 1] = t; }
        for (int i = 0; i < k; i++) paint_box(P, list[i], bx + list[i]->x, by + list[i]->y, depth + 1);
    }
    P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3];
    // the focus ring of a focused box (links are drawn by web_paint)
    if (d->focus == n && (n->tag == T_button || n->tag == T_a)) {
        uint32_t c = 0xFF1A73E8u;
        fill(P, bx - 2, by - 2, n->w + 4, 2, c); fill(P, bx - 2, by + n->h, n->w + 4, 2, c);
        fill(P, bx - 2, by, 2, n->h, c); fill(P, bx + n->w, by, 2, n->h, c);
    }
}

void paint_doc(web_doc_t *d, uint16_t *fb, int stride, int x, int y, int w, int h, int sx, int sy)
{
    P_t P = {d, fb, stride, x, y, x + w, y + h, (float)(x - sx), (float)(y - sy)};
    fill(&P, x, y, w, h, 0xFF000000u | d->bg);
    if (!d->html || !d->laid) return;
    // the page's background picture
    const style_t *rs = d->html->st && (d->html->st->bg_image || d->html->st->has_grad) ? d->html->st :
                        d->body && d->body->st && (d->body->st->bg_image || d->body->st->has_grad) ? d->body->st : NULL;
    if (rs && rs->has_grad) fill_gradient(&P, P.ox, P.oy, (float)d->doc_w, (float)(d->doc_h > h + sy ? d->doc_h : h + sy), rs, 0);
    if (rs && rs->bg_image) {
        web_image_t *img = image_for(d, rs->bg_image);
        if (img) draw_bg_image(&P, rs, img, P.ox, P.oy, (float)(d->doc_w > w ? d->doc_w : w), (float)(d->doc_h > h + sy ? d->doc_h : h + sy));
    }
    paint_box(&P, d->html, P.ox + d->html->x, P.oy + d->html->y, 0);
    // a focused link: a ring around its text
    web_node_t *f = d->focus;
    if (f && f->tag == T_a) {
        int rx, ry, rw, rh;
        if (web_rect(d, f, &rx, &ry, &rw, &rh)) {
            uint32_t c = 0xFF1A73E8u;
            float fx = P.ox + rx, fy = P.oy + ry;
            fill(&P, fx - 2, fy - 1, rw + 4, 2, c); fill(&P, fx - 2, fy + rh - 1, rw + 4, 2, c);
            fill(&P, fx - 2, fy - 1, 2, rh + 2, c); fill(&P, fx + rw, fy - 1, 2, rh + 2, c);
        }
    }
}

void web_paint(web_doc_t *d, uint16_t *fb, int stride, int x, int y, int w, int h, int sx, int sy)
{
    if (d) paint_doc(d, fb, stride, x, y, w, h, sx, sy);
}

// ================================================================ hit testing

static web_node_t *hit_box(web_doc_t *d, web_node_t *n, float bx, float by, float x, float y, int depth)
{
    const style_t *s = n->st;
    if (!s || depth > 150 || s->display == D_NONE || s->opacity < 0.05f || (s->tr & TR_GONE)) return NULL;
    bx += tr_dx(n);
    by += tr_dy(n);
    int inside = x >= bx && x < bx + n->w && y >= by && y < by + n->h;
    if (s->overflow != OV_VISIBLE && n != d->html && n != d->body && !inside) return NULL;
    // the top-most first: positioned boxes, then lines, then blocks
    if (n->abs_first) {
        web_node_t *list[64];
        int k = 0;
        for (web_node_t *a = n->abs_first; a && k < 64; a = a->abs_next) list[k++] = a;
        for (int i = 1; i < k; i++) for (int j = i; j > 0 && z_of(list[j - 1]) > z_of(list[j]); j--) { web_node_t *t = list[j]; list[j] = list[j - 1]; list[j - 1] = t; }
        for (int i = k - 1; i >= 0; i--) { web_node_t *h = hit_box(d, list[i], bx + list[i]->x, by + list[i]->y, x, y, depth + 1); if (h) return h; }
    }
    web_node_t *found = NULL;
    for (int32_t i = n->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        if (f->kind == FR_BOX) {
            web_node_t *h = hit_box(d, f->node, bx + f->node->x, by + f->node->y, x, y, depth + 1);
            if (h) found = h;
            continue;
        }
        if (f->kind == FR_MARKER) continue;
        // a little slack around words, for fingers
        if (x >= bx + f->x - 1 && x < bx + f->x + f->w + 1 && y >= by + f->y - 2 && y < by + f->y + f->h + 2)
            found = f->node->type == N_TEXT ? f->node->parent : f->node;
    }
    if (found) return found;
    // children boxes, last on top
    web_node_t *best = NULL;
    for (web_node_t *c = n->first; c; c = dom_next(c, n)) {
        if (c->type != N_ELEM || !(c->lflags & LF_BOX) || c->lc != n || (c->lflags & (LF_ABS | LF_INLINE_BOX))) continue;
        if (c->lflags & LF_FLOAT) continue;
        web_node_t *h = hit_box(d, c, bx + c->x, by + c->y, x, y, depth + 1);
        if (h) best = h;
    }
    if (best) return best;
    return inside ? n : NULL;
}

web_node_t *web_hit(web_doc_t *d, int x, int y)
{
    if (!d || !d->html || !d->laid) return NULL;
    return hit_box(d, d->html, d->html->x, d->html->y, (float)x, (float)y, 0);
}

int web_link(web_doc_t *d, web_node_t *n, char *buf, int size)
{
    for (; n; n = n->parent) {
        if (n->type != N_ELEM) continue;
        if ((n->tag == T_a || n->tag == T_area) && dom_attr(n, "href")) {
            const char *h = dom_attr(n, "href");
            url_resolve(d->base ? d->base : d->url, h, buf, size);
            if (!buf[0]) {
                // javascript:, mailto: and the like are not followed
                snprintf(buf, size, "%s", h);
                return web_strnieq(h, "javascript:", 11) ? 0 : 2;
            }
            return 1;
        }
    }
    return 0;
}

// ================================================================ where an element is

static web_node_t *box_ancestor(web_node_t *n)
{
    for (web_node_t *p = n->parent; p; p = p->parent) if (p->type == N_ELEM && (p->lflags & LF_BOX)) return p;
    return NULL;
}

int web_rect(web_doc_t *d, web_node_t *n, int *rx, int *ry, int *rw, int *rh)
{
    if (!d || !n || !d->laid) return 0;
    if (n->lflags & LF_BOX) {
        float x, y;
        node_abs_pos(n, &x, &y);
        *rx = (int)x; *ry = (int)y; *rw = (int)(n->w + 0.5f); *rh = (int)(n->h + 0.5f);
        return 1;
    }
    // an inline element: the fragments of its text, in the box that holds its lines
    web_node_t *own = box_ancestor(n);
    if (!own) return 0;
    float ox, oy;
    node_abs_pos(own, &ox, &oy);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int32_t i = own->frag_first; i >= 0; i = d->frags[i].next) {
        frag_t *f = &d->frags[i];
        if (f->kind == FR_MARKER || !f->el || !dom_is_ancestor(n, f->el)) continue;
        if (f->x < x0) x0 = f->x;
        if (f->y < y0) y0 = f->y;
        if (f->x + f->w > x1) x1 = f->x + f->w;
        if (f->y + f->h > y1) y1 = f->y + f->h;
    }
    if (x1 < x0) return 0;
    *rx = (int)(ox + x0); *ry = (int)(oy + y0); *rw = (int)(x1 - x0 + 0.5f); *rh = (int)(y1 - y0 + 0.5f);
    return 1;
}

// ================================================================ focus

static int focusable(const web_node_t *n)
{
    if (n->type != N_ELEM || !n->st || n->st->display == D_NONE || n->st->visibility) return 0;
    if (n->tag == T_a) return dom_attr(n, "href") != NULL;
    if (n->tag == T_input) return !web_strieq(input_type(n), "hidden") && !dom_attr(n, "disabled");
    if (n->tag == T_select || n->tag == T_textarea || n->tag == T_button) return !dom_attr(n, "disabled");
    return 0;
}

web_node_t *web_focus(web_doc_t *d) { return d ? d->focus : NULL; }
void web_set_focus(web_doc_t *d, web_node_t *n) { if (d) d->focus = n; }

web_node_t *web_focus_next(web_doc_t *d, int dir, int top, int bottom)
{
    if (!d) return NULL;
    // the focusable elements that are drawn, in document order
    web_node_t *prev = NULL, *first_in = NULL, *last_in = NULL, *first = NULL, *last = NULL, *after = NULL;
    int seen_focus = 0, focus_in_band = 0;
    for (web_node_t *n = d->root; n; ) {
        if (n->type == N_ELEM && n->st && n->st->display == D_NONE) {
            // skip the subtree
            while (n && !n->next && n != d->root) n = n->parent;
            if (!n || n == d->root) break;
            n = n->next;
            continue;
        }
        if (focusable(n)) {
            int x, y, w, h;
            if (web_rect(d, n, &x, &y, &w, &h) && (w > 0 || h > 0)) {
                if (!first) first = n;
                last = n;
                int in = y + h > top && y < bottom;
                if (in && !first_in) first_in = n;
                if (in) last_in = n;
                if (n == d->focus) { seen_focus = 1; focus_in_band = in; if (dir < 0) { if (prev) return d->focus = prev, prev; } }
                else if (seen_focus && !after) after = n;
                prev = n;
            }
        }
        n = dom_next(n, d->root);
    }
    web_node_t *r;
    if (!d->focus || !seen_focus || !focus_in_band) r = dir > 0 ? first_in : last_in;
    else if (dir > 0) r = after ? after : first;
    else r = last;
    if (!r) r = dir > 0 ? first : last;
    d->focus = r;
    return r;
}

// ================================================================ form controls

int web_control(web_doc_t *d, web_node_t *n, web_node_t **ctl)
{
    (void)d;
    for (; n; n = n->parent) {
        if (n->type != N_ELEM) continue;
        if (n->tag == T_label) {
            // a label works its control
            const char *f = dom_attr(n, "for");
            web_node_t *c = NULL;
            if (f) for (web_node_t *x = d->root; x; x = dom_next(x, d->root)) if (x->id && !strcmp(x->id, f)) { c = x; break; }
            if (!c) for (web_node_t *x = n->first; x; x = dom_next(x, n)) if (x->type == N_ELEM && (x->tag == T_input || x->tag == T_select || x->tag == T_textarea)) { c = x; break; }
            if (c) return web_control(d, c, ctl);
            return WEB_CTL_NONE;
        }
        if (n->tag == T_input) {
            *ctl = n;
            const char *t = input_type(n);
            if (web_strieq(t, "checkbox")) return WEB_CTL_CHECK;
            if (web_strieq(t, "radio")) return WEB_CTL_RADIO;
            if (web_strieq(t, "submit") || web_strieq(t, "image")) return WEB_CTL_SUBMIT;
            if (web_strieq(t, "reset")) return WEB_CTL_RESET;
            if (web_strieq(t, "button")) return WEB_CTL_BUTTON;
            if (web_strieq(t, "hidden")) return WEB_CTL_NONE;
            if (web_strieq(t, "password")) return WEB_CTL_PASSWORD;
            return WEB_CTL_TEXT;
        }
        if (n->tag == T_button) {
            *ctl = n;
            const char *t = dom_attr(n, "type");
            return !t || web_strieq(t, "submit") ? WEB_CTL_SUBMIT : web_strieq(t, "reset") ? WEB_CTL_RESET : WEB_CTL_BUTTON;
        }
        if (n->tag == T_select) { *ctl = n; return WEB_CTL_SELECT; }
        if (n->tag == T_textarea) { *ctl = n; return WEB_CTL_TEXTAREA; }
        if (n->tag == T_a) return WEB_CTL_NONE;
    }
    return WEB_CTL_NONE;
}

void web_control_set(web_doc_t *d, web_node_t *n, const char *v)
{
    if (!d || !n) return;
    n->value = ar_strndup(&d->ar, v, strlen(v));
}

static web_node_t *form_of(web_doc_t *d, web_node_t *n)
{
    const char *f = dom_attr(n, "form");
    if (f) for (web_node_t *x = d->root; x; x = dom_next(x, d->root)) if (x->tag == T_form && x->id && !strcmp(x->id, f)) return x;
    for (web_node_t *p = n->parent; p; p = p->parent) if (p->type == N_ELEM && p->tag == T_form) return p;
    return NULL;
}

void web_control_click(web_doc_t *d, web_node_t *n)
{
    if (!d || !n) return;
    if (n->tag == T_input && web_strieq(input_type(n), "checkbox")) { n->checked = !is_checked(n); d->styled = 0; }
    else if (n->tag == T_input && web_strieq(input_type(n), "radio")) {
        const char *name = dom_attr(n, "name");
        web_node_t *form = form_of(d, n);
        web_node_t *root = form ? form : d->root;
        if (name)
            for (web_node_t *x = root; x; x = dom_next(x, root))
                if (x->tag == T_input && web_strieq(input_type(x), "radio") && dom_attr(x, "name") && !strcmp(dom_attr(x, "name"), name) && form_of(d, x) == form)
                    x->checked = 0;
        n->checked = 1;
        d->styled = 0;
    } else if (n->tag == T_select) {
        int idx, count = 0;
        selected_option(n, &idx);
        for (web_node_t *o = n->first; o; o = dom_next(o, n)) if (o->type == N_ELEM && o->tag == T_option) count++;
        if (count) n->selected = (int16_t)((idx + 1) % count);
    }
}

int web_select_options(web_doc_t *d, web_node_t *n, char *buf, int size)
{
    (void)d;
    int idx = -1, o = 0;
    if (!n || n->tag != T_select) return -1;
    selected_option(n, &idx);
    buf[0] = 0;
    for (web_node_t *x = n->first; x; x = dom_next(x, n)) {
        if (x->type != N_ELEM || x->tag != T_option) continue;
        char t[200];
        dom_text_content(x, t, sizeof(t));
        o += snprintf(buf + o, size > o ? size - o : 0, "%s\n", t);
        if (o >= size) { o = size - 1; break; }
    }
    return idx;
}

void web_select_set(web_doc_t *d, web_node_t *n, int index)
{
    (void)d;
    if (n && n->tag == T_select && index >= 0) n->selected = (int16_t)index;
}

static int enc_add(char **buf, int *len, int *cap, const char *s, int raw)
{
    for (; *s; s++) {
        char tmp[4];
        int k;
        unsigned char c = *s;
        if (raw || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '*') { tmp[0] = c; k = 1; }
        else if (c == ' ') { tmp[0] = '+'; k = 1; }
        else { snprintf(tmp, sizeof(tmp), "%%%02X", c); k = 3; }
        if (*len + k + 1 > *cap) {
            int nc = *cap * 2 + 64;
            char *nb = realloc(*buf, nc);
            if (!nb) return 0;
            *buf = nb;
            *cap = nc;
        }
        memcpy(*buf + *len, tmp, k);
        *len += k;
        (*buf)[*len] = 0;
    }
    return 1;
}

int web_form_submit(web_doc_t *d, web_node_t *ctl, char *url, int size, char **body, int *body_len)
{
    *body = NULL;
    *body_len = 0;
    if (!d || !ctl) return -1;
    web_node_t *form = form_of(d, ctl);
    if (!form) return -1;
    char *q = NULL;
    int len = 0, cap = 0;
    enc_add(&q, &len, &cap, "", 1);
    for (web_node_t *x = form; x; x = dom_next(x, form)) {
        if (x->type != N_ELEM) continue;
        if (x->tag != T_input && x->tag != T_select && x->tag != T_textarea && x->tag != T_button) continue;
        const char *name = dom_attr(x, "name");
        if (!name || !*name || dom_attr(x, "disabled")) continue;
        const char *v;
        if (x->tag == T_input) {
            const char *t = input_type(x);
            if ((web_strieq(t, "checkbox") || web_strieq(t, "radio")) && !is_checked(x)) continue;
            if ((web_strieq(t, "submit") || web_strieq(t, "image") || web_strieq(t, "button") || web_strieq(t, "reset")) && x != ctl) continue;
            if (web_strieq(t, "file")) continue;
            v = web_control_value(d, x);
            if ((web_strieq(t, "checkbox") || web_strieq(t, "radio")) && !dom_attr(x, "value")) v = "on";
        } else if (x->tag == T_button) {
            if (x != ctl) continue;
            v = dom_attr(x, "value") ? dom_attr(x, "value") : "";
        } else v = web_control_value(d, x);
        if (len) enc_add(&q, &len, &cap, "&", 1);
        enc_add(&q, &len, &cap, name, 0);
        enc_add(&q, &len, &cap, "=", 1);
        enc_add(&q, &len, &cap, v, 0);
    }
    const char *action = dom_attr(ctl, "formaction");
    if (!action) action = dom_attr(form, "action");
    char abs_[1024];
    url_resolve(d->base ? d->base : d->url, action && *action ? action : "", abs_, sizeof(abs_));
    if (!abs_[0]) snprintf(abs_, sizeof(abs_), "%s", d->url);
    const char *m = dom_attr(ctl, "formmethod");
    if (!m) m = dom_attr(form, "method");
    int post = m && web_strieq(m, "post");
    if (post) {
        snprintf(url, size, "%s", abs_);
        *body = q;
        *body_len = len;
        return WEB_POST;
    }
    char *qm = strchr(abs_, '?');
    if (qm) *qm = 0;
    snprintf(url, size, "%s?%s", abs_, q ? q : "");
    free(q);
    return WEB_GET;
}

int web_form_fields(web_doc_t *d, web_node_t *ctl)
{
    web_node_t *form = d && ctl ? form_of(d, ctl) : NULL;
    if (!form) return 0;
    int n = 0;
    for (web_node_t *x = form; x; x = dom_next(x, form)) {
        if (x->type != N_ELEM || x->tag != T_input || dom_attr(x, "disabled")) continue;
        web_node_t *c;
        int k = web_control(d, x, &c);
        if (k == WEB_CTL_TEXT || k == WEB_CTL_PASSWORD) n++;
    }
    return n;
}
