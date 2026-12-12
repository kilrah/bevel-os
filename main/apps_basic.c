// Small built-in apps: System information, Task list, Help, Benchmark, Widget gallery.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "display.h"
#include "comp.h"
#include "esp_heap_caps.h"
#include "esp_chip_info.h"
#include "esp_psram.h"
#include "esp_flash.h"
#include "net.h"
#include "sysstats.h"
#include "usb_media.h"

// ================================================================ System information

static window_t *s_sys;
static int s_sys_timer;

static void sys_paint(widget_t *w, gfx_t *g)
{
    char line[96];
    int y = 0;
    gfx_bitmap(g, 4, 2, &icon32_logo);
    gfx_text(g, 48, 4, OS_NAME " " OS_VERSION, -1, FONT_UI_BOLD, C_TEXT);
    gfx_text(g, 48, 20, "A small desktop OS for the " OS_CHIP, -1, FONT_UI, C_TEXT);
    y = 46;
    ui_draw_groove(g, 0, y - 6, w->r.w, 2);
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    uint32_t up = os_uptime_ms() / 1000;
    const char *labels[16];
    char vals[16][64];
    int n = 0;
    labels[n] = "Processor:"; snprintf(vals[n++], 64, OS_CHIP " rev %d.%d, %d cores at %d MHz", chip.revision / 100, chip.revision % 100, chip.cores, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    labels[n] = "Memory:"; snprintf(vals[n++], 64, "%u KB free of %u KB internal RAM",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_total_size(MALLOC_CAP_INTERNAL) / 1024));
    labels[n] = "External memory:"; snprintf(vals[n++], 64, "%u KB free of %u KB PSRAM",
        (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(esp_psram_get_size() / 1024));
    labels[n] = "Flash:"; snprintf(vals[n++], 64, "%u MB", (unsigned)(flash >> 20));
    labels[n] = "Drive:"; os_disk_summary(vals[n++], 64);
    labels[n] = "SD card:"; os_sd_summary(vals[n++], 64);
    labels[n] = "USB stick:"; os_usb_summary(vals[n++], 64);
    labels[n] = "Floppy disk:"; os_floppy_summary(vals[n++], 64);
    labels[n] = "CD:"; os_cd_summary(vals[n++], 64);
    labels[n] = "Display:";
#if DISP_HAS_OVERLAYS
    snprintf(vals[n++], 64, "%d x %d DSI panel, 16-bit colour", SCREEN_W, SCREEN_H);
#else
    // no true-colour layers on the VGA scan-out: the 64 colours are all there is
    snprintf(vals[n++], 64, "%d x %d VGA monitor, 64 colours", SCREEN_W, SCREEN_H);
#endif
    labels[n] = "Network:"; net_summary(vals[n++], 64);
    labels[n] = "Uptime:"; snprintf(vals[n++], 64, "%u:%02u:%02u", (unsigned)(up / 3600), (unsigned)(up / 60 % 60), (unsigned)(up % 60));
    labels[n] = "Screen updates:"; snprintf(vals[n++], 64, "%u per second", (unsigned)wm_fps());
    for (int i = 0; i < n; i++, y += 16) {
        gfx_text(g, 4, y, labels[i], -1, FONT_UI, C_TEXT);
        gfx_text(g, 124, y, vals[i], -1, FONT_UI, C_NAVY);
    }
    (void)line;
}
static const canvas_ops_t sys_ops = {sys_paint, NULL, NULL};

static void sys_tick(void *arg)
{
    if (!s_sys) return;
    for (widget_t *w = s_sys->widgets; w; w = w->next) if (!w->text) ui_invalidate(w);
}
static void sys_destroy(window_t *w) { timer_del(s_sys_timer); s_sys = NULL; }
static void sys_ok(widget_t *w, int code) { wm_close(w->win); }

void app_system(const char *arg)
{
    if (s_sys) { wm_activate(s_sys); return; }
    window_t *w = wm_create("System", 400, 304, 0);
    w->icon = &icon16_computer;
    w->task_id = 0;
    ui_canvas(w, 12, 10, 376, 254, &sys_ops, false);
    widget_t *ok = ui_button(w, 310, 270, 78, 24, "OK", sys_ok);
    w->def_btn = ok; w->cancel_btn = ok;
    w->on_destroy = sys_destroy;
    s_sys = w;
    s_sys_timer = timer_add(1000, true, sys_tick, NULL);
    timer_owner(s_sys_timer, w);
    wm_show(w);
}

// ================================================================ Task list

static window_t *s_tl;
static widget_t *s_tl_list, *s_tl_perf;
static int s_tl_timer;
// Rows without a window: services the system runs.
enum { SVC_WEB, SVC_NET, SVC_COUNT };
static const struct { const char *name, *status; } s_svc[SVC_COUNT] = {
    [SVC_WEB] = {"Web server (remote screen)", "Service"},
    [SVC_NET] = {"Network stack", "Service"},
};
// The network stack's tasks: lwIP, the Ethernet driver's receive task, and on the P4 esp_hosted's link
// to the ESP32-C6 that does the Wi-Fi (on the S3, the Wi-Fi driver's own task).
static const char *const s_net_tasks[] = {"tcpip", "tiT", "emac", "sdio_", "eh_", "wifi", NULL};

static window_t *s_tl_wins[24];
static int s_tl_svc[24];          // for a row whose window is NULL
static int s_tl_n;
static char s_tl_mem[24][16], s_tl_cpu[24][8];

// A service's share of both cores since the last look
static int svc_cpu(int svc, uint64_t cpu_us)
{
    static uint64_t prev_us[SVC_COUNT], prev_at[SVC_COUNT];
    static int pct[SVC_COUNT];
    uint64_t now = sysstats_now_us();
    if (prev_at[svc] && now - prev_at[svc] < 200000) return pct[svc];
    if (prev_at[svc] && cpu_us >= prev_us[svc]) {    // a task that ended takes its time with it: keep the last figure
        int p = (int)((cpu_us - prev_us[svc]) * 100 / ((now - prev_at[svc]) * SYSSTATS_CORES));
        pct[svc] = p > 100 ? 100 : p;
    }
    prev_us[svc] = cpu_us;
    prev_at[svc] = now;
    return pct[svc];
}

static void tl_refresh(void *arg)
{
    if (!s_tl) return;
    int n = 0;
    for (window_t *w = wm_top(); w && n < 24; w = w->prev) {
        if ((w->flags & (WIN_HIDDEN | WIN_DEAD)) || w->owner || w == s_tl) continue;
        s_tl_wins[n] = w;
        // a loaded program has its own tasks and memory; a built-in app is measured by the window
        // manager (time) and reports its memory itself, or shows a dash
        int kb = os_task_mem_kb(w->task_id);
        if (kb < 0 && w->on_mem) kb = (int)((w->on_mem(w) + 1023) / 1024);
        if (kb >= 0) snprintf(s_tl_mem[n], 16, "%d KB", kb); else strcpy(s_tl_mem[n], "-");
        // its own tasks (a loaded program), plus what the GUI task does for its window
        int cpu = os_task_cpu(w->task_id), gui = wm_win_cpu(w);
        if (cpu < 0) cpu = gui; else if (gui > 0) cpu = cpu + gui > 100 ? 100 : cpu + gui;
        if (cpu >= 0) snprintf(s_tl_cpu[n], 8, "%d%%", cpu); else s_tl_cpu[n][0] = 0;
        n++;
    }
    uint64_t web_us;
    uint32_t web_mem;
    if (n < 24 && remote_stats(&web_us, &web_mem)) {
        s_tl_wins[n] = NULL;
        s_tl_svc[n] = SVC_WEB;
        snprintf(s_tl_mem[n], 16, "%u KB", (unsigned)((web_mem + 1023) / 1024));
        snprintf(s_tl_cpu[n], 8, "%d%%", svc_cpu(SVC_WEB, web_us));
        n++;
    }
    int64_t net_us = sysstats_runtime_of(s_net_tasks);
    if (n < 24 && net_us >= 0) {
        s_tl_wins[n] = NULL;
        s_tl_svc[n] = SVC_NET;
        strcpy(s_tl_mem[n], "-");     // lwIP's buffers come and go with the traffic
        snprintf(s_tl_cpu[n], 8, "%d%%", svc_cpu(SVC_NET, (uint64_t)net_us));
        n++;
    }
    s_tl_n = n;
    ui_listview_set_count(s_tl_list, n);
    ui_invalidate(s_tl_list);
    ui_invalidate(s_tl_perf);
}

// The Performance panel: a minute of load for each core, memory, the caches.
#define PERF_W 380
#define PERF_H 190

static void perf_graph(gfx_t *g, int x, int y, int w, int h, const uint8_t *hist, int samples)
{
    gfx_fill(g, x, y, w, h, C_BLACK);
    for (int q = 1; q < 4; q++) gfx_hline(g, x, y + h * q / 4, w, C_DKGREEN);
    for (int i = SYSSTATS_HISTORY - samples; i < SYSSTATS_HISTORY; i++) {
        int x0 = x + i * w / SYSSTATS_HISTORY, x1 = x + (i + 1) * w / SYSSTATS_HISTORY;
        int bh = (hist[i] * (h - 1) + 50) / 100;
        if (bh > 0) gfx_fill(g, x0, y + h - bh, x1 - x0 - (x1 - x0 > 2), bh, C_GREEN);
    }
    ui_draw_sunken(g, x - 2, y - 2, w + 4, h + 4);
}

// Used part of a sunken bar, and "312 of 500 KB used" after it. cached: how much of the used part
// is disk cache, shown in teal at its end.
static void perf_mem(gfx_t *g, int y, const char *label, uint32_t total, uint32_t free_b, uint32_t block, uint32_t min_b,
                     uint32_t cached, bool mb)
{
    char t[80];
    gfx_text(g, 0, y, label, -1, FONT_UI, C_TEXT);
    int bx = 96, bw = 120, used = total > free_b ? total - free_b : 0;
    gfx_fill(g, bx, y + 1, bw, 11, C_WHITE);
    if (total) {
        int uw = (int)((uint64_t)used * bw / total), cw = (int)((uint64_t)(cached < (uint32_t)used ? cached : used) * bw / total);
        if (cached && !cw) cw = 1;
        gfx_fill(g, bx, y + 1, uw - cw, 11, C_NAVY);
        gfx_fill(g, bx + uw - cw, y + 1, cw, 11, C_TEAL);
    }
    ui_draw_sunken(g, bx - 2, y - 1, bw + 4, 15);
    if (mb) snprintf(t, sizeof(t), "%u.%u of %u.%u MB used", (unsigned)(used >> 20), (unsigned)((used >> 10) * 10 >> 10) % 10,
                     (unsigned)(total >> 20), (unsigned)((total >> 10) * 10 >> 10) % 10);
    else snprintf(t, sizeof(t), "%u of %u KB used", (unsigned)(used >> 10), (unsigned)(total >> 10));
    gfx_text(g, bx + bw + 8, y, t, -1, FONT_UI, C_NAVY);
    snprintf(t, sizeof(t), "Largest free block %u KB, lowest free %u KB", (unsigned)(block >> 10), (unsigned)(min_b >> 10));
    gfx_text(g, bx, y + 16, t, -1, FONT_UI, C_DKGREY);
}

static void hit_text(char *out, int n, const char *name, int pm)
{
    if (pm < 0) snprintf(out, n, "%s -", name);
    else snprintf(out, n, "%s %d.%d%%", name, pm / 10, pm % 10);
}

static void perf_paint(widget_t *w, gfx_t *g)
{
    const sysstats_t *s = sysstats();
    char t[96];
    gfx_fill(g, 0, 0, w->r.w, w->r.h, C_FACE);
    for (int c = 0; c < SYSSTATS_CORES; c++) {
        int y = c * 38 + 2;
        snprintf(t, sizeof(t), "CPU %d", c);
        gfx_text(g, 0, y + 2, t, -1, FONT_UI_BOLD, C_TEXT);
        snprintf(t, sizeof(t), "%d%%", s->load[c]);
        gfx_text(g, 0, y + 18, t, -1, FONT_UI, C_NAVY);
        perf_graph(g, 54, y, PERF_W - 56, 32, s->hist[c], s->samples);
    }
    media_cache_t fc;
    media_floppy_cache(&fc);
    int y = 82;
    perf_mem(g, y, "Internal RAM", s->int_total, s->int_free, s->int_block, s->int_min, fc.in_psram ? 0 : fc.bytes, false);
    perf_mem(g, y + 36, "PSRAM", s->ext_total, s->ext_free, s->ext_block, s->ext_min, fc.in_psram ? fc.bytes : 0, true);
    y += 72;
    // the floppy's cylinder cache: reserved whole while a disk is mounted
    gfx_text(g, 0, y, "Disk cache", -1, FONT_UI, C_TEXT);
    if (fc.bytes) {
        // where it is shows as teal in the RAM or PSRAM bar
        int n = snprintf(t, sizeof(t), "Floppy %u KB, holds %d of %d cylinders", (unsigned)(fc.bytes >> 10),
                         fc.held, fc.cylinders);
        if (fc.dirty) snprintf(t + n, sizeof(t) - n, ", %d to write", fc.dirty);
    } else {
        strcpy(t, "none");
    }
    gfx_fill(g, 86, y + 3, 7, 7, C_TEAL);
    gfx_text(g, 96, y, t, -1, FONT_UI, C_NAVY);
    y += 18;
    gfx_text(g, 0, y, "Cache hits", -1, FONT_UI, C_TEXT);
#if CONFIG_IDF_TARGET_ESP32P4
    if (s->have_cache) {
        char a[24], b[24], c[24];
        hit_text(a, sizeof(a), "L1 code", s->l1i_hit);
        hit_text(b, sizeof(b), "L1 data", s->l1d_hit);
        hit_text(c, sizeof(c), "L2", s->l2_hit);
        snprintf(t, sizeof(t), "%s   %s   %s", a, b, c);
    } else {
        strcpy(t, "measuring...");
    }
#else
    snprintf(t, sizeof(t), "not measured (%u KB code, %u KB data cache)",
             (unsigned)(CONFIG_ESP32S3_INSTRUCTION_CACHE_SIZE / 1024), (unsigned)(CONFIG_ESP32S3_DATA_CACHE_SIZE / 1024));
#endif
    gfx_text(g, 96, y, t, -1, FONT_UI, C_NAVY);
}
static const canvas_ops_t perf_ops = {perf_paint, NULL, NULL};

static void tl_get(widget_t *lv, int i, lv_item_t *it)
{
    window_t *w = s_tl_wins[i];
    if (!w) {
        it->text = s_svc[s_tl_svc[i]].name;
        it->icon = &icon16_computer;
        it->col[0] = s_svc[s_tl_svc[i]].status;
        it->col[1] = s_tl_cpu[i];
        it->col[2] = s_tl_mem[i];
        return;
    }
    it->text = w->title;
    it->icon = w->icon;
    it->col[0] = (w->flags & WIN_HUNG) ? "Not responding" : (w->flags & WIN_MINIMIZED) ? "Minimised" : "Running";
    it->col[1] = s_tl_cpu[i];
    it->col[2] = s_tl_mem[i];
}

static window_t *tl_selected(void)
{
    int i = ui_listview_sel(s_tl_list);
    if (i < 0 || i >= s_tl_n || !wm_valid(s_tl_wins[i])) return NULL;
    return s_tl_wins[i];
}

static void tl_switch(widget_t *b, int code)
{
    window_t *w = tl_selected();
    if (w) { wm_close(s_tl); wm_activate(w); }
}

static void tl_end(widget_t *b, int code)
{
    int i = ui_listview_sel(s_tl_list);
    if (i >= 0 && i < s_tl_n && !s_tl_wins[i]) {
        msgbox(s_tl, "Tasks", s_tl_svc[i] == SVC_WEB ? "The web server is switched off in Settings."
                                                     : "The network stack is part of the system and keeps running.", MB_INFO, MB_OK);
        return;
    }
    window_t *w = tl_selected();
    if (!w) return;
    if (!os_task_kill(w->task_id)) wm_destroy(w);   // system windows are simply destroyed
    tl_refresh(NULL);
    ui_focus(s_tl_list);
}

static void tl_close(widget_t *b, int code) { wm_close(b->win); }
static void tl_list_action(widget_t *lv, int code) { if (code == UI_ACTIVATE) tl_switch(lv, 0); }
static void tl_destroy(window_t *w) { timer_del(s_tl_timer); s_tl = NULL; }

void app_tasks(const char *arg)
{
    if (s_tl) { wm_activate(s_tl); return; }
    sysstats_start();
    window_t *w = wm_create("Tasks", 420, 418, WIN_DIALOG);
    w->icon = &icon16_tasks;
    ui_label(w, 10, 8, 400, 14, "&Running tasks:");
    s_tl_list = ui_listview(w, 10, 26, 400, 124, tl_get);
    static const char *const titles[] = {"Task", "Status", "CPU", "Memory"};
    static const int widths[] = {170, 96, 50, 76};
    ui_listview_columns(s_tl_list, 4, titles, widths);
    s_tl_list->on_action = tl_list_action;
    ui_groupbox(w, 10, 158, 400, PERF_H + 30, "Performance");
    s_tl_perf = ui_canvas(w, 20, 178, PERF_W, PERF_H, &perf_ops, false);
    int by = 158 + PERF_H + 30 + 10;
    ui_button(w, 10, by, 90, 24, "&Switch To", tl_switch);
    ui_button(w, 108, by, 90, 24, "&End Task", tl_end);
    widget_t *c = ui_button(w, 332, by, 78, 24, "Close", tl_close);
    w->cancel_btn = c;
    w->on_destroy = tl_destroy;
    s_tl = w;
    tl_refresh(NULL);
    s_tl_timer = timer_add(1000, true, tl_refresh, NULL);
    timer_owner(s_tl_timer, w);
    w->focus = s_tl_list;
    wm_show(w);
}

// ================================================================ Help

static window_t *s_help;
static widget_t *s_help_list;
static const char *const s_help_rows[][2] = {
    {"ANYWHERE", NULL},
    {"Ctrl+Esc or the GUI key", "Open the Bevel menu"},
    {"Alt+Tab / Alt+Shift+Tab", "Switch windows (hold Alt, release to pick)"},
    {"Alt+F4", "Close the window; on the desktop: shut down"},
    {"Alt+Space", "Window menu: Restore, Move, Size, Minimise, Maximise, Close"},
    {"Ctrl+Alt+Del", "Task list (close a task that hangs)"},
    {"GUI+D", "Show the desktop"},
    {"GUI+E", "Open Files"},
    {"F1", "This help"},
    {"MOVING AND SIZING", NULL},
    {"Alt+Space, M / S", "Start moving / sizing with the keyboard"},
    {"Arrow keys", "Move or resize (hold Ctrl for single pixels)"},
    {"Enter / Esc", "Keep / undo the change"},
    {"DESKTOP AND TASKBAR", NULL},
    {"Arrow keys, Home, End", "Select a desktop icon"},
    {"Enter", "Open the selected icon"},
    {"Letters", "Jump to the icon starting with that letter"},
    {"Tab", "Switch between desktop icons and the taskbar"},
    {"Left / Right, Enter", "On the taskbar: pick the menu button or a window"},
    {"Esc", "On the taskbar: back to the last window"},
    {"Menu key or Shift+F10", "Desktop menu"},
    {"WINDOWS AND DIALOGS", NULL},
    {"Tab / Shift+Tab", "Next / previous control"},
    {"Arrow keys", "Move inside lists, menus, radio groups, between buttons"},
    {"Enter", "Default button, or open the selection"},
    {"Space", "Press the focused button, tick a check box"},
    {"Esc", "Cancel or close the dialog"},
    {"Alt or F10", "Go to the menu bar"},
    {"Alt+underlined letter", "Open that menu or press that button"},
    {"Home, End, PgUp, PgDn", "Jump in lists and text"},
    {"MENUS", NULL},
    {"Arrow keys", "Move; Right opens a submenu, Left closes it"},
    {"Enter", "Choose the item"},
    {"Underlined letter", "Choose that item"},
    {"Esc", "Close one level"},
    {"FILES", NULL},
    {"Enter", "Open the file or folder"},
    {"Backspace", "Go to the parent folder"},
    {"Delete", "Delete (asks first)"},
    {"F2", "Rename"},
    {"Ctrl+C / Ctrl+X / Ctrl+V", "Copy / cut / paste files"},
    {"Ctrl+N / Ctrl+Shift+N", "New text file / new folder"},
    {"F5", "Refresh"},
    {"Letters", "Jump to the next matching name"},
    {"TEXT EDITOR", NULL},
    {"Ctrl+N / Ctrl+O / Ctrl+S", "New / open / save"},
    {"Ctrl+Shift+S", "Save as"},
    {"Shift+arrows", "Select text"},
    {"Ctrl+A", "Select all"},
    {"Ctrl+C / Ctrl+X / Ctrl+V", "Copy / cut / paste"},
    {"Ctrl+F / F3", "Find / find next"},
    {"Ctrl+Home / Ctrl+End", "Start / end of the file"},
    {"Ctrl+Left / Ctrl+Right", "Previous / next word"},
    {"CALCULATOR", NULL},
    {"0-9 . + - * / %", "Type the calculation; the numeric keypad works too"},
    {"Enter or =", "Result; again repeats the last step"},
    {"Backspace / Del / Esc", "Delete a digit / clear the entry / clear all"},
    {"F9 / R / @", "Change sign / 1/x / square root"},
    {"Ctrl+M / Ctrl+R / Ctrl+L", "Memory store / recall / clear"},
    {"Ctrl+P / Ctrl+Q", "Memory add / subtract"},
    {"Ctrl+C / Ctrl+V", "Copy the result / paste a number"},
    {"Arrow keys, Space", "Pick a key on screen and press it"},
    {"PICTURE VIEWER", NULL},
    {"Arrow keys", "Scroll the picture"},
    {"Left or right drag", "Scroll the picture"},
    {"+ / -", "Zoom in / out"},
    {"F or double-click", "Fit to screen, on / off"},
#if BOARD_HAS_TOUCH
    {"Pinch with two fingers", "Zoom in / out, and move the picture"},
    {"TOUCHSCREEN", NULL},
    {"Tap", "Click"},
    {"Touch and move", "Scroll lists, text and pages; elsewhere drag"},
    {"Touch and hold", "Right click"},
#endif
    {"DOOM", NULL},
    {"Arrow keys", "Move and turn"},
    {"Ctrl / Space", "Fire / open doors and use switches"},
    {"Shift", "Run"},
    {", and .", "Step left / right"},
    {"1 to 7", "Choose a weapon"},
    {"Tab", "Map"},
    {"Esc, then arrows and Enter", "Game menu (new game, save, load, quit)"},
    {"GAMES AND APPS", NULL},
    {"Arrow keys, Space, Enter", "Play (see each game)"},
    {"Esc or Alt+F4", "Leave the game"},
};
#define HELP_N ((int)(sizeof(s_help_rows) / sizeof(s_help_rows[0])))

static void help_get(widget_t *lv, int i, lv_item_t *it)
{
    it->text = s_help_rows[i][0];
    it->col[0] = s_help_rows[i][1];
}
static void help_resize(window_t *w)
{
    ui_set_rect(s_help_list, 6, 6, wm_client_w(w) - 12, wm_client_h(w) - 12);
}
static void help_destroy(window_t *w) { s_help = NULL; }
static bool help_key(window_t *w, const event_t *e)
{
    if (e->key == K_ESC) { wm_close(w); return true; }
    return false;
}

void app_help(const char *arg)
{
    if (s_help) { wm_activate(s_help); return; }
    window_t *w = wm_create("Help: keyboard shortcuts", 480, 330, WIN_RESIZABLE);
    w->icon = &icon16_help;
    s_help_list = ui_listview(w, 6, 6, 468, 318, help_get);
    static const char *const titles[] = {"Key", "What it does"};
    static const int widths[] = {170, 280};
    ui_listview_columns(s_help_list, 2, titles, widths);
    ui_listview_set_count(s_help_list, HELP_N);
    w->on_resize = help_resize;
    w->on_destroy = help_destroy;
    w->on_key = help_key;
    s_help = w;
    wm_show(w);
}

// ================================================================ Benchmark

static window_t *s_bench;
static widget_t *s_bench_list;
static char s_bench_val[PERF_MAX][24];

static void bench_get(widget_t *lv, int i, lv_item_t *it)
{
    it->text = perf_results[i].name;
    const char *u = perf_results[i].unit;
    uint32_t v = perf_results[i].value;
    if (!strcmp(u, "KB/s")) snprintf(s_bench_val[i], 24, "%u.%u MB/s", (unsigned)(v / 1024), (unsigned)(v % 1024 * 10 / 1024));
    else if (strstr(u, "x10")) { char unit[12]; strlcpy(unit, u, sizeof(unit)); char *sp = strchr(unit, ' '); if (sp) *sp = 0; snprintf(s_bench_val[i], 24, "%u.%u %s", (unsigned)(v / 10), (unsigned)(v % 10), unit); }
    else snprintf(s_bench_val[i], 24, "%u %s", (unsigned)v, u);
    it->col[0] = s_bench_val[i];
}

static void bench_run(widget_t *b, int code)
{
    wm_busy(true);
    wm_pump(0);
    perf_run("all");
    wm_busy(false);
    ui_listview_set_count(s_bench_list, perf_count);
    comp_invalidate_all();
}
static void bench_resize(window_t *w)
{
    ui_set_rect(s_bench_list, 6, 40, wm_client_w(w) - 12, wm_client_h(w) - 46);
}
static void bench_destroy(window_t *w) { s_bench = NULL; }

void app_bench(const char *arg)
{
    if (s_bench) { wm_activate(s_bench); return; }
    window_t *w = wm_create("Benchmark", 400, 330, WIN_RESIZABLE);
    w->icon = &icon16_tasks;
    widget_t *run = ui_button(w, 6, 8, 100, 24, "&Run benchmark", bench_run);
    ui_label(w, 116, 14, 280, 14, "Takes about ten seconds. The display stays live.");
    s_bench_list = ui_listview(w, 6, 40, 388, 284, bench_get);
    static const char *const titles[] = {"Test", "Result"};
    static const int widths[] = {210, 150};
    ui_listview_columns(s_bench_list, 2, titles, widths);
    ui_listview_set_count(s_bench_list, perf_count);
    w->on_resize = bench_resize;
    w->on_destroy = bench_destroy;
    w->def_btn = run;
    s_bench = w;
    wm_show(w);
}

// ================================================================ Widget gallery

static const char *const s_fruit[] = {"Apple", "Apricot", "Banana", "Blackcurrant", "Cherry", "Cloudberry", "Damson",
    "Elderberry", "Fig", "Gooseberry", "Grape", "Kiwi", "Lemon", "Lime", "Mango", "Nectarine", "Orange", "Peach", "Pear", "Plum"};
static void fruit_get(widget_t *lv, int i, lv_item_t *it) { it->text = s_fruit[i]; it->icon = &icon16_file; }
static const char *const s_sizes[] = {"Small", "Medium", "Large", "Extra large"};
static void size_get(widget_t *dd, int i, lv_item_t *it) { it->text = s_sizes[i]; }
static void gal_hello(widget_t *b, int code)
{
    widget_t *f = b->win->user;
    char msg[96];
    snprintf(msg, sizeof(msg), "Hello, %s!", ui_textfield_get(f));
    msgbox(b->win, "Greeting", msg, MB_INFO, MB_OK);
}
static void gal_close(widget_t *b, int code) { wm_close(b->win); }
enum { GC_ABOUT = 1, GC_CLOSE, GC_A, GC_B };
static const menu_item_t gal_file[] = {{"&About...", GC_ABOUT, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0}, {"&Close\tAlt+F4", GC_CLOSE, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t gal_more[] = {{"Option &A", GC_A, NULL, NULL, MI_CHECKED}, {"Option &B", GC_B, NULL, NULL, MI_DISABLED}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t gal_bar[] = {{"&File", 0, gal_file, NULL, 0}, {"&Options", 0, gal_more, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static void gal_cmd(window_t *w, int cmd)
{
    if (cmd == GC_ABOUT) msgbox(w, "About", "A window showing every control of the Bevel toolkit.\nAll of them work from the keyboard.", MB_INFO, MB_OK);
    else if (cmd == GC_CLOSE) wm_close(w);
}

void app_gallery(const char *arg)
{
    window_t *w = wm_create("Widget Gallery", 420, 260, 0);
    w->icon = &icon16_app;
    wm_set_menubar(w, gal_bar);
    w->on_command = gal_cmd;
    ui_label(w, 12, 12, 60, 14, "&Name:");
    widget_t *f = ui_textfield(w, 60, 9, 150, "World", 40);
    w->user = f;
    ui_button(w, 220, 7, 80, 24, "Say &hello", gal_hello);
    ui_groupbox(w, 12, 40, 190, 90, "Options");
    ui_checkbox(w, 24, 58, 160, "&Check me", true);
    ui_checkbox(w, 24, 78, 160, "&Disabled box", false)->flags |= WF_DISABLED;
    ui_radio(w, 24, 100, 70, "&One", 1, true);
    ui_radio(w, 84, 100, 60, "&Two", 1, false);
    ui_radio(w, 140, 100, 60, "Th&ree", 1, false);
    ui_label(w, 12, 140, 60, 14, "&Speed:");
    ui_slider(w, 60, 134, 140, 1, 10, 5);
    ui_label(w, 12, 176, 60, 14, "Si&ze:");
    widget_t *dd = ui_dropdown(w, 60, 172, 140, size_get);
    ui_dropdown_set_count(dd, 4);
    ui_dropdown_select(dd, 1);
    ui_label(w, 216, 40, 100, 14, "&Fruit:");
    widget_t *lv = ui_listview(w, 216, 56, 192, 160, fruit_get);
    ui_listview_set_count(lv, 20);
    widget_t *c = ui_button(w, 330, 226, 78, 24, "Close", gal_close);
    w->cancel_btn = c;
    wm_show(w);
}
