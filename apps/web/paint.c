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

// how much of the pixel centred at (px, py) a rectangle with rounded corners (radius r) covers, 0..1
static inline float round_cov(float px, float py, float x0, float y0, float x1, float y1, float r)
{
    if (r <= 0.5f) return 1;
    float cx = px < x0 + r ? x0 + r : px > x1 - r ? x1 - r : px;
    float cy = py < y0 + r ? y0 + r : py > y1 - r ? y1 - r : py;
    float dx = px - cx, dy = py - cy;
    if (dx == 0 && dy == 0) return 1;
    float c = r + 0.5f - sqrtf(dx * dx + dy * dy);
    return c < 0 ? 0 : c > 1 ? 1 : c;
}

static float glen(len_t l, float ref) { return l.px + l.pct * ref / 100; }

static uint32_t mix(uint32_t a, uint32_t b, float u)
{
    // a transparent end takes the other's colour, so the colour does not go dark as it fades
    if (!(a >> 24)) a = b & 0xFFFFFF;
    if (!(b >> 24)) b = a & 0xFFFFFF;
    uint32_t c = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        int ca = (a >> sh) & 255, cb = (b >> sh) & 255;
        c |= (uint32_t)(int)(ca + (cb - ca) * u + 0.5f) << sh;
    }
    return c;
}

// A gradient over a box (rounded by r): linear at any angle, radial, conic, repeating or not. Worked
// out per row (grad_row) into colours and coverage, which are then blended onto the page; big boxes
// (a colour wheel) are kept worked out, as painting them again is most of a page's painting time.
typedef struct {
    float fx, fy, fw, fh, r;
    int kind, repeating;
    float cx, cy, dx, dy, ilen, irx, iry, lo, span, scale, turn0;
    uint16_t c565[256];
    uint8_t a[256];
} gpaint_t;

static int grad_setup(gpaint_t *G, float fx, float fy, float fw, float fh, const grad_t *g, float r)
{
    if (!g || g->n < 2 || fw < 1 || fh < 1) return 0;
    if (r > fw / 2) r = fw / 2;
    if (r > fh / 2) r = fh / 2;
    G->fx = fx; G->fy = fy; G->fw = fw; G->fh = fh; G->r = r;
    G->kind = g->kind; G->repeating = g->repeating;
    // the gradient's geometry, and its length for the stops' positions
    float cx = fx + glen(g->cx, fw), cy = fy + glen(g->cy, fh), len = 1, dx = 0, dy = 0, rx = 1, ry = 1;
    if (g->kind == GR_LINEAR) {
        float a = g->angle * 0.01745329f;
        dx = w_sin(a); dy = -w_cos(a);
        len = fabsf(fw * dx) + fabsf(fh * dy);
        if (len < 1) len = 1;
        cx = fx + fw / 2; cy = fy + fh / 2;
    } else if (g->kind == GR_RADIAL) {
        float l = cx - fx, rt = fx + fw - cx, t = cy - fy, b = fy + fh - cy;
        float hx = g->size == GS_CLOSEST_SIDE || g->size == GS_CLOSEST_CORNER ? fminf_(l, rt) : fmaxf_(l, rt);
        float hy = g->size == GS_CLOSEST_SIDE || g->size == GS_CLOSEST_CORNER ? fminf_(t, b) : fmaxf_(t, b);
        if (g->circle) {
            float k = g->size == GS_CLOSEST_SIDE ? fminf_(hx, hy) : g->size == GS_FARTHEST_SIDE ? fmaxf_(hx, hy) : sqrtf(hx * hx + hy * hy);
            rx = ry = k;
        } else if (g->size == GS_CLOSEST_SIDE || g->size == GS_FARTHEST_SIDE) { rx = hx; ry = hy; }
        else { rx = hx * 1.41421f; ry = hy * 1.41421f; }
        if (rx < 0.5f) rx = 0.5f;
        if (ry < 0.5f) ry = 0.5f;
        len = rx;
    }
    // the stops along it (0..1), the ones with no place spread between their neighbours
    float pos[GRAD_STOPS];
    int n = g->n;
    for (int i = 0; i < n; i++) pos[i] = g->pos[i].kind == LK_AUTO ? -1e9f : glen(g->pos[i], g->kind == GR_CONIC ? 1 : len) / (g->kind == GR_CONIC ? 1 : len);
    if (g->kind == GR_CONIC) for (int i = 0; i < n; i++) if (pos[i] > -1e8f) pos[i] = g->pos[i].pct / 100;
    if (pos[0] < -1e8f) pos[0] = 0;
    if (pos[n - 1] < -1e8f) pos[n - 1] = 1;
    for (int i = 1; i < n; i++) if (pos[i] > -1e8f && pos[i] < pos[i - 1]) pos[i] = pos[i - 1];
    for (int i = 1; i < n - 1; i++) {
        if (pos[i] > -1e8f) continue;
        int j = i;
        while (pos[j] < -1e8f) j++;
        for (int k = i; k < j; k++) pos[k] = pos[i - 1] + (pos[j] - pos[i - 1]) * (k - i + 1) / (j - i + 1);
    }
    // its colours, in a table over [lo, hi]
    float lo = g->repeating ? pos[0] : fminf_(0, pos[0]), hi = g->repeating ? pos[n - 1] : fmaxf_(1, pos[n - 1]);
    if (hi - lo < 1e-4f) { lo = 0; hi = 1; }
    for (int i = 0, k = 0; i < 256; i++) {
        float t = lo + (hi - lo) * i / 255;
        uint32_t c;
        while (k < n - 1 && t > pos[k + 1]) k++;
        if (t <= pos[0]) c = g->col[0];
        else if (k >= n - 1) c = g->col[n - 1];
        else { float sp = pos[k + 1] - pos[k]; c = sp > 1e-6f ? mix(g->col[k], g->col[k + 1], (t - pos[k]) / sp) : g->col[k + 1]; }
        G->c565[i] = to565(c);
        G->a[i] = (uint8_t)(c >> 24);
    }
    G->cx = cx; G->cy = cy; G->dx = dx; G->dy = dy;
    G->ilen = 1 / len; G->irx = 1 / rx; G->iry = 1 / ry;
    G->lo = lo; G->span = hi - lo; G->scale = 255 / (hi - lo);
    G->turn0 = g->angle / 360;
    G->turn0 -= (float)(int)G->turn0;
    return 1;
}

