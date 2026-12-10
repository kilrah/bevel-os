// Bevel web engine: HTML parser, CSS cascade, layout and RGB565 painting, for programs that show
// web pages (the Browser, WLED's window). Plain C, no OS calls of its own: it uses malloc and the C
// library the program loader provides, and reads its fonts through fopen. Not thread-safe: one thread
// works on a document; only web_image_decode may run on another thread.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct web_doc web_doc_t;
typedef struct web_node web_node_t;
typedef struct web_image web_image_t;

// Load the fonts (TrueType files in font_dir: Sans.ttf, Sans-Bold.ttf, Mono.ttf). Once per program.
// Returns 0, or -1 if the sans font is missing (nothing can be drawn then).
int web_init(const char *font_dir);

// A document from HTML (or plain text, shown as preformatted). url is its address (for relative
// links); content_type the server's Content-Type (its charset is used) or NULL. The text is copied.
web_doc_t *web_load(const char *data, int len, const char *url, const char *content_type, int plain_text);
void web_free(web_doc_t *d);
const char *web_title(web_doc_t *d);
const char *web_url(web_doc_t *d);
// <meta http-equiv="refresh"> to another address: that address (absolute), or NULL
const char *web_refresh(web_doc_t *d, int *delay_s);

// Resources the document wants (style sheets, images, scripts, and the requests scripts make): the
// program fetches each and hands back the answer. web_next_request gives one not asked for yet: 1 and
// its id, address and kind, or 0.
enum { WEB_RES_CSS = 1, WEB_RES_IMAGE = 2, WEB_RES_SCRIPT = 3, WEB_RES_FETCH = 4 };
int  web_next_request(web_doc_t *d, int *id, char *url, int size, int *kind);
// A style sheet's or script's text (NULL if it could not be fetched).
void web_resource_text(web_doc_t *d, int id, const char *text, int len);
// A script's request (WEB_RES_FETCH): its method ("GET"...), extra headers ("Name: value\r\n" each, or "")
// and body (len 0: none). The strings stay valid until the answer is given.
void web_request_info(web_doc_t *d, int id, const char **method, const char **headers, const char **body, int *len);
// Its answer: the HTTP status (or a negative error), Content-Type, headers ("name: value\n" each), body.
void web_resource_answer(web_doc_t *d, int id, int status, const char *type, const char *headers, const char *body, int len);
// A gzip stream (what servers send with Content-Encoding: gzip) inflated: allocated, NUL-terminated, or NULL.
char *web_gunzip(const void *data, int len, int *out_len);
// An image: decode it (any thread) with web_image_decode, then give it to the document (its thread).
// A NULL image means it could not be fetched or decoded. The document owns the image afterwards.
web_image_t *web_image_decode(const void *data, int len);
void web_image_free(web_image_t *img);
void web_resource_image(web_doc_t *d, int id, web_image_t *img);

// Lay the document out for a view of width x height pixels (does nothing if nothing changed).
// Returns the document's height.
int  web_layout(web_doc_t *d, int width, int height);
int  web_doc_height(web_doc_t *d);
int  web_doc_width(web_doc_t *d);
uint32_t web_background(web_doc_t *d);      // the page's colour, 0xRRGGBB

// Paint the part of the document at (sx, sy) into a w x h area of a RGB565 frame (row stride in pixels).
void web_paint(web_doc_t *d, uint16_t *fb, int stride, int x, int y, int w, int h, int sx, int sy);

// What changed in the page's picture since the last call (after web_layout), so that only that part
// needs painting again: 1 and a rectangle in document coordinates (w 0: nothing), or 0 when it could
// be anything. Clears it.
int web_damage(web_doc_t *d, int *x, int *y, int *w, int *h);

// What is at a point of the document (document coordinates): the element, or NULL.
web_node_t *web_hit(web_doc_t *d, int x, int y);
// The link an element is in: its address (absolute, in buf), 1 if there is one.
int web_link(web_doc_t *d, web_node_t *n, char *buf, int size);
// Form controls
enum { WEB_CTL_NONE, WEB_CTL_TEXT, WEB_CTL_PASSWORD, WEB_CTL_CHECK, WEB_CTL_RADIO, WEB_CTL_SUBMIT, WEB_CTL_BUTTON,
       WEB_CTL_SELECT, WEB_CTL_TEXTAREA, WEB_CTL_RESET, WEB_CTL_RANGE };
int  web_control(web_doc_t *d, web_node_t *n, web_node_t **ctl);   // WEB_CTL_*; *ctl = the control element
const char *web_control_value(web_doc_t *d, web_node_t *ctl);
void web_control_set(web_doc_t *d, web_node_t *ctl, const char *value);
void web_control_click(web_doc_t *d, web_node_t *ctl);             // checkbox, radio: toggle; select: next option
int  web_select_options(web_doc_t *d, web_node_t *ctl, char *buf, int size); // one per line; the selected index
void web_select_set(web_doc_t *d, web_node_t *ctl, int index);
// Submitting the form a control is in: the address to load, and for POST the body (allocated, free
// it) and its length. WEB_GET or WEB_POST, or -1 if there is no form. The control is the button used (or a text field).
enum { WEB_GET = 0, WEB_POST = 1 };
int  web_form_submit(web_doc_t *d, web_node_t *ctl, char *url, int size, char **body, int *body_len);
// How many one-line text fields (text, password...) the control's form has: with just one, finishing
// its text submits the form, as Enter does in a desktop browser.
int  web_form_fields(web_doc_t *d, web_node_t *ctl);

