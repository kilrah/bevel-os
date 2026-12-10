// Bevel OS application interface. An app needs only this header.
//
//   #include "bevel.h"
//   int app_main(const bevel_api_t *os, const char *arg) { ... }
//
// Build with tools/build_apps.sh, which produces Apps/<name>.elf for the drive. The app runs in
// its own task. It draws into its window's canvas with the calls below and receives input
// through os->event(). All coordinates are canvas pixels; colours are RGB222 (see BV_RGB).
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define BEVEL_API_VERSION 8     // 7: big_stack_call; programs may also use the C library's maths and time (sin, pow, gmtime...)
                                // 8: lib_open (libraries, such as the page engine /System/Web.lib)
#define BV_LIB_MAGIC 0x42564C42 // "BVLB": what a library's entry is called with (see lib_open)
#define BV_RGB(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))  // each 0..3

// BV_MOUSE_DOWN: repeat is the click count (2 = double click). BV_WHEEL (version 3): BV_WHEEL_STEPS(ev)
// notches, positive = up (away from the user). BV_OPEN (version 3): files were handed over, see open_next.
// BV_RESIZE (version 6): the window's client area is now x by y pixels (see canvas_resize). BV_COMMAND
// (version 6): a menu item was chosen, x is its id (see win_menu).
enum { BV_NONE = 0, BV_KEY_DOWN, BV_KEY_UP, BV_MOUSE_DOWN, BV_MOUSE_UP, BV_MOUSE_MOVE, BV_CLOSE, BV_OPEN, BV_WHEEL,
       BV_RESIZE, BV_COMMAND };
#define BV_WHEEL_STEPS(ev) ((int8_t)(ev)->key)
enum { BV_FONT_UI = 0, BV_FONT_BOLD = 1, BV_FONT_MONO = 2 };
enum { BV_MOD_CTRL = 1, BV_MOD_SHIFT = 2, BV_MOD_ALT = 4 };
// key codes are USB HID usages
enum { BV_K_A = 0x04, BV_K_D = 0x07, BV_K_N = 0x11, BV_K_P = 0x13, BV_K_R = 0x15, BV_K_S = 0x16, BV_K_W = 0x1A,
       BV_K_B = 0x05, BV_K_C = 0x06, BV_K_L = 0x0F, BV_K_V = 0x19, BV_K_X = 0x1B, BV_K_Z = 0x1D,
       BV_K_ENTER = 0x28, BV_K_ESC = 0x29, BV_K_BACKSPACE = 0x2A, BV_K_TAB = 0x2B, BV_K_SPACE = 0x2C,
       BV_K_MINUS = 0x2D, BV_K_EQUAL = 0x2E, BV_K_HOME = 0x4A, BV_K_PGUP = 0x4B, BV_K_DELETE = 0x4C, BV_K_END = 0x4D,
       BV_K_PGDN = 0x4E, BV_K_RIGHT = 0x4F, BV_K_LEFT = 0x50, BV_K_DOWN = 0x51, BV_K_UP = 0x52,
       BV_K_KP_MINUS = 0x56, BV_K_KP_PLUS = 0x57, BV_K_F5 = 0x3E, BV_K_F6 = 0x3F, BV_K_F2 = 0x3B, BV_K_F3 = 0x3C, BV_K_KP_ENTER = 0x58 };
enum { BV_SND_U8_MONO = 0, BV_SND_S16_MONO = 1, BV_SND_S16_STEREO = 2 };
#define BV_RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))   // each 0..255
enum { BV_MB_OK = 1, BV_MB_YESNO = 3, BV_ID_OK = 1, BV_ID_YES = 3, BV_ID_NO = 4 };

