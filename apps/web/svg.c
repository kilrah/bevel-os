// SVG pictures: the <svg> elements of a page, and SVG files used as images. Shapes (rect, circle,
// ellipse, line, polyline, polygon, path with curves and arcs), fills and strokes with their opacity,
// transforms, nested <svg>, <use> of other parts (symbols too), and CSS fill and stroke. Not done:
// text, clip paths, masks, filters, patterns; a gradient fill uses one of its colours.
#include <math.h>
#include <stdio.h>
#include "web_int.h"

static float w_hypot(float x, float y) { return sqrtf(x * x + y * y); }
static float w_atan2(float y, float x) { return (float)atan2(y, x); }

typedef struct { float a, b, c, d, e, f; } mat_t;      // x' = a x + c y + e, y' = b x + d y + f

static mat_t mat_mul(mat_t m, mat_t n)                  // m then n... applied as m * n (n first)
{
    mat_t r = {m.a * n.a + m.c * n.b, m.b * n.a + m.d * n.b, m.a * n.c + m.c * n.d, m.b * n.c + m.d * n.d,
               m.a * n.e + m.c * n.f + m.e, m.b * n.e + m.d * n.f + m.f};
    return r;
}

static float mat_scale(const mat_t *m) { float k = fabsf(m->a * m->d - m->b * m->c); return k > 0 ? sqrtf(k) : 1; }

// ================================================================ paths (in frame pixels)

typedef struct {
    float *xy; int n, cap;          // points
    int *st; uint8_t *closed; int ns, cs;   // where each subpath starts, and whether it is closed
    mat_t m;                        // what points go through as they are added
    float cx, cy, sx, sy;           // the pen and the subpath's start (user units)
} path_t;

static void path_free(path_t *p) { free(p->xy); free(p->st); free(p->closed); memset(p, 0, sizeof(*p)); }

static void sub_new(path_t *p)
{
    if (p->ns && p->st[p->ns - 1] == p->n) return;     // an empty one is reused
    if (p->ns == p->cs) {
        int nc = p->cs ? p->cs * 2 : 8;
        int *s = realloc(p->st, nc * sizeof(int));
        if (!s) return;
        p->st = s;
        uint8_t *c = realloc(p->closed, nc);
        if (!c) return;
        p->closed = c;
        p->cs = nc;
    }
    p->st[p->ns] = p->n;
    p->closed[p->ns++] = 0;
}

static void pt_raw(path_t *p, float x, float y)
{
    if (!p->ns) sub_new(p);
    if (p->n == p->cap) {
        int nc = p->cap ? p->cap * 2 : 64;
        if (nc > 1 << 20) return;
        float *a = realloc(p->xy, nc * 2 * sizeof(float));
        if (!a) return;
        p->xy = a;
        p->cap = nc;
    }
    p->xy[p->n * 2] = x;
    p->xy[p->n * 2 + 1] = y;
    p->n++;
}

static void pt_add(path_t *p, float x, float y)     // user units, through the matrix
{
    const mat_t *m = &p->m;
    pt_raw(p, m->a * x + m->c * y + m->e, m->b * x + m->d * y + m->f);
}

static void close_sub(path_t *p) { if (p->ns) p->closed[p->ns - 1] = 1; }

static int sub_len(const path_t *p, int i) { return (i + 1 < p->ns ? p->st[i + 1] : p->n) - p->st[i]; }

// how many pieces a curve this long (frame pixels) is drawn with
static int pieces(float len) { int n = (int)(len / 3); return n < 2 ? 2 : n > 64 ? 64 : n; }

static void cubic(path_t *p, float x1, float y1, float x2, float y2, float x3, float y3)
{
    float x0 = p->cx, y0 = p->cy, k = mat_scale(&p->m);
    float l = (w_hypot(x1 - x0, y1 - y0) + w_hypot(x2 - x1, y2 - y1) + w_hypot(x3 - x2, y3 - y2)) * k;
    int n = pieces(l);
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        pt_add(p, u * u * u * x0 + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x3,
                  u * u * u * y0 + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y3);
    }
    p->cx = x3; p->cy = y3;
}

static void quad(path_t *p, float x1, float y1, float x2, float y2)
{
    float x0 = p->cx, y0 = p->cy, k = mat_scale(&p->m);
    int n = pieces((w_hypot(x1 - x0, y1 - y0) + w_hypot(x2 - x1, y2 - y1)) * k);
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        pt_add(p, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
    }
    p->cx = x2; p->cy = y2;
}

// an elliptical arc to (x, y), as SVG gives it (its centre worked out as the specification says)
static void arc(path_t *p, float rx, float ry, float rot, int large, int sweep, float x, float y)
{
    float x0 = p->cx, y0 = p->cy;
    p->cx = x; p->cy = y;
    rx = fabsf(rx); ry = fabsf(ry);
    if (rx < 1e-6f || ry < 1e-6f || (x0 == x && y0 == y)) { pt_add(p, x, y); return; }
    float phi = rot * 0.01745329f, cs = w_cos(phi), sn = w_sin(phi);
    float dx = (x0 - x) / 2, dy = (y0 - y) / 2;
    float x1 = cs * dx + sn * dy, y1 = -sn * dx + cs * dy;
    float lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (lam > 1) { float s = sqrtf(lam); rx *= s; ry *= s; }
    float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    float co = den > 0 && num > 0 ? sqrtf(num / den) : 0;
    if (large == sweep) co = -co;
    float cxp = co * rx * y1 / ry, cyp = -co * ry * x1 / rx;
    float cx = cs * cxp - sn * cyp + (x0 + x) / 2, cy = sn * cxp + cs * cyp + (y0 + y) / 2;
    float t1 = w_atan2((y1 - cyp) / ry, (x1 - cxp) / rx), t2 = w_atan2((-y1 - cyp) / ry, (-x1 - cxp) / rx);
    float dt = t2 - t1;
    if (sweep && dt < 0) dt += 6.2831853f;
    else if (!sweep && dt > 0) dt -= 6.2831853f;
    int n = pieces(fabsf(dt) * (rx > ry ? rx : ry) * mat_scale(&p->m));
    for (int i = 1; i <= n; i++) {
        float t = t1 + dt * i / n, ex = rx * w_cos(t), ey = ry * w_sin(t);
        pt_add(p, cs * ex - sn * ey + cx, sn * ex + cs * ey + cy);
    }
}