// one row's pixels x0..x1 (frame coordinates): colours and how much they cover (255: all, else 0..254
// as blend() takes it)
static void grad_row(const gpaint_t *G, int y, int x0, int x1, uint16_t *col, uint8_t *cov)
{
    float py = y + 0.5f, fx = G->fx, fy = G->fy, fw = G->fw, fh = G->fh, r = G->r;
    memset(cov, 0, x1 - x0);
    // with rounded corners: the pixels of this row the box covers, and those it covers wholly
    int xa = x0, xb = x1;
    float in0 = -1e9f, in1 = 1e9f;
    if (r > 0.5f) {
        float ccy = py < fy + r ? fy + r : py > fy + fh - r ? fy + fh - r : py, ddy = fabsf(py - ccy);
        if (ddy >= r + 0.5f) return;
        float ho = sqrtf((r + 0.5f) * (r + 0.5f) - ddy * ddy);
        int oa = (int)web_floor(fx + r - ho), ob = (int)web_ceil(fx + fw - r + ho);
        if (oa > xa) xa = oa;
        if (ob < xb) xb = ob;
        if (ddy < r - 0.5f) {
            float hi_ = sqrtf((r - 0.5f) * (r - 0.5f) - ddy * ddy);
            in0 = fx + r - hi_ + 0.5f; in1 = fx + fw - r + hi_ - 0.5f;
        } else in0 = 1e9f, in1 = -1e9f;
    }
    float cx = G->cx, cy = G->cy, ry_ = (py - cy) * G->iry, ry2 = ry_ * ry_, ly = (py - cy) * G->dy;
    for (int x = xa; x < xb; x++) {
        float px = x + 0.5f, t;
        if (G->kind == GR_LINEAR) t = ((px - cx) * G->dx + ly) * G->ilen + 0.5f;
        else if (G->kind == GR_RADIAL) { float u = (px - cx) * G->irx; t = sqrtf(u * u + ry2); }
        else { t = w_turns(px - cx, cy - py) - G->turn0; if (t < 0) t += 1; else if (t >= 1) t -= 1; }
        if (G->repeating) { float q = (t - G->lo) / G->span; int k = (int)q; if (q < k) k--; t -= G->span * k; }
        int i = (int)((t - G->lo) * G->scale + 0.5f);
        i = i < 0 ? 0 : i > 255 ? 255 : i;
        int a = G->a[i];
        if (!a) continue;
        if (px < in0 || px > in1) {
            float c = round_cov(px, py, fx, fy, fx + fw, fy + fh, r);
            if (c <= 0) continue;
            a = (int)(c * (a + 1));
        } else a++;
        col[x - x0] = G->c565[i];
        cov[x - x0] = a >= 256 ? 255 : a > 254 ? 254 : (uint8_t)a;
    }
}

static void blend_row(uint16_t *row, const uint16_t *col, const uint8_t *cov, int n)
{
    for (int i = 0; i < n; i++) {
        int a = cov[i];
        if (!a) continue;
        row[i] = a == 255 ? col[i] : blend(row[i], col[i], a);
    }
}

