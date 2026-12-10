// USB sticks: a FAT-formatted mass storage device on the USB host port appears as the folder /disk/USB
// (a FAT mount inside the drive, like the SD card), so Files, the file dialogs and loaded apps reach it
// without knowing about it. One stick at a time. This file's task also hands floppy and CD/DVD drives
// to usb_media.c and does all the work on them, so every device is only ever used from one task.
//
// A stick holds three of the controller's host channels, and the S3 only has eight (usb_input.c), so
// the keyboard and mouse come first: a stick or drive is only claimed once the bus has gone quiet, is
// left alone if there is no room, and gives its channels back if an input device turns up later and
// cannot get one. After that, or after "eject", a stick stays unmounted until it is plugged in again.
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "esp_blockdev.h"
#include "usb/usb_host.h"
#include "usb/msc_host.h"
#include "usb_media.h"
#include "wm.h"
#include "os.h"

static const char *TAG = "usbdisk";

// The driver keeps one DMA buffer, grown to the largest transfer so far, and if growing it fails it
// is left holding a freed pointer. FatFs asks for whole files in one read when it can. So every
// transfer is cut to this size here, and the buffer is grown to it once, up front (attach()).
#define CHUNK_BYTES   8192
#define SETTLE_MS     1500      // no new device and no HID activity for this long: input has had its turn
#define SETTLE_MAX_MS 10000

#if CONFIG_USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM
#define USB_BUF_CAPS (MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM)
#else
#define USB_BUF_CAPS (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)
#endif

typedef enum { EV_ATTACHED, EV_GONE, EV_EJECT } ev_kind_t;
typedef struct {
    ev_kind_t kind;
    uint8_t src;            // which driver reported it (SRC_*)
    uint8_t addr;           // EV_ATTACHED
    void *dev;              // EV_GONE: that driver's handle
    const char *root;       // EV_EJECT: the volume, or NULL for any (input needs the channels)
} ev_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_io_lock, s_eject_done, s_req_lock;
static volatile bool s_eject_ok;

static msc_host_device_handle_t s_dev;
static esp_blockdev_handle_t s_inner;   // the driver's block device
static esp_blockdev_t s_outer;          // what FatFs is given: s_inner, in chunks
static bool s_alive;                    // s_inner may be used (under s_io_lock)
static volatile bool s_mounted;
static const char *volatile s_status = "no stick";

// ---------------------------------------------------------------- block device, in chunks

static esp_err_t chunked(bool write, uint8_t *buf, uint64_t addr, size_t len)
{
    size_t block = s_outer.geometry.read_size;
    size_t max = CHUNK_BYTES - CHUNK_BYTES % block;
    while (len) {
        size_t n = len < max ? len : max;
        esp_err_t err = ESP_ERR_INVALID_STATE;
        xSemaphoreTake(s_io_lock, portMAX_DELAY);
        if (s_alive) err = write ? s_inner->ops->write(s_inner, buf, addr, n)
                                 : s_inner->ops->read(s_inner, buf, n, addr, n);
        xSemaphoreGive(s_io_lock);
        if (err != ESP_OK) return err;
        buf += n; addr += n; len -= n;
    }
    return ESP_OK;
}

static esp_err_t outer_read(esp_blockdev_handle_t h, uint8_t *dst, size_t dst_size, uint64_t addr, size_t len)
{
    if (len > dst_size) return ESP_ERR_INVALID_SIZE;
    return chunked(false, dst, addr, len);
}

static esp_err_t outer_write(esp_blockdev_handle_t h, const uint8_t *src, uint64_t addr, size_t len)
{
    return chunked(true, (uint8_t *)src, addr, len);
}

static const esp_blockdev_ops_t s_outer_ops = {.read = outer_read, .write = outer_write};

// ---------------------------------------------------------------- attach and detach

static void changed(void *arg) { extern void files_refresh_all(void); files_refresh_all(); }