// Audio CDs (version 3). A track is 75 sectors a second of 2352 bytes: 588 frames of 16-bit stereo at
// 44.1 kHz. A disc's id changes when a disc goes in, comes out or the drive goes; reads with an old id
// fail with BV_CD_CHANGED.
enum { BV_CD_NO_DRIVE = 0, BV_CD_EMPTY = 1, BV_CD_READY = 2 };
enum { BV_CD_ERROR = -1, BV_CD_CHANGED = -2 };
enum { BV_CD_TITLE = 0, BV_CD_PERFORMER = 1 };
#define BV_CD_SECTOR 2352
typedef struct { uint8_t number, audio, preemphasis, pad; uint32_t lba, sectors; } bv_cd_track_t;
typedef struct { uint32_t id; int tracks; bv_cd_track_t track[99]; } bv_cd_disc_t;

// Expansion header pins (version 5). state says who holds a pin; user names the holder.
enum { BV_PIN_FREE = 0, BV_PIN_MINE = 1, BV_PIN_TAKEN = 2, BV_PIN_SYSTEM = 3 };
enum { BV_PIN_OK = 0, BV_PIN_ERR_NONE = -1, BV_PIN_ERR_SYSTEM = -2, BV_PIN_ERR_TAKEN = -3 };
enum { BV_PIN_IN = 0, BV_PIN_IN_PULLUP, BV_PIN_IN_PULLDOWN, BV_PIN_OUT, BV_PIN_OUT_OD };
enum { BV_PINCAP_OUT = 1, BV_PINCAP_IN = 2, BV_PINCAP_PWM = 4, BV_PINCAP_LED = 8 };
typedef struct { int8_t gpio; uint8_t header, state, caps; char user[28]; } bv_pin_t;
// One bit on an LED strip's wire: high and low times of a 0 and of a 1 (ns), and the reset gap (us)
typedef struct { uint16_t t0h, t0l, t1h, t1l, reset_us; } bv_led_timing_t;
// A request to a program's web server (version 5)
enum { BV_HTTP_GET = 1, BV_HTTP_POST = 2, BV_HTTP_DELETE = 4, BV_HTTP_PUT = 8, BV_HTTP_PATCH = 16, BV_HTTP_HEAD = 32, BV_HTTP_OPTIONS = 64 };
typedef struct {
    int method;                 // BV_HTTP_*
    char uri[512];              // path and query ("/json/state?x=1")
    char type[96];              // Content-Type of the body, or ""
    char host[64];              // Host header, or ""
    char if_none_match[48];     // If-None-Match header, or ""
    const uint8_t *body;        // the body (complete), or NULL
    int body_len;
    uint32_t client_ip;         // network byte order
} bv_http_req_t;

// Windows and menus (version 6)
enum { BV_WIN_RESIZABLE = 1 };
enum { BV_MI_DISABLED = 1, BV_MI_CHECKED = 2 };

// An HTTP or HTTPS request made by the program (version 6). Redirects are followed (a 303, or a 301/302
// after a POST, goes on as a GET). Errors are negative: BV_NET_* (net_error gives a sentence for each).
enum { BV_NET_OFFLINE = -1, BV_NET_UNREACHABLE = -2, BV_NET_TOO_LARGE = -3, BV_NET_CANCELLED = -4, BV_NET_NO_MEMORY = -5 };
typedef struct {
    const char *method;         // "GET" if NULL; "POST", "PUT", "DELETE", "HEAD", "PATCH", "OPTIONS"
    const char *url;            // http:// or https://
    const char *headers;        // extra request headers, "Name: value\r\n" each, or NULL
    const void *body;           // the request's body, or NULL
    int body_len;
    int max_bytes;              // the largest answer taken (0: 4 MB)
    int timeout_ms;             // 0: 12 s
    volatile int *cancel;       // set to non-zero (from another thread) to stop, or NULL
    volatile int *progress;     // bytes received so far, or NULL
} bv_fetch_t;
typedef struct {
    int status;                 // the HTTP status (200...), or BV_NET_*
    char *body;                 // the answer, NUL-terminated; free it with os->free. NULL on error
    int len;
    char *headers;              // the answer's headers, "name: value\n" each, names in lower case; os->free
    char type[96];              // its Content-Type, or ""
    char url[512];              // where it came from in the end (after redirects)
} bv_fetch_result_t;

