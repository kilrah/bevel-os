# Guition JC1060P470-V2 / -V3 (ESP32-P4)

A 7-inch panel board: ESP32-P4 with 16 MB flash and 32 MB PSRAM, a 1024x600 MIPI-DSI display with
GT911 touch, an ESP32-C6 for Wi-Fi, Ethernet, a microSD slot, an RX8025T clock, an ES8311 codec with a
speaker amplifier, an OV02C10 MIPI camera, and a high-speed USB host port. Every pin the OS uses is in
`main/board_p4.h`; the board-specific configuration, with a reason for each option, is in
`sdkconfig.defaults.esp32p4`.

| Version | Chip | Preset |
|---|---|---|
| JC1060P470-V2 | pre-production ESP32-P4 rev 1.x | `esp32p4` |
| JC1060P470-V3 | production ESP32-P4 rev 3.x | `esp32p4-v3` (adds `sdkconfig.defaults.p4v3`: rev < 3.0 and rev >= 3.0 support exclude each other) |

The board's other version has a different display, which the OS does not drive.

## Ports

- **USB1** (USB-C): the P4's USB-Serial-JTAG: flashing, console, logs and the serial command channel.
  `tools/bv.py` finds it by its USB ID (303A:1001).
- **The other USB-C**: the high-speed USB host port for keyboard, mouse, hubs and drives. Everything is
  run at full speed (`USB_FORCE_FULL_SPEED` in `usb_input.c`), because ESP-IDF has no transaction
  translator for full- and low-speed devices behind a high-speed hub. 16 host channels.
- **Expansion header (JP1)**: GPIO1-4 are the PCM5102 DAC's I2S when that is the sound output; GPIO5 is
  the display reset and GPIO7/8 the I2C bus (touch, RTC, codec, camera). Programs can claim the free
  pins (`pin_*`, `led_*`, see [PROGRAMS.md](PROGRAMS.md)).

## State

| Part | State |
|---|---|
| Display | JD9165 over DSI (`main/display_dsi.c`), RGB565. The boot splash is up about 1 s after reset and holds the screen until USB input has enumerated (about 1.8 s with a receiver plugged straight into the port, 3-6 s behind a hub, at most 4 s of waiting with nothing plugged in). |
| Touch | GT911: tap, drag, scroll, hold for right click, pinch. |
| Loadable programs | All of them, including Doom with sound, the Browser with the page engine, Player and WLED. |
| USB | Keyboard, mouse, hubs (several levels), sticks, floppy and optical drives (DVD read about 770 KB/s), audio CDs in the Player. |
| SD card | `/disk/SD`, eject from Files. Shares the SDMMC controller with the C6 (see below). |
| Ethernet | IP101GR: link, DHCP, SNTP at boot; used for the remote screen and the browser. |
| Wi-Fi | Through the C6 over ESP-Hosted (SDIO); C6 firmware in `tools/c6fw/`. |
| Clock | RX8025T keeps the time across power cycles; time zone in Settings. |
| Audio | PCM5102 on the header or the on-board ES8311 and speaker, chosen in Settings. |
| Camera | OV02C10, see below. |
| Not done | On-screen keyboard; the ES8311's microphone input. |

## Configuration that matters

- **Programs need executable PSRAM.** With `CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION=y`, ESP-IDF
  gives the PSRAM heap read-write and no execute permission in the PMP, so a program faults on its first
  instruction (cause 1, `mtval == pc` at the entry point). The option is off in
  `sdkconfig.defaults.esp32p4`; the internal RAM's IRAM/DRAM split stays protected. Tested on both
  chip generations. (The S3 never had the problem: its region protection does not cover PSRAM.)
- **newlib**, not picolibc (the 6.x default): programs import `FILE`, `errno` and `_ctype_` by name.
- **`CONFIG_VFS_MAX_COUNT` is 12**: the drive, SD card, stick, floppy, CD and the camera's
  `/dev/video0` each need a VFS slot.
