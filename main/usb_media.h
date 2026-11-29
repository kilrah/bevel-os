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

// The floppy's cylinder cache, for the Tasks window (GUI task; never waits for the drive). All 0 when
// no disk is mounted: the cache exists from a disk's mount to its unmount.
typedef struct { uint32_t bytes; int cylinders, held, dirty; bool in_psram; } media_cache_t;
void media_floppy_cache(media_cache_t *c);
void media_poll(void);              // look for a disk going in or coming out
bool media_eject(const char *root); // FLOPPY_ROOT or CD_ROOT
bool media_evict(void);             // give a drive's host channels back for input; false if none held

// Audio CDs for programs (the music player reads CD-DA through these). The drive is also polled by the
// USB storage task, and can be unplugged or handed back for input at any time, so every call takes the
// drive lock. A disc has a generation number that changes whenever a disc goes in; a call made with an
// old one fails with MEDIA_CD_CHANGED, so a player never plays half of one disc and half of another.
typedef struct {
    uint8_t number;             // 1..99
    bool audio;                 // otherwise a data track (an Enhanced CD's last track)
    bool preemphasis;           // mastered with 50/15 us pre-emphasis: needs de-emphasis
    uint32_t lba, sectors;      // 75 sectors a second, 2352 bytes each
} media_cd_track_t;
enum { MEDIA_CD_NO_DRIVE = 0, MEDIA_CD_EMPTY, MEDIA_CD_READY };
enum { MEDIA_CD_OK = 0, MEDIA_CD_ERROR = -1, MEDIA_CD_CHANGED = -2 };
// The disc: state, its generation and up to max tracks. A disc that has not been read yet is read now.
int  media_cd_disc(uint32_t *gen, int *tracks, media_cd_track_t *out, int max);
int  media_cd_read_audio(uint32_t gen, uint32_t lba, int count, void *buf);   // MEDIA_CD_*
// CD-TEXT, UTF-8: field 0 title, 1 performer; track 0 is the album. 0 if the disc has none of it.
int  media_cd_text(uint32_t gen, int track, int field, char *buf, int n);