typedef struct {
    uint8_t type;       // BV_*
    uint8_t key;        // HID usage (key events)
    char ch;            // printable character, or 0
    uint8_t mods;       // BV_MOD_*
    uint8_t button;     // 1 left, 2 right, 4 middle
    uint8_t repeat;     // key auto-repeat
    int16_t x, y;       // mouse position in the canvas
} bv_event_t;

typedef struct bevel_api {
    uint32_t version;
    // window: one per app, with a canvas of w x h pixels
    int  (*win_open)(const char *title, int w, int h);          // 0 on success
    void (*win_title)(const char *title);
    // input: waits up to timeout_ms (0 = poll, -1 = forever). Returns 1 and fills ev, or 0.
    int  (*event)(bv_event_t *ev, int timeout_ms);
    // drawing (into the canvas; call flush to show it)
    void (*clear)(int color);
    void (*fill)(int x, int y, int w, int h, int color);
    void (*frame)(int x, int y, int w, int h, int color);
    void (*pixel)(int x, int y, int color);
    void (*line)(int x0, int y0, int x1, int y1, int color);
    int  (*text)(int x, int y, const char *s, int font, int color);  // returns the width drawn
    int  (*text_width)(const char *s, int font);
    void (*blit)(int x, int y, int w, int h, const uint8_t *pixels); // 0xFF = transparent
    void (*bevel)(int x, int y, int w, int h, int raised);
    void (*flush)(void);
    void (*flush_rect)(int x, int y, int w, int h);
    // files (paths are relative to the drive root, e.g. "/Documents/score.txt")
    int  (*file_read)(const char *path, void *buf, int max);     // bytes read, or -1
    int  (*file_write)(const char *path, const void *buf, int len); // 0 on success
    // time and misc
    uint32_t (*ticks_ms)(void);
    void (*sleep_ms)(int ms);
    uint32_t (*random)(void);
    void *(*alloc)(int bytes);                                   // freed automatically when the app ends
    void (*free)(void *p);
    int  (*msgbox)(const char *title, const char *text, int buttons);
    void (*log)(const char *text);                               // to the serial console
    // direct access to the canvas: w x h bytes, one RGB222 pixel each, row stride = w
    uint8_t *(*canvas)(int *w, int *h);

    // ---- API version 2 ----
    // sound: play a block of samples once. format is BV_SND_*, volume 0..255, pan 0 (left)..255
    // (right). The samples must stay where they are while they play. Returns a voice (> 0), or 0.
    int  (*snd_play)(const void *pcm, int frames, int rate, int format, int volume, int pan);
    void (*snd_set)(int voice, int volume, int pan);
    int  (*snd_playing)(int voice);
    void (*snd_stop)(int voice);
    // true colour: a layer of w x h RGB565 pixels that replaces the canvas on screen (the drawing
    // calls above no longer show). Write pixels, then call flush16.
    uint16_t *(*canvas16)(int *w, int *h);
    void (*flush16)(void);

    // ---- API version 3 ----
    // A music stream, one per program, mixed with the others' (four at a time in the whole system):
    // 16-bit samples (interleaved if stereo) at any usual rate, queued for about 3 s. stream_write takes what fits, waiting up to timeout_ms for room, and
    // returns the frames it took; stream_queued is what was written and not heard yet. The level
    // (volume 0..255, pan 0..255) applies to what is queued too. All of these fail on a board with no
    // sound output, or when four programs have a stream open already (stream_open returns -1).
    int  (*stream_open)(int rate, int channels);                            // 0 on success
    int  (*stream_write)(const int16_t *pcm, int frames, int timeout_ms);
    int  (*stream_queued)(void);
    void (*stream_pause)(int on);
    void (*stream_flush)(void);                                             // drop what is queued
    void (*stream_level)(int volume, int pan);
    void (*stream_close)(void);
    // A second thread, for work that goes on while the window waits (decoding, reading a CD). One per
    // program; it may use every call here except event(). It is ended with the program, so the program
    // should tell it to finish and wait for thread_running() to say 0 before returning from app_main.
    int  (*thread_start)(void (*fn)(void *arg), void *arg, int stack_bytes); // 0 on success
    int  (*thread_running)(void);
    // The system's open/save dialog, and the files in a folder. These take full paths ("/disk/Music/a.wav",
    // as fopen does). dir_list writes each name on a line of its own, folders ending in '/'; returns how many.
    int  (*file_dialog)(int save, const char *title, char *path, int size);  // 1 if a file was chosen
    int  (*dir_list)(const char *dir, char *buf, int size);                  // count, or -1
    // One window for every file: after single_instance(), opening another file with this program
    // hands it to the running copy used last (a BV_OPEN event) instead of starting another one.
    // Starting the program with no file still starts a new copy.
    void (*single_instance)(void);
    int  (*open_next)(char *path, int size);                                 // 1 and a path, or 0
    // Audio CDs in a USB CD/DVD drive
    int  (*cd_disc)(bv_cd_disc_t *disc);                                     // BV_CD_*: no drive, no disc, ready
    int  (*cd_read)(uint32_t id, uint32_t lba, int sectors, void *buf);      // 0, BV_CD_ERROR or BV_CD_CHANGED; <= 64 sectors
    int  (*cd_text)(uint32_t id, int track, int field, char *buf, int size); // CD-TEXT (track 0 = the album), length or 0
    int  (*cd_eject)(void);                                                  // opens the tray; 0 on success
    // ---- API version 4 ----
    // flush16 for part of the layer only: much cheaper when a small area changed. The layer keeps its
    // pixels, and the system shows them again by itself when the window moves or is uncovered, so a
    // program only flushes what it has drawn.
    void (*flush16_rect)(int x, int y, int w, int h);

    // ---- API version 5 ----
    // Pins on the board's expansion header, for programs that drive hardware of their own. pin_list says
    // what the header has and who holds each pin. A program claims a pin before using it, and its pins are
    // freed when it ends. A pin the system uses (the sound output on GPIO1-4 while the external DAC is the
    // output, the display's reset line, the shared I2C bus) cannot be claimed.
    int  (*pin_list)(bv_pin_t *pins, int max);                              // how many the header has
    int  (*pin_claim)(int gpio);                                            // BV_PIN_OK or BV_PIN_ERR_*
    void (*pin_release)(int gpio);
    // on a pin this program holds
    int  (*pin_mode)(int gpio, int mode);                                   // BV_PIN_IN... ; 0, or -1
    void (*pin_write)(int gpio, int level);
    int  (*pin_read)(int gpio);                                             // 0, 1, or -1
    int  (*pin_pwm)(int gpio, int freq_hz, int bits, uint32_t duty);        // freq 0 stops it; 0, or -1
    // Addressable LED strips (WS2812 and the like): one RMT channel per strip, four at a time in the whole
    // system. led_write sends a frame of bytes as they go down the wire; it waits for the frame before it
    // (and its reset time) to finish, not for this one.
    int  (*led_open)(int gpio, const bv_led_timing_t *timing);             // a strip number >= 0, or -1
    int  (*led_write)(int strip, const uint8_t *bytes, int len);            // 0, or -1
    int  (*led_busy)(int strip);                                            // 1 while a frame is going out
    void (*led_close)(int strip);
    // The network. net_addr gives the board's address ("192.168.0.10") and MAC; 1 while it has one.
    int  (*net_addr)(char *ip, int size, uint8_t mac[6]);
    // A web server of the program's own on a port (not 80, which is the system's): its requests wait,
    // one at a time, until the program takes one with http_next and answers it with http_reply (within
    // 10 s, or the client gets 503). The request and its body stay valid until the reply.
    int  (*http_open)(int port);                                            // 0 on success
    int  (*http_next)(bv_http_req_t *req, int timeout_ms);                  // 1 and a request, or 0
    int  (*http_reply)(int status, const char *type, const char *headers, const void *body, int len);
    // UDP sockets (addresses are IPv4 in network byte order, as inet_addr gives them). recv does not wait.
    int  (*udp_open)(int port, uint32_t multicast_group);                   // a socket >= 0, or -1 (port 0: any)
    int  (*udp_recv)(int sock, void *buf, int size, uint32_t *from_ip, uint16_t *from_port); // bytes, or 0
    int  (*udp_send)(int sock, uint32_t ip, uint16_t port, const void *buf, int len);       // 0, or -1
    void (*udp_close)(int sock);
    // Start this program again (with the file it was started with) once it has ended.
    void (*relaunch)(void);

    // ---- API version 6 ----
    // The window's frame. win_style before win_open: BV_WIN_RESIZABLE lets the user resize and maximise
    // it, down to min_w x min_h. Each new size comes as a BV_RESIZE event; the canvas (and the true-colour
    // layer) keep theirs until canvas_resize makes new ones of that size (contents cleared; canvas16 must
    // be asked for again). 0 on success.
    int  (*win_style)(int flags, int min_w, int min_h);
    int  (*canvas_resize)(int w, int h);
    // A menu bar, before win_open (it adds to the window's height, not to the canvas). One item per line:
    // a top-level menu ("&File"), an item under it ("|1|&Reload\tF5": its id 1..32767, the label, and
    // after a tab the keys shown for it), or a separator ("|-"). Choosing one sends BV_COMMAND. The
    // program handles the keys itself (they also come as key events). menu_state: BV_MI_* flags for an id.
    int  (*win_menu)(const char *spec);
    void (*menu_state)(int id, int flags);
    // The system's line of text to type, modal to the window: 1 if OK was chosen (buf holds the text).
    int  (*input_box)(const char *title, const char *prompt, char *buf, int size);
    // The clipboard (text). clip_get returns the clipboard's length (it copies what fits), 0 if empty.
    void (*clip_set)(const char *text, int len);
    int  (*clip_get)(char *buf, int size);
    // Start a built-in program by name ("Editor", "Network", "Files"...) or a program file (a path), with
    // a file or address for it, or NULL. 0 if started.
    int  (*run)(const char *program, const char *arg);
    // The hourglass pointer, while on (counted; cleared when the program ends).
    void (*busy)(int on);
    // HTTP(S). Waits for the whole answer, so call it from the second thread (thread_start) to keep
    // the window answering. Returns res->status.
    int  (*fetch)(const bv_fetch_t *req, bv_fetch_result_t *res);
    const char *(*net_error)(int code);     // a sentence for a BV_NET_* code
    // Version 7. Run fn(arg) on a big stack (stack_bytes, up to 1 MB, in PSRAM) and wait for it to return:
    // for code that recurses deeply, a script engine say. The stack is kept for the next call. fn must
    // not use files (the drive is flash, written with the caches off, which a PSRAM stack cannot
    // survive): read and write them before or after. A call from fn itself runs at once. 0, or -1 (no memory).
    int  (*big_stack_call)(void (*fn)(void *arg), void *arg, int stack_bytes);
    // Version 8. Load a library into the program: an ELF built like a program, whose entry the OS calls
    // as entry(BV_LIB_MAGIC, argv) with argv[0] this table and argv[1] where the library puts what it
    // offers (a table of its functions), which lands in *out. Programs share a library's file, not its
    // memory: each loads its own copy, which stays until it ends. Opening one again gives the same
    // *out. The path is relative to the drive, as for files. 0, or -1 (missing, not a library, no memory).
    int  (*lib_open)(const char *path, const void **out);
} bevel_api_t;

int app_main(const bevel_api_t *os, const char *arg);

// The program's main stack is 8 KB (32 KB on the P4 for a file over 100 KB). A program that needs
// another size (8 to 64 KB) puts it in a section .bv_stack, which the OS reads before starting it:
//   BV_STACK_SIZE(32768);
// and refers to bv_stack_size once (so the linker keeps it), e.g. (void)*(volatile const int *)&bv_stack_size.
#define BV_STACK_SIZE(bytes) const int bv_stack_size __attribute__((section(".bv_stack"), used)) = (bytes)
#ifdef __cplusplus
}
#endif
