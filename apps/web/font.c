// Fonts: TrueType files drawn with stb_truetype, glyphs cached per size, blended into RGB565.
#include <stdio.h>
#include <math.h>
#include "web_int.h"

static float f_fabs(float x) { return x < 0 ? -x : x; }
static float f_fmod(float x, float y) { return x - y * (float)(int)(x / y); }
// only the signed-distance-field code (not used) wants these
static float f_cos(float x) { float x2 = x * x; return 1 - x2 / 2 + x2 * x2 / 24 - x2 * x2 * x2 / 720; }
static float f_acos(float x) { return 1.5707963f - x - x * x * x / 6; }

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_ifloor(x) ((int)web_floor(x))
#define STBTT_iceil(x) ((int)web_ceil(x))
#define STBTT_sqrt(x) sqrtf(x)
#define STBTT_pow(x, y) powf(x, y)
#define STBTT_fmod(x, y) f_fmod(x, y)
#define STBTT_cos(x) f_cos(x)
#define STBTT_acos(x) f_acos(x)
#define STBTT_fabs(x) f_fabs(x)
#define STBTT_assert(x) ((void)0)
#include "stb_truetype.h"

// the files: 0 sans, 1 sans bold, 2 mono
static struct { stbtt_fontinfo info; unsigned char *data; int ok; float asc, desc; } s_files[3];

typedef struct glyph {
    uint32_t cp;            // 0 = empty slot
    int16_t x0, y0, w, h;
    uint8_t *bmp;
    float adv;
} glyph_t;

struct font {
    int file, px, fake_bold;
    float scale, ascent, descent;
    float adv[128];          // ASCII advances
    glyph_t *glyphs;
    int nglyphs, cap;        // cap: a power of two
    uint32_t used;           // when it was last asked for (the least used one makes room)
};

// A page uses a font per face and size: up to this many are kept, the one used longest ago making room
// for a new one. A font_t stays valid while it is among the most recently used ones, which covers the
// few a caller holds at a time.
#define MAX_FONTS 64
static font_t s_fonts[MAX_FONTS];
static int s_nfonts;
static uint32_t s_font_clock;
static int s_glyph_mem;
#define GLYPH_MEM_MAX (1536 * 1024)

static unsigned char *read_all(const char *path, int *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = n > 0 ? malloc(n) : NULL;
    if (b && (long)fread(b, 1, n, f) != n) { free(b); b = NULL; }
    fclose(f);
    if (len) *len = (int)n;
    return b;
}

int web_init(const char *dir)
{
    static const char *const names[3] = {"Sans.ttf", "Sans-Bold.ttf", "Mono.ttf"};
    for (int i = 0; i < 3; i++) {
        if (s_files[i].ok) continue;
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        int len;
        s_files[i].data = read_all(path, &len);
        if (!s_files[i].data) continue;
        if (!stbtt_InitFont(&s_files[i].info, s_files[i].data, stbtt_GetFontOffsetForIndex(s_files[i].data, 0))) {
            free(s_files[i].data);
            s_files[i].data = NULL;
            continue;
        }
        int a, d, g;
        stbtt_GetFontVMetrics(&s_files[i].info, &a, &d, &g);
        float em = stbtt_ScaleForMappingEmToPixels(&s_files[i].info, 1);
        // Noto's ascent and descent are tall (for accents and other scripts): use what Latin text needs,
        // so lines are as high as in a desktop browser
        s_files[i].asc = a * em > 0.95f ? 0.95f : a * em;
        s_files[i].desc = -d * em > 0.25f ? 0.25f : -d * em;
        s_files[i].ok = 1;
    }
    return s_files[0].ok ? 0 : -1;
}

static void free_glyphs(font_t *f)
{
    for (int j = 0; j < f->cap; j++) {
        if (f->glyphs[j].bmp) s_glyph_mem -= f->glyphs[j].w * f->glyphs[j].h;
        free(f->glyphs[j].bmp);
    }
    s_glyph_mem -= f->cap * (int)sizeof(glyph_t) / 2;
    free(f->glyphs);
    f->glyphs = NULL;
    f->nglyphs = f->cap = 0;
}

