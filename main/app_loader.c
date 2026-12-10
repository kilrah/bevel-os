// Loadable apps: ELF files from the drive, run with Espressif's elf_loader.
//
// Each app runs in its own task on the system core and talks to the OS only through the
// function table in apps/bevel.h. It draws into a private canvas (PSRAM) that the compositor
// blits, so a slow or hung app never blocks the desktop. Faults inside an app task are caught
// and turned into an error dialog; the task list can end an app that stopped responding.
//
// An app may start one second thread (thread_start), for work that must go on while its window
// waits for the user: the music player decodes in one. Both of an app's tasks count as the app for
// every OS call, and each is ended outside an OS call (its own in_api counter says when) so a lock
// held inside the OS is never left behind.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_elf.h"
#include "private/elf_symbol.h"
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/reent.h>
#include "esp_attr.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "riscv/rvruntime-frames.h"
#include "riscv/csr.h"
#else
#include "esp_ipc.h"
#include "xtensa_api.h"
#include "xtensa_context.h"
#endif
#include "display.h"
#include "audio.h"
#include "wm.h"
#include "apps.h"
#include "boot.h"
#include "os.h"
#include "fsutil.h"
#include "comp.h"
#include "usb_media.h"
#include "sysstats.h"
#include "app_periph.h"
#include "app_http.h"
#include "net.h"
#include "esp_timer.h"
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include "../apps/bevel.h"

#define MAX_APPS 4
#define MAX_APP_FILES 8
#define MAX_APP_LIBS 2
#define APP_MAGIC 0x42564C31  // "BVL1"

typedef struct mem_hdr { struct mem_hdr *next, *prev; uint32_t size; uint32_t magic; } mem_hdr_t;
typedef struct pend { struct pend *next; char path[]; } pend_t;  // a file handed to a running app

typedef struct {
    bool used, crashed, closing;
    int id;
    char name[40], path[300];
    TaskHandle_t task;
    TaskHandle_t worker;        // the app's second thread, or NULL
    void (*wfn)(void *);
    void *warg;
    volatile bool worker_done;  // its function returned: it waits, suspended, to be deleted with the app
    TaskHandle_t big;           // big_stack_call's task (its stack in PSRAM), or NULL; the caller waits while it runs
    int big_size;
    SemaphoreHandle_t big_go, big_done;
    void (*bfn)(void *);
    void *barg;
    volatile bool big_exit;     // exit() was called on it: the main task, still waiting, is ended with the app
    TaskHandle_t crash_task;    // which of the tasks faulted
    bool single;                // later runs hand their file to this one (single_instance)
    char *arg;                  // what it was started with, or NULL
    pend_t *pending;            // files handed over, oldest first
    esp_elf_t elf;
    struct { esp_elf_t elf; const void *out; char path[64]; bool used; } libs[MAX_APP_LIBS];   // lib_open
    window_t *win;
    widget_t *canvas_w;
    uint8_t *canvas;
    int cw, ch;
    int overlay;                // true-colour layer over the canvas, or -1
    gfx_t g;
    QueueHandle_t q;
    volatile int in_api, w_in_api;  // inside an OS call: the main task, the worker
    volatile uint32_t last_poll_ms;
    mem_hdr_t *mem;
    FILE *files[MAX_APP_FILES];
    uint32_t mem_bytes, image_bytes;
    uint32_t crash_cause, crash_pc, crash_addr;
    uint64_t cpu_rt, cpu_at;    // both tasks' run time, and when it was read (os_task_cpu)
    int cpu_pct;
    bool relaunch;              // start it again when it ends (relaunch)
    // its window's frame (win_style, win_menu): set before win_open
    int win_flags, min_w, min_h;
    void *menu_mem;             // the menu bar: its items and their labels, in one block
    menu_item_t *menubar;
    struct { int16_t id; uint8_t flags; } mstate[48];
    int busy;                   // busy(1) not yet undone
    int last_rw, last_rh;       // the last size sent as BV_RESIZE
    volatile int ending;        // being ended (app_end): its tasks stop at their next way out of the OS
    uint32_t end_since;         // when that began
    bool end_stalled;           // its next look could not get a timer (hung_check takes over)
} app_t;

static app_t s_apps[MAX_APPS];
static int s_next_id = 1;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;   // an app's lists, used by both of its tasks
static const bevel_api_t s_api;
static void *api_alloc(int bytes);
static void api_free(void *p);

static app_t *cur_app(void)
{
    TaskHandle_t t = xTaskGetCurrentTaskHandle();
    for (int i = 0; i < MAX_APPS; i++)
        if (s_apps[i].used && (s_apps[i].task == t || (s_apps[i].worker && s_apps[i].worker == t) ||
                               (s_apps[i].big && s_apps[i].big == t))) return &s_apps[i];
    return NULL;
}

// The in_api counter of whichever of the app's tasks is running
static volatile int *api_count(app_t *a)
{
    return a->worker && xTaskGetCurrentTaskHandle() == a->worker ? &a->w_in_api : &a->in_api;
}

static app_t *app_by_id(int id)
{
    for (int i = 0; i < MAX_APPS; i++) if (s_apps[i].used && !s_apps[i].ending && s_apps[i].id == id) return &s_apps[i];
    return NULL;
}

// A task of a program that is being ended stops for good where it holds nothing of the OS: on its way
// into the OS (not from inside another call) and on its way out, and waits there to be deleted.
static void __attribute__((noreturn)) app_park(void) { for (;;) vTaskSuspend(NULL); }
#define ENTER app_t *a = cur_app(); if (!a) return; volatile int *in_api_ = api_count(a); if (a->ending && !*in_api_) app_park(); (*in_api_)++
#define ENTER_R(r) app_t *a = cur_app(); if (!a) return r; volatile int *in_api_ = api_count(a); if (a->ending && !*in_api_) app_park(); (*in_api_)++
#define LEAVE do { if (--(*in_api_) == 0 && a->ending) app_park(); } while (0)

// ---------------------------------------------------------------- GUI side of an app window

static void push_event(app_t *a, const bv_event_t *e)
{
    if (a->q) xQueueSend(a->q, e, 0);
}

static void cv_paint(widget_t *w, gfx_t *g)
{
    app_t *a = w->win->user;
    if (!a || !a->canvas) return;
    if (a->overlay >= 0) disp_overlay_place(a->overlay, g->ox, g->oy);
    gfx_blit_rgb222(g, 0, 0, a->cw, a->ch, a->canvas, a->cw);
    // a window made larger than the canvas (until the program makes a new one)
    if (w->r.w > a->cw) gfx_fill(g, a->cw, 0, w->r.w - a->cw, w->r.h, C_GREY);
    if (w->r.h > a->ch) gfx_fill(g, 0, a->ch, a->cw, w->r.h - a->ch, C_GREY);
}

static bool cv_key(widget_t *w, const event_t *e)
{
    app_t *a = w->win->user;
    if (!a) return false;
    // Alt with a letter is the menu bar's; Alt with the arrows, Home and End is the program's
    if ((e->mods & MOD_ALT) && !(e->key == K_LEFT || e->key == K_RIGHT || e->key == K_UP || e->key == K_DOWN ||
                                 e->key == K_HOME || e->key == K_END)) return false;
    bv_event_t b = {.type = e->down ? BV_KEY_DOWN : BV_KEY_UP, .key = e->key, .ch = e->ch, .mods = e->mods & 7, .repeat = e->repeat};
    push_event(a, &b);
    return true;
}

static void cv_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    app_t *a = w->win->user;
    if (!a) return;
    if (type == EV_WHEEL) {
        bv_event_t b = {.type = BV_WHEEL, .key = (uint8_t)(int8_t)(btn > 100 ? 100 : btn < -100 ? -100 : btn), .x = x, .y = y};
        push_event(a, &b);
        return;
    }
    if (type != EV_MOUSE_DOWN && type != EV_MOUSE_UP && type != EV_MOUSE_MOVE) return;
    bv_event_t b = {.type = type == EV_MOUSE_DOWN ? BV_MOUSE_DOWN : type == EV_MOUSE_UP ? BV_MOUSE_UP : BV_MOUSE_MOVE,
                    .button = btn, .x = x, .y = y, .repeat = type == EV_MOUSE_DOWN ? (uint8_t)clicks : 0};
    if (b.type == BV_MOUSE_MOVE && a->q && uxQueueMessagesWaiting(a->q) > 8) return; // do not flood a slow app
    push_event(a, &b);
}
static const canvas_ops_t cv_ops = {cv_paint, cv_key, cv_mouse};

static bool appwin_close(window_t *w)
{
    app_t *a = w->user;
    if (!a) return true;
    bv_event_t b = {.type = BV_CLOSE};
    push_event(a, &b);
    a->closing = true;
    return false; // the app closes its window by returning from app_main
}

typedef struct { app_t *a; const char *title; int w, h, res; } open_req_t;

// --- the frame: a new size, menu commands

static void appwin_resize(window_t *w)
{
    app_t *a = w->user;
    if (!a || !a->canvas_w) return;
    int cw = wm_client_w(w), ch = wm_client_h(w);
    ui_set_rect(a->canvas_w, 0, 0, cw, ch);
    if (cw == a->last_rw && ch == a->last_rh) return;
    a->last_rw = cw; a->last_rh = ch;
    bv_event_t b = {.type = BV_RESIZE, .x = cw, .y = ch};
    push_event(a, &b);
}

static void appwin_command(window_t *w, int cmd)
{
    app_t *a = w->user;
    if (!a) return;
    bv_event_t b = {.type = BV_COMMAND, .x = cmd};
    push_event(a, &b);
}