static void ellipse(path_t *p, float cx, float cy, float rx, float ry)
{
    if (rx <= 0 || ry <= 0) return;
    int n = pieces(6.2831853f * (rx > ry ? rx : ry) * mat_scale(&p->m));
    if (n < 12) n = 12;
    sub_new(p);
    for (int i = 0; i < n; i++) { float t = 6.2831853f * i / n; pt_add(p, cx + rx * w_cos(t), cy + ry * w_sin(t)); }
    close_sub(p);
}

// ================================================================ numbers, path data, transforms

static int num(const char **pp, float *out)
{
    const char *p = *pp;
    while (ws_char(*p) || *p == ',') p++;
    double v = 0, frac = 0.1;
    int sign = 1, any = 0;
    if (*p == '-') { sign = -1; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') { v += (*p++ - '0') * frac; frac *= 0.1; any = 1; } }
    if (!any) return 0;
    if ((*p == 'e' || *p == 'E') && (p[1] == '-' || p[1] == '+' || (p[1] >= '0' && p[1] <= '9'))) {
        p++;
        int es = 1, ev = 0;
        if (*p == '-') { es = -1; p++; } else if (*p == '+') p++;
        while (*p >= '0' && *p <= '9') ev = ev * 10 + (*p++ - '0');
        while (ev-- > 0) v = es > 0 ? v * 10 : v / 10;
    }
    *out = (float)(sign * v);
    *pp = p;
    return 1;
}

static int flag(const char **pp, int *out)
{
    const char *p = *pp;
    while (ws_char(*p) || *p == ',') p++;
    if (*p != '0' && *p != '1') return 0;
    *out = *p == '1';
    *pp = p + 1;
    return 1;
}

static void path_data(path_t *p, const char *s)
{
    char cmd = 0, last = 0;
    float qx = 0, qy = 0;           // the last control point (S and T reflect it)
    int start = 0;                  // after Z: the next drawing command starts a subpath at the pen
    for (int guard = 0; *s && guard < 200000; guard++) {
        while (ws_char(*s) || *s == ',') s++;
        if (!*s) break;
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')) cmd = *s++;
        else if (!cmd || (cmd | 32) == 'z') break;
        int rel = cmd >= 'a';
        char c = cmd & ~32;
        float a[7];
        float ox = rel ? p->cx : 0, oy = rel ? p->cy : 0;
        if (start && c != 'M' && c != 'Z') { sub_new(p); pt_add(p, p->cx, p->cy); start = 0; }
        switch (c) {
        case 'M':
            if (!num(&s, &a[0]) || !num(&s, &a[1])) return;
            sub_new(p);
            start = 0;
            p->cx = p->sx = ox + a[0]; p->cy = p->sy = oy + a[1];
            pt_add(p, p->cx, p->cy);
            cmd = rel ? 'l' : 'L';      // more pairs are lines
            break;
        case 'L':
            if (!num(&s, &a[0]) || !num(&s, &a[1])) return;
            p->cx = ox + a[0]; p->cy = oy + a[1];
            pt_add(p, p->cx, p->cy);
            break;
        case 'H': if (!num(&s, &a[0])) return; p->cx = ox + a[0]; pt_add(p, p->cx, p->cy); break;
        case 'V': if (!num(&s, &a[0])) return; p->cy = oy + a[0]; pt_add(p, p->cx, p->cy); break;
        case 'C':
            for (int i = 0; i < 6; i++) if (!num(&s, &a[i])) return;
            cubic(p, ox + a[0], oy + a[1], ox + a[2], oy + a[3], ox + a[4], oy + a[5]);
            qx = ox + a[2]; qy = oy + a[3];
            break;
        case 'S': {
            for (int i = 0; i < 4; i++) if (!num(&s, &a[i])) return;
            float x1 = p->cx, y1 = p->cy;
            if (last == 'C' || last == 'S') { x1 = 2 * p->cx - qx; y1 = 2 * p->cy - qy; }
            cubic(p, x1, y1, ox + a[0], oy + a[1], ox + a[2], oy + a[3]);
            qx = ox + a[0]; qy = oy + a[1];
            break;
        }
        case 'Q':
            for (int i = 0; i < 4; i++) if (!num(&s, &a[i])) return;
            quad(p, ox + a[0], oy + a[1], ox + a[2], oy + a[3]);
            qx = ox + a[0]; qy = oy + a[1];
            break;
        case 'T': {
            if (!num(&s, &a[0]) || !num(&s, &a[1])) return;
            float x1 = p->cx, y1 = p->cy;
            if (last == 'Q' || last == 'T') { x1 = 2 * p->cx - qx; y1 = 2 * p->cy - qy; }
            quad(p, x1, y1, ox + a[0], oy + a[1]);
            qx = x1; qy = y1;
            break;
        }
        case 'A': {
            int la, sw;
            if (!num(&s, &a[0]) || !num(&s, &a[1]) || !num(&s, &a[2]) || !flag(&s, &la) || !flag(&s, &sw) || !num(&s, &a[3]) || !num(&s, &a[4])) return;
            arc(p, a[0], a[1], a[2], la, sw, ox + a[3], oy + a[4]);
            break;
        }
        case 'Z':
            close_sub(p);
            p->cx = p->sx; p->cy = p->sy;
            start = 1;
            break;
        default: return;
        }
        last = c;
    }
}

static mat_t transform_of(const char *s)
{
    mat_t m = {1, 0, 0, 1, 0, 0};
    while (s && *s) {
        while (ws_char(*s) || *s == ',') s++;
        const char *name = s;
        while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) s++;
        int nl = (int)(s - name);
        while (ws_char(*s)) s++;
        if (!nl || *s != '(') break;
        s++;
        float a[6] = {0, 0, 0, 0, 0, 0};
        int na = 0;
        while (na < 6 && num(&s, &a[na])) na++;
        while (*s && *s != ')') s++;
        if (*s) s++;
        mat_t t = {1, 0, 0, 1, 0, 0};
        if (nl == 6 && web_strnieq(name, "matrix", 6) && na == 6) { t.a = a[0]; t.b = a[1]; t.c = a[2]; t.d = a[3]; t.e = a[4]; t.f = a[5]; }
        else if (nl == 9 && web_strnieq(name, "translate", 9)) { t.e = a[0]; t.f = na > 1 ? a[1] : 0; }
        else if (nl == 5 && web_strnieq(name, "scale", 5)) { t.a = a[0]; t.d = na > 1 ? a[1] : a[0]; }
        else if (nl == 6 && web_strnieq(name, "rotate", 6)) {
            float r = a[0] * 0.01745329f, c = w_cos(r), sn = w_sin(r);
            t.a = c; t.b = sn; t.c = -sn; t.d = c;
            if (na == 3) {      // about a point
                mat_t to = {1, 0, 0, 1, a[1], a[2]}, back = {1, 0, 0, 1, -a[1], -a[2]};
                t = mat_mul(mat_mul(to, t), back);
            }
        } else if (nl == 5 && web_strnieq(name, "skewX", 5)) t.c = w_tan(a[0] * 0.01745329f);
        else if (nl == 5 && web_strnieq(name, "skewY", 5)) t.b = w_tan(a[0] * 0.01745329f);
        m = mat_mul(m, t);
    }
    return m;
}