// The pointer, at (x, y) of the document: pressed (WEB_PTR_DOWN), moved, released. The page's scripts get
// their mouse and pointer events; a range slider follows it; a press in a text field puts the caret there;
// an open list (web_select_open) takes it. Returns WEB_PTR_* flags: TAKEN, the press is the page's (do
// not scroll the page with it); PAINT, the page's picture changed. Clicks are still web_click's.
enum { WEB_PTR_DOWN, WEB_PTR_MOVE, WEB_PTR_UP };
enum { WEB_PTR_TAKEN = 1, WEB_PTR_PAINT = 2 };
int  web_pointer(web_doc_t *d, int what, int x, int y);
// Keys for the focused control: a text field (or text area) is typed in in place, a range slider moves,
// an open list moves its choice. 1 if the key was used (paint the page again). Enter in a field of one
// line is not (0): the program sends the form, as a browser does.
enum { WEB_KEY_LEFT = 1, WEB_KEY_RIGHT, WEB_KEY_UP, WEB_KEY_DOWN, WEB_KEY_HOME, WEB_KEY_END, WEB_KEY_PGUP, WEB_KEY_PGDN,
       WEB_KEY_BACKSPACE, WEB_KEY_DELETE, WEB_KEY_ENTER, WEB_KEY_ESC, WEB_KEY_TAB, WEB_KEY_SELECT_ALL };
int  web_edit_key(web_doc_t *d, int key);
int  web_edit_text(web_doc_t *d, const char *utf8);     // typed or pasted text, at the caret
int  web_edit_selection(web_doc_t *d, char *buf, int size);   // the selected text (to copy), its length
// A <select>'s list, opened over the page (instead of a dialog): it takes the pointer and keys until a
// choice is made or it is closed. web_popup_scroll: the wheel over it (1 if it was over it).
void web_select_open(web_doc_t *d, web_node_t *sel);
int  web_popup_open(web_doc_t *d);
int  web_popup_scroll(web_doc_t *d, int x, int y, int dy);

// Keyboard focus over links and controls
web_node_t *web_focus(web_doc_t *d);
void web_set_focus(web_doc_t *d, web_node_t *n);
// The next (dir 1) or previous (-1) one, starting from the first one in the band [top, bottom) of the
// document if the focus is not in it. NULL if there is none.
web_node_t *web_focus_next(web_doc_t *d, int dir, int top, int bottom);
// Scroll the box under a point of the document (one with overflow: auto or scroll, the innermost that
// can still move that way) by dx, dy pixels. 1 if one moved: paint the page again.
int web_scroll_box(web_doc_t *d, int x, int y, int dx, int dy);
// The element with this id (or an <a name>), for links to a part of the page; NULL if none.
web_node_t *web_by_id(web_doc_t *d, const char *id);
// Where an element is drawn (document coordinates): 1 if it is.
int web_rect(web_doc_t *d, web_node_t *n, int *x, int *y, int *w, int *h);

// The engine's own allocation counters (for the Tasks window and tests)
int web_mem_used(void);

// ---- Scripts (JavaScript, with QuickJS)
// What the program does for the scripts. Set it before web_load; with scripts on, documents run theirs.
typedef struct {
    int scripts;                                    // 1: run the pages' scripts
    uint32_t (*now_ms)(void);                       // a millisecond clock
    void (*log)(const char *text);                  // console.log and script errors
    // alert (kind 0), confirm (1: returns 1 for OK), prompt (2: buf holds the default, then the answer; 1 for OK)
    int  (*dialog)(int kind, const char *text, char *buf, int size);
    const char *storage_dir;                        // where localStorage keeps its files, or NULL
    // Run fn(arg) on a bigger stack than the caller's and wait for it (0 if done), or NULL. Everything
    // the scripts do runs through it; the engine reads and writes its files outside of it.
    int  (*on_stack)(void (*fn)(void *arg), void *arg);
    int  stack_size;                                // bytes of stack the scripts may use there (0: 20 KB)
} web_host_t;
void web_set_host(const web_host_t *h);
int  web_scripts_on(void);
// Run what is due: scripts whose files are in, timers, promise jobs. Returns the milliseconds until it
// wants to run again (-1: only when something happens).
int  web_run(web_doc_t *d);
// Run a javascript: link's code.
void web_eval(web_doc_t *d, const char *code);
// 1 if scripts changed the page since the last call: lay it out and paint it again.
int  web_changed(web_doc_t *d);
// The part of the page in view (scripts ask for it: window.innerWidth, scrollY...).
void web_set_view(web_doc_t *d, int scroll_x, int scroll_y);
// Where a script wants the view scrolled to (scrollTo, scrollIntoView): 1 and the position, once.
int  web_scroll_request(web_doc_t *d, int *x, int *y);
// A page a script wants loaded (location.href = ..., a form it sent): 1 and its address, once. For a
// POST, *body is the form (allocated: free it) and *body_len its length; else *body is NULL.
int  web_navigation(web_doc_t *d, char *url, int size, char **body, int *body_len);
// The user's actions, as events for the scripts. Each returns 1 if a script cancelled what the browser
// would do next (follow the link, send the form...).
int  web_click(web_doc_t *d, web_node_t *n);                 // mousedown, mouseup, click on n
int  web_submit_event(web_doc_t *d, web_node_t *ctl);        // the submit event of ctl's form
void web_input_event(web_doc_t *d, web_node_t *ctl);         // input and change: the user changed a control's value
int  web_key_event(web_doc_t *d, int down, const char *key, int code, int mods);   // keydown/keyup on the focus
// The scripts' memory, in bytes (0 if none run)
int  web_js_mem(web_doc_t *d);

#ifdef __cplusplus
}
#endif