static int appwin_menu_state(window_t *w, int cmd)
{
    app_t *a = w->user;
    if (!a) return 0;
    for (int i = 0; i < (int)(sizeof(a->mstate) / sizeof(a->mstate[0])); i++)
        if (a->mstate[i].id == cmd) return a->mstate[i].flags;
    return 0;
}

static void gui_open(void *arg)
{
    open_req_t *r = arg;
    app_t *a = r->a;
    r->res = -1;
    if (a->win) return;
    if (r->w < 64) r->w = 64;
    if (r->h < 32) r->h = 32;
    if (r->w > SCREEN_W) r->w = SCREEN_W;
    if (r->h > DESK_H - TITLE_H - 2 * BORDER_W - 1) r->h = DESK_H - TITLE_H - 2 * BORDER_W - 1;
    a->canvas = heap_caps_aligned_alloc(16, r->w * r->h + 16, MALLOC_CAP_SPIRAM);
    if (!a->canvas) return;
    memset(a->canvas, 0, r->w * r->h);
    a->cw = r->w; a->ch = r->h;
    gfx_init(&a->g, a->canvas, a->cw, 0, 0, a->cw, a->ch);
    window_t *w = wm_create(r->title, r->w, r->h, (a->win_flags & BV_WIN_RESIZABLE) ? WIN_RESIZABLE : 0);
    if (!w) return;
    if (a->menubar) wm_set_menubar(w, a->menubar);
    if (a->win_flags & BV_WIN_RESIZABLE) {
        w->min_w = (a->min_w > 64 ? a->min_w : 64) + (w->r.w - wm_client_w(w));
        w->min_h = (a->min_h > 32 ? a->min_h : 32) + (w->r.h - wm_client_h(w));
    }
    w->on_resize = appwin_resize;
    w->on_command = appwin_command;
    w->on_menu_state = appwin_menu_state;
    a->last_rw = r->w; a->last_rh = r->h;
    w->icon = strcasestr(a->name, "snake") || strcasestr(a->name, "doom") ? &icon16_game
            : strcasestr(a->name, "player") ? &icon16_sound : &icon16_app;
    w->user = a;
    w->task_id = a->id;
    w->on_close = appwin_close;
    a->canvas_w = ui_canvas(w, 0, 0, r->w, r->h, &cv_ops, true);
    a->win = w;
    if (w->r.w > SCREEN_W) { w->r.x = (SCREEN_W - w->r.w) / 2; w->r.y = 8; }   // full-width canvas: borders hang off the sides
    wm_show(w);
    r->res = 0;
}

static void gui_title(void *arg)
{
    open_req_t *r = arg;
    if (r->a->win) wm_set_title(r->a->win, r->title);
}

// flush and flush_rect: the canvas goes to the screen now, and the program waits for it. The
// compositor reads the canvas while it paints; a program going on drawing meanwhile (its next
// picture: a fill, then what goes over it) would have the half-drawn picture shown for a moment.
static void gui_flush(void *arg)
{
    app_t *a = arg;
    if (a->used && a->win && a->canvas_w) ui_invalidate(a->canvas_w);
    comp_flush();
}

typedef struct { app_t *a; int x, y, w, h; } rect_req_t;
static void gui_flush_rect(void *arg)
{
    rect_req_t *r = arg;
    app_t *a = r->a;
    if (a->used && a->win && !(a->win->flags & (WIN_MINIMIZED | WIN_HIDDEN | WIN_DEAD))) {
        rect_t c;
        wm_client_rect(a->win, &c);
        rect_t d = {c.x + r->x, c.y + r->y, r->w, r->h};
        if (rect_intersect(&d, &d, &c)) comp_invalidate_rect(&d);
    }
    comp_flush();
}

typedef struct { app_t *a; const char *title, *text; int buttons, res; } mb_req_t;
static void gui_msgbox(void *arg)
{
    mb_req_t *r = arg;
    r->res = msgbox(r->a->win, r->title, r->text, MB_INFO, r->buttons == BV_MB_YESNO ? MB_YESNO : MB_OK);
}

// ---------------------------------------------------------------- API (runs in the app's task)

static int api_win_open(const char *title, int w, int h)
{
    ENTER_R(-1);
    open_req_t r = {a, title ? title : a->name, w, h, -1};
    ev_call_sync(gui_open, &r);
    LEAVE;
    return r.res;
}

static void api_win_title(const char *title)
{
    ENTER;
    open_req_t r = {a, title, 0, 0, 0};
    ev_call_sync(gui_title, &r);
    LEAVE;
}