// ================================================================ filling (anti-aliased scanlines)

typedef struct { float x0, y0, x1, y1; int dir; } edge_t;

static int edge_cmp(const void *a, const void *b)
{
    float d = ((const edge_t *)a)->y0 - ((const edge_t *)b)->y0;
    return d < 0 ? -1 : d > 0;
}

static inline uint16_t to565(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x1F)); }

static inline uint16_t blend(uint16_t d, uint16_t c, int a)     // a 0..256
{
    if (a >= 256) return c;
    uint32_t x = (d | (uint32_t)d << 16) & 0x07E0F81Fu, y = (c | (uint32_t)c << 16) & 0x07E0F81Fu;
    int a5 = a >> 3;
    x = ((((y - x) * a5) >> 5) + x) & 0x07E0F81Fu;
    return (uint16_t)(x | x >> 16);
}

static void span_add(float *cov, int bx0, int bx1, float xa, float xb, float w)
{
    if (xa < bx0) xa = (float)bx0;
    if (xb > bx1) xb = (float)bx1;
    if (xb <= xa) return;
    int ia = (int)xa, ib = (int)xb;
    if (ia == ib) { cov[ia - bx0] += (xb - xa) * w; return; }
    cov[ia - bx0] += (ia + 1 - xa) * w;
    for (int i = ia + 1; i < ib; i++) cov[i - bx0] += w;
    if (ib < bx1) cov[ib - bx0] += (xb - ib) * w;
}

#define SUBS 4      // sub-scanlines per pixel row