// the big ones kept: the gradient, the box's size and where it falls within a pixel decide the picture
typedef struct {
    grad_t g;
    float sx, sy, fw, fh, r;        // (sx, sy: the box's place within a pixel)
    int w, h;
    uint16_t *col;
    uint8_t *cov;
    uint32_t used;
} gcache_t;
#define GCACHE_N 6
#define GCACHE_MIN (96 * 96)        // smaller boxes are painted each time
#define GCACHE_MAX (520 * 520)
static gcache_t s_gc[GCACHE_N];
static uint32_t s_gc_clock;

static gcache_t *gcache_get(const gpaint_t *G, const grad_t *g, int bx, int by, int w, int h)
{
    float sx = G->fx - bx, sy = G->fy - by;
    gcache_t *e = NULL, *old = &s_gc[0];
    for (int i = 0; i < GCACHE_N; i++) {
        gcache_t *x = &s_gc[i];
        if (x->col && x->w == w && x->h == h && x->sx == sx && x->sy == sy && x->fw == G->fw && x->fh == G->fh &&
            x->r == G->r && !memcmp(&x->g, g, sizeof(grad_t))) { e = x; break; }
        if (!x->col || x->used < old->used) old = x;
    }
    if (!e) {
        e = old;
        free(e->col);
        free(e->cov);
        e->col = malloc((size_t)w * h * 2);
        e->cov = malloc((size_t)w * h);
        if (!e->col || !e->cov) { free(e->col); free(e->cov); e->col = NULL; e->cov = NULL; return NULL; }
        memcpy(&e->g, g, sizeof(grad_t));
        e->sx = sx; e->sy = sy; e->fw = G->fw; e->fh = G->fh; e->r = G->r; e->w = w; e->h = h;
        // worked out with the box at (sx, sy): the same pixels wherever it is moved by whole pixels
        gpaint_t at = *G;
        at.cx -= bx; at.cy -= by; at.fx = sx; at.fy = sy;
        for (int y = 0; y < h; y++) grad_row(&at, y, 0, w, e->col + (size_t)y * w, e->cov + (size_t)y * w);
    }
    e->used = ++s_gc_clock;
    return e;
}