static int api_event(bv_event_t *ev, int timeout_ms)
{
    app_t *a = cur_app();
    if (!a || !ev) return 0;
    a->last_poll_ms = os_uptime_ms();
    int got = xQueueReceive(a->q, ev, timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    a->last_poll_ms = os_uptime_ms();
    return got;
}

#define DRAW(stmt) do { app_t *a = cur_app(); if (a && a->canvas) { stmt; } } while (0)
static void api_clear(int c) { DRAW(gfx_fill8(&a->g, 0, 0, a->cw, a->ch, c & 63)); }
static void api_fill(int x, int y, int w, int h, int c) { DRAW(gfx_fill8(&a->g, x, y, w, h, c & 63)); }
static void api_frame(int x, int y, int w, int h, int c) { DRAW(gfx_frame8(&a->g, x, y, w, h, c & 63)); }
static void api_pixel(int x, int y, int c) { DRAW(gfx_pixel8(&a->g, x, y, c & 63)); }
static void api_line(int x0, int y0, int x1, int y1, int c)
{
    // clamp wild coordinates so a buggy app cannot spin here for seconds
    if (x0 < -2000 || x0 > 2000 || x1 < -2000 || x1 > 2000 || y0 < -2000 || y0 > 2000 || y1 < -2000 || y1 > 2000) return;
    DRAW(gfx_line8(&a->g, x0, y0, x1, y1, c & 63));
}
static int api_text(int x, int y, const char *s, int font, int c)
{
    app_t *a = cur_app();
    if (!a || !a->canvas || !s) return 0;
    return gfx_text8(&a->g, x, y, s, -1, font < 0 || font > 2 ? 0 : font, c & 63);
}
static int api_text_width(const char *s, int font) { return s ? gfx_text_w(s, -1, font < 0 || font > 2 ? 0 : font) : 0; }
static void api_blit(int x, int y, int w, int h, const uint8_t *px)
{
    if (!px || w <= 0 || h <= 0 || w > 255 || h > 255) return;
    bitmap_t b = {w, h, 0, 0, px};
    DRAW(gfx_bitmap8(&a->g, x, y, &b));
}
// the toolkit's raised and sunken frames, in the palette bytes of a canvas
static void canvas_bevel(gfx_t *g, int x, int y, int w, int h, bool raised)
{
    uint8_t white = RGB222_8(3, 3, 3), face = RGB222_8(2, 2, 2), shadow = RGB222_8(1, 1, 1), black = RGB222_8(0, 0, 0);
    gfx_bevel8(g, x, y, w, h, raised ? white : shadow, raised ? black : white);
    gfx_bevel8(g, x + 1, y + 1, w - 2, h - 2, raised ? face : black, raised ? shadow : face);
}
static void api_bevel(int x, int y, int w, int h, int raised)
{
    DRAW(canvas_bevel(&a->g, x, y, w, h, raised));
}
static void api_flush(void)
{
    ENTER;
    ev_call_sync(gui_flush, a);
    LEAVE;
}
static void api_flush_rect(int x, int y, int w, int h)
{
    ENTER;
    rect_req_t r = {a, x, y, w, h};
    ev_call_sync(gui_flush_rect, &r);
    LEAVE;
}

static bool app_path(const char *in, char *out, int n)
{
    if (!in || strstr(in, "..")) return false;
    snprintf(out, n, "%s%s%s", DISK_ROOT, in[0] == '/' ? "" : "/", in);
    return true;
}

static int api_file_read(const char *path, void *buf, int max)
{
    ENTER_R(-1);
    char p[300];
    int n = -1;
    if (buf && max > 0 && app_path(path, p, sizeof(p))) {
        FILE *f = fopen(p, "rb");
        if (f) { n = fread(buf, 1, max, f); fclose(f); }
    }
    LEAVE;
    return n;
}

static int api_file_write(const char *path, const void *buf, int len)
{
    ENTER_R(-1);
    char p[300];
    int res = -1;
    if (buf && len >= 0 && app_path(path, p, sizeof(p))) {
        FILE *f = fopen(p, "wb");
        if (f) { res = fwrite(buf, 1, len, f) == (size_t)len ? 0 : -1; if (fclose(f) != 0) res = -1; }
    }
    LEAVE;
    return res;
}

static uint32_t api_ticks(void) { return os_uptime_ms(); }
static void api_sleep(int ms) { if (ms > 0) vTaskDelay(pdMS_TO_TICKS(ms > 10000 ? 10000 : ms)); else taskYIELD(); }
static uint32_t api_random(void) { return esp_random(); }

static void *api_alloc(int bytes)
{
    ENTER_R(NULL);
    void *res = NULL;
    if (bytes > 0 && bytes <= BOARD_APP_MEM_MAX) {
        mem_hdr_t *h = heap_caps_malloc(sizeof(mem_hdr_t) + bytes, MALLOC_CAP_SPIRAM);
        if (h) {
            h->size = bytes; h->magic = APP_MAGIC; h->prev = NULL;
            portENTER_CRITICAL(&s_mux);
            h->next = a->mem;
            if (a->mem) a->mem->prev = h;
            a->mem = h;
            a->mem_bytes += bytes;
            portEXIT_CRITICAL(&s_mux);
            res = h + 1;
        }
    }
    LEAVE;
    return res;
}

static void api_free(void *p)
{
    if (!p) return;
    ENTER;
    mem_hdr_t *h = (mem_hdr_t *)p - 1;
    if (h->magic == APP_MAGIC) {   // ignore pointers that did not come from alloc
        portENTER_CRITICAL(&s_mux);
        h->magic = 0;
        if (h->prev) h->prev->next = h->next; else a->mem = h->next;
        if (h->next) h->next->prev = h->prev;
        a->mem_bytes -= h->size;
        portEXIT_CRITICAL(&s_mux);
        free(h);
    }
    LEAVE;
}

static int api_msgbox(const char *title, const char *text, int buttons)
{
    ENTER_R(0);
    mb_req_t r = {a, title ? title : a->name, text ? text : "", buttons, 0};
    ev_call_sync(gui_msgbox, &r);
    a->last_poll_ms = os_uptime_ms();
    LEAVE;
    return r.res;
}

static void api_log(const char *text) { if (text) serial_printf("[app] %.200s\n", text); }

static uint8_t *api_canvas(int *w, int *h)
{
    app_t *a = cur_app();
    if (!a || !a->canvas) return NULL;
    if (w) *w = a->cw;
    if (h) *h = a->ch;
    return a->canvas;
}

// --- API version 2: sound and true colour

static int api_snd_play(const void *pcm, int frames, int rate, int format, int volume, int pan)
{
    app_t *a = cur_app();
    return a ? audio_play(pcm, frames, rate, format, volume, pan, a) : 0;
}
static void api_snd_set(int voice, int volume, int pan) { audio_voice_set(voice, volume, pan); }
static int api_snd_playing(int voice) { return audio_playing(voice); }
static void api_snd_stop(int voice) { audio_stop(voice); }

static void gui_key_canvas(void *arg)
{
    app_t *a = arg;
    if (a->used && a->canvas && a->overlay >= 0) {
        memset(a->canvas, DISP_OVERLAY_KEY8(a->overlay), a->cw * a->ch);
        if (a->canvas_w) ui_invalidate(a->canvas_w);
    }
}

static uint16_t *api_canvas16(int *w, int *h)
{
    ENTER_R(NULL);
    uint16_t *px = NULL;
    if (a->canvas) {
        if (a->overlay < 0) {
            a->overlay = disp_overlay_alloc(a->cw, a->ch);
            if (a->overlay >= 0) ev_call_sync(gui_key_canvas, a);   // the canvas now only says where the layer shows
        }
        px = disp_overlay_px(a->overlay, w, h);
    }
    LEAVE;
    return px;
}

static void api_flush16(void)
{
    app_t *a = cur_app();
    if (a && a->overlay >= 0) disp_overlay_update(a->overlay);
}
static void api_flush16_rect(int x, int y, int w, int h)
{
    app_t *a = cur_app();
    if (a && a->overlay >= 0) disp_overlay_update_rect(a->overlay, x, y, w, h);
}

// --- API version 3: the music stream, a second thread, file dialogs, folders, audio CDs

static int api_stream_open(int rate, int channels)
{
    ENTER_R(-1);
    int r = audio_stream_open(rate, channels, a) ? 0 : -1;
    LEAVE;
    return r;
}
// Blocks for up to timeout_ms while the stream is full, so it counts as inside the OS.
static int api_stream_write(const int16_t *pcm, int frames, int timeout_ms)
{
    ENTER_R(0);
    int r = pcm && frames > 0 ? audio_stream_write(a, pcm, frames, timeout_ms < 0 ? 0 : timeout_ms > 2000 ? 2000 : timeout_ms) : 0;
    LEAVE;
    return r;
}
// Each program has its own stream: these act on the caller's, and do nothing if it has none.
static int api_stream_queued(void) { return audio_stream_pending_frames(cur_app()); }
static void api_stream_pause(int on) { audio_stream_pause(cur_app(), on); }
static void api_stream_flush(void) { audio_stream_flush(cur_app()); }
static void api_stream_level(int volume, int pan) { audio_stream_level(cur_app(), volume, pan); }
static void api_stream_close(void) { audio_stream_close(cur_app()); }

// Which core a new task of a program goes on. On the S3, core 1 belongs to the VGA scan-out and the
// GUI (docs/PERF-S3.md), so programs stay on SYS_CORE. On the P4 the panel needs no CPU, so each task is
// pinned to the core that was less busy over the last second; a task that is only just starting has
// not shown up in that figure yet, so the cores that received one in the last two seconds count as
// busier. Pinned rather than left free because the port pins a task to whichever core it is on when
// it first uses the FPU (the player's spectrum does at once), which would put most of them on one.
static int app_core(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    static uint32_t s_given_ms[SYSSTATS_CORES];
    const sysstats_t *s = sysstats();
    uint32_t now = os_uptime_ms();
    int best = SYS_CORE, best_score = 1 << 30;
    for (int c = 0; c < SYSSTATS_CORES; c++) {
        int score = s->load[c] + (s_given_ms[c] && now - s_given_ms[c] < 2000 ? 30 : 0);
        if (score < best_score || (score == best_score && c == SYS_CORE)) { best = c; best_score = score; }
    }
    s_given_ms[best] = now ? now : 1;
    return best;
#else
    return SYS_CORE;
#endif
}

static void worker_task(void *arg)
{
    app_t *a = arg;
    a->wfn(a->warg);
    a->worker_done = true;
    for (;;) vTaskSuspend(NULL);    // deleted with the app (app_release), never by itself
}

static int api_thread_start(void (*fn)(void *), void *arg, int stack_bytes)
{
    ENTER_R(-1);
    int r = -1;
    if (fn && !a->worker && api_count(a) == &a->in_api) {
        a->wfn = fn; a->warg = arg; a->worker_done = false;
        stack_bytes = stack_bytes < 4096 ? 4096 : stack_bytes > 32768 ? 32768 : stack_bytes;
        // one above the app's own task, so a busy window does not starve it; internal RAM like the other stack
        // straight into a->worker: FreeRTOS stores the handle before the task can run (at once, if it
        // gets an idle core or this one), and cur_app() must already know it there. Its core is chosen
        // on its own, so a program's window and its work can end up on different cores.
        if (xTaskCreatePinnedToCore(worker_task, a->name, stack_bytes, a, 4, &a->worker, app_core()) == pdPASS) r = 0;
        else a->worker = NULL;
    }
    LEAVE;
    return r;
}

// big_stack_call: a task that waits for work, with its stack in PSRAM (internal RAM has no room for a big
// one). It counts as the main task (in_api): the main task waits while it runs.
static void big_task(void *arg)
{
    app_t *a = arg;
    for (;;) {
        xSemaphoreTake(a->big_go, portMAX_DELAY);
        a->bfn(a->barg);
        xSemaphoreGive(a->big_done);
    }
}

static int api_big_stack_call(void (*fn)(void *), void *arg, int stack_bytes)
{
    app_t *a = cur_app();
    if (!a || !fn) return -1;
    if (a->big && xTaskGetCurrentTaskHandle() == a->big) { fn(arg); return 0; }
    stack_bytes = stack_bytes < 16384 ? 16384 : stack_bytes > 1048576 ? 1048576 : stack_bytes;
    if (a->big && a->big_size < stack_bytes) { vTaskDeleteWithCaps(a->big); a->big = NULL; }
    if (!a->big_go) {
        a->big_go = xSemaphoreCreateBinary();
        a->big_done = xSemaphoreCreateBinary();
        if (!a->big_go || !a->big_done) return -1;
    }
    if (!a->big) {
        // on the caller's core and at its priority: it only ever runs while the caller waits
        TaskHandle_t t;
        if (xTaskCreatePinnedToCoreWithCaps(big_task, a->name, stack_bytes, a, uxTaskPriorityGet(NULL), &t, xPortGetCoreID(),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) return -1;
        a->big = t;
        a->big_size = stack_bytes;
    }
    a->bfn = fn;
    a->barg = arg;
    xSemaphoreGive(a->big_go);
    xSemaphoreTake(a->big_done, portMAX_DELAY);
    return 0;
}

// on the GUI task, with the app's tasks gone (app_end_step deleted the big-stack one)
static void big_end(app_t *a)
{
    if (a->big_go) { vSemaphoreDelete(a->big_go); a->big_go = NULL; }
    if (a->big_done) { vSemaphoreDelete(a->big_done); a->big_done = NULL; }
    a->big_exit = false;
}

static int api_thread_running(void)
{
    app_t *a = cur_app();
    return a && a->worker && !a->worker_done;
}

typedef struct { app_t *a; int save; const char *title; char *path; int size, res; } fd_req_t;
static void gui_file_dialog(void *arg)
{
    fd_req_t *r = arg;
    r->res = file_dialog(r->a->win, r->save, r->title, r->path, r->size);
}

static int api_file_dialog(int save, const char *title, char *path, int size)
{
    ENTER_R(0);
    int res = 0;
    if (path && size > 1) {
        fd_req_t r = {a, save, title ? title : (save ? "Save" : "Open"), path, size, 0};
        ev_call_sync(gui_file_dialog, &r);
        res = r.res;
    }
    a->last_poll_ms = os_uptime_ms();
    LEAVE;
    return res;
}

static int api_dir_list(const char *dir, char *buf, int size)
{
    ENTER_R(-1);
    int n = -1;
    fs_entry_t *all = NULL;
    if (dir && buf && size > 0 && !strstr(dir, "..") && (n = fs_list(dir, &all)) >= 0) {
        int used = 0, count = 0;
        buf[0] = 0;
        for (int i = 0; i < n; i++) {
            int len = strlen(all[i].name), need = len + (all[i].is_dir ? 2 : 1);
            if (used + need >= size) break;
            memcpy(buf + used, all[i].name, len);
            used += len;
            if (all[i].is_dir) buf[used++] = '/';
            buf[used++] = '\n';
            count++;
        }
        buf[used] = 0;
        n = count;
    }
    free(all);
    LEAVE;
    return n;
}

static void api_single_instance(void)
{
    app_t *a = cur_app();
    if (a) a->single = true;
}

static int api_open_next(char *path, int size)
{
    app_t *a = cur_app();
    if (!a || !path || size <= 0) return 0;
    portENTER_CRITICAL(&s_mux);
    pend_t *p = a->pending;
    if (p) a->pending = p->next;
    portEXIT_CRITICAL(&s_mux);
    if (!p) return 0;
    strlcpy(path, p->path, size);
    free(p);
    return 1;
}

static int api_cd_disc(bv_cd_disc_t *disc)
{
    ENTER_R(BV_CD_NO_DRIVE);
    int state = BV_CD_NO_DRIVE;
    media_cd_track_t *t = disc ? heap_caps_malloc(sizeof(media_cd_track_t) * 99, MALLOC_CAP_SPIRAM) : NULL;
    if (t) {
        int n = 0;
        uint32_t gen = 0;
        state = media_cd_disc(&gen, &n, t, 99);
        memset(disc, 0, sizeof(*disc));
        disc->id = gen;
        disc->tracks = n;
        for (int i = 0; i < n; i++)
            disc->track[i] = (bv_cd_track_t){t[i].number, t[i].audio, t[i].preemphasis, 0, t[i].lba, t[i].sectors};
        free(t);
    }
    LEAVE;
    return state == MEDIA_CD_READY ? BV_CD_READY : state == MEDIA_CD_EMPTY ? BV_CD_EMPTY : BV_CD_NO_DRIVE;
}

static int api_cd_read(uint32_t id, uint32_t lba, int sectors, void *buf)
{
    ENTER_R(BV_CD_ERROR);
    int r = buf && sectors > 0 && sectors <= 64 ? media_cd_read_audio(id, lba, sectors, buf) : MEDIA_CD_ERROR;
    LEAVE;
    return r == MEDIA_CD_OK ? 0 : r == MEDIA_CD_CHANGED ? BV_CD_CHANGED : BV_CD_ERROR;
}

static int api_cd_text(uint32_t id, int track, int field, char *buf, int size)
{
    ENTER_R(0);
    int r = buf ? media_cd_text(id, track, field, buf, size) : 0;
    LEAVE;
    return r;
}

static int api_cd_eject(void)
{
    ENTER_R(-1);
    int r = usb_storage_eject_volume(CD_ROOT) ? 0 : -1;
    LEAVE;
    return r;
}

// ---------------------------------------------------------------- C library for apps
// Apps may also link against the C library. Memory and files go through these wrappers so that
// everything is returned when the app ends or is ended, and exit() ends the app, not the OS.

static void *app_malloc(size_t n) { return api_alloc((int)n); }
static void app_free(void *p) { api_free(p); }
static void *app_calloc(size_t n, size_t m)
{
    size_t t = n * m;
    void *p = api_alloc((int)t);
    if (p) memset(p, 0, t);
    return p;
}
static void *app_realloc(void *p, size_t n)
{
    if (!p) return api_alloc((int)n);
    if (!n) { api_free(p); return NULL; }
    mem_hdr_t *h = (mem_hdr_t *)p - 1;
    if (h->magic != APP_MAGIC) return NULL;
    if (h->size >= n) return p;
    void *q = api_alloc((int)n);
    if (q) { memcpy(q, p, h->size); api_free(p); }
    return q;
}
static char *app_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = api_alloc((int)n);
    if (d) memcpy(d, s, n);
    return d;
}

// relative paths land in /disk/System (config files, saved games)
static const char *fix_path(const char *in, char *buf, int n)
{
    if (in[0] == '/') return in;
    while (in[0] == '.' && in[1] == '/') in += 2;
    snprintf(buf, n, DISK_ROOT "/System/%s", in);
    return buf;
}

static FILE *app_fopen(const char *path, const char *mode)
{
    ENTER_R(NULL);
    char buf[300];
    FILE *f = fopen(fix_path(path, buf, sizeof(buf)), mode);
    if (f) {
        int i;
        portENTER_CRITICAL(&s_mux);
        for (i = 0; i < MAX_APP_FILES; i++) if (!a->files[i]) { a->files[i] = f; break; }
        portEXIT_CRITICAL(&s_mux);
        if (i == MAX_APP_FILES) { fclose(f); f = NULL; }
    }
    LEAVE;
    return f;
}

static int app_fclose(FILE *f)
{
    ENTER_R(-1);
    int r = -1;
    bool mine = false;
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < MAX_APP_FILES; i++) if (a->files[i] == f) { a->files[i] = NULL; mine = true; break; }
    portEXIT_CRITICAL(&s_mux);
    if (mine) r = fclose(f);
    LEAVE;
    return r;
}