font_t *font_get(int face, int bold, int px)
{
    int file = face == FACE_MONO ? 2 : bold ? 1 : 0;
    if (!s_files[file].ok) file = 0;
    int fake = bold && file != 1;
    if (px < 4) px = 4;
    if (px > 160) px = 160;
    s_font_clock++;
    for (int i = 0; i < s_nfonts; i++) {
        font_t *f = &s_fonts[i];
        if (f->file == file && f->px == px && f->fake_bold == fake) { f->used = s_font_clock; return f; }
    }
    font_t *f;
    if (s_nfonts < MAX_FONTS) f = &s_fonts[s_nfonts++];
    else {
        f = &s_fonts[0];
        for (int i = 1; i < MAX_FONTS; i++) if (s_fonts[i].used < f->used) f = &s_fonts[i];
        free_glyphs(f);
    }
    memset(f, 0, sizeof(*f));
    f->used = s_font_clock;
    f->file = file;
    f->px = px;
    f->fake_bold = fake;
    if (!s_files[file].ok) { f->scale = 0; f->ascent = px * 0.8f; f->descent = px * 0.2f; return f; }
    f->scale = stbtt_ScaleForMappingEmToPixels(&s_files[file].info, (float)px);
    f->ascent = s_files[file].asc * px;
    f->descent = s_files[file].desc * px;
    for (int c = 0; c < 128; c++) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&s_files[file].info, c < 32 ? ' ' : c, &adv, &lsb);
        f->adv[c] = adv * f->scale + (fake ? 1 : 0);
    }
    return f;
}

float font_ascent(font_t *f) { return f->ascent; }
float font_descent(font_t *f) { return f->descent; }

// the file that has a character (the font's own, else the other ones)
static int file_for(const font_t *f, uint32_t cp, int *glyph)
{
    int g = stbtt_FindGlyphIndex(&s_files[f->file].info, cp);
    if (g) { *glyph = g; return f->file; }
    for (int i = 0; i < 3; i++) {
        if (i == f->file || !s_files[i].ok) continue;
        g = stbtt_FindGlyphIndex(&s_files[i].info, cp);
        if (g) { *glyph = g; return i; }
    }
    *glyph = 0;
    return f->file;
}

static glyph_t *glyph_get(font_t *f, uint32_t cp)
{
    if (!f->scale) return NULL;
    if (f->cap && f->nglyphs * 2 < f->cap) {
        for (unsigned h = cp * 2654435761u >> 8;; h++) {
            glyph_t *g = &f->glyphs[h & (f->cap - 1)];
            if (g->cp == cp) return g;
            if (!g->cp) break;
        }
    }
    // too many glyphs kept: drop those of the fonts used longest ago (not this one)
    while (s_glyph_mem > GLYPH_MEM_MAX) {
        font_t *old = NULL;
        for (int i = 0; i < s_nfonts; i++)
            if (&s_fonts[i] != f && s_fonts[i].cap && (!old || s_fonts[i].used < old->used)) old = &s_fonts[i];
        if (!old) { free_glyphs(f); break; }
        free_glyphs(old);
    }
    if (f->nglyphs * 2 + 2 >= f->cap) {
        int nc = f->cap ? f->cap * 2 : 128;
        glyph_t *ng = calloc(nc, sizeof(glyph_t));
        if (!ng) return NULL;
        for (int i = 0; i < f->cap; i++) {
            glyph_t *o = &f->glyphs[i];
            if (!o->cp) continue;
            for (unsigned h = o->cp * 2654435761u >> 8;; h++) {
                glyph_t *g = &ng[h & (nc - 1)];
                if (!g->cp) { *g = *o; break; }
            }
        }
        free(f->glyphs);
        f->glyphs = ng;
        f->cap = nc;
        s_glyph_mem += nc * (int)sizeof(glyph_t) / 2;
    }
    glyph_t *g = NULL;
    for (unsigned h = cp * 2654435761u >> 8;; h++) {
        g = &f->glyphs[h & (f->cap - 1)];
        if (!g->cp) break;
    }
    g->cp = cp;
    f->nglyphs++;
    int gi;
    int file = file_for(f, cp, &gi);
    const stbtt_fontinfo *fi = &s_files[file].info;
    float sc = file == f->file ? f->scale : stbtt_ScaleForMappingEmToPixels(fi, (float)f->px);
    int adv, lsb, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(fi, gi, &adv, &lsb);
    g->adv = adv * sc + (f->fake_bold ? 1 : 0);
    stbtt_GetGlyphBitmapBox(fi, gi, sc, sc, &x0, &y0, &x1, &y1);
    g->x0 = x0; g->y0 = y0; g->w = x1 - x0; g->h = y1 - y0;
    if (g->w > 0 && g->h > 0 && cp != ' ') {
        g->bmp = malloc(g->w * g->h);
        if (g->bmp) {
            stbtt_MakeGlyphBitmap(fi, g->bmp, g->w, g->h, g->w, sc, sc, gi);
            s_glyph_mem += g->w * g->h;
        }
    }
    return g;
}