static void fill_path(const canvas_t *cv, const path_t *p, uint32_t color, int evenodd)
{
    int alpha = color >> 24;
    if (!alpha || p->n < 3) return;
    // the edges (every subpath is closed for filling)
    edge_t *E = malloc(p->n * sizeof(edge_t));
    if (!E) return;
    int ne = 0;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    for (int s = 0; s < p->ns; s++) {
        int k = sub_len(p, s), o = p->st[s];
        if (k < 2) continue;
        for (int i = 0; i < k; i++) {
            const float *a = p->xy + (o + i) * 2, *b = p->xy + (o + (i + 1) % k) * 2;
            if (a[0] < minx) minx = a[0];
            if (a[0] > maxx) maxx = a[0];
            if (a[1] < miny) miny = a[1];
            if (a[1] > maxy) maxy = a[1];
            if (a[1] == b[1]) continue;
            edge_t *e = &E[ne++];
            if (a[1] < b[1]) { e->x0 = a[0]; e->y0 = a[1]; e->x1 = b[0]; e->y1 = b[1]; e->dir = 1; }
            else { e->x0 = b[0]; e->y0 = b[1]; e->x1 = a[0]; e->y1 = a[1]; e->dir = -1; }
        }
    }
    int bx0 = (int)web_floor(minx), bx1 = (int)web_ceil(maxx) + 1, by0 = (int)web_floor(miny), by1 = (int)web_ceil(maxy) + 1;
    if (bx0 < cv->cx0) bx0 = cv->cx0;
    if (bx1 > cv->cx1) bx1 = cv->cx1;
    if (by0 < cv->cy0) by0 = cv->cy0;
    if (by1 > cv->cy1) by1 = cv->cy1;
    if (!ne || bx0 >= bx1 || by0 >= by1) { free(E); return; }
    web_sort(E, ne, sizeof(edge_t), edge_cmp);
    float *cov = calloc(bx1 - bx0 + 1, sizeof(float));
    float *xs = malloc(ne * sizeof(float));
    int *ds = malloc(ne * sizeof(int));
    if (!cov || !xs || !ds) { free(E); free(cov); free(xs); free(ds); return; }
    uint16_t v = to565(color);
    for (int y = by0; y < by1; y++) {
        int lo = bx1, hi = bx0 - 1;
        for (int s = 0; s < SUBS; s++) {
            float sy = y + (s + 0.5f) / SUBS;
            int nx = 0;
            for (int i = 0; i < ne && E[i].y0 <= sy; i++) {
                const edge_t *e = &E[i];
                if (e->y1 <= sy) continue;
                float x = e->x0 + (sy - e->y0) * (e->x1 - e->x0) / (e->y1 - e->y0);
                int j = nx++;
                while (j > 0 && xs[j - 1] > x) { xs[j] = xs[j - 1]; ds[j] = ds[j - 1]; j--; }
                xs[j] = x;
                ds[j] = e->dir;
            }
            int wind = 0;
            for (int i = 0; i + 1 < nx; i++) {
                wind += ds[i];
                if (evenodd ? (wind & 1) : wind != 0) {
                    span_add(cov, bx0, bx1, xs[i], xs[i + 1], 1.0f / SUBS);
                    int a = (int)xs[i], b = (int)xs[i + 1] + 1;
                    if (a < lo) lo = a;
                    if (b > hi) hi = b;
                }
            }
        }
        if (lo < bx0) lo = bx0;
        if (hi > bx1 - 1) hi = bx1 - 1;
        uint16_t *row = cv->fb + y * cv->stride;
        for (int x = lo; x <= hi; x++) {
            float c = cov[x - bx0];
            cov[x - bx0] = 0;
            if (c <= 0.004f) continue;
            if (c > 1) c = 1;
            int a = (int)(c * (alpha + 1));
            row[x] = blend(row[x], v, a);
        }
    }
    free(E); free(cov); free(xs); free(ds);
}

// ================================================================ strokes: the outline as polygons, filled

// a closed polygon, turned to go the same way round as the others (so that overlaps add up)
static void poly_add(path_t *o, const float *pt, int n)
{
    float area = 0;
    for (int i = 0; i < n; i++) { int j = (i + 1) % n; area += pt[i * 2] * pt[j * 2 + 1] - pt[j * 2] * pt[i * 2 + 1]; }
    if (fabsf(area) < 1e-6f) return;
    sub_new(o);
    for (int i = 0; i < n; i++) { int k = area > 0 ? i : n - 1 - i; pt_raw(o, pt[k * 2], pt[k * 2 + 1]); }
    close_sub(o);
}

static void disc(path_t *o, float x, float y, float r)
{
    int n = (int)(r * 2);
    n = n < 8 ? 8 : n > 48 ? 48 : n;
    float pt[96];
    for (int i = 0; i < n; i++) { float t = 6.2831853f * i / n; pt[i * 2] = x + r * w_cos(t); pt[i * 2 + 1] = y + r * w_sin(t); }
    poly_add(o, pt, n);
}

enum { CAP_BUTT, CAP_ROUND, CAP_SQUARE };
enum { JOIN_MITER, JOIN_ROUND, JOIN_BEVEL };

static void stroke_outline(const path_t *p, path_t *o, float hw, int cap, int join)
{
    for (int s = 0; s < p->ns; s++) {
        int k0 = sub_len(p, s);
        const float *P = p->xy + p->st[s] * 2;
        // the points without repeats
        float *q = malloc((k0 + 1) * 2 * sizeof(float));
        if (!q) return;
        int k = 0;
        for (int i = 0; i < k0; i++)
            if (!k || fabsf(P[i * 2] - q[(k - 1) * 2]) > 1e-4f || fabsf(P[i * 2 + 1] - q[(k - 1) * 2 + 1]) > 1e-4f) { q[k * 2] = P[i * 2]; q[k * 2 + 1] = P[i * 2 + 1]; k++; }
        int closed = p->closed[s];
        if (closed && k > 1 && fabsf(q[0] - q[(k - 1) * 2]) < 1e-4f && fabsf(q[1] - q[(k - 1) * 2 + 1]) < 1e-4f) k--;
        if (k == 1) {
            if (cap == CAP_ROUND) disc(o, q[0], q[1], hw);
            else if (cap == CAP_SQUARE) { float r[8] = {q[0] - hw, q[1] - hw, q[0] + hw, q[1] - hw, q[0] + hw, q[1] + hw, q[0] - hw, q[1] + hw}; poly_add(o, r, 4); }
            free(q);
            continue;
        }
        if (k < 2) { free(q); continue; }
        int nseg = closed ? k : k - 1;
        for (int i = 0; i < nseg; i++) {
            float ax = q[i * 2], ay = q[i * 2 + 1], bx = q[((i + 1) % k) * 2], by = q[((i + 1) % k) * 2 + 1];
            float dx = bx - ax, dy = by - ay, l = sqrtf(dx * dx + dy * dy);
            if (l < 1e-6f) continue;
            float nx = -dy / l * hw, ny = dx / l * hw;
            float ex = 0, ey = 0, sx = 0, sy = 0;   // square caps lengthen the ends
            if (!closed && cap == CAP_SQUARE) {
                if (i == 0) { sx = dx / l * hw; sy = dy / l * hw; }
                if (i == nseg - 1) { ex = dx / l * hw; ey = dy / l * hw; }
            }
            float r[8] = {ax + nx - sx, ay + ny - sy, bx + nx + ex, by + ny + ey, bx - nx + ex, by - ny + ey, ax - nx - sx, ay - ny - sy};
            poly_add(o, r, 4);
        }
        // the joins
        for (int j = closed ? 0 : 1; j < (closed ? k : k - 1); j++) {
            int a = (j + k - 1) % k, b = (j + 1) % k;
            float vx = q[j * 2], vy = q[j * 2 + 1];
            float d1x = vx - q[a * 2], d1y = vy - q[a * 2 + 1], d2x = q[b * 2] - vx, d2y = q[b * 2 + 1] - vy;
            float l1 = sqrtf(d1x * d1x + d1y * d1y), l2 = sqrtf(d2x * d2x + d2y * d2y);
            if (l1 < 1e-6f || l2 < 1e-6f) continue;
            d1x /= l1; d1y /= l1; d2x /= l2; d2y /= l2;
            float cross = d1x * d2y - d1y * d2x, dot = d1x * d2x + d1y * d2y;
            if (fabsf(cross) < 1e-4f && dot > 0) continue;
            if (join == JOIN_ROUND || hw < 1) { disc(o, vx, vy, hw); continue; }
            float sg = cross > 0 ? -1 : 1;
            float n1x = -d1y * hw * sg, n1y = d1x * hw * sg, n2x = -d2y * hw * sg, n2y = d2x * hw * sg;
            float mx = n1x + n2x, my = n1y + n2y, ml = sqrtf(mx * mx + my * my);
            float cosh = ml > 1e-6f ? (mx * n1x + my * n1y) / (ml * hw) : 0;
            if (join == JOIN_MITER && cosh > 0.25f) {      // the miter limit, 4
                float len = hw / cosh;
                float r[8] = {vx, vy, vx + n1x, vy + n1y, vx + mx / ml * len, vy + my / ml * len, vx + n2x, vy + n2y};
                poly_add(o, r, 4);
            } else {
                float r[6] = {vx, vy, vx + n1x, vy + n1y, vx + n2x, vy + n2y};
                poly_add(o, r, 3);
            }
        }
        if (!closed && cap == CAP_ROUND) { disc(o, q[0], q[1], hw); disc(o, q[(k - 1) * 2], q[(k - 1) * 2 + 1], hw); }
        free(q);
    }
}