static void fill_gradient(P_t *P, float fx, float fy, float fw, float fh, const grad_t *g, float r)
{
    gpaint_t G;
    if (!grad_setup(&G, fx, fy, fw, fh, g, r)) return;
    int bx = (int)web_floor(fx + 0.5f), by = (int)web_floor(fy + 0.5f);
    int bw = (int)web_floor(fx + fw + 0.5f) - bx, bh = (int)web_floor(fy + fh + 0.5f) - by;
    int x0 = bx, y0 = by, x1 = bx + bw, y1 = by + bh;
    if (x0 < P->cx0) x0 = P->cx0;
    if (y0 < P->cy0) y0 = P->cy0;
    if (x1 > P->cx1) x1 = P->cx1;
    if (y1 > P->cy1) y1 = P->cy1;
    if (x0 >= x1 || y0 >= y1) return;
    if (bw > 0 && bh > 0 && bw * bh >= GCACHE_MIN && bw * bh <= GCACHE_MAX) {
        gcache_t *e = gcache_get(&G, g, bx, by, bw, bh);
        if (e) {
            for (int y = y0; y < y1; y++) {
                size_t o = (size_t)(y - by) * e->w + (x0 - bx);
                blend_row(P->fb + y * P->stride + x0, e->col + o, e->cov + o, x1 - x0);
            }
            return;
        }
    }
    uint16_t col[256];
    uint8_t cov[256];
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x += 256) {
            int n = x1 - x > 256 ? 256 : x1 - x;
            grad_row(&G, y, x, x + n, col, cov);
            blend_row(P->fb + y * P->stride + x, col, cov, n);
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

// where a range slider's value is between its min and max, 0..1
static float range_pos(const web_node_t *n)
{
    const char *v = dom_attr(n, "value"), *mn = dom_attr(n, "min"), *mx = dom_attr(n, "max");
    float lo = mn ? (float)atof(mn) : 0, hi = mx ? (float)atof(mx) : 100, val = n->value ? (float)atof(n->value) : v ? (float)atof(v) : (lo + hi) / 2;
    float k = hi > lo ? (val - lo) / (hi - lo) : 0;
    return k < 0 ? 0 : k > 1 ? 1 : k;
}

// ---------------------------------------------------------------- text fields

static float field_lh(const style_t *s) { return s->line_height >= 0 ? s->line_height : -s->line_height * s->font_size; }

// what a field shows: its text, or bullets for a password (one per character); *map: the caret's byte
// offset in it for the value's offset 'caret'
static const char *field_shown(const web_node_t *n, const char *v, char *buf, int size, int caret, int *map)
{
    if (n->tag != T_input || !web_strieq(input_type(n), "password")) { *map = caret; return v; }
    int k = 0, m = 0;
    for (int i = 0; v[i] && k < size - 4; i++) {
        if (i == caret) m = k;
        if (((unsigned char)v[i] & 0xC0) != 0x80) { memcpy(buf + k, "\xE2\x80\xA2", 3); k += 3; }
    }
    if (caret >= (int)strlen(v)) m = k;
    buf[k] = 0;
    *map = m;
    return buf;
}

// a text field or text area: its text, scrolled to show the caret when it has the focus
static void paint_field(P_t *P, web_node_t *n, float x0, float y0, float cw, float ch)
{
    web_doc_t *d = P->d;
    const style_t *s = n->st;
    font_t *f = font_of(s);
    int sc[4] = {P->cx0, P->cy0, P->cx1, P->cy1};
    if (x0 > P->cx0) P->cx0 = (int)x0;
    if (y0 > P->cy0) P->cy0 = (int)y0;
    if (x0 + cw < P->cx1) P->cx1 = (int)(x0 + cw + 0.5f);
    if (y0 + ch < P->cy1) P->cy1 = (int)(y0 + ch + 0.5f);
    int editing = d->focus == n && dom_text_field(n);
    const char *v = web_control_value(d, n);
    uint32_t color = s->color;
    float asc = font_ascent(f), desc = font_descent(f);
    if (!*v) {
        const char *ph = dom_attr(n, "placeholder");
        if (ph && *ph) {
            float y = n->tag == T_textarea ? y0 + asc : y0 + (ch - asc - desc) / 2 + asc;
            font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0, (int)(y + 0.5f), ph, strlen(ph), 0xFF757575u, 0);
        }
        if (editing) fill(P, x0, n->tag == T_textarea ? y0 : y0 + (ch - asc - desc) / 2, 1, asc + desc, color);
        P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3];
        return;
    }
    char buf[800];
    int caret = d->caret > (int)strlen(v) ? (int)strlen(v) : d->caret, cm;
    const char *t = field_shown(n, v, buf, sizeof(buf), caret, &cm);
    uint32_t sel_bg = 0xFF3390FFu;
    if (n->tag != T_textarea) {
        float tw = font_width(f, t, strlen(t)), base = y0 + (ch - asc - desc) / 2 + asc, scroll = 0;
        if (editing) {
            float cx = font_width(f, t, cm);
            scroll = d->ed_scroll;
            if (cx - scroll > cw - 1) scroll = cx - (cw - 1);
            if (cx - scroll < 0) scroll = cx;
            if (tw > cw && tw - scroll < cw - 1) scroll = tw - (cw - 1);
            if (tw <= cw - 1) scroll = 0;
            d->ed_scroll = scroll;
            if (d->sel_all) { fill(P, x0 - scroll, base - asc, tw, asc + desc, sel_bg); color = 0xFFFFFFFFu; }
        }
        font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0 - scroll, (int)(base + 0.5f), t, strlen(t), color, 0);
        if (editing && !d->sel_all) fill(P, x0 - scroll + font_width(f, t, cm), base - asc, 1, asc + desc, s->color);
    } else {
        float lh = field_lh(s), scroll = 0;
        if (editing) {
            // the caret's line
            int line = 0;
            for (int i = 0; i < caret; i++) line += v[i] == '\n';
            scroll = d->ed_scroll;
            if (line * lh - scroll < 0) scroll = line * lh;
            if ((line + 1) * lh - scroll > ch) scroll = (line + 1) * lh - ch;
            if (scroll < 0) scroll = 0;
            d->ed_scroll = scroll;
        }
        float y = y0 + asc - scroll;
        const char *p = t;
        while (*p && y < y0 + ch + lh) {
            const char *e = strchr(p, '\n');
            int len = e ? (int)(e - p) : (int)strlen(p);
            if (y > y0 - lh) {
                if (editing && d->sel_all) fill(P, x0, y - asc, font_width(f, p, len) + 3, lh, sel_bg);
                font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0, (int)y, p, len, editing && d->sel_all ? 0xFFFFFFFFu : color, 0);
            }
            if (editing && !d->sel_all && cm >= p - t && cm <= p - t + len)
                fill(P, x0 + font_width(f, p, cm - (int)(p - t)), y - asc, 1, asc + desc, s->color);
            y += lh;
            if (!e) break;
            p = e + 1;
            if (!*p && editing && !d->sel_all && cm == p - t) fill(P, x0, y - asc, 1, asc + desc, s->color);   // after a last line break
        }
    }
    P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3];
}

