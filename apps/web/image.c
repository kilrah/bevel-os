// Images: PNG, JPEG, GIF (the first frame) and BMP, decoded with stb_image into RGB565 (+ alpha).
#include <stdio.h>
#include "web_int.h"

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_FAILURE_STRINGS
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wreturn-local-addr"
#include "stb_image.h"
#pragma GCC diagnostic pop

#define MAX_SIDE 4096           // bigger images are not decoded
#define KEEP_SIDE 1280          // decoded ones are scaled down to this

web_image_t *web_image_decode(const void *data, int len)
{
    int w, h, comp;
    if (!data || len <= 0) return NULL;
    if (svg_sniff(data, len)) return svg_decode(data, len);
    if (!stbi_info_from_memory(data, len, &w, &h, &comp)) return NULL;
    if (w <= 0 || h <= 0 || w > MAX_SIDE || h > MAX_SIDE) return NULL;
    unsigned char *px = stbi_load_from_memory(data, len, &w, &h, &comp, 4);
    if (!px) return NULL;
    // big pictures: scaled down by a whole factor (averaging), to keep the memory they take sensible
    int f = 1;
    while (w / f > KEEP_SIDE || h / f > KEEP_SIDE) f++;
    int ow = w / f, oh = h / f;
    if (ow < 1) ow = 1;
    if (oh < 1) oh = 1;
    web_image_t *img = calloc(1, sizeof(web_image_t));
    if (!img) { stbi_image_free(px); return NULL; }
    img->w = ow;
    img->h = oh;
    img->px = malloc((size_t)ow * oh * 2);
    int has_alpha = 0;
    for (int i = 0; i < w * h; i++) if (px[i * 4 + 3] != 255) { has_alpha = 1; break; }
    if (has_alpha) img->alpha = malloc((size_t)ow * oh);
    if (!img->px || (has_alpha && !img->alpha)) { web_image_free(img); stbi_image_free(px); return NULL; }
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            unsigned r = 0, g = 0, b = 0, a = 0;
            for (int dy = 0; dy < f; dy++)
                for (int dx = 0; dx < f; dx++) {
                    const unsigned char *p = px + (((size_t)(y * f + dy) * w) + x * f + dx) * 4;
                    // colours weighted by their coverage, so transparent edges do not darken
                    r += p[0] * p[3]; g += p[1] * p[3]; b += p[2] * p[3]; a += p[3];
                }
            if (a) { r /= a; g /= a; b /= a; }
            a /= f * f;
            img->px[y * ow + x] = (uint16_t)((r & 0xF8) << 8 | (g & 0xFC) << 3 | b >> 3);
            if (img->alpha) img->alpha[y * ow + x] = (uint8_t)a;
        }
    stbi_image_free(px);
    return img;
}

void web_image_free(web_image_t *img)
{
    if (!img) return;
    free(img->px);
    free(img->alpha);
    free(img);
}

// ---------------------------------------------------------------- data: addresses

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

// the bytes of a data: address (allocated), or NULL
char *web_data_url(const char *url, int *len)
{
    const char *comma = strchr(url, ',');
    if (!comma) return NULL;
    int base64 = 0;
    for (const char *p = url; p < comma; p++) if (web_strnieq(p, ";base64", 7)) base64 = 1;
    const char *s = comma + 1;
    int n = strlen(s);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    int o = 0;
    if (base64) {
        unsigned acc = 0;
        int bits = 0;
        for (const char *p = s; *p; p++) {
            int v = b64v((unsigned char)*p);
            if (*p == '%' && p[1] == '3' && (p[2] == 'D' || p[2] == 'd')) break;
            if (v < 0) continue;
            acc = acc << 6 | v;
            bits += 6;
            if (bits >= 8) { bits -= 8; out[o++] = (char)(acc >> bits); }
        }
    } else {
        for (const char *p = s; *p; p++) {
            if (*p == '%' && p[1] && p[2]) {
                int h = 0;
                for (int k = 1; k <= 2; k++) {
                    int c = p[k];
                    h = h * 16 + (c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : 0);
                }
                out[o++] = (char)h;
                p += 2;
            } else out[o++] = *p;
        }
    }
    out[o] = 0;
    *len = o;
    return out;
}

// gzip (RFC 1952): a header, a deflate stream (inflated by stb_image's zlib), a trailer
char *web_gunzip(const void *data, int len, int *out_len)
{
    const unsigned char *p = data, *end = p + len;
    if (len < 18 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return NULL;
    int flags = p[3];
    p += 10;
    if (flags & 4) { if (end - p < 2) return NULL; p += 2 + (p[0] | p[1] << 8); }   // FEXTRA
    if (flags & 8) { while (p < end && *p) p++; p++; }                              // FNAME
    if (flags & 16) { while (p < end && *p) p++; p++; }                             // FCOMMENT
    if (flags & 2) p += 2;                                                          // FHCRC
    if (p >= end) return NULL;
    int n = 0;
    char *out = stbi_zlib_decode_noheader_malloc((const char *)p, (int)(end - p), &n);
    if (!out) return NULL;
    char *z = realloc(out, n + 1);
    if (!z) { free(out); return NULL; }
    z[n] = 0;
    if (out_len) *out_len = n;
    return z;
}
