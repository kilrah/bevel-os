// Floppy and CD/DVD drives on the USB host port. A disk in a USB floppy drive appears as the folder
// /disk/Floppy (FAT, read-write) and a disc in an optical drive as /disk/CD (ISO 9660 or UDF,
// read-only), next to a stick at /disk/USB, so Files, the file dialogs and loaded apps reach them
// without knowing about them. One drive of each kind.
//
// Neither drive says when a disk goes in or comes out, so the USB storage task polls them every two
// seconds (media_poll). An empty floppy drive is asked with READ FORMAT CAPACITIES, which it answers
// without a disk: TEST UNIT READY makes it stall the command, and the USB host library logs every
// stall from its interrupt handler. With a disk in, TEST UNIT READY tells a removal (no medium) and a
// swap (UNIT ATTENTION, counted by the driver) apart.
//
// Drivers: kilrah/esp_usb_host_floppy and kilrah/esp_usb_host_atapi (main/idf_component.yml).
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "usb/floppy_fs.h"
#include "usb/atapi_fs.h"
#include "usb_media.h"
#include "wm.h"
#include "os.h"

static const char *TAG = "usbmedia";

typedef enum {
    M_EMPTY,        // no disk: look for one
    M_MOUNTED,
    M_UNUSABLE,     // a disk that could not be mounted: wait for it to come out or be swapped
    M_EJECTED,      // unmounted on request: same wait
} mstate_t;

static void changed(void *arg) { extern void files_refresh_all(void); files_refresh_all(); }

// ---------------------------------------------------------------- floppy

// The cylinder cache: a miss reads a whole cylinder in one command (600 ms for 18 KB, about what one
// sector costs), and FAT and directory sectors stay cached. With the P4's 32 MB of PSRAM a whole
// 1.44 MB disk fits; the S3 keeps 16 cylinders.
#if CONFIG_IDF_TARGET_ESP32P4
#define FLOPPY_CACHE_CYLINDERS 80
#else
#define FLOPPY_CACHE_CYLINDERS 16
#endif

static floppy_host_device_handle_t s_fd;
static floppy_fs_handle_t s_ffs;
static volatile mstate_t s_fstate;
static uint32_t s_fchanges;                 // the driver's disk change count when the disk was mounted
static volatile uint64_t s_ftotal, s_ffree;
static volatile bool s_fprotected;
static char s_flabel[12];
static const char *volatile s_fstatus = "no drive";

static void floppy_refresh_info(void)
{
    floppy_fs_info_t info;
    if (!s_ffs || floppy_fs_get_info(s_ffs, &info) != ESP_OK) return;
    s_ftotal = info.total_bytes;
    s_ffree = info.free_bytes;
    s_fprotected = info.media.write_protected;
    strlcpy(s_flabel, info.label, sizeof(s_flabel));
}

// The Tasks window reads the cache figures from the GUI task (media_floppy_cache) while this task may be
// unmounting: s_ffs changes and is freed only under this lock.
static SemaphoreHandle_t s_ffs_lock;
static media_cache_t s_fcache_last;

void media_floppy_cache(media_cache_t *c)
{
    memset(c, 0, sizeof(*c));
    if (!s_ffs_lock || xSemaphoreTake(s_ffs_lock, 0) != pdTRUE) { *c = s_fcache_last; return; }  // busy: what it was
    floppy_fs_cache_info_t ci;
    if (s_ffs && floppy_fs_get_cache_info(s_ffs, &ci) == ESP_OK)
        *c = (media_cache_t){ci.bytes, ci.cylinders, ci.held, ci.dirty, ci.in_psram};
    s_fcache_last = *c;
    xSemaphoreGive(s_ffs_lock);
}

static void floppy_unmount(mstate_t next, const char *status)
{
    if (s_ffs) {
        s_fstate = next;        // first, so the folder is hidden before it goes
        xSemaphoreTake(s_ffs_lock, portMAX_DELAY);
        floppy_fs_unmount(s_ffs);
        s_ffs = NULL;
        s_fcache_last = (media_cache_t){0};
        xSemaphoreGive(s_ffs_lock);
        ESP_LOGI(TAG, "floppy unmounted");
        ev_call(changed, NULL);
    }
    s_fstate = next;
    s_fstatus = status;
}