// Grow the driver's buffer to its working size while a failure can still be handled.
static bool prime_buffer(void)
{
    size_t max = CHUNK_BYTES - CHUNK_BYTES % s_inner->geometry.read_size;
    if (heap_caps_get_largest_free_block(USB_BUF_CAPS) < max + 1024) return false;
    uint8_t *tmp = heap_caps_malloc(max, MALLOC_CAP_SPIRAM);
    if (!tmp) return false;
    bool ok = s_inner->ops->read(s_inner, tmp, max, 0, max) == ESP_OK;
    free(tmp);
    return ok;
}

static void release_device(void)
{
    if (s_inner) { msc_host_release_blockdev(s_inner); s_inner = NULL; }
    if (s_dev) { msc_host_uninstall_device(s_dev); s_dev = NULL; }
}

static void attach(uint8_t addr)
{
    esp_err_t err = msc_host_install_device(addr, &s_dev);
    if (err != ESP_OK) {
        s_dev = NULL;
        if (err == ESP_ERR_NOT_SUPPORTED) {
            s_status = "not mounted, USB channels in use";
            ESP_LOGW(TAG, "stick left unmounted: no free USB host channels (keyboard and mouse come first)");
        } else {
            s_status = "stick not responding";
            ESP_LOGW(TAG, "stick did not start: %s", esp_err_to_name(err));
        }
        return;
    }
    msc_host_device_info_t info;
    msc_host_get_device_info(s_dev, &info);
    uint64_t bytes = (uint64_t)info.sector_count * info.sector_size;
    ESP_LOGI(TAG, "stick %04x:%04x, %llu MB, %u-byte sectors", info.idVendor, info.idProduct, bytes >> 20, (unsigned)info.sector_size);

    if (msc_host_get_blockdev(s_dev, &s_inner) != ESP_OK || !prime_buffer()) {
        s_status = "stick not usable";
        ESP_LOGW(TAG, "stick: could not read it, or no memory for its buffer");
        release_device();
        return;
    }
    s_outer = *s_inner;
    s_outer.ctx = NULL;
    s_outer.ops = &s_outer_ops;
    s_alive = true;
    const esp_vfs_fat_mount_config_t cfg = {.max_files = 6, .format_if_mount_failed = false};
    err = esp_vfs_fat_bdl_mount(USB_ROOT, &s_outer, &cfg);
    if (err != ESP_OK) {
        s_alive = false;
        s_status = "not FAT formatted";
        ESP_LOGW(TAG, "stick has no FAT file system: %s", esp_err_to_name(err));
        release_device();
        return;
    }
    // The first free-space query can walk the whole FAT: do it here, not in the GUI task's repaint.
    uint64_t total, free_bytes;
    esp_vfs_fat_info(USB_ROOT, &total, &free_bytes);
    s_mounted = true;
    s_status = "";
    ESP_LOGI(TAG, "mounted at " USB_ROOT);
    ev_call(changed, NULL);
}

static void detach(bool still_there, const char *status)
{
    if (s_mounted) {
        s_mounted = false;
        if (!still_there) {     // anything still in flight fails at once instead of waiting for a dead device
            xSemaphoreTake(s_io_lock, portMAX_DELAY);
            s_alive = false;
            xSemaphoreGive(s_io_lock);
        }
        esp_vfs_fat_bdl_unmount(USB_ROOT, &s_outer);
        xSemaphoreTake(s_io_lock, portMAX_DELAY);
        s_alive = false;
        xSemaphoreGive(s_io_lock);
        ESP_LOGI(TAG, "unmounted");
        ev_call(changed, NULL);
    }
    release_device();
    s_status = status;
}

// ---------------------------------------------------------------- task

// Three drivers hear about every new device, and each reports the ones with an interface it could
// drive: the floppy driver UFI (and SFF-8070i) interfaces, the ATAPI driver every Bulk-Only one with
// a SCSI, SFF-8020i or SFF-8070i subclass, the stick driver Bulk-Only SCSI ones. A CD/DVD drive
// behind a USB bridge and a stick look the same in their descriptors (Bulk-Only, SCSI), so such a
// device is offered to the ATAPI driver first, which asks it (INQUIRY) and turns down anything that
// is not an optical drive; the stick driver gets the rest.
enum { SRC_MSC = 1, SRC_FLOPPY = 2, SRC_ATAPI = 4 };
#define MEDIA_POLL_MS 2000
#define MAX_PENDING 4