static int app_mkdir(const char *path, mode_t mode) { char b[300]; return mkdir(fix_path(path, b, sizeof(b)), mode); }
static int app_remove(const char *path) { char b[300]; return remove(fix_path(path, b, sizeof(b))); }
static int app_rename(const char *x, const char *y)
{
    char b1[300], b2[300];
    y = fix_path(y, b2, sizeof(b2));
    unlink(y);
    return rename(fix_path(x, b1, sizeof(b1)), y);
}
static int app_no_system(const char *cmd) { return -1; }
static void gui_app_exited(void *arg);
static void app_exit(int code)
{
    app_t *a = cur_app();
    if (a && a->worker && xTaskGetCurrentTaskHandle() == a->worker) {
        a->worker_done = true;          // exit() in the second thread ends that thread only
        for (;;) vTaskSuspend(NULL);
    }
    if (a && a->big && xTaskGetCurrentTaskHandle() == a->big) {
        a->big_exit = true;             // the program ends; its main task waits for this one
        ev_call(gui_app_exited, a);
        for (;;) vTaskSuspend(NULL);
    }
    if (a) { a->task = NULL; ev_call(gui_app_exited, a); }    // a->task: see app_task
    vTaskDelete(NULL);
    for (;;) { }
}
// file I/O marks the task as "inside the OS" so it is never ended while holding the drive's lock
static size_t app_fread(void *p, size_t s, size_t n, FILE *f) { ENTER_R(0); size_t r = fread(p, s, n, f); LEAVE; return r; }
static size_t app_fwrite(const void *p, size_t s, size_t n, FILE *f) { ENTER_R(0); size_t r = fwrite(p, s, n, f); LEAVE; return r; }
static int app_fseek(FILE *f, long o, int w) { ENTER_R(-1); int r = fseek(f, o, w); LEAVE; return r; }
static int app_putchar(int c) { return c; }
static int app_puts(const char *t) { return 0; }
static int app_printf(const char *fmt, ...) { return 0; }
static int app_fprintf(FILE *f, const char *fmt, ...)
{
    if (f == stdout || f == stderr) return 0;
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}
static int app_vfprintf(FILE *f, const char *fmt, va_list ap)
{
    if (f == stdout || f == stderr) return 0;
    return vfprintf(f, fmt, ap);
}

// Compiler support routines (64-bit division, double-precision arithmetic). The RISC-V toolchain's
// libgcc is not position-independent, so apps built for the P4 import these from the OS instead of
// linking libgcc. The small Xtensa apps for the S3 link their own copy (tools/build_apps.sh), but
// Doom cannot (ld asserts on libgcc's __divdi3 in a shared object) and imports them like the P4
// apps; it also needs single-precision division, which the S3's FPU leaves to libgcc.
#if CONFIG_IDF_TARGET_ESP32S3
#define LIBGCC_TARGET(X) X(__divsf3)
#else
#define LIBGCC_TARGET(X) X(__bswapsi2)
#endif
#define LIBGCC_LIST(X) LIBGCC_TARGET(X) X(__divdi3) X(__udivdi3) X(__moddi3) X(__umoddi3) X(__muldi3) X(__ashldi3) X(__lshrdi3) X(__ashrdi3) X(__clzsi2) X(__clzdi2) X(__ctzsi2) X(__adddf3) X(__subdf3) X(__muldf3) X(__divdf3) X(__extendsfdf2) X(__truncdfsf2) X(__fixdfsi) X(__fixunsdfsi) X(__floatsidf) X(__floatunsidf) X(__floatdidf) X(__fixdfdi) X(__eqdf2) X(__nedf2) X(__ltdf2) X(__ledf2) X(__gtdf2) X(__gedf2) X(__unorddf2)
#define X(n) extern void n(void);
LIBGCC_LIST(X)
#undef X