int field_caret_at(web_doc_t *d, web_node_t *n, float x, float y)
{
    int rx, ry, rw, rh;
    const style_t *s = n->st;
    if (!s || !web_rect(d, n, &rx, &ry, &rw, &rh)) return 0;
    float x0 = rx + s->border_w[3] + s->padding[3].px, y0 = ry + s->border_w[0] + s->padding[0].px;
    font_t *f = font_of(s);
    const char *v = web_control_value(d, n);
    float scroll = d->focus == n ? d->ed_scroll : 0;
    const char *line = v;
    if (n->tag == T_textarea) {
        int want = (int)((y - y0 + scroll) / field_lh(s));
        for (int i = 0; i < want; i++) { const char *e = strchr(line, '\n'); if (!e) break; line = e + 1; }
    }
    const char *end = strchr(line, '\n');
    int len = end && n->tag == T_textarea ? (int)(end - line) : (int)strlen(line);
    float rel = x - x0 + (n->tag == T_textarea ? 0 : scroll);
    int pw = n->tag == T_input && web_strieq(input_type(n), "password");
    float acc = 0;
    int i = 0;
    while (i < len) {
        int j = i + 1;
        while (j < len && ((unsigned char)line[j] & 0xC0) == 0x80) j++;
        float cwid = pw ? font_width(f, "\xE2\x80\xA2", 3) : font_width(f, line + i, j - i);
        if (acc + cwid / 2 > rel) break;
        acc += cwid;
        i = j;
    }
    return (int)(line - v) + i;
}

// ---------------------------------------------------------------- an open list

int popup_geom(web_doc_t *d, float *x, float *y, float *w, float *h, float *ih, int *first, int *shown)
{
    web_node_t *sel = d->popup;
    int rx, ry, rw, rh;
    if (!sel || !sel->st || !d->popup_n || !web_rect(d, sel, &rx, &ry, &rw, &rh)) return 0;
    font_t *f = font_of(sel->st);
    *ih = web_floor(font_ascent(f) + font_descent(f) + 6);
    float wide = (float)rw;
    for (web_node_t *o = sel->first; o; o = dom_next(o, sel)) {
        if (o->type != N_ELEM || o->tag != T_option) continue;
        char t[160];
        dom_text_content(o, t, sizeof(t));
        float tw = font_width(f, t, strlen(t)) + 16;
        if (tw > wide) wide = tw;
    }
    int vh = d->lay_h > 0 ? d->lay_h : 600, vw = d->lay_w > 0 ? d->lay_w : 800;
    float top = (float)d->view_y, bot = (float)(d->view_y + vh);
    float below = bot - (ry + rh) - 2, above = ry - top - 2;
    int n = d->popup_n < 12 ? d->popup_n : 12;
    if (n * *ih + 4 > below && above > below) {
        int fit = (int)((above - 4) / *ih);
        if (n > fit) n = fit;
        if (n < 1) n = 1;
        *y = ry - n * *ih - 4;
    } else {
        int fit = (int)((below - 4) / *ih);
        if (n > fit) n = fit;
        if (n < 1) n = 1;
        *y = (float)(ry + rh);
    }
    *x = (float)rx;
    if (wide > vw - 4) wide = (float)(vw - 4);
    if (*x + wide > d->view_x + vw - 2) *x = d->view_x + vw - 2 - wide;
    if (*x < d->view_x + 2) *x = (float)(d->view_x + 2);
    *w = wide;
    *h = n * *ih + 4;
    if (d->popup_top > d->popup_n - n) d->popup_top = d->popup_n - n;
    if (d->popup_top < 0) d->popup_top = 0;
    *first = d->popup_top;
    *shown = n;
    return 1;
}

