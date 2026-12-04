// The browser's page engine (apps/web, with QuickJS) on a Windows PC, for trying pages and scripts
// without the board: it loads a page (curl fetches it and everything it asks for), runs its scripts
// for a while as the browser does, then paints it into build/webtest/out.ppm. Built by
// tools/webtest/build.sh (mingw gcc); run from the repository's top folder:
//   build/webtest/webtest.exe <url> [seconds] [width height] [script.js to run at the end]
// Environment: WT_ACTIONS=<file> plays the user's actions after loading, one a line (page coordinates):
//   down|move|up X Y, click X Y (down, up and the click), wheel X Y DY, key NAME (left right up down home
//   end pgup pgdn backspace delete enter esc tab all), text WORDS, wait MS, shot FILE.ppm (the view now),
//   eval JS, focus (prints the focused element), select (opens the list of the <select> at the focus);
// WT_BENCH=1 times 50 style passes and layouts of the loaded page (bench.c);
// WT_NOHOP=1 runs the scripts on the main thread instead of a thread with its own stack, as the
// board does; WT_STACK=<KB> the scripts' stack limit (x86-64 frames are about twice a RISC-V's).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "web.h"

void bench(web_doc_t *d);

#define WT_DIR "build/webtest/"

static uint32_t now(void) { return GetTickCount(); }
static void log_line(const char *s) { fputs(s, stdout); fflush(stdout); }
static int dialog(int kind, const char *text, char *buf, int size) { printf("[dialog %d] %s\n", kind, text); return 0; }

static char *slurp(const char *path, int *len)
{
    FILE *f = fopen(path, "rb");
    *len = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (b) { n = (long)fread(b, 1, n, f); b[n] = 0; *len = (int)n; }
    fclose(f);
    return b;
}

// a request through curl: the status (or -1), the type, the headers ("name: value\n" each) and the body
static int fetch(const char *url, const char *method, const char *headers, const char *body, int blen,
                 char *type, int tsize, char **hdr, char **out, int *olen)
{
    char cmd[4096];
    int o = snprintf(cmd, sizeof(cmd), "curl -s -m 10 --compressed -D " WT_DIR "wt_h.txt -o " WT_DIR "wt_b.bin "
                     "-w \"%%{http_code} %%{content_type}\" -X %s", method ? method : "GET");
    for (const char *h = headers ? headers : ""; *h; ) {
        const char *e = strstr(h, "\r\n");
        if (!e) e = h + strlen(h);
        if (e > h) o += snprintf(cmd + o, sizeof(cmd) - o, " -H \"%.*s\"", (int)(e - h), h);
        h = *e ? e + 2 : e;
    }
    if (body && blen > 0) {
        FILE *f = fopen(WT_DIR "wt_req.bin", "wb");
        if (f) { fwrite(body, 1, blen, f); fclose(f); }
        o += snprintf(cmd + o, sizeof(cmd) - o, " --data-binary @" WT_DIR "wt_req.bin");
    }
    snprintf(cmd + o, sizeof(cmd) - o, " \"%s\"", url);
    remove(WT_DIR "wt_b.bin");
    remove(WT_DIR "wt_h.txt");
    char res[300] = "";
    FILE *p = _popen(cmd, "r");
    if (p) { if (!fgets(res, sizeof(res), p)) res[0] = 0; _pclose(p); }
    int st = atoi(res);
    const char *sp = strchr(res, ' ');
    snprintf(type, tsize, "%s", sp ? sp + 1 : "");
    int hl;
    char *h = slurp(WT_DIR "wt_h.txt", &hl);
    if (h) {        // "Name: value\r\n" lines, without the status line
        char *w = h, *r = strchr(h, '\n');
        for (r = r ? r + 1 : h + hl; *r; r++) if (*r != '\r') *w++ = *r;
        *w = 0;
    }
    *hdr = h;
    *out = slurp(WT_DIR "wt_b.bin", olen);
    return st ? st : -1;
}

// what the page asks for, fetched and handed back
static void pump(web_doc_t *d)
{
    int id, kind;
    char url[2048];
    while (web_next_request(d, &id, url, sizeof(url), &kind)) {
        const char *m = "GET", *h = "", *b = NULL;
        int bl = 0, len = 0, st = -1;
        if (kind == WEB_RES_FETCH) web_request_info(d, id, &m, &h, &b, &bl);
        char type[200] = "";
        char *hdr = NULL, *body = NULL;
        if (strncmp(url, "data:", 5)) st = fetch(url, m, h, b, bl, type, sizeof(type), &hdr, &body, &len);
        printf("[net] %s %s -> %d %s (%d bytes)\n", m, url, st, type, len);
        if (kind == WEB_RES_FETCH) web_resource_answer(d, id, st, type, hdr ? hdr : "", body ? body : "", len);
        else if (kind == WEB_RES_IMAGE) web_resource_image(d, id, st == 200 && body ? web_image_decode(body, len) : NULL);
        else web_resource_text(d, id, st == 200 ? body : NULL, len);
        free(hdr);
        free(body);
    }
}