static void floppy_mount(void)
{
    floppy_fs_config_t cfg = FLOPPY_FS_CONFIG_DEFAULT();
    cfg.base_path = FLOPPY_ROOT;
    cfg.max_files = 6;
    cfg.cache_cylinders = FLOPPY_CACHE_CYLINDERS;
    s_fstatus = "reading the disk";
    floppy_fs_handle_t fs = NULL;
    esp_err_t err = floppy_fs_mount(s_fd, &cfg, &fs);
    s_fchanges = floppy_host_get_media_change_count(s_fd);
    if (err == ESP_OK) {
        xSemaphoreTake(s_ffs_lock, portMAX_DELAY);
        s_ffs = fs;
        xSemaphoreGive(s_ffs_lock);
        // The first free-space count reads the whole FAT: here, not in a repaint of the GUI task.
        floppy_refresh_info();
        s_fstate = M_MOUNTED;
        s_fstatus = "";
        ESP_LOGI(TAG, "floppy mounted at " FLOPPY_ROOT ": \"%s\", %llu KB free of %llu KB%s", s_flabel,
                 s_ffree >> 10, s_ftotal >> 10, s_fprotected ? ", write protected" : "");
        ev_call(changed, NULL);
        return;
    }
    s_ffs = NULL;
    if (err == ESP_ERR_FLOPPY_NO_MEDIUM) { s_fstate = M_EMPTY; s_fstatus = "no disk"; return; }
    s_fstate = M_UNUSABLE;
    s_fstatus = err == ESP_ERR_NOT_FOUND ? "disk not FAT formatted" : "disk not readable";
    ESP_LOGW(TAG, "floppy disk not mounted: %s", floppy_err_to_name(err));
}

static void floppy_poll(void)
{
    if (s_fstate == M_EMPTY) {
        floppy_format_capacities_t caps;
        esp_err_t err = floppy_host_read_format_capacities(s_fd, &caps);
        if (err == ESP_OK && caps.state == FLOPPY_MEDIA_NONE) return;
        if (err == ESP_ERR_FLOPPY_NO_MEDIUM || err == ESP_ERR_FLOPPY_TRANSPORT || err == ESP_ERR_INVALID_STATE) return;
        floppy_mount();     // a disk, or the disk change the drive reports first when one goes in
        return;
    }
    esp_err_t err = floppy_host_test_unit_ready(s_fd);
    if (err == ESP_ERR_FLOPPY_NO_MEDIUM) {
        if (s_fstate == M_MOUNTED) ESP_LOGI(TAG, "floppy disk removed");
        floppy_unmount(M_EMPTY, "no disk");
        return;
    }
    uint32_t changes = floppy_host_get_media_change_count(s_fd);
    if (changes != s_fchanges) {
        // swapped between two looks: start again with the new disk
        ESP_LOGI(TAG, "floppy disk changed");
        floppy_unmount(M_EMPTY, "no disk");
        floppy_mount();
        return;
    }
    if (s_fstate == M_MOUNTED) floppy_refresh_info();
}

void media_floppy_attach(uint8_t addr)
{
    if (s_fd) { ESP_LOGW(TAG, "one floppy drive at a time: this one is ignored"); return; }
    if (!s_ffs_lock) s_ffs_lock = xSemaphoreCreateMutex();
    esp_err_t err = floppy_host_install_device(addr, &s_fd);
    if (err != ESP_OK) {
        s_fd = NULL;
        s_fstatus = err == ESP_ERR_NOT_SUPPORTED ? "not mounted, USB channels in use" : "drive not responding";
        ESP_LOGW(TAG, "floppy drive did not start: %s", floppy_err_to_name(err));
        return;
    }
    floppy_host_device_info_t info;
    floppy_host_get_device_info(s_fd, &info);
    static const char *const tr[] = {"CBI", "CB", "Bulk-Only"};
    ESP_LOGI(TAG, "floppy drive %04x:%04x '%s %s', %s", info.vid, info.pid, info.vendor, info.product,
             info.transport <= FLOPPY_TRANSPORT_BOT ? tr[info.transport] : "?");
    s_fstate = M_EMPTY;
    s_fstatus = "no disk";
    floppy_mount();     // a disk may already be in
}

