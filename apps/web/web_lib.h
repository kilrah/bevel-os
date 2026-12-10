// The page engine as a library: /System/Web.lib, which the Browser and WLED load with lib_open
// (program interface 8) rather than each carrying its own copy (with QuickJS it is most of a
// megabyte, and the firmware carries every program it puts on the drive).
//
// A program links apps/web/bevel/client.c, calls web_lib_open once, and then uses web.h and
// web_view.h as if the engine were part of it: each function there is a small stub that calls the
// library's. The library's side is apps/web/bevel/lib.c. Both are made from the list below, so a
// function added to the engine's interface goes into WEB_LIB_FUNCS (and WEB_LIB_VERSION goes up).
#pragma once
#include "bevel.h"
#include "web.h"
#include "web_view.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEB_LIB_VERSION 1
#define WEB_LIB_PATH "/System/Web.lib"

// F(return type, name, parameters, arguments) for functions with a result, V(name, parameters, arguments)
// for those without
#define WEB_LIB_FUNCS(F, V) \
    F(int, web_init, (const char *font_dir), (font_dir)) \
    F(web_doc_t *, web_load, (const char *data, int len, const char *url, const char *content_type, int plain_text), \
      (data, len, url, content_type, plain_text)) \
    V(web_free, (web_doc_t *d), (d)) \
    F(const char *, web_title, (web_doc_t *d), (d)) \
    F(const char *, web_url, (web_doc_t *d), (d)) \
    F(const char *, web_refresh, (web_doc_t *d, int *delay_s), (d, delay_s)) \
    F(int, web_next_request, (web_doc_t *d, int *id, char *url, int size, int *kind), (d, id, url, size, kind)) \
    V(web_resource_text, (web_doc_t *d, int id, const char *text, int len), (d, id, text, len)) \
    V(web_request_info, (web_doc_t *d, int id, const char **method, const char **headers, const char **body, int *len), \
      (d, id, method, headers, body, len)) \
    V(web_resource_answer, (web_doc_t *d, int id, int status, const char *type, const char *headers, const char *body, int len), \
      (d, id, status, type, headers, body, len)) \
    F(char *, web_gunzip, (const void *data, int len, int *out_len), (data, len, out_len)) \
    F(web_image_t *, web_image_decode, (const void *data, int len), (data, len)) \
    V(web_image_free, (web_image_t *img), (img)) \
    V(web_resource_image, (web_doc_t *d, int id, web_image_t *img), (d, id, img)) \
    F(int, web_layout, (web_doc_t *d, int width, int height), (d, width, height)) \
    F(int, web_doc_height, (web_doc_t *d), (d)) \
    F(int, web_doc_width, (web_doc_t *d), (d)) \
    F(uint32_t, web_background, (web_doc_t *d), (d)) \
    V(web_paint, (web_doc_t *d, uint16_t *fb, int stride, int x, int y, int w, int h, int sx, int sy), \
      (d, fb, stride, x, y, w, h, sx, sy)) \
    F(int, web_damage, (web_doc_t *d, int *x, int *y, int *w, int *h), (d, x, y, w, h)) \
    F(web_node_t *, web_hit, (web_doc_t *d, int x, int y), (d, x, y)) \
    F(int, web_link, (web_doc_t *d, web_node_t *n, char *buf, int size), (d, n, buf, size)) \
    F(int, web_control, (web_doc_t *d, web_node_t *n, web_node_t **ctl), (d, n, ctl)) \
    F(const char *, web_control_value, (web_doc_t *d, web_node_t *ctl), (d, ctl)) \
    V(web_control_set, (web_doc_t *d, web_node_t *ctl, const char *value), (d, ctl, value)) \
    V(web_control_click, (web_doc_t *d, web_node_t *ctl), (d, ctl)) \
    F(int, web_select_options, (web_doc_t *d, web_node_t *ctl, char *buf, int size), (d, ctl, buf, size)) \
    V(web_select_set, (web_doc_t *d, web_node_t *ctl, int index), (d, ctl, index)) \
    F(int, web_form_submit, (web_doc_t *d, web_node_t *ctl, char *url, int size, char **body, int *body_len), \
      (d, ctl, url, size, body, body_len)) \
    F(int, web_form_fields, (web_doc_t *d, web_node_t *ctl), (d, ctl)) \
    F(int, web_pointer, (web_doc_t *d, int what, int x, int y), (d, what, x, y)) \
    F(int, web_edit_key, (web_doc_t *d, int key), (d, key)) \
    F(int, web_edit_text, (web_doc_t *d, const char *utf8), (d, utf8)) \
    F(int, web_edit_selection, (web_doc_t *d, char *buf, int size), (d, buf, size)) \
    V(web_select_open, (web_doc_t *d, web_node_t *sel), (d, sel)) \
    F(int, web_popup_open, (web_doc_t *d), (d)) \
    F(int, web_popup_scroll, (web_doc_t *d, int x, int y, int dy), (d, x, y, dy)) \
    F(web_node_t *, web_focus, (web_doc_t *d), (d)) \
    V(web_set_focus, (web_doc_t *d, web_node_t *n), (d, n)) \
    F(web_node_t *, web_focus_next, (web_doc_t *d, int dir, int top, int bottom), (d, dir, top, bottom)) \
    F(int, web_scroll_box, (web_doc_t *d, int x, int y, int dx, int dy), (d, x, y, dx, dy)) \
    F(web_node_t *, web_by_id, (web_doc_t *d, const char *id), (d, id)) \
    F(int, web_rect, (web_doc_t *d, web_node_t *n, int *x, int *y, int *w, int *h), (d, n, x, y, w, h)) \
    F(int, web_mem_used, (void), ()) \
    V(web_set_host, (const web_host_t *h), (h)) \
    F(int, web_scripts_on, (void), ()) \
    F(int, web_run, (web_doc_t *d), (d)) \
    V(web_eval, (web_doc_t *d, const char *code), (d, code)) \
    F(int, web_changed, (web_doc_t *d), (d)) \
    V(web_set_view, (web_doc_t *d, int scroll_x, int scroll_y), (d, scroll_x, scroll_y)) \
    F(int, web_scroll_request, (web_doc_t *d, int *x, int *y), (d, x, y)) \
    F(int, web_navigation, (web_doc_t *d, char *url, int size, char **body, int *body_len), (d, url, size, body, body_len)) \
    F(int, web_click, (web_doc_t *d, web_node_t *n), (d, n)) \
    F(int, web_submit_event, (web_doc_t *d, web_node_t *ctl), (d, ctl)) \
    V(web_input_event, (web_doc_t *d, web_node_t *ctl), (d, ctl)) \
    F(int, web_key_event, (web_doc_t *d, int down, const char *key, int code, int mods), (d, down, key, code, mods)) \
    F(int, web_js_mem, (web_doc_t *d), (d)) \
    F(web_view_t *, web_view_new, (const web_view_host_t *h), (h)) \
    V(web_view_free, (web_view_t *v), (v)) \
    V(web_view_place, (web_view_t *v, int x, int y, int w, int h), (v, x, y, w, h)) \
    F(int, web_view_open, (web_view_t *v, const char *url, const char *post, int post_len), (v, url, post, post_len)) \
    F(int, web_view_event, (web_view_t *v, const bv_event_t *e), (v, e)) \
    F(int, web_view_update, (web_view_t *v), (v)) \
    V(web_view_repaint, (web_view_t *v), (v)) \
    F(web_doc_t *, web_view_doc, (web_view_t *v), (v)) \
    F(const char *, web_view_url, (web_view_t *v), (v)) \
    F(int, web_view_back, (web_view_t *v), (v))

typedef struct {
    uint32_t version;       // WEB_LIB_VERSION
    uint32_t size;          // sizeof(web_lib_t)
#define F(r, n, p, a) r (*n) p;
#define V(n, p, a) void (*n) p;
    WEB_LIB_FUNCS(F, V)
#undef F
#undef V
} web_lib_t;

// Load the library (once; later calls return at once): 0, or -1 if the system has no lib_open, the
// file is missing, or it is another version. Until it succeeds, nothing of web.h may be called.
int web_lib_open(const bevel_api_t *os);

#ifdef __cplusplus
}
#endif
