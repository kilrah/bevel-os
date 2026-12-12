# Bevel OS

![Bevel OS on ESP32-P4](docs/img/cover.png)

A retro-looking multitasking desktop operating system for ESP32 microcontrollers. Grey bevelled windows, navy
title bars, a taskbar with a start menu, its own bitmap fonts and pixel-art icons, all drawn from
scratch on top of ESP-IDF and FreeRTOS. It runs built-in programs (files, text editor, picture
viewer, terminal, settings), loads further programs as ELF files from its own drive, and talks to
USB keyboards, mice, sticks, floppy and CD drives, Wi-Fi and Ethernet.

## Supported boards

| Board | Chip | Screen | Extras |
|---|---|---|---|
| **ESP32-S3 devkit (N16R8) with a resistor VGA DAC** | ESP32-S3, 16 MB flash, 8 MB PSRAM | VGA monitor, 640x480, 64 colours, through six resistors | USB host on native port, Wi-Fi |
| **Guition JC1060P470-V2 / -V3** | ESP32-P4 (V2: rev 1.x, V3: rev 3.x) + ESP32-C6 for Wi-Fi | 7" 1024x600 MIPI-DSI panel, 16-bit colour, GT911 touch | Ethernet, microSD, real-time clock, audio (I2S DAC or on-board speaker), MIPI camera, USB host |

Both build from the same tree; the board is chosen with a CMake preset. Hardware notes for each:
[docs/BOARD-ESP32S3-VGA.md](docs/BOARD-ESP32S3-VGA.md) and
[docs/BOARD-JC1060P470.md](docs/BOARD-JC1060P470.md).

## Screenshots

<table>
<tr>
<td width="33%"><img src="docs/img/p4_taskmanager.png" alt="P4 desktop, background and task manager"></td>
<td width="33%"><img src="docs/img/p4_doom_player.png" alt="P4 Doom and music player"></td>
<td width="33%"><img src="docs/img/p4_apps.png" alt="P4 browser, text editor, terminal, file manager"></td>
</tr>
<tr>
<td>P4 desktop, background and task manager</td>
<td>P4 Doom and music player, audio streams mixed</td>
<td>P4 browser, text editor, terminal, file manager</td>
</tr>
<tr>
<td width="33%"><img src="docs/img/s3_photo.png" alt="S3 Files and photo viewer"></td>
<td width="33%"><img src="docs/img/s3_net_settings.png" alt="Settings and Wi-Fi"></td>
<td width="33%"><img src="docs/img/s3_browser.png" alt="The browser in text mode on the S3"></td>
</tr>
<tr>
<td>S3 photo viewer displaying a photo from a floppy</td>
<td>Settings and Wi-Fi</td>
<td>The browser in text mode on the S3</td>
</tr>
</table>

These are screenshots taken from the boards using the remote desktop viewer.

## Features

**Desktop**
- Overlapping windows that move, resize, minimise and maximise; menus, dialogs, Alt+Tab, a task
  list (Ctrl+Alt+Del). Everything works with the mouse alone, the keyboard alone, or touch on the
  P4 board (F1 lists every shortcut).
- Keyboard layouts: US, United Kingdom, German, French, Spanish, Swiss German and Swiss French.
- A clock set over the network (SNTP) on both boards whenever a network is available, kept across
  power cycles by the P4 board's RTC, with a time-zone setting. Until the time is known, the taskbar
  shows the uptime.
- A boot splash that shows progress and hands over once the keyboard and mouse are ready.

**Built-in programs**
- Files (copy, move, rename, delete, folders, free space, eject), Text Editor, Picture Viewer
  (BMP, PNG, baseline JPEG; zoom, pan, pinch), Calculator, Terminal, Settings, Network, System Information,
  Tasks (live CPU and memory per task and program), Help, Benchmark and Widget Gallery.
- P4 board only: Camera (live picture, photos saved as BMP) and a desktop picture.

**Loadable programs** (ELF files in `/disk/Apps`, see [docs/PROGRAMS.md](docs/PROGRAMS.md))
- **Browser**: on the P4, a page engine with HTML, CSS (cascade, flex, tables, gradients), SVG,
  TrueType fonts, pictures and JavaScript (QuickJS); on the S3, a text-mode browser.
- **Player** (P4): WAV, MP3 and audio CDs from a USB optical drive, with playlists and a spectrum
  analyser.
- **WLED** (P4): the LED-strip controller, driving strips on the expansion header, with its web
  page shown in its own window and served on the network.
- **Doom** (shareware or your own WAD), **Snake**, and the samples **Hello** and **CrashTest**.
- A crash in a program's own code becomes an error dialog and the desktop keeps running; a hung
  program is marked "not responding" and can be ended.

**Storage**
- The drive is a FAT partition in the board's flash, mounted at `/disk`.
- microSD card at `/disk/SD` (P4).
- USB sticks at `/disk/USB`, USB floppy drives at `/disk/Floppy`, and CD/DVD/Blu-ray drives at
  `/disk/CD` (ISO 9660 with Joliet or Rock Ridge, or UDF), directly or behind a hub. Inserted and
  removed disks are noticed; Eject unmounts them and opens a CD tray.