float font_cp_width(font_t *f, uint32_t cp)
{
    if (cp < 128) return f->adv[cp < 32 ? ' ' : cp];
    if (cp == 0xA0) return f->adv[' '];
    if (cp == 0xAD || (cp >= 0x200B && cp <= 0x200F) || cp == 0xFEFF) return 0;   // soft hyphen, zero-width
    glyph_t *g = glyph_get(f, cp);
    return g ? g->adv : f->px * 0.5f;
}

float font_width(font_t *f, const char *s, int len)
{
    float w = 0;
    const char *p = s, *end = s + len;
    while (p < end) {
        unsigned char c = *p;
        if (c < 128) { w += f->adv[c < 32 ? ' ' : c]; p++; continue; }
        w += font_cp_width(f, utf8_next(&p, end));
    }
    return w;
}

// blending a 565 pixel towards a colour: a is 0..32
static inline uint16_t blend(uint16_t d, uint32_t cx, int a)
{
    uint32_t x = (d | (uint32_t)d << 16) & 0x07E0F81Fu;
    x = ((((cx - x) * a) >> 5) + x) & 0x07E0F81Fu;
    return (uint16_t)(x | x >> 16);
}

static void draw_glyph(const glyph_t *g, uint16_t *fb, int stride, int cx0, int cy0, int cx1, int cy1, int gx, int gy,
                       uint32_t cx, int alpha, int italic, int baseline)
{
    for (int r = 0; r < g->h; r++) {
        int y = gy + r;
        if (y < cy0 || y >= cy1) continue;
        int shift = italic ? (baseline - y) / 4 : 0;
        const uint8_t *src = g->bmp + r * g->w;
        uint16_t *row = fb + y * stride;
        for (int c = 0; c < g->w; c++) {
            int x = gx + c + shift;
            if (x < cx0 || x >= cx1 || !src[c]) continue;
            int a = (src[c] * alpha + 128) >> 8;   // 0..255
            row[x] = blend(row[x], cx, (a + 4) >> 3);
        }
    }
}

float font_draw(font_t *f, uint16_t *fb, int stride, int cx0, int cy0, int cx1, int cy1, float x, int y,
                const char *s, int len, uint32_t color, int italic)
{
    int alpha = color >> 24;
    uint16_t c565 = (uint16_t)(((color >> 8) & 0xF800) | ((color >> 5) & 0x07E0) | ((color >> 3) & 0x1F));
    uint32_t cx = (c565 | (uint32_t)c565 << 16) & 0x07E0F81Fu;
    const char *p = s, *end = s + len;
    float x0 = x;
    while (p < end) {
        uint32_t cp = (unsigned char)*p < 128 ? (unsigned char)*p++ : utf8_next(&p, end);
        if (cp == 0xAD || (cp >= 0x200B && cp <= 0x200F) || cp == 0xFEFF) continue;
        if (cp < 32 || cp == 0xA0) cp = ' ';
        if (cp == ' ') { x += f->adv[' ']; continue; }
        glyph_t *g = glyph_get(f, cp);
        if (!g) { x += f->px * 0.5f; continue; }
        if (g->bmp && alpha) {
            int gx = (int)(x + 0.5f) + g->x0, gy = y + g->y0;
            if (gx + g->w + 4 >= cx0 && gx - 4 < cx1 && gy + g->h >= cy0 && gy < cy1) {
                draw_glyph(g, fb, stride, cx0, cy0, cx1, cy1, gx, gy, cx, alpha, italic, y);
                if (f->fake_bold) draw_glyph(g, fb, stride, cx0, cy0, cx1, cy1, gx + 1, gy, cx, alpha, italic, y);
            }
        }
        x += g->adv;
    }
    return x - x0;
}