void media_floppy_gone(floppy_host_device_handle_t dev)
{
    if (!s_fd || dev != s_fd) return;
    floppy_unmount(M_EMPTY, "no drive");
    floppy_host_uninstall_device(s_fd);
    s_fd = NULL;
    ESP_LOGI(TAG, "floppy drive gone");
}

bool storage_floppy_ok(void) { return s_fstate == M_MOUNTED && s_fd; }

bool storage_floppy_df(uint64_t *total, uint64_t *free_bytes)
{
    if (!storage_floppy_ok()) return false;
    *total = s_ftotal;
    *free_bytes = s_ffree;
    return true;
}

void os_floppy_summary(char *buf, int n)
{
    if (!storage_floppy_ok()) { snprintf(buf, n, "%s", s_fstatus); return; }
    char a[20], b[20];
    os_fmt_size(a, sizeof(a), s_ffree);
    os_fmt_size(b, sizeof(b), s_ftotal);
    snprintf(buf, n, "%s%s%s free of %s%s", s_flabel[0] ? s_flabel : "", s_flabel[0] ? ", " : "", a, b,
             s_fprotected ? ", write protected" : "");
}

// ---------------------------------------------------------------- CD / DVD

static atapi_host_device_handle_t s_cd;
static SemaphoreHandle_t s_cd_lock;         // s_cd stays valid while it is held (programs use the drive)
static volatile uint32_t s_cgen;            // + 1 for every disc that goes in
static atapi_toc_t *s_ctoc;                 // the TOC of disc s_ctoc_gen, read for a program
static uint32_t s_ctoc_gen;
static atapi_cd_text_t *s_ctext;            // its CD-TEXT, or NULL; s_ctext_gen says which disc was asked
static uint32_t s_ctext_gen, s_cspeed_gen;
static atapi_fs_handle_t s_cfs;
static volatile mstate_t s_cstate;
static volatile uint64_t s_ctotal;
static char s_clabel[40];
static const char *s_ctype = "";
static const char *volatile s_cstatus = "no drive";

static void cd_unmount(mstate_t next, const char *status)
{
    if (s_cfs) {
        s_cstate = next;
        atapi_fs_unmount(s_cfs);        // closes what is still open through the VFS
        s_cfs = NULL;
        ESP_LOGI(TAG, "disc unmounted");
        ev_call(changed, NULL);
    }
    s_cstate = next;
    s_cstatus = status;
}

// An unmountable disc: an audio CD, or one with no file system this driver knows.
static const char *cd_why_not(esp_err_t err)
{
    if (err == ESP_ERR_NOT_SUPPORTED) return "disc format not supported";
    if (err != ESP_ERR_NOT_FOUND) return "disc not readable";
    atapi_toc_t *toc = heap_caps_malloc(sizeof(*toc), MALLOC_CAP_SPIRAM);
    if (!toc) return "no files on this disc";
    bool data = false;
    if (atapi_host_read_toc(s_cd, toc) == ESP_OK)
        for (int i = 0; i < toc->num_tracks; i++) data |= atapi_toc_entry_is_data(&toc->tracks[i]);
    int tracks = toc->num_tracks;
    free(toc);
    return data || !tracks ? "no files on this disc" : "audio CD";
}

static void cd_size(void)
{
    s_ctotal = 0;
    atapi_toc_t *toc = heap_caps_malloc(sizeof(*toc), MALLOC_CAP_SPIRAM);
    if (!toc) return;
    if (atapi_host_read_toc(s_cd, toc) == ESP_OK) s_ctotal = (uint64_t)toc->leadout_lba * ATAPI_CD_DATA_SECTOR_SIZE;
    free(toc);
}