**Network**
- Wi-Fi (the S3's own radio; on the P4, the on-board ESP32-C6 over ESP-Hosted) and wired
  Ethernet on the P4.
- Remote screen: with Settings > Remote access switched on, `http://<board address>/` shows the
  screen in a browser on another machine and takes its mouse and keyboard. `/files` there lists
  every mounted drive and uploads, downloads, renames and deletes files. There is no password, so it
  is off until switched on.

## Quick start

Requirements: [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32p4/) and Python
with `pyserial` (the ESP-IDF environment has it).

```sh
git clone https://github.com/kilrah/bevel-os
cd bevel-os
. $HOME/esp/esp-idf/export.sh                 # or wherever ESP-IDF v6.1 is installed
idf.py --preset esp32p4-v3 -p PORT flash      # build and flash the firmware
idf.py --preset esp32p4-v3 -p PORT storage-flash   # write the drive (replaces everything on it)
```

| Preset | Board |
|---|---|
| `esp32s3` | ESP32-S3 VGA devkit, console at 2 Mbaud (CP210x or CH343 USB-serial bridge) |
| `esp32s3-ch340` | the same with a CH340 bridge, console at 460800 |
| `esp32p4` | JC1060P470-V2 (pre-production ESP32-P4 rev 1.x) |
| `esp32p4-v3` | JC1060P470-V3 (ESP32-P4 rev 3.x) |

The drive is not part of the firmware: write it once on a new board, and again when the programs
in `disk/` change. Doom also needs `doom1.wad` copied onto the drive (see
[docs/PROGRAMS.md](docs/PROGRAMS.md#doom)). On Windows, `tools\flash.ps1 -Target <preset> -Port COMx`
builds, flashes and starts the serial tool in one go, and adds `-Disk` for the drive.
Everything else (the serial tool, building programs, tests) is in
[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Documentation

| | |
|---|---|
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | how the OS is put together: display, compositor, window manager, input, storage, network, program loader |
| [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) | building, flashing, the drive image, the serial tool, building programs, tests |
| [docs/PROGRAMS.md](docs/PROGRAMS.md) | writing a loadable program, and the Browser, Player, WLED and Doom ports |
| [docs/BOARD-ESP32S3-VGA.md](docs/BOARD-ESP32S3-VGA.md) | the S3 VGA machine: parts, wiring, video timing, USB limits |
| [docs/BOARD-JC1060P470.md](docs/BOARD-JC1060P470.md) | the P4 board: what works, board-specific configuration, open items |
| [docs/PERF-S3.md](docs/PERF-S3.md) | S3 measurements and the experiments behind its display design |
| [third_party/README.md](third_party/README.md) | bundled third-party code and its licences |

## Known limitations

- **USB is full speed** on both boards, and the S3 has only 8 host channels (a hub with a
  keyboard-and-mouse receiver and a stick uses all of them; input takes precedence). Sticks and
  floppies must be FAT formatted, and one of each kind of drive is used at a time.
- **The page engine runs on the P4 only** and is slow on large pages (WLED's page takes a few
  seconds to load). There is no WebSocket; CSS transforms only translate.
- **The Wi-Fi password is stored in plain text** in `/disk/System/wifi.ini`.
- **Loadable programs** cannot create the OS's toolkit widgets, and a program that faults inside an
  OS call (a bad pointer passed to a file call, for example) still restarts the system.
- **No on-screen keyboard** on the P4's touch panel yet.

## Origins

Bevel OS began as [andrisgauracs/bevel-os](https://github.com/andrisgauracs/bevel-os), an
experiment in whether an AI coding agent (Claude Fable 5.2 in Claude Code) could write a desktop OS
for a microcontroller: the ESP32-S3 VGA machine, built in one session. This repository continues
it with the P4 board, true colour, touch, audio, removable drives, networking, the program
interface and more programs that use it.

## Licence

Bevel OS is released under the [MIT licence](LICENSE), with these exceptions:

- **Doom**: `third_party/doomgeneric/` is GPL v2, so `apps/doom/` and the built `Doom.elf` files are
  distributed under the GPL v2. All of their source is in this repository. The game data
  (`doom1.wad`, id Software) is not included.
- **WLED** is EUPL 1.2: `apps/wled/` and the built `WLED.elf` are distributed under the EUPL 1.2;
  its source is in https://github.com/kilrah/WLED 's `bevel-os` branch.
- The other bundled code (stb, QuickJS, the Noto fonts, minimp3) keeps its own licence; see
  [third_party/README.md](third_party/README.md), `third_party/minimp3/` and `disk/System/Fonts/OFL.txt`.

Both GPL and EUPL programs are separate files on the drive, loaded at run time; the firmware does not
contain them. The ESP-IDF components the build downloads (`elf_loader`, `usb_host_hid`,
`usb_host_msc`, `esp_video` and others) keep their own licences.
