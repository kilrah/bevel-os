# Development

## Toolchain

[ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32p4/) for both boards. On
Windows, activate it in PowerShell with the profile script the installer writes, for example
`. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1`; on Linux or macOS, source `export.sh`.

## Presets and configuration

Each board is a configure preset in `CMakePresets.json`, with its own build directory and its own
`sdkconfig` there, so switching boards rebuilds nothing of the other:

| Preset | Build directory | Defaults files |
|---|---|---|
| `esp32s3` | `build-esp32s3/` | `sdkconfig.defaults` + `.esp32s3` |
| `esp32s3-ch340` | `build-esp32s3-ch340/` | + `sdkconfig.defaults.ch340` (console at 460800) |
| `esp32p4` | `build-esp32p4/` | `sdkconfig.defaults` + `.esp32p4` (JC1060P470-V2, P4 rev 1.x) |
| `esp32p4-v3` | `build-esp32p4-v3/` | + `sdkconfig.defaults.p4v3` (JC1060P470-V3, P4 rev 3.x, pre-3.0 chip support off) |

```sh
idf.py --preset esp32p4-v3 build
idf.py --preset esp32p4-v3 -p PORT flash
```

ESP-IDF 6.1's `idf.py` takes the first preset (`esp32s3`) when given neither `--preset` nor
`IDF_PRESET`. The VS Code ESP-IDF extension offers the same presets under "Select Project
Configuration".

A preset's `sdkconfig` is generated from the defaults files the first time it is configured and is not
kept in the tree. To change an option for good, put it in a defaults file **and** delete (or edit) the
existing `build-*/sdkconfig`, which is not regenerated; `idf.py menuconfig` changes only that build
directory's copy.

`dependencies.lock` is a single file for all presets and is committed with the P4's full set of
components. Configuring an S3 preset rewrites it with only the S3's: run `git checkout dependencies.lock`
afterwards. After a change to `main/idf_component.yml`, regenerate it from `esp32p4-v3` and check the
diff for unrelated version moves.

The P4 and S3 consoles differ: the S3 console is UART0 behind the devkit's USB-serial bridge (2 Mbaud,
or 460800 with the `esp32s3-ch340` preset, because a CH340 loses about one byte in 3500 at 2 Mbaud);
the P4 uses its USB-Serial-JTAG port.

### Windows: `tools\flash.ps1`

```powershell
tools\flash.ps1 -Target esp32p4-v3 -Port COM40          # build, flash, restart the serial daemon, show the log
tools\flash.ps1 -Target esp32p4-v3 -Port COM40 -Disk    # write the drive image instead
tools\flash.ps1 -Target esp32s3 -Port COM15 -NoFlash    # build only
```

It stops the `bv.py` daemon before flashing and starts it again afterwards. The default target is
`esp32p4` and the default port `BV_PORT`, else COM13.

## The drive

The `storage` partition is not part of the firmware and `idf.py flash` leaves it alone.
`idf.py -p PORT storage-flash` (or `flash.ps1 -Disk`) builds a FAT image of `disk/` for the board being
built and flashes it, **replacing everything on the board's drive**:

- `tools/stage_disk.py` copies `disk/` to a staging folder: the programs from `disk/Apps/<target>/` go
  to `/Apps`, `.lib` files from there to `/System`, everything else as it is.
- `tools/mkdiskimg.py` fills an empty `wl_fatfsgen` image with the staged files itself (IDF's
  `wl_fatfsgen` changes the case of file names).

Write it once on a new board and again when the programs, fonts or other files in `disk/` change.
For a single file, use `bv.py put` and check it with the serial `crc /disk/...` command. A drive that
was never written, or was reformatted after damage, comes up with empty folders.

The prebuilt programs in `disk/Apps/esp32s3/` and `disk/Apps/esp32p4/` are committed, so the drive
image can be made without building them. `disk/System/wifi.ini` and `disk/System/settings.ini` are ignored by git: customised settings and/or saved Wi-Fi
credentials can be put there so your board is configured straight away.

## The serial tool

Opening the console port can reset the board, so `tools/bv.py` runs a daemon that holds the port,
logs everything to `build/serial.log` and serves commands on localhost. The port is `BV_PORT`, else
the first Espressif USB-Serial-JTAG device, else a likely default. The baud rate follows the USB
bridge (CH340: 460800, otherwise 2 Mbaud; `BV_BAUD` overrides).