static void msc_event(const msc_host_event_t *e, void *arg)
{
    ev_t ev = {.src = SRC_MSC};
    if (e->event == MSC_DEVICE_CONNECTED) { ev.kind = EV_ATTACHED; ev.addr = e->device.address; }
    else if (e->event == MSC_DEVICE_DISCONNECTED) { ev.kind = EV_GONE; ev.dev = e->device.handle; }
    else return;
    xQueueSend(s_q, &ev, pdMS_TO_TICKS(100));
}

static void floppy_event(const floppy_host_event_t *e, void *arg)
{
    ev_t ev = {.src = SRC_FLOPPY};
    if (e->event == FLOPPY_DEVICE_CONNECTED) { ev.kind = EV_ATTACHED; ev.addr = e->device.address; }
    else { ev.kind = EV_GONE; ev.dev = e->device.handle; }
    xQueueSend(s_q, &ev, pdMS_TO_TICKS(100));
}

static void atapi_event(const atapi_host_event_t *e, void *arg)
{
    ev_t ev = {.src = SRC_ATAPI};
    if (e->event == ATAPI_DEVICE_CONNECTED) { ev.kind = EV_ATTACHED; ev.addr = e->device.address; }
    else { ev.kind = EV_GONE; ev.dev = e->device.handle; }
    xQueueSend(s_q, &ev, pdMS_TO_TICKS(100));
}

static void attach_device(uint8_t addr, uint8_t srcs)
{
    if (srcs & SRC_FLOPPY) { media_floppy_attach(addr); return; }
    if (srcs & SRC_ATAPI) {
        esp_err_t err = media_cd_attach(addr);
        if (err == ESP_OK) return;
        if (err != ESP_ERR_NOT_SUPPORTED && err != ESP_ERR_INVALID_STATE)
            ESP_LOGW(TAG, "device %d: no answer as an optical drive (%s)", addr, esp_err_to_name(err));
    }
    if (!(srcs & SRC_MSC)) return;
    if (s_dev) { ESP_LOGW(TAG, "one stick at a time: this one is ignored"); return; }
    s_status = "starting";
    attach(addr);
}

static void device_gone(const ev_t *e)
{
    if (e->src == SRC_MSC) { if (e->dev == s_dev) detach(false, "no stick"); }
    else if (e->src == SRC_FLOPPY) media_floppy_gone(e->dev);
    else media_cd_gone(e->dev);
}

static bool eject_volume(const char *root)
{
    if (!root) {    // for input: the stick first, then a drive
        if (s_dev) { detach(true, "not mounted, USB channels in use"); return true; }
        return media_evict();
    }
    if (strcmp(root, USB_ROOT)) return media_eject(root);
    if (!s_mounted) return false;
    detach(true, "ejected, plug it in again to use it");
    return true;
}

static void storage_task(void *arg)
{
    extern int usb_devices_mounted(void), usb_hid_activity(void);
    struct { uint8_t addr, srcs; } pend[MAX_PENDING];
    int npend = 0;
    int quiet = 0, waited = 0, last_dev = -1, last_hid = -1;
    TickType_t next_poll = 0;
    for (;;) {
        TickType_t wait = portMAX_DELAY;
        if (npend) wait = pdMS_TO_TICKS(100);
        else if (media_drives_present()) {
            int32_t left = (int32_t)(next_poll - xTaskGetTickCount());
            wait = left > 0 ? (TickType_t)left : 0;
        }
        ev_t e;
        if (xQueueReceive(s_q, &e, wait)) {
            switch (e.kind) {
            case EV_ATTACHED: {
                int i = 0;
                while (i < npend && pend[i].addr != e.addr) i++;
                if (i == npend) {
                    if (npend == MAX_PENDING) break;
                    pend[npend].addr = e.addr;
                    pend[npend].srcs = 0;
                    npend++;
                }
                pend[i].srcs |= e.src;
                quiet = waited = 0; last_dev = last_hid = -1;
                break;
            }
            case EV_GONE:
                device_gone(&e);
                break;
            case EV_EJECT:
                s_eject_ok = eject_volume(e.root);
                xSemaphoreGive(s_eject_done);
                break;
            }
            continue;
        }
        if (media_drives_present() && (int32_t)(xTaskGetTickCount() - next_poll) >= 0) {
            media_poll();
            next_poll = xTaskGetTickCount() + pdMS_TO_TICKS(MEDIA_POLL_MS);
        }
        if (!npend) continue;
        int d = usb_devices_mounted(), h = usb_hid_activity();
        quiet = d == last_dev && h == last_hid ? quiet + 100 : 0;
        last_dev = d; last_hid = h;
        waited += 100;
        if (quiet >= SETTLE_MS || waited >= SETTLE_MAX_MS) {
            for (int i = 0; i < npend; i++) attach_device(pend[i].addr, pend[i].srcs);
            npend = 0;
            next_poll = xTaskGetTickCount() + pdMS_TO_TICKS(MEDIA_POLL_MS);
        }
    }
}