static const struct { const char *name; void *fn; } s_overrides[] = {
    {"malloc", app_malloc}, {"free", app_free}, {"calloc", app_calloc}, {"realloc", app_realloc}, {"strdup", app_strdup},
    {"fopen", app_fopen}, {"fclose", app_fclose}, {"fread", app_fread}, {"fwrite", app_fwrite}, {"fseek", app_fseek},
    {"mkdir", app_mkdir}, {"remove", app_remove}, {"rename", app_rename}, {"system", app_no_system}, {"exit", app_exit},
    {"putchar", app_putchar}, {"puts", app_puts}, {"printf", app_printf}, {"fprintf", app_fprintf}, {"vfprintf", app_vfprintf},
    // the rest of what apps may import, straight from the C library
    {"ftell", ftell}, {"fflush", fflush}, {"memcpy", memcpy}, {"memmove", memmove}, {"memset", memset}, {"memcmp", memcmp},
    {"strlen", strlen}, {"strcmp", strcmp}, {"strncmp", strncmp}, {"strcasecmp", strcasecmp}, {"strncasecmp", strncasecmp},
    {"strchr", strchr}, {"strrchr", strrchr}, {"strncpy", strncpy}, {"strcpy", strcpy}, {"strcat", strcat}, {"strstr", strstr},
    {"atoi", atoi}, {"snprintf", snprintf}, {"vsnprintf", vsnprintf}, {"sscanf", sscanf}, {"abs", abs},
    {"atof", atof}, {"strtol", strtol}, {"strtoul", strtoul}, {"strtoull", strtoull}, {"sprintf", sprintf},
    {"strlcpy", strlcpy}, {"strnlen", strnlen}, {"memchr", memchr}, {"rand", rand},
    {"isalnum", isalnum}, {"isspace", isspace}, {"tolower", tolower}, {"toupper", toupper},
    {"sqrt", sqrt}, {"sqrtf", sqrtf}, {"powf", powf}, {"logf", logf}, {"log10f", log10f}, {"fmin", fmin}, {"fmax", fmax},
    {"time", time}, {"mktime", mktime}, {"esp_timer_get_time", esp_timer_get_time},
    {"heap_caps_get_free_size", heap_caps_get_free_size}, {"heap_caps_get_largest_free_block", heap_caps_get_largest_free_block},
    {"heap_caps_get_total_size", heap_caps_get_total_size},
    {"__errno", __errno}, {"__getreent", __getreent}, {"_ctype_", (void *)_ctype_},
    // version 7: the maths and time the browser's JavaScript engine (QuickJS) needs
    {"sin", sin}, {"cos", cos}, {"tan", tan}, {"asin", asin}, {"acos", acos}, {"atan", atan}, {"atan2", atan2},
    {"sinh", sinh}, {"cosh", cosh}, {"tanh", tanh}, {"asinh", asinh}, {"acosh", acosh}, {"atanh", atanh},
    {"exp", exp}, {"expm1", expm1}, {"log", log}, {"log10", log10}, {"log1p", log1p}, {"log2", log2}, {"pow", pow},
    {"cbrt", cbrt}, {"hypot", hypot}, {"fabs", fabs}, {"floor", floor}, {"ceil", ceil}, {"trunc", trunc}, {"fmod", fmod},
    {"lrint", lrint}, {"round", round}, {"gettimeofday", gettimeofday}, {"gmtime", gmtime}, {"localtime", localtime},
#define X(n) {#n, n},
    LIBGCC_LIST(X)
#undef X
};

static uintptr_t app_resolver(const char *name)
{
    for (int i = 0; i < (int)(sizeof(s_overrides) / sizeof(s_overrides[0])); i++) {
        if (!strcmp(name, s_overrides[i].name)) return (uintptr_t)s_overrides[i].fn;
    }
    serial_printf("[app] symbol not provided by the OS: %s\n", name);
    return 0;
}

// --- API version 6: the window's frame, the clipboard, other programs, HTTP

// --- API version 8: libraries
// The library is loaded like a program (its imports from the same table) and its entry run on the
// calling task, outside the OS call, so a fault in it is the program's, as anywhere in its code.
static int api_lib_open(const char *path, const void **out)
{
    if (!out) return -1;
    *out = NULL;
    app_t *a = cur_app();
    char p[300];
    if (!a || !app_path(path, p, sizeof(p))) return -1;
    int slot = -1;
    for (int i = 0; i < MAX_APP_LIBS; i++) {
        if (a->libs[i].used && !strcasecmp(a->libs[i].path, path)) { *out = a->libs[i].out; return *out ? 0 : -1; }
        if (!a->libs[i].used && slot < 0) slot = i;
    }
    if (slot < 0 || strlen(path) >= sizeof(a->libs[0].path)) return -1;
    volatile int *in_api_ = api_count(a);
    (*in_api_)++;
    int len = 0, ok = 0;
    char *img = NULL;
    FILE *f = fopen(p, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
        img = len > 52 ? heap_caps_aligned_alloc(4, len + 4, MALLOC_CAP_SPIRAM) : NULL;
        if (img && fread(img, 1, len, f) != (size_t)len) { free(img); img = NULL; }
        fclose(f);
    }
    esp_elf_t *e = &a->libs[slot].elf;
    if (img && !memcmp(img, "\x7f" "ELF", 4)) {
        esp_elf_init(e);
        ok = esp_elf_relocate(e, (const uint8_t *)img, len) == 0;
        if (!ok) esp_elf_deinit(e);
    }
    free(img);
    if (ok) {
        portENTER_CRITICAL(&s_mux);
        a->libs[slot].used = true;
        a->libs[slot].out = NULL;
        strlcpy(a->libs[slot].path, path, sizeof(a->libs[slot].path));
        a->image_bytes += len;
        portEXIT_CRITICAL(&s_mux);
    }
    (*in_api_)--;
    if (!ok) { serial_printf("[app] %s: library %s could not be loaded\n", a->name, path); return -1; }
    const void *got = NULL;
    char *argv[2] = {(char *)&s_api, (char *)&got};
    if (esp_elf_request(e, 0, BV_LIB_MAGIC, argv) != 0) got = NULL;
    a->libs[slot].out = got;
    *out = got;
    return got ? 0 : -1;
}

static int api_win_style(int flags, int min_w, int min_h)
{
    app_t *a = cur_app();
    if (!a || a->win) return -1;
    a->win_flags = flags;
    a->min_w = min_w;
    a->min_h = min_h;
    return 0;
}

typedef struct { app_t *a; int w, h, res; } resize_req_t;
static void gui_canvas_resize(void *arg)
{
    resize_req_t *r = arg;
    app_t *a = r->a;
    r->res = -1;
    if (!a->canvas || r->w < 1 || r->h < 1 || r->w > SCREEN_W || r->h > SCREEN_H) return;
    uint8_t *c = heap_caps_aligned_alloc(16, r->w * r->h + 16, MALLOC_CAP_SPIRAM);
    if (!c) return;
    memset(c, 0, r->w * r->h);
    if (a->overlay >= 0) { disp_overlay_free(a->overlay); a->overlay = -1; }   // canvas16 makes a new one
    free(a->canvas);
    a->canvas = c;
    a->cw = r->w; a->ch = r->h;
    gfx_init(&a->g, a->canvas, a->cw, 0, 0, a->cw, a->ch);
    if (a->canvas_w) ui_invalidate(a->canvas_w);
    r->res = 0;
}
static int api_canvas_resize(int w, int h)
{
    ENTER_R(-1);
    resize_req_t r = {a, w, h, -1};
    ev_call_sync(gui_canvas_resize, &r);
    LEAVE;
    return r.res;
}

// "&File\n|1|&Open...\tCtrl+O\n|-\n&Go\n..." to the window manager's menus, in one block
static int api_win_menu(const char *spec)
{
    app_t *a = cur_app();
    if (!a || !spec || a->win) return -1;
    int tops = 0, items = 0, len = strlen(spec);
    for (const char *l = spec; *l;) {
        const char *e = strchr(l, '\n');
        if (*l == '|') items++; else if (*l != '\n') tops++;
        if (!e) break;
        l = e + 1;
    }
    if (!tops) return -1;
    size_t bytes = (tops + 1) * sizeof(menu_item_t) + (items + tops) * sizeof(menu_item_t) + len + 1;
    char *mem = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
    if (!mem) return -1;
    menu_item_t *bar = (menu_item_t *)mem, *it = bar + tops + 1;
    char *text = (char *)(it + items + tops);
    memcpy(text, spec, len + 1);
    int t = -1;
    for (char *l = text; l && *l;) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        if (*l == '|') {
            if (t >= 0) {
                if (l[1] == '-') it->label = "-";
                else {
                    it->cmd = atoi(l + 1);
                    char *lab = strchr(l + 1, '|');
                    it->label = lab ? lab + 1 : l + 1;
                }
                it++;
            }
        } else if (*l) {
            if (t >= 0) it++;                   // the end of the menu before
            t++;
            bar[t].label = l;
            bar[t].sub = it;
        }
        l = e ? e + 1 : NULL;
    }
    free(a->menu_mem);
    a->menu_mem = mem;
    a->menubar = bar;
    return 0;
}

static void api_menu_state(int id, int flags)
{
    app_t *a = cur_app();
    if (!a) return;
    int n = sizeof(a->mstate) / sizeof(a->mstate[0]), free_at = -1;
    for (int i = 0; i < n; i++) {
        if (a->mstate[i].id == id) { a->mstate[i].flags = flags; return; }
        if (!a->mstate[i].id && free_at < 0) free_at = i;
    }
    if (free_at >= 0) { a->mstate[free_at].id = id; a->mstate[free_at].flags = flags; }
}

typedef struct { app_t *a; const char *title, *prompt; char *buf; int size, res; } ib_req_t;
static void gui_input_box(void *arg)
{
    ib_req_t *r = arg;
    r->res = inputbox(r->a->win, r->title, r->prompt, r->buf, r->size) ? 1 : 0;
}
static int api_input_box(const char *title, const char *prompt, char *buf, int size)
{
    ENTER_R(0);
    int res = 0;
    if (buf && size > 0) {
        ib_req_t r = {a, title ? title : a->name, prompt ? prompt : "", buf, size, 0};
        ev_call_sync(gui_input_box, &r);
        res = r.res;
    }
    a->last_poll_ms = os_uptime_ms();
    LEAVE;
    return res;
}