// ================================================================ the picture

typedef struct {
    uint32_t fill, stroke;          // 0xAARRGGBB; alpha 0: none
    float sw, fill_op, stroke_op, op;
    uint8_t evenodd, cap, join;
    mat_t m;
} gs_t;

typedef struct {
    web_doc_t *d;                   // a page's (for <use> and url(#...)), or the SVG file's own
    web_node_t *root;
    const canvas_t *cv;
    uint32_t color;                 // currentColor
    int depth;
} R_t;

static void draw(R_t *R, web_node_t *n, gs_t g);

static web_node_t *by_id(R_t *R, const char *ref)
{
    if (!ref) return NULL;
    while (ws_char(*ref)) ref++;
    if (web_strnieq(ref, "url(", 4)) { ref += 4; while (ws_char(*ref) || *ref == '\'' || *ref == '"') ref++; }
    if (*ref != '#') return NULL;
    ref++;
    int len = 0;
    while (ref[len] && ref[len] != ')' && ref[len] != '\'' && ref[len] != '"' && !ws_char(ref[len])) len++;
    for (web_node_t *x = R->root; x; x = dom_next(x, R->root))
        if (x->type == N_ELEM && x->id && (int)strlen(x->id) == len && !strncmp(x->id, ref, len)) return x;
    return NULL;
}

// a paint (fill or stroke): 1 and the colour (alpha 0 for none), or 0 if not understood
static int paint_of(R_t *R, web_node_t *n, const char *v, uint32_t *out)
{
    while (ws_char(*v)) v++;
    if (web_strnieq(v, "none", 4)) { *out = 0; return 1; }
    if (web_strnieq(v, "currentcolor", 12)) { *out = n->st ? n->st->color : R->color; return 1; }
    if (web_strnieq(v, "url(", 4)) {
        // a gradient: one of its stops' colours (the middle one)
        web_node_t *gr = by_id(R, v);
        web_node_t *stops[16];
        int k = 0;
        for (int hops = 0; gr && hops < 4 && !k; hops++) {
            for (web_node_t *x = gr->first; x && k < 16; x = x->next)
                if (x->type == N_ELEM && x->name && !strcmp(x->name, "stop")) stops[k++] = x;
            if (!k) gr = by_id(R, dom_attr(gr, "href") ? dom_attr(gr, "href") : dom_attr(gr, "xlink:href"));
        }
        if (k) {
            web_node_t *st = stops[k / 2];
            const char *c = dom_attr(st, "stop-color"), *sty = dom_attr(st, "style");
            char buf[64];
            if (!c && sty && (c = strstr(sty, "stop-color:"))) { snprintf(buf, sizeof(buf), "%s", c + 11); c = buf; char *e = strchr(buf, ';'); if (e) *e = 0; }
            uint32_t col = 0xFF000000u;
            if (c && css_parse_color(c, &col)) { *out = col; return 1; }
            *out = 0xFF000000u;
            return 1;
        }
        // a fallback colour after it
        const char *e = strchr(v, ')');
        if (e && css_parse_color(e + 1, out)) return 1;
        *out = 0xFF000000u;
        return 1;
    }
    return css_parse_color(v, out);
}

static float opacity_of(const char *v) { float f = (float)atof(v); if (strchr(v, '%')) f /= 100; return f < 0 ? 0 : f > 1 ? 1 : f; }