void usb_storage_start(void)
{
    s_q = xQueueCreate(8, sizeof(ev_t));
    s_io_lock = xSemaphoreCreateMutex();
    s_req_lock = xSemaphoreCreateMutex();
    s_eject_done = xSemaphoreCreateBinary();
    // Each driver's task also completes every transfer, so file access waits on it: they run above
    // the tasks that read and write files.
    const msc_host_driver_config_t cfg = {
        .create_backround_task = true,
        .task_priority = 7,
        .stack_size = 4096,
        .core_id = SYS_CORE,
        .callback = msc_event,
    };
    ESP_ERROR_CHECK(msc_host_install(&cfg));
    const floppy_host_driver_config_t fcfg = {
        .create_background_task = true,
        .task_priority = 7,
        .stack_size = 4096,
        .core_id = SYS_CORE,
        .callback = floppy_event,
    };
    ESP_ERROR_CHECK(floppy_host_install(&fcfg));
    const atapi_host_driver_config_t acfg = {
        .create_background_task = true,
        .task_priority = 7,
        .stack_size = 4096,
        .core_id = SYS_CORE,
        .callback = atapi_event,
    };
    ESP_ERROR_CHECK(atapi_host_install(&acfg));
    xTaskCreatePinnedToCore(storage_task, "usbdisk", 6144, NULL, 3, NULL, SYS_CORE);
}

// The storage task does all the work on the devices: ask it, and wait. root NULL: whatever holds host
// channels, which input needs (usb_input.c).
static bool request_eject(const char *root)
{
    xSemaphoreTake(s_req_lock, portMAX_DELAY);
    xSemaphoreTake(s_eject_done, 0);
    const ev_t e = {.kind = EV_EJECT, .root = root};
    bool ok = xQueueSend(s_q, &e, pdMS_TO_TICKS(500)) == pdTRUE &&
              xSemaphoreTake(s_eject_done, pdMS_TO_TICKS(15000)) == pdTRUE && s_eject_ok;
    xSemaphoreGive(s_req_lock);
    return ok;
}

// Unmounts the stick and gives back its channels. False if none was mounted.
bool usb_storage_eject(void) { return s_mounted && request_eject(USB_ROOT); }

// FLOPPY_ROOT, CD_ROOT or USB_ROOT. False if nothing was there to eject.
bool usb_storage_eject_volume(const char *root) { return request_eject(root); }

// For input: the stick, or else a floppy or optical drive, gives its host channels back.
bool usb_storage_evict(void) { return request_eject(NULL); }

bool storage_usb_ok(void) { return s_mounted; }

void os_usb_summary(char *buf, int n)
{
    uint64_t t, f;
    if (!s_mounted || esp_vfs_fat_info(USB_ROOT, &t, &f) != ESP_OK) { snprintf(buf, n, "%s", s_status); return; }
    char a[20], b[20];
    os_fmt_size(a, sizeof(a), f);
    os_fmt_size(b, sizeof(b), t);
    snprintf(buf, n, "%s free of %s", a, b);
}