static void paint_popup(P_t *P)
{
    web_doc_t *d = P->d;
    float x, y, w, h, ih;
    int first, shown;
    if (!popup_geom(d, &x, &y, &w, &h, &ih, &first, &shown)) return;
    x += P->ox; y += P->oy;
    fill(P, x + 2, y + 2, w, h, 0x40000000u);            // a shadow
    fill(P, x, y, w, h, 0xFF767676u);
    fill(P, x + 1, y + 1, w - 2, h - 2, 0xFFFFFFFFu);
    font_t *f = font_of(d->popup->st);
    int i = 0;
    int sc[4] = {P->cx0, P->cy0, P->cx1, P->cy1};
    if (x + 1 > P->cx0) P->cx0 = (int)(x + 1);
    if (x + w - 1 < P->cx1) P->cx1 = (int)(x + w - 1);
    char tmp[4];
    int chosen = web_select_options(d, d->popup, tmp, sizeof(tmp));
    for (web_node_t *o = d->popup->first; o; o = dom_next(o, d->popup)) {
        if (o->type != N_ELEM || o->tag != T_option) continue;
        if (i >= first && i < first + shown) {
            float iy = y + 2 + (i - first) * ih;
            uint32_t c = dom_attr(o, "disabled") ? 0xFF999999u : 0xFF000000u;
            if (i == d->popup_hover) { fill(P, x + 1, iy, w - 2, ih, 0xFF1A73E8u); c = 0xFFFFFFFFu; }
            else if (i == chosen) fill(P, x + 1, iy, w - 2, ih, 0xFFE3ECFAu);
            char t[160];
            dom_text_content(o, t, sizeof(t));
            font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x + 6, (int)(iy + 3 + font_ascent(f) + 0.5f), t, strlen(t), c, 0);
        }
        i++;
    }
    P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3];
    if (d->popup_n > shown) {           // where the list is scrolled to
        float th = (h - 4) * shown / d->popup_n, ty = y + 2 + (h - 4 - th) * first / (d->popup_n - shown);
        fill_round(P, x + w - 6, ty, 4, th, 2, 0x80808080u);
    }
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
            float k = range_pos(n);
            const style_t *th = n->st_thumb;
            if (s->appearance_none && th) {
                // the page's own thumb (its track is the page's too: the input's background, or boxes under it)
                float tw = th->width.kind == LK_LEN ? th->width.px : 16, thh = th->height.kind == LK_LEN ? th->height.px : 16;
                if (th->box_sizing != 1) { tw += th->border_w[1] + th->border_w[3]; thh += th->border_w[0] + th->border_w[2]; }
                float tx = x0 + k * (cw - tw), ty = y0 + (ch - thh) / 2;
                float r = th->radius > tw / 2 ? tw / 2 : th->radius;
                if (th->border_w[0] > 0 && (th->border_color[0] >> 24)) {
                    fill_round(P, tx, ty, tw, thh, r, th->border_color[0]);
                    float b = th->border_w[0];
                    fill_round(P, tx + b, ty + b, tw - 2 * b, thh - 2 * b, r - b, th->bg_color >> 24 ? th->bg_color : 0xFFFFFFFFu);
                } else fill_round(P, tx, ty, tw, thh, r, th->bg_color >> 24 ? th->bg_color : 0xFFDDDDDDu);
                return;
            }
            if (!s->appearance_none) fill_round(P, x0, y0 + ch / 2 - 2, cw, 4, 2, 0xFFCCCCCCu);
            fill_round(P, x0 + k * (cw - 14), y0 + ch / 2 - 7, 14, 14, 7, 0xFF0075FFu);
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
        if (!button) { paint_field(P, n, x0, y0, cw, ch); return; }
        const char *v = web_control_value(P->d, n);
        if (!dom_attr(n, "value")) v = web_strieq(t, "reset") ? "Reset" : web_strieq(t, "submit") ? "Submit" : "";
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (x0 + cw < P->cx1) P->cx1 = (int)(x0 + cw);
        float tw = font_width(f, v, strlen(v));
        font_draw(f, P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1, x0 + (cw - tw) / 2, (int)(base + 0.5f), v, strlen(v), s->color, 0);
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
    if (n->tag == T_textarea) { paint_field(P, n, x0, y0, cw, ch); return; }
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
        // (glyphs can reach a little past their fragment: a part of the page painted alone must match)
        if (fy > P->cy1 + 4 || fy + f->h < P->cy0 - 4 || fx > P->cx1 + 6 || fx + f->w < P->cx0 - 6) continue;
        const style_t *s = f->st;
        if (!s || s->visibility) continue;
        draw_text(P, s, fx, fy + f->base, d->ltext + f->off, f->len, s->color);
    }
}

static int z_of(const web_node_t *n) { return n->st->z_auto ? 0 : n->st->z_index; }