typedef struct { const char *text; char *buf; int len, size; } clip_req_t;
static void gui_clip_set(void *arg) { clip_req_t *r = arg; clip_set(r->text, r->len); }
static void gui_clip_get(void *arg)
{
    clip_req_t *r = arg;
    int n = 0;
    const char *c = clip_get(&n);
    r->len = c ? n : 0;
    if (r->size > 0) {
        int k = r->len < r->size - 1 ? r->len : r->size - 1;
        if (k > 0) memcpy(r->buf, c, k);
        r->buf[k > 0 ? k : 0] = 0;
    }
}
static void api_clip_set(const char *text, int len)
{
    ENTER;
    if (text) { clip_req_t r = {text, NULL, len < 0 ? (int)strlen(text) : len, 0}; ev_call_sync(gui_clip_set, &r); }
    LEAVE;
}
static int api_clip_get(char *buf, int size)
{
    ENTER_R(0);
    clip_req_t r = {NULL, buf, 0, buf ? size : 0};
    ev_call_sync(gui_clip_get, &r);
    LEAVE;
    return r.len;
}

typedef struct { char *program, *arg; } run_req_t;
static void gui_run(void *arg)
{
    run_req_t *r = arg;
    if (strchr(r->program, '/')) os_run_elf_arg(r->program, r->arg);
    else app_launch_name(r->program, r->arg);
    free(r->program);
    free(r->arg);
    free(r);
}
static int api_run(const char *program, const char *arg)
{
    if (!program || !*program) return -1;
    run_req_t *r = malloc(sizeof(run_req_t));
    if (!r) return -1;
    r->program = strdup(program);
    r->arg = arg ? strdup(arg) : NULL;
    ev_call(gui_run, r);
    return 0;
}

static void gui_busy_on(void *arg) { wm_busy(true); }
static void gui_busy_off(void *arg) { wm_busy(false); }
static void api_busy(int on)
{
    ENTER;
    if (on) { a->busy++; ev_call_sync(gui_busy_on, NULL); }
    else if (a->busy > 0) { a->busy--; ev_call_sync(gui_busy_off, NULL); }
    LEAVE;
}

// the answer goes into the program's own memory, freed with it
static void *fetch_grow(void *old, size_t keep, size_t size)
{
    void *p = api_alloc((int)size);
    if (p && old && keep) memcpy(p, old, keep);
    if (p && old) api_free(old);
    return p;
}
static int api_fetch(const bv_fetch_t *q, bv_fetch_result_t *res)
{
    if (!q || !res) return BV_NET_UNREACHABLE;
    ENTER_R(BV_NET_UNREACHABLE);
    net_req_t r = {q->method, q->url, q->headers, q->body, q->body_len, q->max_bytes, q->timeout_ms,
                   q->cancel, q->progress, fetch_grow, api_free, &a->ending};
    net_resp_t out;
    net_request(&r, &out);
    res->status = out.status;
    res->body = out.body;
    res->len = out.len;
    res->headers = out.headers;
    strlcpy(res->type, out.type, sizeof(res->type));
    strlcpy(res->url, out.url, sizeof(res->url));
    LEAVE;
    return res->status;
}

// --- API version 5: header pins, LED strips, the network

static int api_pin_list(bv_pin_t *pins, int max) { ENTER_R(0); int r = periph_pin_list(a, pins, max); LEAVE; return r; }
static int api_pin_claim(int gpio) { ENTER_R(BV_PIN_ERR_NONE); int r = periph_pin_claim(a, a->name, gpio); LEAVE; return r; }
static void api_pin_release(int gpio) { ENTER; periph_pin_release(a, gpio); LEAVE; }
static int api_pin_mode(int gpio, int mode) { ENTER_R(-1); int r = periph_pin_mode(a, gpio, mode); LEAVE; return r; }
static void api_pin_write(int gpio, int level) { ENTER; periph_pin_write(a, gpio, level); LEAVE; }
static int api_pin_read(int gpio) { ENTER_R(-1); int r = periph_pin_read(a, gpio); LEAVE; return r; }
static int api_pin_pwm(int gpio, int freq, int bits, uint32_t duty) { ENTER_R(-1); int r = periph_pin_pwm(a, gpio, freq, bits, duty); LEAVE; return r; }
static int api_led_open(int gpio, const bv_led_timing_t *t) { ENTER_R(-1); int r = periph_led_open(a, gpio, t); LEAVE; return r; }
static int api_led_write(int strip, const uint8_t *bytes, int len) { ENTER_R(-1); int r = periph_led_write(a, strip, bytes, len); LEAVE; return r; }
static int api_led_busy(int strip) { ENTER_R(0); int r = periph_led_busy(a, strip); LEAVE; return r; }
static void api_led_close(int strip) { ENTER; periph_led_close(a, strip); LEAVE; }
static int api_net_addr(char *ip, int size, uint8_t mac[6]) { ENTER_R(0); int r = nethttp_addr(ip, size, mac); LEAVE; return r; }
static int api_http_open(int port) { ENTER_R(-1); int r = nethttp_open(a, port); LEAVE; return r; }
static int api_http_next(bv_http_req_t *req, int timeout_ms)
{
    ENTER_R(0);
    int r = req ? nethttp_next(a, req, timeout_ms < 0 ? 0 : timeout_ms > 2000 ? 2000 : timeout_ms) : 0;
    LEAVE;
    return r;
}
static int api_http_reply(int status, const char *type, const char *headers, const void *body, int len)
{
    ENTER_R(-1);
    int r = nethttp_reply(a, status, type, headers, body, len);
    LEAVE;
    return r;
}
static int api_udp_open(int port, uint32_t group) { ENTER_R(-1); int r = nethttp_udp_open(a, port, group); LEAVE; return r; }
static int api_udp_recv(int sock, void *buf, int size, uint32_t *ip, uint16_t *port) { ENTER_R(0); int r = nethttp_udp_recv(a, sock, buf, size, ip, port); LEAVE; return r; }
static int api_udp_send(int sock, uint32_t ip, uint16_t port, const void *buf, int len) { ENTER_R(-1); int r = nethttp_udp_send(a, sock, ip, port, buf, len); LEAVE; return r; }
static void api_udp_close(int sock) { ENTER; nethttp_udp_close(a, sock); LEAVE; }
static void api_relaunch(void) { app_t *a = cur_app(); if (a) a->relaunch = true; }

static const bevel_api_t s_api = {
    BEVEL_API_VERSION, api_win_open, api_win_title, api_event, api_clear, api_fill, api_frame, api_pixel, api_line,
    api_text, api_text_width, api_blit, api_bevel, api_flush, api_flush_rect, api_file_read, api_file_write,
    api_ticks, api_sleep, api_random, api_alloc, api_free, api_msgbox, api_log, api_canvas,
    api_snd_play, api_snd_set, api_snd_playing, api_snd_stop, api_canvas16, api_flush16,
    api_stream_open, api_stream_write, api_stream_queued, api_stream_pause, api_stream_flush, api_stream_level,
    api_stream_close, api_thread_start, api_thread_running, api_file_dialog, api_dir_list, api_single_instance,
    api_open_next, api_cd_disc, api_cd_read, api_cd_text, api_cd_eject,
    api_flush16_rect,
    api_pin_list, api_pin_claim, api_pin_release, api_pin_mode, api_pin_write, api_pin_read, api_pin_pwm,
    api_led_open, api_led_write, api_led_busy, api_led_close,
    api_net_addr, api_http_open, api_http_next, api_http_reply,
    api_udp_open, api_udp_recv, api_udp_send, api_udp_close,
    api_relaunch,
    api_win_style, api_canvas_resize, api_win_menu, api_menu_state, api_input_box, api_clip_set, api_clip_get,
    api_run, api_busy, api_fetch, net_error_text,
    api_big_stack_call,
    api_lib_open,
};

// ---------------------------------------------------------------- lifecycle

static void gui_cleanup(void *arg)
{
    app_t *a = arg;
    if (a->win) { a->win->user = NULL; a->win->on_close = NULL; wm_destroy(a->win); a->win = NULL; }
    a->canvas_w = NULL;         // it went with the window
}

// Free everything an app owned. GUI task, once all of the app's tasks are gone.
static void app_release(app_t *a)
{
    big_end(a);
    audio_stop_owner(a);
    while (a->busy > 0) { a->busy--; wm_busy(false); }
    periph_release_owner(a);
    nethttp_release_owner(a);
    gui_cleanup(a);
    if (a->overlay >= 0) { disp_overlay_free(a->overlay); a->overlay = -1; }
    for (int i = 0; i < MAX_APP_FILES; i++) if (a->files[i]) { fclose(a->files[i]); a->files[i] = NULL; }
    for (mem_hdr_t *h = a->mem; h;) { mem_hdr_t *n = h->next; free(h); h = n; }
    a->mem = NULL;
    free(a->canvas);
    a->canvas = NULL;
    // not the program's global destructors (.fini_array): its memory is already gone, and they would
    // run on this task, where a fault stops the whole system
    a->elf.fini_count = 0;
    esp_elf_deinit(&a->elf);
    for (int i = 0; i < MAX_APP_LIBS; i++) {
        if (!a->libs[i].used) continue;
        a->libs[i].elf.fini_count = 0;
        esp_elf_deinit(&a->libs[i].elf);
        a->libs[i].used = false;
    }
    if (a->q) { vQueueDelete(a->q); a->q = NULL; }
    for (pend_t *p = a->pending; p;) { pend_t *n = p->next; free(p); p = n; }
    a->pending = NULL;
    free(a->arg);
    a->arg = NULL;
    free(a->menu_mem);          // the window (and its menu bar) went with gui_cleanup
    a->menu_mem = NULL;
    a->menubar = NULL;
    a->win_flags = a->min_w = a->min_h = 0;
    memset(a->mstate, 0, sizeof(a->mstate));
    a->used = false;
}