// one presentation property (an attribute, or a declaration of the style attribute)
static void prop(R_t *R, web_node_t *n, gs_t *g, const char *name, const char *v)
{
    uint32_t c;
    if (!strcmp(name, "fill")) { if (paint_of(R, n, v, &c)) g->fill = c; }
    else if (!strcmp(name, "stroke")) { if (paint_of(R, n, v, &c)) g->stroke = c; }
    else if (!strcmp(name, "stroke-width")) { float w = (float)atof(v); if (w >= 0) g->sw = w; }
    else if (!strcmp(name, "fill-opacity")) g->fill_op = opacity_of(v);
    else if (!strcmp(name, "stroke-opacity")) g->stroke_op = opacity_of(v);
    else if (!strcmp(name, "opacity")) g->op *= opacity_of(v);
    else if (!strcmp(name, "fill-rule")) g->evenodd = web_strnieq(v, "evenodd", 7);
    else if (!strcmp(name, "stroke-linecap")) g->cap = web_strnieq(v, "round", 5) ? CAP_ROUND : web_strnieq(v, "square", 6) ? CAP_SQUARE : CAP_BUTT;
    else if (!strcmp(name, "stroke-linejoin")) g->join = web_strnieq(v, "round", 5) ? JOIN_ROUND : web_strnieq(v, "bevel", 5) ? JOIN_BEVEL : JOIN_MITER;
}

static void props(R_t *R, web_node_t *n, gs_t *g)
{
    static const char *const names[] = {"fill", "stroke", "stroke-width", "fill-opacity", "stroke-opacity", "opacity",
                                        "fill-rule", "stroke-linecap", "stroke-linejoin"};
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        const char *v = dom_attr(n, names[i]);
        if (v) prop(R, n, g, names[i], v);
    }
    // the style attribute's declarations of these
    const char *s = dom_attr(n, "style");
    while (s && *s) {
        while (ws_char(*s) || *s == ';') s++;
        const char *ne = s;
        while (*ne && *ne != ':' && *ne != ';') ne++;
        if (*ne != ':') { s = ne; continue; }
        char name[24], val[128];
        int nl = (int)(ne - s);
        while (nl > 0 && ws_char(s[nl - 1])) nl--;
        const char *vs = ne + 1, *ve = vs;
        while (*ve && *ve != ';') ve++;
        if (nl > 0 && nl < (int)sizeof(name) && ve - vs < (int)sizeof(val)) {
            for (int i = 0; i < nl; i++) name[i] = (char)lc(s[i]);
            name[nl] = 0;
            memcpy(val, vs, ve - vs);
            val[ve - vs] = 0;
            prop(R, n, g, name, val);
        }
        s = ve;
    }
    // CSS fill and stroke set on this element win over its attributes
    const style_t *st = n->st;
    if (st && (st->svg_own & 1)) g->fill = st->fill;
    if (st && (st->svg_own & 2)) g->stroke = st->stroke;
    if (st && (st->svg_own & 4)) g->sw = st->stroke_w;
}

static float attr_f(web_node_t *n, const char *name, float def, float ref)
{
    const char *v = dom_attr(n, name);
    if (!v || !*v) return def;
    float f = (float)atof(v);
    if (strchr(v, '%')) f = f * ref / 100;
    return f;
}

static void shape(R_t *R, path_t *p, const gs_t *g)
{
    uint32_t fill = g->fill, stroke = g->stroke;
    float fa = (fill >> 24) * g->fill_op * g->op, sa = (stroke >> 24) * g->stroke_op * g->op;
    if (fa >= 1) fill_path(R->cv, p, (fill & 0xFFFFFF) | (uint32_t)(int)(fa + 0.5f) << 24, g->evenodd);
    if (sa >= 1 && g->sw > 0) {
        path_t o = {0};
        float hw = g->sw * mat_scale(&g->m) / 2;
        if (hw < 0.35f) hw = 0.35f;         // hairlines stay visible
        stroke_outline(p, &o, hw, g->cap, g->join);
        fill_path(R->cv, &o, (stroke & 0xFFFFFF) | (uint32_t)(int)(sa + 0.5f) << 24, 0);
        path_free(&o);
    }
}

static void points(path_t *p, const char *s, int close)
{
    float x, y;
    sub_new(p);
    while (num(&s, &x) && num(&s, &y)) pt_add(p, x, y);
    if (close) close_sub(p);
}

// a viewBox mapped into a w x h area (preserveAspectRatio: none, or xMidYMid and the like with meet or slice)
static mat_t viewbox(web_node_t *n, float w, float h, int *has)
{
    mat_t m = {1, 0, 0, 1, 0, 0};
    const char *vb = dom_attr(n, "viewbox");
    float v[4];
    *has = 0;
    if (!vb || !num(&vb, &v[0]) || !num(&vb, &v[1]) || !num(&vb, &v[2]) || !num(&vb, &v[3]) || v[2] <= 0 || v[3] <= 0) return m;
    *has = 1;
    const char *par = dom_attr(n, "preserveaspectratio");
    float sx = w / v[2], sy = h / v[3];
    if (par && web_strnieq(par, "none", 4)) { m.a = sx; m.d = sy; m.e = -v[0] * sx; m.f = -v[1] * sy; return m; }
    int slice = par && strstr(par, "slice");
    float k = slice ? fmaxf_(sx, sy) : fminf_(sx, sy);
    float ax = 0.5f, ay = 0.5f;
    if (par && strlen(par) >= 8) {
        ax = web_strnieq(par + 1, "min", 3) ? 0 : web_strnieq(par + 1, "max", 3) ? 1 : 0.5f;
        ay = web_strnieq(par + 5, "min", 3) ? 0 : web_strnieq(par + 5, "max", 3) ? 1 : 0.5f;
    }
    m.a = m.d = k;
    m.e = (w - v[2] * k) * ax - v[0] * k;
    m.f = (h - v[3] * k) * ay - v[1] * k;
    return m;
}