// a scroll box whose content is larger than it is: thin bars at its edges showing where it is scrolled to
static void scroll_bars(P_t *P, const web_node_t *n, float bx, float by)
{
    const style_t *s = n->st;
    float iw = n->w - s->border_w[1] - s->border_w[3], ih = n->h - s->border_w[0] - s->border_w[2];
    float x0 = bx + s->border_w[3], y0 = by + s->border_w[0];
    float cw = n->scw - s->border_w[1] - s->border_w[3], ch = n->sch - s->border_w[0] - s->border_w[2];
    uint32_t c = 0x80808080u;
    if ((s->ov_scroll & 2) && ch > ih + 1 && ih > 12) {
        float th = ih * ih / ch, ty = y0 + n->sy * (ih - (th < 10 ? 10 : th)) / (ch - ih);
        fill_round(P, x0 + iw - 5, ty, 4, th < 10 ? 10 : th, 2, c);
    }
    if ((s->ov_scroll & 1) && cw > iw + 1 && iw > 12) {
        float tw = iw * iw / cw, tx = x0 + n->sx * (iw - (tw < 10 ? 10 : tw)) / (cw - iw);
        fill_round(P, tx, y0 + ih - 5, tw < 10 ? 10 : tw, 4, 2, c);
    }
}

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
        if (s->has_grad) fill_gradient(P, bx, by, n->w, n->h, s->grad, s->radius);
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
        } else if (n->tag == T_svg) {
            canvas_t cv = {P->fb, P->stride, P->cx0, P->cy0, P->cx1, P->cy1};
            svg_paint(d, n, &cv, bx + s->border_w[3] + s->padding[3].px, by + s->border_w[0] + s->padding[0].px,
                      n->w - s->border_w[1] - s->border_w[3] - s->padding[1].px - s->padding[3].px,
                      n->h - s->border_w[0] - s->border_w[2] - s->padding[0].px - s->padding[2].px);
        } else paint_control(P, n, bx, by);
        if (d->focus == n) {
            uint32_t c = 0xFF1A73E8u;
            fill(P, bx - 2, by - 2, n->w + 4, 2, c); fill(P, bx - 2, by + n->h, n->w + 4, 2, c);
            fill(P, bx - 2, by, 2, n->h, c); fill(P, bx + n->w, by, 2, n->h, c);
        }
        return;
    }
    int sc[4] = {P->cx0, P->cy0, P->cx1, P->cy1};
    float ox = bx, oy = by;     // the border box; bx, by become where what it holds goes (scrolled)
    if (s->overflow != OV_VISIBLE && n != d->html && n != d->body) {
        float x0 = bx + s->border_w[3], y0 = by + s->border_w[0];
        float x1 = bx + n->w - s->border_w[1], y1 = by + n->h - s->border_w[2];
        if (x0 > P->cx0) P->cx0 = (int)x0;
        if (y0 > P->cy0) P->cy0 = (int)y0;
        if (x1 < P->cx1) P->cx1 = (int)(x1 + 0.5f);
        if (y1 < P->cy1) P->cy1 = (int)(y1 + 0.5f);
        if (P->cx0 >= P->cx1 || P->cy0 >= P->cy1) { P->cx0 = sc[0]; P->cy0 = sc[1]; P->cx1 = sc[2]; P->cy1 = sc[3]; return; }
        if (n->lflags & LF_SCROLL) { bx -= n->sx; by -= n->sy; }
    }
    // the positioned boxes it contains, by z-index: those below zero go under everything else
    web_node_t *list[64];
    int k = 0, kneg = 0;
    for (web_node_t *a = n->abs_first; a && k < 64; a = a->abs_next) list[k++] = a;
    for (int i = 1; i < k; i++) for (int j = i; j > 0 && z_of(list[j - 1]) > z_of(list[j]); j--) { web_node_t *t = list[j]; list[j] = list[j - 1]; list[j - 1] = t; }
    while (kneg < k && z_of(list[kneg]) < 0) { paint_box(P, list[kneg], bx + list[kneg]->x, by + list[kneg]->y, depth + 1); kneg++; }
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
    for (int i = kneg; i < k; i++) paint_box(P, list[i], bx + list[i]->x, by + list[i]->y, depth + 1);
    if ((n->lflags & LF_SCROLL) && s->ov_scroll) scroll_bars(P, n, ox, oy);
    bx = ox; by = oy;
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
    // (sized by the view, not by the part being painted: a part painted alone matches the rest)
    float pw = (float)(d->doc_w > d->lay_w ? d->doc_w : d->lay_w), ph = (float)(d->doc_h > d->lay_h ? d->doc_h : d->lay_h);
    if (rs && rs->has_grad) fill_gradient(&P, P.ox, P.oy, (float)d->doc_w, ph, rs->grad, 0);
    if (rs && rs->bg_image) {
        web_image_t *img = image_for(d, rs->bg_image);
        if (img) draw_bg_image(&P, rs, img, P.ox, P.oy, pw, ph);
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
    if (d->popup) paint_popup(&P);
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
    float ox = bx, oy = by;
    if (n->lflags & LF_SCROLL) { bx -= n->sx; by -= n->sy; }
    // the top-most first: positioned boxes, then lines, then blocks, then boxes below zero
    web_node_t *list[64];
    int k = 0, kneg = 0;
    for (web_node_t *a = n->abs_first; a && k < 64; a = a->abs_next) list[k++] = a;
    for (int i = 1; i < k; i++) for (int j = i; j > 0 && z_of(list[j - 1]) > z_of(list[j]); j--) { web_node_t *t = list[j]; list[j] = list[j - 1]; list[j - 1] = t; }
    while (kneg < k && z_of(list[kneg]) < 0) kneg++;
    for (int i = k - 1; i >= kneg; i--) { web_node_t *h = hit_box(d, list[i], bx + list[i]->x, by + list[i]->y, x, y, depth + 1); if (h) return h; }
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
        if (x >= bx + f->x - 1 && x < bx + f->x + f->w + 1 && y >= by + f->y - 2 && y < by + f->y + f->h + 2) {
            web_node_t *el = f->node->type == N_TEXT ? f->node->parent : f->node;
            if (!(el->st && el->st->no_pointer)) found = el;
        }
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
    for (int i = kneg - 1; i >= 0; i--) { web_node_t *h = hit_box(d, list[i], bx + list[i]->x, by + list[i]->y, x, y, depth + 1); if (h) return h; }
    (void)ox; (void)oy;
    return inside && !s->no_pointer ? n : NULL;
}