// Ending a program. A task must not be deleted inside an OS call: a lock taken there, or what the call
// had allocated (a network connection: its buffers and socket, about 11 KB of internal RAM), would be
// lost for good, and the internal heap runs out after a few such ends. So the window goes at once,
// the program is marked as ending (a fetch in progress stops at its next check; ENTER and LEAVE stop
// a task at its next way into or out of the OS), and each task is deleted once it is outside the OS,
// looked at again every 50 ms. One that has not come out after END_WAIT_MS (a connection attempt
// lasts up to 12 s) is deleted anyway.
#define END_WAIT_MS 30000

// Delete task t if it is outside the OS, or anyway with force. Never waits.
static bool task_try_end(TaskHandle_t t, volatile int *in_api, bool caps, bool force)
{
    if (!force && *in_api) return false;
    vTaskSuspend(t);
    if (!force && *in_api) { vTaskResume(t); return false; }   // it went in just now
    if (caps) vTaskDeleteWithCaps(t); else vTaskDelete(t);
    return true;
}

static void app_end_step(void *arg)
{
    app_t *a = arg;
    if (!a->used || !a->ending) return;
    a->end_stalled = false;
    bool force = os_uptime_ms() - a->end_since > END_WAIT_MS;
    // the worker, then the big-stack task: the main task waits for it, and they share in_api
    if (a->worker) { if (!task_try_end(a->worker, &a->w_in_api, false, force)) goto later; a->worker = NULL; }
    if (a->big) { if (!task_try_end(a->big, &a->in_api, true, force)) goto later; a->big = NULL; }
    if (a->task) { if (!task_try_end(a->task, &a->in_api, false, force)) goto later; a->task = NULL; }
    if (force) ESP_LOGW("apps", "%s: a task still inside the OS after %d s was deleted anyway", a->name, END_WAIT_MS / 1000);
    bool again = a->relaunch && !a->crashed;
    char path[300], *start_arg = again && a->arg ? strdup(a->arg) : NULL;
    strlcpy(path, a->path, sizeof(path));
    app_release(a);
    if (again) os_run_elf_arg(path, start_arg);
    free(start_arg);
    return;
later:
    if (!timer_add(50, false, app_end_step, a)) a->end_stalled = true;   // no timer free: hung_check looks again
}

// GUI task: end the app, whichever of its tasks are still there (a->task, a->worker, a->big).
static void app_end(app_t *a)
{
    if (!a->used || a->ending) return;
    a->ending = 1;
    a->end_since = os_uptime_ms();
    gui_cleanup(a);
    app_end_step(a);
}

static void gui_app_exited(void *arg)
{
    app_t *a = arg;
    if (!a->used || a->ending) return;
    vTaskDelay(pdMS_TO_TICKS(20)); // let the task finish deleting itself
    if (!a->big_exit) a->task = NULL;  // gone; after exit() on the big stack the main task still waits
    app_end(a);
}

static void app_task(void *arg)
{
    app_t *a = arg;
    char *argv[2] = {(char *)&s_api, a->arg ? a->arg : a->path};   // the file it was opened with, or its own path
    a->last_poll_ms = os_uptime_ms();
    esp_elf_request(&a->elf, 0, APP_MAGIC, argv);
    a->task = NULL;     // before the handle goes stale: the Tasks window reads it (os_task_cpu)
    ev_call(gui_app_exited, a);
    vTaskDelete(NULL);
}

static void gui_app_crashed(void *arg)
{
    app_t *a = arg;
    if (!a->used) return;
    char name[40], msg[200];
    strlcpy(name, a->name, sizeof(name));
#if CONFIG_IDF_TARGET_ESP32P4
    static const char *const causes[] = {[0] = "a jump to an invalid address", [1] = "a jump to an invalid address",
        [2] = "an illegal instruction", [3] = "a breakpoint", [4] = "an unaligned memory access", [5] = "reading an invalid address",
        [6] = "an unaligned memory access", [7] = "writing to an invalid address"};
    const char *why = a->crash_cause < 8 && causes[a->crash_cause] ? causes[a->crash_cause] : "an error";
#else
    static const char *const causes[] = {[0] = "an illegal instruction", [2] = "a bad instruction address", [3] = "a memory access error",
        [6] = "a division by zero", [9] = "an unaligned memory access", [20] = "a jump to an invalid address",
        [28] = "reading an invalid address", [29] = "writing to an invalid address"};
    const char *why = a->crash_cause < 30 && causes[a->crash_cause] ? causes[a->crash_cause] : "an error";
#endif
    snprintf(msg, sizeof(msg), "%s has stopped because of %s (at 0x%08x, address 0x%08x).\n\nIt was closed. Everything else keeps running.",
             name, why, (unsigned)a->crash_pc, (unsigned)a->crash_addr);
    serial_printf("[app] %s crashed: cause %u pc %08x addr %08x\n", name, (unsigned)a->crash_cause, (unsigned)a->crash_pc, (unsigned)a->crash_addr);
    // the faulting task waits in app_crash_landing, outside the OS; the others end with the app
    if (a->crash_task == a->big) {
        vTaskDeleteWithCaps(a->big);
        a->big = NULL;
    } else {
        vTaskDelete(a->crash_task);
        if (a->crash_task == a->worker) a->worker = NULL;
        if (a->crash_task == a->task) a->task = NULL;
    }
    app_end(a);
    msgbox(NULL, "Program error", msg, MB_ERROR, MB_OK);
}

// The faulting app task resumes here instead of at the bad instruction.
static void app_crash_landing(void)
{
    app_t *a = cur_app();
    if (a) { a->crashed = true; ev_call(gui_app_crashed, a); }
    for (;;) vTaskSuspend(NULL);
}

#if CONFIG_IDF_TARGET_ESP32P4
// Every CPU exception that is not an interrupt passes through here (the linker wraps ESP-IDF's
// xt_unhandled_exception, see main/CMakeLists.txt). A fault in an app's own code is turned into a
// jump to the landing function; anything else goes on to the normal panic handler.
extern void __real_xt_unhandled_exception(void *frame);
void IRAM_ATTR __wrap_xt_unhandled_exception(void *frame)
{
    RvExcFrame *f = frame;
    app_t *a = xPortInIsrContext() ? NULL : cur_app();
    if (!a || a->crashed || *api_count(a) || f->mcause >= 8) { __real_xt_unhandled_exception(frame); return; }
    a->crash_task = xTaskGetCurrentTaskHandle();
    a->crash_cause = f->mcause;
    a->crash_pc = f->mepc;
    a->crash_addr = RV_READ_CSR(mtval);
    f->mepc = (uint32_t)app_crash_landing;
}
#else
// On the S3 the exception table is per core, so a handler is installed on each of them; a fault in
// an app's own code jumps to the landing function, anything else goes on to the panic handler.
static void app_exception(XtExcFrame *frame)
{
    extern void xt_unhandled_exception(XtExcFrame *frame);
    app_t *a = xPortInIsrContext() ? NULL : cur_app();
    if (!a || a->crashed || *api_count(a)) { xt_unhandled_exception(frame); return; }
    a->crash_task = xTaskGetCurrentTaskHandle();
    a->crash_cause = frame->exccause;
    a->crash_pc = frame->pc;
    a->crash_addr = frame->excvaddr;
    frame->pc = (uint32_t)app_crash_landing;
    frame->ps &= ~(3u << 16);       // CALLINC = 0, so the landing function's ENTRY does not rotate the window
    frame->lcount = 0;
}

static void install_handlers(void *arg)
{
    static const int causes[] = {0, 2, 3, 6, 9, 20, 28, 29};
    for (int i = 0; i < (int)(sizeof(causes) / sizeof(causes[0])); i++) xt_set_exception_handler(causes[i], app_exception);
}
#endif

void app_loader_init(void)
{
    elf_set_symbol_resolver(app_resolver);
    periph_init();
#if CONFIG_IDF_TARGET_ESP32S3
    install_handlers(NULL);                                     // this core
    esp_ipc_call_blocking(1 - xPortGetCoreID(), install_handlers, NULL);   // and the other one
#endif
}

// A file opened with a program that asked for one window per file set (single_instance) goes to the
// copy of it that is running, the one used last if there are several. Starting the program itself,
// with no file, always starts another copy.
static bool hand_over(const char *path, const char *arg)
{
    if (!arg || !arg[0]) return false;
    app_t *to = NULL;
    for (window_t *w = wm_top(); w && !to; w = w->prev)     // the front-most window is the one used last
        for (int i = 0; i < MAX_APPS; i++) {
            app_t *a = &s_apps[i];
            if (a->used && a->single && a->win == w && !strcasecmp(a->path, path)) { to = a; break; }
        }
    for (int i = 0; i < MAX_APPS && !to; i++) {             // still starting up: no window yet
        app_t *a = &s_apps[i];
        if (a->used && !a->ending && a->single && !strcasecmp(a->path, path)) to = a;
    }
    if (!to) return false;
    pend_t *p = malloc(sizeof(pend_t) + strlen(arg) + 1);
    if (p) {
        strcpy(p->path, arg);
        p->next = NULL;
        portENTER_CRITICAL(&s_mux);
        pend_t **e = &to->pending;
        while (*e) e = &(*e)->next;
        *e = p;
        portEXIT_CRITICAL(&s_mux);
        bv_event_t b = {.type = BV_OPEN};
        push_event(to, &b);
    }
    if (to->win) wm_activate(to->win);
    return true;
}

void os_run_elf(const char *path) { os_run_elf_arg(path, NULL); }