static void children(R_t *R, web_node_t *n, const gs_t *g)
{
    for (web_node_t *c = n->first; c; c = c->next) if (c->type == N_ELEM) draw(R, c, *g);
}

static void draw(R_t *R, web_node_t *n, gs_t g)
{
    if (R->depth > 40 || !n->name) return;
    if (n->st && (n->st->display == D_NONE)) return;
    const char *t = n->name;
    if (!strcmp(t, "defs") || !strcmp(t, "symbol") || !strcmp(t, "clippath") || !strcmp(t, "mask") || !strcmp(t, "lineargradient") ||
        !strcmp(t, "radialgradient") || !strcmp(t, "pattern") || !strcmp(t, "marker") || !strcmp(t, "title") || !strcmp(t, "desc") ||
        !strcmp(t, "metadata") || !strcmp(t, "style") || !strcmp(t, "script") || !strcmp(t, "filter") || !strcmp(t, "text"))
        return;
    R->depth++;
    props(R, n, &g);
    const char *tr = dom_attr(n, "transform");
    if (tr) g.m = mat_mul(g.m, transform_of(tr));
    int hidden = n->st && n->st->visibility;
    path_t p = {0};
    p.m = g.m;
    if (!strcmp(t, "g") || !strcmp(t, "a") || !strcmp(t, "switch")) children(R, n, &g);
    else if (!strcmp(t, "svg")) {
        // a nested picture: its own place and viewBox
        float x = attr_f(n, "x", 0, 0), y = attr_f(n, "y", 0, 0), w = attr_f(n, "width", 0, 0), h = attr_f(n, "height", 0, 0);
        int has;
        mat_t at = {1, 0, 0, 1, x, y};
        g.m = mat_mul(g.m, at);
        if (w > 0 && h > 0) g.m = mat_mul(g.m, viewbox(n, w, h, &has));
        children(R, n, &g);
    } else if (!strcmp(t, "use")) {
        const char *href = dom_attr(n, "href");
        if (!href) href = dom_attr(n, "xlink:href");
        web_node_t *ref = by_id(R, href);
        if (ref && !dom_is_ancestor(ref, n)) {
            mat_t at = {1, 0, 0, 1, attr_f(n, "x", 0, 0), attr_f(n, "y", 0, 0)};
            g.m = mat_mul(g.m, at);
            if (ref->name && !strcmp(ref->name, "symbol")) {
                float w = attr_f(n, "width", 0, 0), h = attr_f(n, "height", 0, 0);
                int has;
                if (w <= 0 || h <= 0) { w = attr_f(ref, "width", 0, 0); h = attr_f(ref, "height", 0, 0); }
                if (w > 0 && h > 0) g.m = mat_mul(g.m, viewbox(ref, w, h, &has));
                props(R, ref, &g);
                children(R, ref, &g);
            } else draw(R, ref, g);
        }
    } else if (!hidden) {
        if (!strcmp(t, "path")) { const char *dd = dom_attr(n, "d"); if (dd) path_data(&p, dd); }
        else if (!strcmp(t, "rect")) {
            float x = attr_f(n, "x", 0, 0), y = attr_f(n, "y", 0, 0), w = attr_f(n, "width", 0, 0), h = attr_f(n, "height", 0, 0);
            float rx = attr_f(n, "rx", -1, w), ry = attr_f(n, "ry", -1, h);
            if (rx < 0) rx = ry;
            if (ry < 0) ry = rx;
            if (rx < 0) rx = ry = 0;
            if (rx > w / 2) rx = w / 2;
            if (ry > h / 2) ry = h / 2;
            if (w > 0 && h > 0) {
                sub_new(&p);
                if (rx > 0 && ry > 0) {
                    p.cx = x + rx; p.cy = y;
                    pt_add(&p, x + rx, y);
                    pt_add(&p, x + w - rx, y); p.cx = x + w - rx; arc(&p, rx, ry, 0, 0, 1, x + w, y + ry);
                    pt_add(&p, x + w, y + h - ry); p.cy = y + h - ry; arc(&p, rx, ry, 0, 0, 1, x + w - rx, y + h);
                    pt_add(&p, x + rx, y + h); p.cx = x + rx; arc(&p, rx, ry, 0, 0, 1, x, y + h - ry);
                    pt_add(&p, x, y + ry); p.cy = y + ry; arc(&p, rx, ry, 0, 0, 1, x + rx, y);
                } else { pt_add(&p, x, y); pt_add(&p, x + w, y); pt_add(&p, x + w, y + h); pt_add(&p, x, y + h); }
                close_sub(&p);
            }
        } else if (!strcmp(t, "circle")) { float r = attr_f(n, "r", 0, 0); ellipse(&p, attr_f(n, "cx", 0, 0), attr_f(n, "cy", 0, 0), r, r); }
        else if (!strcmp(t, "ellipse")) ellipse(&p, attr_f(n, "cx", 0, 0), attr_f(n, "cy", 0, 0), attr_f(n, "rx", 0, 0), attr_f(n, "ry", 0, 0));
        else if (!strcmp(t, "line")) {
            sub_new(&p);
            pt_add(&p, attr_f(n, "x1", 0, 0), attr_f(n, "y1", 0, 0));
            pt_add(&p, attr_f(n, "x2", 0, 0), attr_f(n, "y2", 0, 0));
            g.fill = 0;
        } else if (!strcmp(t, "polyline")) { const char *v = dom_attr(n, "points"); if (v) points(&p, v, 0); }
        else if (!strcmp(t, "polygon")) { const char *v = dom_attr(n, "points"); if (v) points(&p, v, 1); }
        if (p.n) shape(R, &p, &g);
    }
    path_free(&p);
    R->depth--;
}

