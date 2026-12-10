# ESP32-C6 firmware (Wi-Fi coprocessor)

The JC1060P470 board's Wi-Fi is an ESP32-C6 on the same module as the ESP32-P4. Bevel OS reaches it over
SDIO with [ESP-Hosted](https://components.espressif.com/components/espressif/esp_hosted): the P4 runs the
host side (`main/idf_component.yml`), the C6 runs the coprocessor firmware built here. Both sides must be
the same ESP-Hosted version (3.0.10). The P4 logs both versions when the link comes up, with "(match)" or
"major version mismatch".

The project is ESP-Hosted's `examples/ota/coprocessor_ota/cp`, trimmed to the C6 and Wi-Fi:

- no Bluetooth (Bevel OS does not use it);
- SDIO in software aggregation, 3.x's default. It needs two 15.5 KB transfer buffers on the P4, which
  keeps them in PSRAM (`CONFIG_EH_HOST_PORT_DMA_PREFER_SPIRAM` in `sdkconfig.defaults.esp32p4`). Stream
  mode, which the 2.x firmware used, does not need them, but with it Wi-Fi requests went unanswered for
  35 s at start-up and SD card uploads stalled;
- the 4 MB flash with two OTA slots (`partitions_eh_cp_ota_4m.csv`), so the P4 can update it.

## Build

From a shell with ESP-IDF 6.1 activated:

```
cd tools/c6fw
idf.py set-target esp32c6     # once
idf.py build                  # build/bevel_c6fw.bin
```

## Put it on a board

The C6 has no USB port of its own: the P4 updates it over the SDIO link. With the board's web access on
(Settings), and the serial daemon running (`tools/bv.py daemon`):

```
curl -X POST --data-binary @build/bevel_c6fw.bin "http://<board>/fs/put?path=/disk&name=c6fw.bin"
python tools/bv.py cmd "c6ota /disk/c6fw.bin" 300
python tools/bv.py cmd c6activate
python tools/bv.py cmd c6ver
```

- `c6ota` writes the image into the C6's spare OTA slot and has the C6 check it. The C6 goes on running
  the firmware it has; nothing changes yet.
- `c6activate` makes the C6 boot the new image, then restarts the P4, which resets the C6 and brings the
  link up again. `c6ver` then shows the new version. Delete `/disk/c6fw.bin` afterwards.

An update replaces only the C6's app. Its bootloader and partition table stay as they were first
flashed. If the new firmware did not come up on SDIO, Wi-Fi would be gone until the C6 is flashed
through its own UART and boot pins on the module.
