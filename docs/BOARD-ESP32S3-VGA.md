# ESP32-S3 with a VGA output

The original Bevel OS machine: an ESP32-S3 devkit driving a VGA monitor through a resistor DAC, with a
keyboard and mouse on the chip's native USB port, used as a USB host. Presets `esp32s3` and `esp32s3-ch340`; pins and
features in `main/board_s3.h`.

## Parts

- **ESP32-S3 devkit with 16 MB flash and 8 MB octal PSRAM (N16R8).** GPIO 33-37 are taken by the octal
  PSRAM. The devkit's UART port (CP210x, CH343 or CH340 bridge) is used for flashing, the console and
  power; its native USB port (GPIO19/20) is the USB host port for keyboard, mouse, hubs and drives.
- **Resistors:** three 1 kΩ and three 440 Ω (two 220 Ω in series each).
- **A VGA cable** cut open, or a VGA socket.
- **A VGA monitor.** A VGA-to-HDMI adapter (one that takes a VGA *source*, with its own USB power)
  also works, for capture cards and network KVMs.

## VGA wiring

Each colour channel uses two GPIOs joined after their resistors: a 2-bit DAC into the monitor's 75 Ω
input, giving about 0, 0.2, 0.45 and 0.65 V. Three channels of two bits make 64 colours (RGB222).

| GPIO | Signal | Resistor | VGA pin |
|---|---|---|---|
| 4 | Red, high bit | 440 Ω | 1 |
| 5 | Red, low bit | 1 kΩ | 1 |
| 6 | Green, high bit | 440 Ω | 2 |
| 7 | Green, low bit | 1 kΩ | 2 |
| 15 | Blue, high bit | 440 Ω | 3 |
| 16 | Blue, low bit | 1 kΩ | 3 |
| 17 | H-sync | none | 13 |
| 18 | V-sync | none | 14 |
| GND | Ground | | 5, 10, cable braid |

The LCD peripheral's 8-bit bus maps D0-D5 to GPIO 5, 4, 7, 6, 16, 15, so one byte is one pixel:
`(B << 4) | (G << 2) | R`, each 0-3. Avoid GPIO 0, 3, 45, 46 (strapping), 43, 44 (UART0 console) and
19, 20 (USB).

## Video timing

`main/vga.c`: 640x480 at 59.9 Hz with a 26.67 MHz pixel clock (160 MHz / 6). Horizontal: 640 visible +
36 front porch + 102 sync + 70 back porch = 848. Vertical: 480 + 10 + 2 + 33 = 525. Both syncs
negative; 31.45 kHz line rate.

The standard 25.175 MHz clock needs the LCD peripheral's fractional divider, which produced a signal a
test monitor refused, so only integer-divided clocks are used (24 MHz, and 800x600 at 40 MHz, also
worked). Because the line is longer than the standard 800 clocks, a capture device shows narrow black
bars at the sides; a monitor's auto-adjust removes them. The porches are set so the picture is centred
in a capture that expects standard timing. An absolute pointer (a network KVM, for example) is mapped
with that offset in mind (`POINTER_SPAN_X` / `POINTER_OFFS_X` in `main/display.h`).

The scan-out interrupt must stay on the same core as the GUI task (core 1); see
[PERF-S3.md](PERF-S3.md).

## USB host

Plug devices into the devkit's native USB port (GPIO19/20), with a USB-C OTG adapter or cable, or wire a
socket of your own to GPIO19/20. Hubs are supported (`CONFIG_USB_HOST_HUBS_SUPPORTED`).

The port has to supply 5 V to the devices, and how that works depends on the devkit:

- Some have a solder bridge (marked "USB-OTG") that connects the native port's VBUS
  to the 5 V rail fed by the UART port. Close it to power devices from the board.
- Some connect the two through a fuse, resettable or not. That is enough for a keyboard and mouse, but
  a stick, a floppy or an optical drive may draw more than it passes; bypass it, or use a powered hub.
- Some put a diode in the way, so the native port gets no 5 V when the board runs from the UART port.
  Feed 5 V to the port (or a powered hub) from elsewhere.

Check your board's schematic before bridging anything. The same goes for VGA pin 9, if an adapter
expects 5 V there.

## Limits of this board

- **8 USB host channels.** Every device takes one, a hub a second, each keyboard or mouse interface one
  more, and a stick two more (a Logitech receiver takes 3, a fourth for a moment while its vendor
  interface is checked). A plain hub with a keyboard-and-mouse receiver and a stick uses all 8. Input
  goes first: a stick stays unmounted when too few channels are left, and gives its channels back if a
  keyboard or mouse needs them. Devices the OS cannot use (a dock's billboard device or network
  adapter) are refused during enumeration. An ejected stick has to be unplugged and plugged in again.
- **USB is full speed**: about 500 KB/s reading and 800 KB/s writing a FAT stick.
- **No SD card, no audio, no real-time clock, no camera, no true-colour layer.** The drive is a 12 MB
  FAT partition in flash; the time comes from SNTP once Wi-Fi is connected, and is lost at power-off. Pictures and Doom are
  dithered to 64 colours, and the browser is text only.
- **Console speed:** a CH340 bridge loses about one byte in 3500 at 2 Mbaud whatever the pacing; build
  for it with `esp32s3-ch340` (460800). `tools/bv.py` picks the rate from the bridge's USB ID.
- **PSRAM runs at 80 MHz.** 120 MHz measured about 58% faster, but ESP-IDF documents it as experimental
  and stable only at constant temperature ([PERF-S3.md](PERF-S3.md)).
- With Wi-Fi on, free internal RAM drops from about 240 KB to about 125 KB.