static gs_t start_state(web_node_t *svg, uint32_t color)
{
    gs_t g = {0xFF000000u, 0, 1, 1, 1, 1, 0, CAP_BUTT, JOIN_MITER, {1, 0, 0, 1, 0, 0}};
    const style_t *st = svg->st;
    // CSS fill and stroke from around the picture (svg { fill: currentColor }...)
    if (st && ((st->svg_own | st->svg_inh) & 1)) g.fill = st->fill;
    if (st && ((st->svg_own | st->svg_inh) & 2)) g.stroke = st->stroke;
    if (st && ((st->svg_own | st->svg_inh) & 4)) g.sw = st->stroke_w;
    (void)color;
    return g;
}

void svg_paint(web_doc_t *d, web_node_t *svg, const canvas_t *cv, float x, float y, float w, float h)
{
    if (!svg || w <= 0 || h <= 0) return;
    R_t R = {d, d ? d->root : svg, cv, svg->st ? svg->st->color : 0xFF000000u, 0};
    gs_t g = start_state(svg, R.color);
    int has;
    mat_t at = {1, 0, 0, 1, x, y};
    g.m = mat_mul(at, viewbox(svg, w, h, &has));
    props(&R, svg, &g);
    // (the outer <svg>'s transform attribute is a CSS transform: not done)
    children(&R, svg, &g);
}

// ================================================================ SVG files as images

// the size an SVG file asks for: width and height, or its viewBox's
static float file_len(const char *v, float def)
{
    if (!v || !*v || strchr(v, '%')) return def;
    float f = (float)atof(v);
    if (strstr(v, "em")) f *= 16;
    else if (strstr(v, "pt")) f *= 1.3333f;
    return f > 0 ? f : def;
}

web_image_t *svg_decode(const char *data, int len)
{
    web_doc_t *d = calloc(1, sizeof(web_doc_t));
    if (!d) return NULL;
    web_image_t *img = NULL;
    web_node_t *root = dom_new(d, N_DOC);
    web_node_t *holder = root ? dom_new(d, N_ELEM) : NULL;
    if (holder) {
        holder->tag = T_div;
        holder->name = "div";
        dom_append(root, holder);
        d->root = root;
        dom_parse_fragment(d, holder, NULL, data, len);
        web_node_t *svg = NULL;
        for (web_node_t *x = holder; x && !svg; x = dom_next(x, holder)) if (x->type == N_ELEM && x->tag == T_svg) svg = x;
        if (svg) {
            float vb[4] = {0, 0, 0, 0};
            const char *v = dom_attr(svg, "viewbox");
            if (v) { num(&v, &vb[0]); num(&v, &vb[1]); num(&v, &vb[2]); num(&v, &vb[3]); }
            float w = file_len(dom_attr(svg, "width"), 0), h = file_len(dom_attr(svg, "height"), 0);
            if (!w && !h) { w = vb[2] > 0 ? vb[2] : 300; h = vb[3] > 0 ? vb[3] : 150; }
            else if (!w) w = vb[3] > 0 ? h * vb[2] / vb[3] : h;
            else if (!h) h = vb[2] > 0 ? w * vb[3] / vb[2] : w;
            int iw = (int)(w + 0.5f), ih = (int)(h + 0.5f);
            int k = 1;
            if (iw > 0 && ih > 0 && iw * k <= 2048 && ih * k <= 2048) {
                iw *= k; ih *= k;
                img = calloc(1, sizeof(web_image_t));
                if (img) {
                    img->w = iw; img->h = ih;
                    // drawn twice, on black and on white, to find each pixel's colour and coverage
                    uint16_t *a = malloc((size_t)iw * ih * 2), *b = malloc((size_t)iw * ih * 2);
                    img->px = malloc((size_t)iw * ih * 2);
                    img->alpha = malloc((size_t)iw * ih);
                    if (a && b && img->px && img->alpha) {
                        memset(a, 0, (size_t)iw * ih * 2);
                        memset(b, 0xFF, (size_t)iw * ih * 2);
                        canvas_t ca = {a, iw, 0, 0, iw, ih}, cb = {b, iw, 0, 0, iw, ih};
                        svg_paint(d, svg, &ca, 0, 0, (float)iw, (float)ih);
                        svg_paint(d, svg, &cb, 0, 0, (float)iw, (float)ih);
                        for (int i = 0; i < iw * ih; i++) {
                            int g0 = (a[i] >> 5) & 63, g1 = (b[i] >> 5) & 63;     // green has the most bits
                            int al = 255 - (g1 - g0) * 255 / 63;
                            al = al < 0 ? 0 : al > 255 ? 255 : al;
                            img->alpha[i] = (uint8_t)al;
                            if (al > 0 && al < 255) {
                                // the colour on black, divided by the coverage
                                int r = ((a[i] >> 11) * 255 / al), gg = (g0 * 255 / al), bl = ((a[i] & 31) * 255 / al);
                                img->px[i] = (uint16_t)((r > 31 ? 31 : r) << 11 | (gg > 63 ? 63 : gg) << 5 | (bl > 31 ? 31 : bl));
                            } else img->px[i] = a[i];
                        }
                    } else { web_image_free(img); img = NULL; }
                    free(a);
                    free(b);
                }
            }
        }
    }
    ar_free(&d->ar);
    free(d);
    return img;
}

int svg_sniff(const char *data, int len)
{
    int n = len < 1024 ? len : 1024;
    const char *p = data, *e = data + n;
    if (n >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (p < e && ws_char(*p)) p++;
    if (p >= e || *p != '<') return 0;
    for (const char *q = p; q + 4 <= e; q++) if (web_strnieq(q, "<svg", 4)) return 1;
    return 0;
}
