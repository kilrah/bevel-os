// webtest's timings of the engine's passes on a loaded page (apart from webtest.c: windows.h and
// the engine's own header do not go together)
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "web_int.h"

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }

void bench(web_doc_t *d)
{
    int ne = 0, nr = d->ua.nrules;
    for (web_node_t *n = d->root; n; n = dom_next(n, d->root)) ne += n->type == N_ELEM;
    for (int i = 0; i < d->nsheets; i++) nr += d->sheets[i].nrules;
    double a = now_ms();
    for (int i = 0; i < 50; i++) css_cascade(d);
    double b = now_ms();
    for (int i = 0; i < 50; i++) { d->laid = 0; layout_doc(d, d->lay_w, d->lay_h); }
    double c = now_ms();
    printf("[bench] %d elements, %d rules: a style pass %.2f ms, a layout %.2f ms\n", ne, nr, (b - a) / 50, (c - b) / 50);
    // painting the view, and which parts of it cost (a grid of 4 x 4)
    int W = d->lay_w, H = d->lay_h;
    uint16_t *fb = malloc((size_t)W * H * 2);
    if (!fb) return;
    double p0 = now_ms();
    for (int i = 0; i < 20; i++) web_paint(d, fb, W, 0, 0, W, H, 0, 0);
    printf("[bench] a paint of %dx%d %.2f ms; by parts:\n", W, H, (now_ms() - p0) / 20);
    for (int gy = 0; gy < 4; gy++) {
        for (int gx = 0; gx < 4; gx++) {
            int x = gx * W / 4, y = gy * H / 4;
            double q = now_ms();
            for (int i = 0; i < 20; i++) web_paint(d, fb, W, x, y, W / 4, H / 4, x, y);
            printf(" %6.2f", (now_ms() - q) / 20);
        }
        printf("\n");
    }
    free(fb);
}
