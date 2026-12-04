# Third-party code

## doomgeneric

`third_party/doomgeneric/` is a copy of [ozkl/doomgeneric](https://github.com/ozkl/doomgeneric)
at commit `e257a09527062bfb986b6e5e0780839b6cbd5b71`, the Doom engine (based on Chocolate Doom)
reduced to a few platform functions. No source file is changed; the upstream `screenshots/`
folder was left out to save space.

- Licence: **GNU GPL v2** (`doomgeneric/LICENSE`; the source headers say "version 2, or (at your
  option) any later version").
- Built into `disk/Apps/<target>/Doom.elf` together with `apps/doom/doom_bevel.c` by
  `tools/build_doom.sh esp32p4` or `tools/build_doom.sh esp32s3`. The copy in `disk/Apps/esp32s3/`
  was built before the two-board split, so it is the older Xtensa build of the same source.
  `Doom.elf` as a whole is therefore covered by the GPL v2, and its complete source is in this
  repository (this folder, `apps/doom/`, `apps/crt.c`, `apps/bevel.h` and the build script).

## stb

`third_party/stb/` holds two unchanged single-file libraries from
[nothings/stb](https://github.com/nothings/stb): `stb_truetype.h` v1.28 (draws the browser's
TrueType fonts) and `stb_image.h` v2.34 (decodes the browser's PNG, JPEG, GIF and BMP pictures).

- Licence: **public domain** (or MIT, at your choice; the text is at the end of each file).
- Built into the P4's `Browser.elf` by the page engine in `apps/web/` (`font.c` and `image.c`).

## QuickJS

`third_party/quickjs/` is the JavaScript engine of [bellard/quickjs](https://github.com/bellard/quickjs),
release 2026-06-04 (`VERSION`): the engine and what it needs (`quickjs.c`, `libregexp.c`,
`libunicode.c`, `cutils.c`, `dtoa.c` and their headers), without the command-line tools, `quickjs-libc`,
the tests and the documentation.

- Licence: **MIT** (`quickjs/LICENSE`).
- Built into the P4's `Browser.elf` (by `tools/build_apps.sh`, with `-Os`), where `apps/web/js.c` runs
  the pages' scripts with it.
- Three changes, each under `BEVEL_OS`, for the OS's C library (newlib): no `Atomics` (no
  `CONFIG_ATOMICS`), the time zone offset taken as on Windows (newlib's `struct tm` has no
  `tm_gmtoff`), and `js_def_malloc_usable_size` returning 0 (newlib has no `malloc_usable_size`;
  `js.c` gives QuickJS its own allocator anyway).

## Noto fonts

`disk/System/Fonts/Sans.ttf`, `Sans-Bold.ttf` and `Mono.ttf` are Noto Sans, Noto Sans Bold and
Noto Sans Mono from [notofonts/latin-greek-cyrillic](https://github.com/notofonts/latin-greek-cyrillic),
cut down with fontTools to Latin, Greek, Cyrillic, punctuation, currency, arrows, maths, box
drawing and common symbols, without hinting or OpenType layout tables, so the three fit in about
290 KB.

- Licence: **SIL Open Font License 1.1** (`disk/System/Fonts/OFL.txt`, which the firmware also puts
  on the drive next to the fonts). The fonts carry no reserved font names.
- On the P4 the firmware carries them (compressed) and writes them to `/disk/System/Fonts`, where
  the browser's page engine reads them.

## Not included

- **DOOM1.WAD** (the shareware game data, id Software). It is not committed. `tools/fetch_doom.sh`
  downloads it to `third_party/wad/doom1.wad` and checks its MD5
  (`f0cefca49926d00903cf57551d901abe`, shareware v1.9). Any copy of the shareware v1.9 `doom1.wad`
  works.
- **ESP-IDF components** `espressif/elf_loader`, `espressif/usb_host_hid` and
  `espressif/usb_host_msc` (Apache-2.0). The
  ESP-IDF component manager downloads them into `managed_components/` on the first build, at the
  versions pinned in `dependencies.lock`.
