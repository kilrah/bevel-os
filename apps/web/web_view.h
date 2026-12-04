// A web view: a page in a part of a Bevel OS program's window, with what a browser does around it.
// It loads pages and the files they want, runs their scripts, lays them out and paints them on the
// window's true-colour layer (canvas16) in its rectangle, and takes the pointer, the wheel and the
// keys over it: links, forms, text fields, sliders, lists, scrolling (dragging scrolls, for touch).
//
// The program gives it its events and calls web_view_update in its loop. Requests go to the
// program's fetch first, which can answer them itself (WLED answers its own pages without the
// network); the rest are fetched with the OS's fetch, which waits for the whole answer: a view is for
// pages whose files come quickly (a program's own, a device on the local network). The Browser does
// its loading on a thread of its own instead, around the engine itself.
//
// The view uses the OS's table it was loaded with (in the library: lib.c). One view per program: the
// scripts' settings (web_set_host) are the program's.
#pragma once
#include "bevel.h"
#include "web.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct web_view web_view_t;

// An answer to a request, as the program's fetch gives it
typedef struct {
    int status;             // the HTTP status (200...), or a BV_NET_* error
    char type[96];          // its Content-Type
    char *headers;          // "name: value\n" each, or NULL; allocated (malloc), the view frees it
    char *body;             // allocated, or NULL; the view frees it. Content-Encoding: gzip is undone.
    int len;
} web_answer_t;

typedef struct {
    void *ctx;
    // Answer a request itself: 1 if *a is the answer, 0 to have the view fetch it with the OS. method is
    // "GET", "POST"...; headers "Name: value\r\n" each, or ""; body len bytes (0: none).
    int  (*fetch)(void *ctx, const char *url, const char *method, const char *headers, const char *body, int len,
                  web_answer_t *a);
    // Optional. A page is to be opened in place of this one (a link, a form, a script): 1 if the program
    // took care of it, 0 to let the view open it.
    int  (*navigate)(void *ctx, const char *url);
    void (*title)(void *ctx, const char *title);    // optional: the page's title, when it changes
    void (*status)(void *ctx, const char *text);    // optional: what is under the pointer ("" for nothing)
    const char *storage_dir;    // where the scripts' localStorage keeps its files, or NULL
    int scripts;                // 1: run the pages' scripts
} web_view_host_t;

// A view (its fonts loaded the first time: NULL if they are missing, see web_init). The host is copied.
web_view_t *web_view_new(const web_view_host_t *h);
void web_view_free(web_view_t *v);
// Where it is in the window's canvas16 (it paints there and nowhere else)
void web_view_place(web_view_t *v, int x, int y, int w, int h);
// Open an address (post: a form's body to send with POST, or NULL). 0, or the error (an HTTP status, or
// BV_NET_*): a page telling it is shown then.
int  web_view_open(web_view_t *v, const char *url, const char *post, int post_len);
// An event of the window: 1 if it was the view's (the pointer over it, a key while it has the keys).
int  web_view_event(web_view_t *v, const bv_event_t *e);
// The view's turn, in the program's loop: answers for the page, its scripts, and painting what changed
// (shown at once with flush16_rect). Returns the milliseconds until it wants another (-1: only after
// an event); call it after the events in any case.
int  web_view_update(web_view_t *v);
// Paint all of it on the next update (the program drew over it)
void web_view_repaint(web_view_t *v);
web_doc_t *web_view_doc(web_view_t *v);
const char *web_view_url(web_view_t *v);
// The page before (in this view): 1 if there was one
int  web_view_back(web_view_t *v);

#ifdef __cplusplus
}
#endif
