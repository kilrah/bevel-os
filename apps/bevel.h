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

#define BEVEL_API_VERSION 4
#define BV_RGB(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))  // each 0..3

// BV_MOUSE_DOWN: repeat is the click count (2 = double click). BV_WHEEL (version 3): BV_WHEEL_STEPS(ev)
// notches, positive = up (away from the user). BV_OPEN (version 3): files were handed over, see open_next.
enum { BV_NONE = 0, BV_KEY_DOWN, BV_KEY_UP, BV_MOUSE_DOWN, BV_MOUSE_UP, BV_MOUSE_MOVE, BV_CLOSE, BV_OPEN, BV_WHEEL };
#define BV_WHEEL_STEPS(ev) ((int8_t)(ev)->key)
enum { BV_FONT_UI = 0, BV_FONT_BOLD = 1, BV_FONT_MONO = 2 };
enum { BV_MOD_CTRL = 1, BV_MOD_SHIFT = 2, BV_MOD_ALT = 4 };
// key codes are USB HID usages
enum { BV_K_A = 0x04, BV_K_D = 0x07, BV_K_N = 0x11, BV_K_P = 0x13, BV_K_R = 0x15, BV_K_S = 0x16, BV_K_W = 0x1A,
       BV_K_B = 0x05, BV_K_C = 0x06, BV_K_L = 0x0F, BV_K_V = 0x19, BV_K_X = 0x1B, BV_K_Z = 0x1D,
       BV_K_ENTER = 0x28, BV_K_ESC = 0x29, BV_K_BACKSPACE = 0x2A, BV_K_TAB = 0x2B, BV_K_SPACE = 0x2C,
       BV_K_MINUS = 0x2D, BV_K_EQUAL = 0x2E, BV_K_HOME = 0x4A, BV_K_PGUP = 0x4B, BV_K_DELETE = 0x4C, BV_K_END = 0x4D,
       BV_K_PGDN = 0x4E, BV_K_RIGHT = 0x4F, BV_K_LEFT = 0x50, BV_K_DOWN = 0x51, BV_K_UP = 0x52,
       BV_K_KP_MINUS = 0x56, BV_K_KP_PLUS = 0x57 };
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
} bevel_api_t;

int app_main(const bevel_api_t *os, const char *arg);