- **ESP-Hosted buffers in PSRAM** (`CONFIG_EH_HOST_PORT_DMA_PREFER_SPIRAM`): the C6 link's two 15.5 KB
  aggregation buffers would otherwise take about 21 KB of internal RAM. The C6's stream mode avoids them
  but left Wi-Fi requests unanswered for 35 s at boot and stalled SD uploads.
- **The C6 firmware must match the host's ESP-Hosted major version**; the boards ship with 2.x.
  `tools/c6fw/README.md` builds 3.x and updates the C6 over the SDIO link (`c6ota`, `c6activate`). The
  P4 restarts when the C6 does; that is expected.
- **The SD card and the C6 share the SDMMC controller.** `storage.c` wraps `sdmmc_host_do_transaction`
  with one lock over both slots, held until the card's automatic stop command has completed, and the
  card task waits for the C6 link (`ESP_HOSTED_EVENT_TRANSPORT_UP`) before mounting. A card left in
  its receive state after a failed write is recovered (stop, status poll, retry). On the first failure
  of a transfer, a trace of the last 16 commands is printed. If write errors come back, the next thing
  to try is running the card at 20 MHz instead of 40.
- **Long arithmetic on the system core starves USB input.** USB, HID and touch tasks run at priorities
  8-10 on core 0; anything heavier above them stalls the pointer. Building the system sounds is done at
  priority 4 for that reason.
- **Ethernet TX pins at full drive strength.** At the driver's default (2), the V3 board lost 5-10% of
  its frames at 100 Mbit/s, intermittently, and TCP crawled at tens of KB/s; 10 Mbit/s was clean.
  `eth_start` sets TX_EN, TXD0 and TXD1 to drive strength 3, which removed the loss (about 1.5 MB/s).
  The serial `eth` command prints the EMAC's dropped-frame counters, the PHY's registers and the drive
  strength; `eth 10` / `eth 100` renegotiate the link offering only that speed, for testing.
- **Reading the task list** (Tasks window, `tasks` command) holds the other core and masks interrupts on
  both, because the other core's idle task can free a deleted task's TCB during the walk.

## Camera

- `espressif/esp_video` brings `esp_cam_sensor`, the ISP pipeline and `esp_ipa` (auto exposure and white
  balance). The registry's `esp_cam_sensor` has no OV02C10 driver: `components/ov02c10/` is a separate
  component with a mirror fix; its detect function lands in the linker section `esp_cam_sensor` walks.
- `CONFIG_CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE=y` is required (otherwise the CSI receiver's state is in PSRAM
  and its DMA refuses it). `dont_init_ldo = true`, because the display already powers the MIPI PHY from
  LDO channel 3.
- The app turns the "ISP" and "ov02c10" log tags down to warnings; at debug level they print every frame
  and corrupt serial dumps.
- Sizes: the sensor's modes (1920x1080, 1288x728) and each halved and quartered; a smaller size is the
  mode shrunk when the picture is saved. 1288x728 previews at about 25 fps, 1920x1080 at about 20 fps
  (its three 4 MB buffers leave about 8.8 MB of PSRAM). Photos are 24-bit BMP, to the SD card if there
  is one, else the drive.
- The preview is bound by PSRAM bandwidth (panel scan-out and camera DMA share it). The PPA was slower
  than the CPU for shrinking (its driver cleans the cache over the whole frame per job). The capture
  task runs at priority 2 and pauses 3 ms per frame, so the web server and USB keep running.

## Measured

Median of five benchmark runs with the RGB565 desktop: full redraw 48 FPS, dragging a 488x357 window
110 FPS. RGB565 drawing costs 33 KB of internal RAM and 0.6 MB of PSRAM over 8-bit; `gfx.c`, `comp.c` and
`display_dsi.c` are built with aligned loops, because where those loops fell across cache lines moved
drawing speed by 20% between builds. Internal RAM free after boot is about 185 KB.

## Open items

- On-screen keyboard for touch-only use.
- `tools/kbtest.py` and `tools/powercut.py` were written for the S3 and have not been run on this
  board.
- Not yet tried: PWM outputs from WLED, several Players playing at once, a disc swap
  during CD playback.