```sh
python tools/bv.py daemon &                           # hold the port
python tools/bv.py dump screen.png [nocursor]         # pixel-exact screenshot
python tools/bv.py cmd "key ctrl+esc"                 # run a console command
python tools/bv.py put local.txt /disk/Documents/local.txt
python tools/bv.py reset                              # reboot and print the boot log
python tools/bv.py quit                               # release the port before flashing
```

`direct "<line>"`, `directdump out.png` and `directput local /disk/path` do the same three jobs without
the daemon, opening and closing the port on each call. Use them in a session that may not start a
background process or listen on a port, or to talk to a second board while the daemon holds the first
(`BV_PORT=COM15 python tools/bv.py direct "stat"`). A port is held by one or the other, never both.

Notes:

- The daemon exits when the board resets with a serial error; start it again.
- From Git Bash, prefix `put` with `MSYS_NO_PATHCONV=1`, or `/disk/...` is rewritten to a Windows path.
- A program that keeps the CPU busy can overflow the console's transmit buffer during a `dump`; the
  tool fills the missing rows with black and says so. Retry. Over a UART, dumps are fetched in checked
  bands of rows (`dump band y0 rows`).
- Useful commands: `stat` (compositor, memory, and on the S3 the scan-out's `late` / `slack_min`),
  `wins` (windows and focus), `tasks`, `usbdev`, `net`, `boottime`, `launch <built-in app>`,
  `click`, `type`, `touch`, `browse <url>`, `perf all`. Loadable programs start from the Terminal:
  `launch Terminal`, then `type run /Apps/WLED.elf` and `key enter`.

## Building programs

Programs are built per chip, from a shell where ESP-IDF is active:

```sh
tools/build_apps.sh esp32p4        # apps/*.c and the page engine -> disk/Apps/esp32p4/
tools/build_doom.sh esp32p4        # Doom -> disk/Apps/esp32p4/Doom.elf
tools/build_wled.sh                # WLED (P4 only), see PROGRAMS.md
```

On Windows, run the scripts with Git's bash from the activated PowerShell, so the toolchain is on the
PATH: `& "C:\Program Files\Git\bin\bash.exe" tools/build_apps.sh esp32p4` (the `bash` on the PATH may
be WSL's, which does not inherit it). Then put the new file on the board with `bv.py put`, or write
the whole drive again.

See [PROGRAMS.md](PROGRAMS.md) for the program interface.

## Tests and tools

| Tool | What it does |
|---|---|
| `tools/webtest/` | The page engine on a Windows PC (mingw gcc, `build.sh`): loads a URL, runs its scripts, paints it to a PPM, plays scripted input (`WT_ACTIONS`), benchmarks (`WT_BENCH`) and checks partial repaints against full ones. `wledmock.py` serves WLED's page with a fake JSON API for it. |
| `tools/kbtest.py` | Keyboard-only acceptance test (windows, focus, files) through the serial channel. Written for the S3's 640x480 desktop. |
| `tools/powercut.py` | Resets the board at random moments during a file write and checks the drive (S3, uses the UART's reset line). |
| `tools/c6fw/` | The ESP32-C6 Wi-Fi coprocessor firmware for the P4 board, and how to update it over the SDIO link (`c6ota`, `c6activate`). See its README. |
| `tools/assets/gen_assets.py` | Fonts, icons and cursors from `tools/assets/src/` to `main/assets/`. |
| `tools/gen_layouts.py` | Keyboard layout tables from the xkeyboard-config extracts in `tools/layouts/` to `main/layout_gen.c`. |
| `tools/gen_app_font.py` | The UI font for programs, `apps/app_font.h`. |
| `tools/elf_fix.py` | Removes an empty relocation the loader's validator rejects (used by the Doom build). |

## Heap debugging (P4)

To find internal-RAM leaks, set `CONFIG_HEAP_TRACING_STANDALONE=y`,
`CONFIG_HEAP_TRACING_STACK_DEPTH=8`, `CONFIG_ESP_SYSTEM_USE_FRAME_POINTER=y` (RISC-V needs it for a stack
depth above 0) and size optimisation (with frame pointers the default image does not fit the 4 MB app
partition) in the build's `sdkconfig`. The serial commands `htrace start` / `htrace stop` then list the
internal-RAM blocks allocated in between and still held; resolve the addresses with
`riscv32-esp-elf-addr2line`. Small `tcp_alloc` and `sys_timeout` leftovers are TCP connections in
TIME_WAIT and go away after about two minutes.