// The stack a program asks for (a section .bv_stack holding the size in bytes, see apps/bevel.h), or 0
static int elf_stack_request(const uint8_t *img, int len)
{
    if (len < 52 || img[4] != 1) return 0;                          // ELF32 only
    uint32_t shoff = img[32] | img[33] << 8 | img[34] << 16 | (uint32_t)img[35] << 24;
    int shentsize = img[46] | img[47] << 8, shnum = img[48] | img[49] << 8, shstrndx = img[50] | img[51] << 8;
    if (shentsize < 40 || shstrndx >= shnum || shoff + (uint64_t)shnum * shentsize > (uint64_t)len) return 0;
    #define SH_U32(i, f) ({ const uint8_t *p_ = img + shoff + (i) * shentsize + (f); (uint32_t)(p_[0] | p_[1] << 8 | p_[2] << 16 | (uint32_t)p_[3] << 24); })
    uint32_t stroff = SH_U32(shstrndx, 16), strsize = SH_U32(shstrndx, 20);
    if (stroff + (uint64_t)strsize > (uint64_t)len) return 0;
    for (int i = 0; i < shnum; i++) {
        uint32_t name = SH_U32(i, 0), off = SH_U32(i, 16), size = SH_U32(i, 20);
        if (name + 10 > strsize || memcmp(img + stroff + name, ".bv_stack", 10)) continue;
        if (size < 4 || off + 4 > (uint32_t)len) return 0;
        return img[off] | img[off + 1] << 8 | img[off + 2] << 16 | (int)img[off + 3] << 24;
    }
    #undef SH_U32
    return 0;
}

void os_run_elf_arg(const char *path, const char *arg)
{
    if (hand_over(path, arg)) return;
    app_t *a = NULL;
    for (int i = 0; i < MAX_APPS; i++) if (!s_apps[i].used) { a = &s_apps[i]; break; }
    if (!a) { msgbox(NULL, "Programs", "Too many programs are running. Close one first.", MB_WARN, MB_OK); return; }
    wm_busy(true);
    wm_pump(0);
    int len = 0;
    char *img = NULL;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
        img = heap_caps_aligned_alloc(4, len + 4, MALLOC_CAP_SPIRAM);
        if (img && fread(img, 1, len, f) != (size_t)len) { free(img); img = NULL; }
        fclose(f);
    }
    const char *err = NULL;
    // big programs (Doom) recurse deeply; the stack must be internal RAM because the drive is flash. A
    // program can ask for its size (a small one whose library does the deep work, say)
    int stack = img && len > 100000 ? BOARD_APP_BIG_STACK : 8192;
    int want = img ? elf_stack_request((const uint8_t *)img, len) : 0;
    if (want > 0) stack = want < 8192 ? 8192 : want > 65536 ? 65536 : want;
    memset(a, 0, sizeof(*a));
    a->overlay = -1;
    if (!img) err = "The program file could not be read.";
    else if (len < 52 || memcmp(img, "\x7f" "ELF", 4)) err = "This file is not a program for Bevel OS.";
    else {
        esp_elf_init(&a->elf);
        if (esp_elf_relocate(&a->elf, (const uint8_t *)img, len) != 0) { esp_elf_deinit(&a->elf); err = "The program could not be loaded (it may be damaged or built for another system)."; }
    }
    free(img);
    wm_busy(false);
    if (err) { msgbox(NULL, "Programs", err, MB_ERROR, MB_OK); return; }
    strlcpy(a->path, path, sizeof(a->path));
    strlcpy(a->name, fs_basename(path), sizeof(a->name));
    char *dot = strrchr(a->name, '.');
    if (dot) *dot = 0;
    a->id = s_next_id++;
    a->image_bytes = len;
    if (arg && arg[0]) a->arg = strdup(arg);
    a->q = xQueueCreate(32, sizeof(bv_event_t));
    a->used = true;
    if (xTaskCreatePinnedToCore(app_task, a->name, stack, a, 3, &a->task, app_core()) != pdPASS) {
        app_release(a);
        msgbox(NULL, "Programs", "Not enough memory to start the program.", MB_ERROR, MB_OK);
    }
}

// For the serial console: where each running program's tasks are, how much CPU time they have had,
// and how close they have come to the end of their stacks.
void app_stack_report(void)
{
    for (int i = 0; i < MAX_APPS; i++) {
        app_t *a = &s_apps[i];
        if (!a->used || !a->task) continue;
        for (int k = 0; k < 3; k++) {
            TaskHandle_t t = k == 2 ? a->big : k ? a->worker : a->task;
            if (!t) continue;
            serial_printf("app %s%s: core %d, %u ms of CPU, %u bytes of stack never used\n", a->name, k == 2 ? " big stack" : k ? " worker" : "",
                          (int)xTaskGetCoreID(t), (unsigned)(sysstats_task_runtime(t) / 1000),
                          (unsigned)uxTaskGetStackHighWaterMark(t));
        }
    }
}

// Share of the whole processor (both cores) the program's two tasks used since the previous call,
// which the Tasks window makes once a second; the first call gives 0.
int os_task_cpu(int task_id)
{
    app_t *a = app_by_id(task_id);
    if (!a) return -1;
    uint64_t now = sysstats_now_us();
    uint64_t rt = sysstats_task_runtime(a->task) + sysstats_task_runtime(a->worker) + sysstats_task_runtime(a->big);
    if (a->cpu_at && now - a->cpu_at >= 200000) {
        int pct = (int)((rt - a->cpu_rt) * 100 / ((now - a->cpu_at) * SYSSTATS_CORES));
        a->cpu_pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    } else if (a->cpu_at) {
        return a->cpu_pct;      // asked again too soon: keep the last answer and its starting point
    }
    a->cpu_rt = rt;
    a->cpu_at = now;
    return a->cpu_pct;
}

int os_task_mem_kb(int task_id)
{
    app_t *a = app_by_id(task_id);
    if (!a) return -1;
    return (a->mem_bytes + a->image_bytes + a->cw * a->ch + 8192 + 1023) / 1024;
}

bool os_task_kill(int task_id)
{
    app_t *a = app_by_id(task_id);
    if (!a) return false;
    app_end(a);                         // each task outside of an OS call, so no lock is left held
    return true;
}

// Mark windows of apps that stopped reading their events.
static void hung_check(void *arg)
{
    uint32_t now = os_uptime_ms();
    for (int i = 0; i < MAX_APPS; i++) {
        app_t *a = &s_apps[i];
        if (a->used && a->end_stalled) app_end_step(a);
        if (!a->used || !a->win) continue;
        bool hung = a->q && uxQueueMessagesWaiting(a->q) > 0 && now - a->last_poll_ms > 3000;
        bool was = a->win->flags & WIN_HUNG;
        if (hung != was) {
            if (hung) a->win->flags |= WIN_HUNG; else a->win->flags &= ~WIN_HUNG;
            wm_invalidate(a->win);
        }
        if (hung && a->closing) {
            // asked to close and not answering: offer to end it
            a->closing = false;
            char msg[120];
            snprintf(msg, sizeof(msg), "%s is not responding.\nEnd it now?", a->name);
            int id = a->id;
            if (msgbox(a->win, "Program not responding", msg, MB_WARN, MB_YESNO) == ID_YES) os_task_kill(id);
            return;
        }
    }
}

// ---------------------------------------------------------------- programs on the drive

#define MAX_DISK_APPS 16
static char s_sd_file[MAX_DISK_APPS][68], s_sd_disp[MAX_DISK_APPS][68];
static int s_sd_n;

void app_sd_rescan(void)
{
    fs_entry_t *all;
    int n = fs_list(DISK_ROOT "/Apps", &all);
    s_sd_n = 0;
    for (int i = 0; i < n && s_sd_n < MAX_DISK_APPS; i++) {
        if (all[i].is_dir || strcasecmp(fs_ext(all[i].name), "elf")) continue;
        strlcpy(s_sd_file[s_sd_n], all[i].name, 68);
        strlcpy(s_sd_disp[s_sd_n], all[i].name, 68);
        char *dot = strrchr(s_sd_disp[s_sd_n], '.');
        if (dot) *dot = 0;
        s_sd_n++;
    }
    free(all);
}

int app_sd_count(void) { return s_sd_n; }
const char *app_sd_name(int i) { return s_sd_disp[i]; }
bool app_sd_is_game(int i) { return strcasestr(s_sd_disp[i], "snake") || strcasestr(s_sd_disp[i], "doom") || strcasestr(s_sd_disp[i], "game"); }
void app_launch_sd(int i)
{
    if (i < 0 || i >= s_sd_n) return;
    char p[300];
    snprintf(p, sizeof(p), DISK_ROOT "/Apps/%s", s_sd_file[i]);
    os_run_elf(p);
}

// The desktop's Player icon and sound files open the music player, which is a program on the drive
// (apps/Player.c) rather than part of the OS. A file joins the playlist of the player used last; the
// icon or menu entry with no file opens another player, and their sound is mixed.
void app_player(const char *arg)
{
    os_run_elf_arg(DISK_ROOT "/Apps/Player.elf", arg);
}

// the web browser is a program too (apps/Browser.c): an address for it, or NULL for its home page
void app_browser(const char *arg)
{
    os_run_elf_arg(DISK_ROOT "/Apps/Browser.elf", arg);
}

void app_loader_start(void)
{
    boot_sub(BOOT_STAGE_APPS, 0, 2, "reading /disk/Apps");
    app_loader_init();
    app_sd_rescan();
    char detail[32];
    snprintf(detail, sizeof(detail), "%d on the card", s_sd_n);
    boot_sub(BOOT_STAGE_APPS, 1, 2, detail);
    timer_add(1000, true, hung_check, NULL);
    sysstats_start();       // core loads, for placing programs (app_core)
    boot_sub(BOOT_STAGE_APPS, 2, 2, "watching for hangs");
}