static void cd_mount(void)
{
    s_cgen++;               // a disc is in: a new one as far as programs are concerned
    s_cstatus = "reading the disc";
    esp_err_t err = atapi_fs_mount(s_cd, NULL, &s_cfs);
    if (err == ESP_OK) {
        err = atapi_fs_vfs_register(s_cfs, CD_ROOT, 6);
        if (err != ESP_OK) { atapi_fs_unmount(s_cfs); s_cfs = NULL; }
    }
    if (err != ESP_OK) {
        s_cfs = NULL;
        s_cstate = M_UNUSABLE;
        s_cstatus = cd_why_not(err);
        ESP_LOGW(TAG, "disc not mounted (%s): %s", s_cstatus, esp_err_to_name(err));
        return;
    }
    atapi_fs_info_t info;
    atapi_fs_get_info(s_cfs, &info);
    strlcpy(s_clabel, info.volume_label, sizeof(s_clabel));
    s_ctype = info.type == ATAPI_FS_UDF ? "UDF" : "ISO 9660";
    cd_size();
    s_cstate = M_MOUNTED;
    s_cstatus = "";
    ESP_LOGI(TAG, "disc mounted at " CD_ROOT ": \"%s\", %s, %llu MB", s_clabel, s_ctype, s_ctotal >> 20);
    ev_call(changed, NULL);
}

static void cd_poll(void)
{
    esp_err_t err = atapi_host_test_unit_ready(s_cd);
    atapi_sense_t sense = {0};
    if (err == ESP_ERR_ATAPI_CHECK_CONDITION) atapi_host_get_last_sense(s_cd, &sense);
    bool swapped = err == ESP_ERR_ATAPI_CHECK_CONDITION && sense.key == ATAPI_SENSE_UNIT_ATTENTION;
    if (s_cstate == M_EMPTY) {
        if (err == ESP_OK) cd_mount();
        return;                 // spinning up (not ready), or still empty
    }
    if (err == ESP_ERR_ATAPI_NO_MEDIUM || swapped) {
        if (s_cstate == M_MOUNTED) ESP_LOGI(TAG, "disc %s", swapped ? "changed" : "removed");
        cd_unmount(M_EMPTY, "no disc");     // a new disc is mounted on the next look, once it is ready
    }
}

esp_err_t media_cd_attach(uint8_t addr)
{
    if (s_cd) return ESP_ERR_INVALID_STATE;
    if (!s_cd_lock && !(s_cd_lock = xSemaphoreCreateMutex())) return ESP_ERR_NO_MEM;
    esp_err_t err = atapi_host_install_device(addr, &s_cd);
    if (err != ESP_OK) { s_cd = NULL; return err; }
    atapi_host_device_info_t info;
    atapi_host_get_device_info(s_cd, &info);
    ESP_LOGI(TAG, "optical drive %04x:%04x '%s %s'", info.vid, info.pid, info.vendor, info.product);
    s_cstate = M_EMPTY;
    s_cstatus = "no disc";
    cd_poll();
    return ESP_OK;
}

void media_cd_gone(atapi_host_device_handle_t dev)
{
    if (!s_cd || dev != s_cd) return;
    cd_unmount(M_EMPTY, "no drive");
    xSemaphoreTake(s_cd_lock, portMAX_DELAY);       // a program's read finishes first
    atapi_host_uninstall_device(s_cd);
    s_cd = NULL;
    s_cgen++;
    xSemaphoreGive(s_cd_lock);
    ESP_LOGI(TAG, "optical drive gone");
}

bool storage_cd_ok(void) { return s_cstate == M_MOUNTED && s_cd; }
bool storage_cd_drive(void) { return s_cd != NULL; }

bool storage_cd_df(uint64_t *total, uint64_t *free_bytes)
{
    if (!storage_cd_ok()) return false;
    *total = s_ctotal;
    *free_bytes = 0;
    return true;
}

void os_cd_summary(char *buf, int n)
{
    if (!storage_cd_ok()) { snprintf(buf, n, "%s", s_cstatus); return; }
    char a[20];
    os_fmt_size(a, sizeof(a), s_ctotal);
    snprintf(buf, n, "%s%s%s, %s, read-only", s_clabel[0] ? s_clabel : "", s_clabel[0] ? ", " : "", a, s_ctype);
}

