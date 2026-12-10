# Programs

Loadable programs are ELF files in `/disk/Apps` on the board's drive. They start from Files, the
Bevel menu (Programs), a desktop icon, or the Terminal (`run Snake`). Each runs in its own task, sees
only the OS's function table, and has its memory, files, pins, sockets and layers released when it
ends. How the loader works: [ARCHITECTURE.md](ARCHITECTURE.md#program-loader).

## Writing a program

A program is C (or C++) that includes `apps/bevel.h` and exports one function:

```c
#include "bevel.h"

int app_main(const bevel_api_t *os, const char *arg)
{
    if (os->win_open("Hello", 260, 150) != 0) return 1;
    for (;;) {
        bv_event_t e;
        while (os->event(&e, 16)) {
            if (e.type == BV_CLOSE) return 0;
        }
        os->clear(BV_RGB(3, 3, 3));
        os->text(10, 10, "Hello", BV_FONT_UI, BV_RGB(0, 0, 0));
        os->flush();
    }
}
```

`arg` is the file the program was opened with, if any. `apps/Hello.c` and `apps/Snake.c` are complete
small examples; `apps/CrashTest.c` faults and hangs on purpose to exercise the OS's error handling.

Build with `tools/build_apps.sh esp32p4` (or `esp32s3`); every `apps/*.c` becomes
`disk/Apps/<target>/<name>.elf`. Copy it to the board with
`python tools/bv.py put disk/Apps/esp32p4/Hello.elf /disk/Apps/Hello.elf`.

### The interface

`apps/bevel.h` is the whole interface: a table of function pointers, grouped by the version that added
them. `BEVEL_API_VERSION` is 8. Programs should check `os->version` before using later groups.

| Version | Adds |
|---|---|
| 1 | window, events, 64-colour canvas drawing (`fill`, `line`, `text`, `blit`, `bevel`, ...), files, time, random, memory, message box, log |
| 2 | sound effects (`snd_*`), a true-colour RGB565 canvas (`canvas16`, `flush16`) on boards that have one |
| 3 | a music stream, a second thread, the open/save dialog, directory listing, single-instance programs and files handed to a running copy, audio CD access (`cd_*`), mouse wheel and click counts |
| 4 | `flush16_rect` |
| 5 | expansion-header pins, PWM and LED strips (P4), the board's address, a web server on the program's own port, UDP sockets, `relaunch` |
| 6 | resizable windows, menu bars, an input box, the clipboard, `run` another program, a busy cursor, HTTP(S) `fetch` |
| 7 | `big_stack_call` (run a function on a large PSRAM stack); the C library's maths and time functions |
| 8 | `lib_open`: load a library such as `/System/Web.lib` |

Besides the table, programs can call a subset of the C library (string, memory, `stdio` files, maths,
time) that the loader resolves to the OS's own copy; memory and files obtained that way are tracked
too. A program that needs more than the default task stack declares it with
`BV_STACK_SIZE(bytes)` (8 to 64 KB).

Colours on the canvas are RGB222 (`BV_RGB(r, g, b)`, each 0-3). Where the board has a true-colour layer
(the P4), `canvas16` gives an RGB565 buffer laid over the window.

### Rules worth knowing

- Programs link without libgcc (it is not position-independent in the toolchain); the OS exports the
  routines it would provide. A missing symbol fails at load time with its name in the serial log.
- A thread on a PSRAM stack (`big_stack_call`) must not call anything that touches flash.
- Faults in the program's own code are caught; a bad pointer handed to an OS call is not, and restarts
  the board.

## Browser

`apps/Browser.c`, started by the desktop's Browser icon or `browse <url>` on the serial console
(single instance: a second URL goes to the running copy). It fetches with `os->fetch` (HTTP and
HTTPS, redirects followed, pages up to 2 MB). Typing words in the address bar searches FrogFind.

- **P4**: pages are drawn by the page engine in `apps/web/`, built as the library
  `/disk/System/Web.lib` and loaded with `lib_open`, so the Browser and WLED share one copy. It has an
  HTML parser; the CSS cascade with selectors, custom properties, `calc()`, media queries, `@import`
  and gradients; block, inline, float, flex, table and positioned layout, with boxes that scroll on
  their own; TrueType text (Noto fonts in `/disk/System/Fonts`); PNG, JPEG, GIF, BMP and SVG pictures;
  forms (text fields typed in place, sliders, drop-down lists, GET and POST). JavaScript runs in
  QuickJS (`third_party/quickjs/`, `apps/web/js.c`, `apps/web/prelude.js`) on a 512 KB PSRAM stack:
  the DOM, events, timers, `fetch`, `XMLHttpRequest`, `localStorage` (in `/disk/System/Browser`) and
  `getComputedStyle`. A script's change restyles and repaints only what it touched. Style sheets and
  pictures are fetched by the program's second thread. File > Run scripts turns scripts off; File >
  Text only uses the text view instead.
- **S3**: no true-colour layer, so the browser lays pages out as text: headings, lists, links,
  preformatted text and simple forms.
- `apps/web/web_lib.h` lists the library's functions (bump `WEB_LIB_VERSION` when it changes);
  `apps/web/web_view.h` is a ready-made page view for other programs.
- `tools/webtest/` runs the same engine on a PC for debugging ([DEVELOPMENT.md](DEVELOPMENT.md#tests-and-tools)).

## Player (P4)

`apps/Player.c`, the music player. The desktop's Player icon starts it, and opening a `.wav` or `.mp3`
file in Files hands the file to the copy already open. It is not built for the S3, which has no sound
output.

- **Plays** WAV (8, 16, 24 or 32-bit PCM and 32-bit float, 4 to 96 kHz), MP3 (MPEG-1 and 2 Layer III,
  CBR and VBR, with [minimp3](../third_party/minimp3/README.md)) and audio CDs in a USB optical drive,
  read as raw CD-DA at 4x, with de-emphasis for discs mastered with pre-emphasis.
- **Playlist** of files and CD tracks: ADD a file, DIR every WAV and MP3 in a folder, CD the disc's
  tracks (an audio CD inserted while the playlist is empty is added by itself), REM, CLR. Titles come
  from ID3v2 and ID3v1 tags and CD-TEXT. The list, volume and switches are kept in
  `/disk/System/Player.ini` and `Player.m3u`.
- **Window**: its own skin in true colour, with a spectrum analyser or oscilloscope (click it), the
  time (click for the time left), bit rate, sample rate, volume and balance, a position bar, shuffle
  and repeat. Eject opens the CD tray. Keys: Z X C V B for previous, play, pause, stop and next; Space
  pauses, Left and Right seek 5 s, `+` and `-` set the volume.
- **How**: a second thread decodes into the OS mixer's music stream, which holds about 3 s, so a CD
  spinning up or a file dialog does not interrupt the sound. Tracks of the same sample rate follow each
  other with no gap. Several copies can play at once, each with its own stream.

## WLED (P4)

`/disk/Apps/WLED.elf` is [WLED](https://github.com/wled/WLED) built as a program. Run it from Files or
the Terminal (`run WLED.elf`).

- **Build**: `tools/build_wled.sh`, from a WLED checkout next to this repository (`../WLED`, branch
  `bevel-os`, patches under `#ifdef WLED_BEVEL`; or set `WLED_DIR`), after `npm ci && npm run build`
  there. The Arduino layer it runs on and the glue to the OS are in `apps/wled/`; `exports.map` keeps
  only the entry point dynamic.
- **Window**: WLED's own web page, drawn by the page engine library; its requests go straight to WLED's
  handlers inside the program, so it works without a network. View > Control panel (F3) shows a native
  control page instead (also used when `Web.lib` is missing): power, brightness, a colour wheel, effects
  and palettes with their sliders, presets, the LEDs as they are, and the first output's pin, length and
  chip type. View > Web page (F2) goes back.
- **Web page**: served on `http://<board address>:8080/` (port 80 is the system's). Everything is
  there except WiFi & Network, because the OS connects the board.
- **Files**: WLED's file system is `/disk/WLED` (`cfg.json`, `presets.json`, ...).
- **Pins**: only the expansion header's free pins can be chosen. GPIO5 (display reset) and GPIO7/8
  (I2C) are the system's; GPIO1-4 are too while the external DAC is the sound output. Strips go out on
  RMT channels (four in the whole system); PWM outputs use LEDC.
- **Clock**: from the OS instead of NTP. Restarting WLED from its page restarts the program, not the
  board.
- Not yet tried with real hardware: PWM outputs.

## Doom

Doom is built from [doomgeneric](https://github.com/ozkl/doomgeneric) (GPL v2, in
`third_party/doomgeneric/`) and the platform layer `apps/doom/doom_bevel.c`. It renders 320x200 in 256
colours and shows it at 640x400: on the P4 in the true-colour layer with sound effects through the
mixer, on the S3 dithered 2x2 into the 64-colour palette, without sound (about 32 FPS there).

The game data is not in this repository. `tools/fetch_doom.sh` downloads the shareware `doom1.wad` v1.9
to `third_party/wad/` from a third-party mirror
([github.com/Akbar30Bill/DOOM_wads](https://github.com/Akbar30Bill/DOOM_wads)) and checks its MD5
(`f0cefca49926d00903cf57551d901abe`); any copy with that checksum works. Doom looks for it in
`/disk/Apps/doom1.wad`, then on the SD card (`/disk/SD/doom1.wad`, `/disk/SD/Apps/doom1.wad`). It is
not part of the drive image, so copy it after writing the drive:

```sh
tools/fetch_doom.sh
python tools/bv.py put third_party/wad/doom1.wad /disk/Apps/doom1.wad   # 4.2 MB
```

Rebuild with `tools/build_doom.sh esp32p4` or `esp32s3`. The zone heap is 8 MB on the P4 and 4 MB on
the S3. Saved games go to `/disk/System`.
