// Floppy and CD/DVD drives on the USB host port (usb_media.c). Everything here is called from the
// USB storage task in usb_storage.c, which decides what each new device is and polls the drives.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "usb/floppy_host.h"
#include "usb/atapi_host.h"

void media_floppy_attach(uint8_t addr);
void media_floppy_gone(floppy_host_device_handle_t dev);
// ESP_ERR_NOT_SUPPORTED: the device answered, but it is not an optical drive (a stick or card reader)
esp_err_t media_cd_attach(uint8_t addr);
void media_cd_gone(atapi_host_device_handle_t dev);

bool media_drives_present(void);    // a floppy or optical drive is installed: media_poll() has work
void media_poll(void);              // look for a disk going in or coming out
bool media_eject(const char *root); // FLOPPY_ROOT or CD_ROOT
bool media_evict(void);             // give a drive's host channels back for input; false if none held