// ---------------------------------------------------------------- both

bool media_drives_present(void) { return s_fd || s_cd; }

void media_poll(void)
{
    if (s_fd) floppy_poll();
    if (s_cd) cd_poll();
}

// The floppy: written out and unmounted. The optical drive: unmounted, and its tray opened, which
// also works with no disc mounted (an audio CD, or to put one in).
bool media_eject(const char *root)
{
    if (!strcmp(root, FLOPPY_ROOT)) {
        if (!storage_floppy_ok()) return false;
        floppy_unmount(M_EJECTED, "ejected, take the disk out");
        return true;
    }
    if (!strcmp(root, CD_ROOT)) {
        if (!s_cd_lock) return false;
        xSemaphoreTake(s_cd_lock, portMAX_DELAY);
        bool have = s_cd != NULL;
        if (have) {
            cd_unmount(M_EJECTED, "tray open");
            s_cgen++;       // what a player had of this disc is gone with it
            esp_err_t err = atapi_host_eject(s_cd);
            if (err != ESP_OK) ESP_LOGW(TAG, "tray did not open: %s", esp_err_to_name(err));
        }
        xSemaphoreGive(s_cd_lock);
        return have;
    }
    return false;
}

bool media_evict(void)
{
    if (s_fd) {
        floppy_unmount(M_EMPTY, "not mounted, USB channels in use");
        floppy_host_uninstall_device(s_fd);
        s_fd = NULL;
        return true;
    }
    if (s_cd) {
        cd_unmount(M_EMPTY, "not mounted, USB channels in use");
        xSemaphoreTake(s_cd_lock, portMAX_DELAY);
        atapi_host_uninstall_device(s_cd);
        s_cd = NULL;
        s_cgen++;
        xSemaphoreGive(s_cd_lock);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- audio CDs for programs

// A disc is in and readable: mounted (a data or Enhanced CD) or not mountable (an audio CD).
static bool cd_disc_in(void) { return s_cd && (s_cstate == M_MOUNTED || s_cstate == M_UNUSABLE); }

// The TOC of the disc in now (lock held).
static bool cd_toc_now(void)
{
    if (s_ctoc && s_ctoc_gen == s_cgen) return true;
    if (!s_ctoc && !(s_ctoc = heap_caps_malloc(sizeof(*s_ctoc), MALLOC_CAP_SPIRAM))) return false;
    uint32_t gen = s_cgen;
    if (atapi_host_read_toc(s_cd, s_ctoc) != ESP_OK) { s_ctoc_gen = 0; return false; }
    s_ctoc_gen = gen;
    return true;
}

int media_cd_disc(uint32_t *gen, int *tracks, media_cd_track_t *out, int max)
{
    *tracks = 0;
    *gen = 0;
    if (!s_cd_lock) return MEDIA_CD_NO_DRIVE;
    xSemaphoreTake(s_cd_lock, portMAX_DELAY);
    int state = !s_cd ? MEDIA_CD_NO_DRIVE : !cd_disc_in() ? MEDIA_CD_EMPTY : MEDIA_CD_READY;
    if (state == MEDIA_CD_READY && !cd_toc_now()) state = MEDIA_CD_EMPTY;
    if (state == MEDIA_CD_READY) {
        *gen = s_ctoc_gen;
        for (int i = 0; i < s_ctoc->num_tracks && i < max; i++) {
            const atapi_toc_entry_t *t = &s_ctoc->tracks[i];
            out[i] = (media_cd_track_t){t->number, !atapi_toc_entry_is_data(t), atapi_toc_entry_has_preemphasis(t),
                                        t->lba, atapi_toc_track_length(s_ctoc, i)};
            (*tracks)++;
        }
    }
    xSemaphoreGive(s_cd_lock);
    return state;
}

// 4x: plenty for one stream, and much quieter than a drive at full speed. Drives differ in which of the two
// commands they honour, so both are sent; some forget it after spinning down, so it is sent again then.
static void cd_audio_speed(void)
{
    uint16_t kbps = 4 * ATAPI_SPEED_1X_KBPS;
    atapi_host_set_speed(s_cd, kbps);
    if (s_ctoc && s_ctoc->leadout_lba) atapi_host_set_streaming(s_cd, s_ctoc->leadout_lba - 1, kbps);
}

int media_cd_read_audio(uint32_t gen, uint32_t lba, int count, void *buf)
{
    if (!s_cd_lock || count <= 0) return MEDIA_CD_ERROR;
    xSemaphoreTake(s_cd_lock, portMAX_DELAY);
    int res = MEDIA_CD_ERROR;
    if (!cd_disc_in() || gen != s_cgen) { res = MEDIA_CD_CHANGED; goto out; }
    if (s_cspeed_gen != gen) { cd_toc_now(); cd_audio_speed(); s_cspeed_gen = gen; }
    for (int attempt = 0; attempt < 3; attempt++) {
        esp_err_t err = atapi_host_read_cd_audio(s_cd, lba, count, buf);
        if (err == ESP_OK) { res = MEDIA_CD_OK; break; }
        atapi_sense_t sense = {0};
        if (err == ESP_ERR_ATAPI_CHECK_CONDITION) atapi_host_get_last_sense(s_cd, &sense);
        if (err == ESP_ERR_ATAPI_NO_MEDIUM || sense.key == ATAPI_SENSE_UNIT_ATTENTION) {
            // out, or swapped between two reads: the poll mounts whatever is in now
            ESP_LOGI(TAG, "audio read: disc %s", sense.key == ATAPI_SENSE_UNIT_ATTENTION ? "changed" : "gone");
            if (s_cstate == M_UNUSABLE) {   // nothing mounted to take down: let the poll look again
                s_cstate = M_EMPTY;
                s_cstatus = "no disc";
            }
            s_cgen++;
            res = MEDIA_CD_CHANGED;
            break;
        }
        if (sense.key == ATAPI_SENSE_NOT_READY && sense.asc == 0x04) {
            // the drive's own standby timer stopped the motor while the player was paused
            ESP_LOGI(TAG, "audio read: drive asleep, starting it");
            atapi_host_start_stop(s_cd, true, false);
            cd_audio_speed();
            continue;
        }
        ESP_LOGW(TAG, "audio read at %u+%d failed: %s %s", (unsigned)lba, count, esp_err_to_name(err),
                 err == ESP_ERR_ATAPI_CHECK_CONDITION ? atapi_sense_to_str(&sense) : "");
    }
out:
    xSemaphoreGive(s_cd_lock);
    return res;
}

int media_cd_text(uint32_t gen, int track, int field, char *buf, int n)
{
    if (n > 0) buf[0] = 0;
    if (!s_cd_lock || n <= 0 || track < 0 || track > ATAPI_MAX_TRACKS || field < 0 || field >= ATAPI_CDTEXT_FIELD_COUNT) return 0;
    xSemaphoreTake(s_cd_lock, portMAX_DELAY);
    if (cd_disc_in() && gen == s_cgen && s_ctext_gen != gen) {
        // asked once per disc: most discs have none, and asking takes a moment
        if (s_ctext) { atapi_cd_text_free(s_ctext); free(s_ctext); s_ctext = NULL; }
        atapi_cd_text_t *t = heap_caps_calloc(1, sizeof(*t), MALLOC_CAP_SPIRAM);
        if (t && atapi_host_read_cd_text(s_cd, t) == ESP_OK) s_ctext = t;
        else free(t);
        s_ctext_gen = gen;
        ESP_LOGI(TAG, "CD-TEXT: %s", s_ctext ? "yes" : "none");
    }
    int len = 0;
    if (gen == s_ctext_gen && s_ctext && s_ctext->text[field][track]) {
        strlcpy(buf, s_ctext->text[field][track], n);
        len = strlen(buf);
    }
    xSemaphoreGive(s_cd_lock);
    return len;
}