// like the board's big_stack_call: another thread, with a stack of its own, while the caller waits
typedef struct { void (*fn)(void *); void *arg; } th_t;
static DWORD WINAPI th_main(LPVOID p) { th_t *t = p; t->fn(t->arg); return 0; }
static int on_stack(void (*fn)(void *), void *arg)
{
    th_t t = {fn, arg};
    HANDLE h = CreateThread(NULL, 1024 * 1024, th_main, &t, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) return -1;
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    return 0;
}

static void save_ppm(web_doc_t *d, const char *path, int W, int ph, int sy)
{
    uint16_t *fb = calloc((size_t)W * ph, 2);
    if (!fb) return;
    web_paint(d, fb, W, 0, 0, W, ph, 0, sy);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6 %d %d 255\n", W, ph);
        for (int i = 0; i < W * ph; i++) {
            uint16_t c = fb[i];
            unsigned char px[3] = {(unsigned char)((c >> 11) << 3), (unsigned char)(((c >> 5) & 63) << 2), (unsigned char)((c & 31) << 3)};
            fwrite(px, 1, 3, f);
        }
        fclose(f);
    }
    free(fb);
}

// the scripts' turns for a while, as the browser's loop gives them
static void settle(web_doc_t *d, int ms, int W, int H)
{
    uint32_t t0 = now();
    do {
        pump(d);
        int next = web_run(d);
        if (web_changed(d)) web_layout(d, W, H);
        if (ms) Sleep(next < 0 || next > 20 ? 20 : next);
    } while (now() - t0 < (uint32_t)ms);
}

// partial redraws checked: a picture kept up to date only where web_damage says, against a whole new one
static uint16_t *kept, *fresh;

static void damage_check(web_doc_t *d, int W, int H, const char *what)
{
    int x, y, w, h;
    int part = web_damage(d, &x, &y, &w, &h);
    if (!kept) {
        kept = calloc((size_t)W * H, 2);
        fresh = calloc((size_t)W * H, 2);
        if (!kept || !fresh) return;
        part = 0;
    }
    if (!part) { x = 0; y = 0; w = W; h = H; }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w > 0 && h > 0) web_paint(d, kept, W, x, y, w, h, x, y);
    web_paint(d, fresh, W, 0, 0, W, H, 0, 0);
    int bad = 0, bx0 = W, by0 = H, bx1 = -1, by1 = -1;
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++)
            if (kept[j * W + i] != fresh[j * W + i]) {
                bad++;
                if (i < bx0) bx0 = i;
                if (j < by0) by0 = j;
                if (i > bx1) bx1 = i;
                if (j > by1) by1 = j;
            }
    printf("[damage] %s: %s %d,%d %dx%d", what, part ? "part" : "all", x, y, w, h);
    if (bad) printf("  ** %d pixels differ in %d,%d-%d,%d **", bad, bx0, by0, bx1, by1);
    putchar(10);
    if (bad && getenv("WT_DMGDUMP")) {
        FILE *f = fopen(getenv("WT_DMGDUMP"), "wb");
        if (f) { fwrite(kept, 2, (size_t)W * H, f); fwrite(fresh, 2, (size_t)W * H, f); fclose(f); }
    }
    if (bad) memcpy(kept, fresh, (size_t)W * H * 2);
}