// ================================================================ scroll boxes

static int can_scroll(const web_node_t *n, int axis)    // axis 1 sideways, 2 down
{
    if (!(n->lflags & LF_SCROLL) || !n->st || !(n->st->ov_scroll & axis)) return 0;
    return axis == 1 ? n->scw > n->w + 0.5f : n->sch > n->h + 0.5f;
}

int web_scroll_box(web_doc_t *d, int x, int y, int dx, int dy)
{
    if (!d || !d->laid || (!dx && !dy)) return 0;
    for (web_node_t *n = web_hit(d, x, y); n; n = n->parent) {
        if (n->type != N_ELEM || !(n->lflags & LF_SCROLL)) continue;
        float nx = n->sx, ny = n->sy;
        if (dx && can_scroll(n, 1)) { nx += dx; if (nx > n->scw - n->w) nx = n->scw - n->w; if (nx < 0) nx = 0; }
        if (dy && can_scroll(n, 2)) { ny += dy; if (ny > n->sch - n->h) ny = n->sch - n->h; if (ny < 0) ny = 0; }
        if (nx != n->sx || ny != n->sy) { n->sx = nx; n->sy = ny; dmg_node(d, n); return 1; }
    }
    return 0;
}

int web_damage(web_doc_t *d, int *x, int *y, int *w, int *h)
{
    if (!d) return 0;
    int part = !d->dmg_full;
    *x = *y = *w = *h = 0;
    if (part && d->dmg[2] > d->dmg[0]) {
        *x = (int)web_floor(d->dmg[0]);
        *y = (int)web_floor(d->dmg[1]);
        *w = (int)web_ceil(d->dmg[2]) - *x;
        *h = (int)web_ceil(d->dmg[3]) - *y;
    }
    d->dmg_full = 0;
    d->dmg[0] = d->dmg[1] = d->dmg[2] = d->dmg[3] = 0;
    return part;
}

void dom_scroll_into_view(web_doc_t *d, web_node_t *n, int block)
{
    for (web_node_t *p = n->parent; p; p = p->parent) {
        if (p->type != N_ELEM || !(p->lflags & LF_SCROLL) || !p->st) continue;
        int x, y, w, h;
        if (!web_rect(d, n, &x, &y, &w, &h)) return;
        float px, py;
        node_abs_pos(p, &px, &py);
        float ih = p->h - p->st->border_w[0] - p->st->border_w[2];
        float rel = y - (py + p->st->border_w[0]), want = 0;
        if (block == 1) want = (ih - h) / 2;
        else if (block == 2) want = ih - h;
        else if (block == 3) { if (rel >= 0 && rel + h <= ih) continue; want = rel < 0 ? 0 : ih - h; }
        float ny = p->sy + rel - want, top = p->sch - p->h;
        if (ny > top) ny = top;
        if (ny < 0) ny = 0;
        p->sy = ny;
    }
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
                if (n == d->focus) { seen_focus = 1; focus_in_band = in; if (dir < 0) { if (prev) { web_set_focus(d, prev); return prev; } } }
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
    web_set_focus(d, r);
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
            if (web_strieq(t, "button") || web_strieq(t, "color") || web_strieq(t, "file")) return WEB_CTL_BUTTON;
            if (web_strieq(t, "range")) return WEB_CTL_RANGE;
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
    if (n->tag == T_input && web_strieq(input_type(n), "checkbox")) { n->checked = !is_checked(n); dom_restyle_paint(d, n); }
    else if (n->tag == T_input && web_strieq(input_type(n), "radio")) {
        const char *name = dom_attr(n, "name");
        web_node_t *form = form_of(d, n);
        web_node_t *root = form ? form : d->root;
        if (name)
            for (web_node_t *x = root; x; x = dom_next(x, root))
                if (x->tag == T_input && web_strieq(input_type(x), "radio") && dom_attr(x, "name") && !strcmp(dom_attr(x, "name"), name) && form_of(d, x) == form)
                    if (x->checked != 0) { x->checked = 0; dom_restyle_paint(d, x); }
        n->checked = 1;
        dom_restyle_paint(d, n);
    } else if (n->tag == T_select) {
        int idx, count = 0;
        selected_option(n, &idx);
        for (web_node_t *o = n->first; o; o = dom_next(o, n)) if (o->type == N_ELEM && o->tag == T_option) count++;
        if (count) n->selected = (int16_t)((idx + 1) % count);
        dom_restyle(d, n);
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