static void actions(web_doc_t *d, const char *path, int W, int H)
{
    web_layout(d, W, H);
    damage_check(d, W, H, "start");
    FILE *f = fopen(path, "r");
    if (!f) { printf("[act] no %s\n", path); return; }
    char line[1024];
    static const char *const keys[] = {"", "left", "right", "up", "down", "home", "end", "pgup", "pgdn", "backspace", "delete",
                                       "enter", "esc", "tab", "all"};
    while (fgets(line, sizeof(line), f)) {
        char *e = line + strlen(line);
        while (e > line && (e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
        char cmd[16] = "", arg[1000] = "";
        int x = 0, y = 0, dy = 0;
        sscanf(line, "%15s", cmd);
        const char *rest = line + strlen(cmd);
        while (*rest == ' ') rest++;
        snprintf(arg, sizeof(arg), "%s", rest);
        sscanf(rest, "%d %d %d", &x, &y, &dy);
        int r = -1;
        LARGE_INTEGER q0, q1, q2, qf;
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        if (!strcmp(cmd, "down")) r = web_pointer(d, WEB_PTR_DOWN, x, y);
        else if (!strcmp(cmd, "move")) r = web_pointer(d, WEB_PTR_MOVE, x, y);
        else if (!strcmp(cmd, "up")) r = web_pointer(d, WEB_PTR_UP, x, y);
        else if (!strcmp(cmd, "click")) {
            int t = web_pointer(d, WEB_PTR_DOWN, x, y);
            r = t | web_pointer(d, WEB_PTR_UP, x, y);
            web_node_t *n = web_hit(d, x, y), *ctl = NULL;
            if (n && !(t & WEB_PTR_TAKEN && web_popup_open(d))) {
                int k = web_control(d, n, &ctl), sc = web_click(d, n);
                if (sc != 1 && k == WEB_CTL_SELECT) web_select_open(d, ctl);
                else if (sc != 1 && (k == WEB_CTL_CHECK || k == WEB_CTL_RADIO) && sc != 2) { web_control_click(d, ctl); web_input_event(d, ctl); }
            }
        } else if (!strcmp(cmd, "wheel")) r = web_popup_scroll(d, x, y, dy) || web_scroll_box(d, x, y, 0, dy);
        else if (!strcmp(cmd, "key")) { for (int i = 1; i < (int)(sizeof(keys) / sizeof(keys[0])); i++) if (!strcmp(arg, keys[i])) r = web_edit_key(d, i); }
        else if (!strcmp(cmd, "text")) r = web_edit_text(d, arg);
        else if (!strcmp(cmd, "wait")) settle(d, x, W, H);
        else if (!strcmp(cmd, "eval")) web_eval(d, arg);
        else if (!strcmp(cmd, "select")) web_select_open(d, web_focus(d));
        else if (!strcmp(cmd, "focus")) {
            web_node_t *n = web_focus(d);
            printf("[act] focus %p value \"%s\"\n", (void *)n, n ? web_control_value(d, n) : "");
        } else if (!strcmp(cmd, "shot")) { web_layout(d, W, H); save_ppm(d, arg, W, H, 0); }
        QueryPerformanceCounter(&q1);
        settle(d, 0, W, H);
        web_layout(d, W, H);
        QueryPerformanceCounter(&q2);
        printf("[act] %s -> %d (%.1f ms, then %.1f ms to lay out)\n", line, r,
               (q1.QuadPart - q0.QuadPart) * 1000.0 / qf.QuadPart, (q2.QuadPart - q1.QuadPart) * 1000.0 / qf.QuadPart);
        damage_check(d, W, H, cmd);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 2) { puts("webtest <url> [seconds] [width height] [script.js]"); return 1; }
    int secs = argc > 2 ? atoi(argv[2]) : 5, W = argc > 4 ? atoi(argv[3]) : 800, H = argc > 4 ? atoi(argv[4]) : 600;
    CreateDirectoryA("build", NULL);
    CreateDirectoryA(WT_DIR, NULL);
    if (web_init("disk/System/Fonts")) { puts("no fonts in disk/System/Fonts (run from the repository's top folder)"); return 1; }
    web_host_t host = {1, now, log_line, dialog, WT_DIR "storage", getenv("WT_NOHOP") ? NULL : on_stack,
                       getenv("WT_STACK") ? atoi(getenv("WT_STACK")) * 1024 : 800 * 1024};
    web_set_host(&host);
    char type[200];
    char *hdr, *body;
    int len;
    int st = fetch(argv[1], "GET", "", NULL, 0, type, sizeof(type), &hdr, &body, &len);
    printf("[page] %d %s %d bytes\n", st, type, len);
    if (!body) return 1;
    web_doc_t *d = web_load(body, len, argv[1], type, 0);
    free(body);
    free(hdr);
    if (!d) return 1;
    web_layout(d, W, H);        // as the browser does: laid out before the scripts run
    uint32_t t0 = now(), t_scripts = 0, t_answers = 0;
    while (now() - t0 < (uint32_t)secs * 1000) {
        uint32_t a = now();
        pump(d);
        uint32_t b = now();
        int next = web_run(d);
        t_answers += b - a;
        t_scripts += now() - b;
        if (web_changed(d)) web_layout(d, W, H);
        char u[1024], *nb;
        int nl;
        if (web_navigation(d, u, sizeof(u), &nb, &nl)) { printf("[nav] %s\n", u); free(nb); }
        Sleep(next < 0 || next > 50 ? 50 : next);
    }
    if (getenv("WT_ACTIONS")) actions(d, getenv("WT_ACTIONS"), W, H);
    if (getenv("WT_BENCH")) bench(d);
    if (argc > 5) { int l; char *js = slurp(argv[5], &l); if (js) { web_eval(d, js); free(js); } }
    web_layout(d, W, H);
    int dh = web_doc_height(d);
    printf("[done] \"%s\", %d px high, scripts' memory %d KB; %u ms in web_run, %u ms in the answers (with curl)\n",
           web_title(d), dh, web_js_mem(d) / 1024, (unsigned)t_scripts, (unsigned)t_answers);
    int ph = dh < H ? H : dh > 4000 ? 4000 : dh;
    uint16_t *fb = calloc((size_t)W * ph, 2);
    if (fb) {
        web_paint(d, fb, W, 0, 0, W, ph, 0, 0);
        FILE *f = fopen(WT_DIR "out.ppm", "wb");
        if (f) {
            fprintf(f, "P6 %d %d 255\n", W, ph);
            for (int i = 0; i < W * ph; i++) {
                uint16_t c = fb[i];
                unsigned char px[3] = {(unsigned char)((c >> 11) << 3), (unsigned char)(((c >> 5) & 63) << 2), (unsigned char)((c & 31) << 3)};
                fwrite(px, 1, 3, f);
            }
            fclose(f);
        }
        free(fb);
    }
    web_free(d);
    return 0;
}
