// The drive: a wear-levelled FAT filesystem in the internal flash, mounted at /disk.
// On boards with a card slot, a microSD card in it appears as the folder /disk/SD (a second FAT
// mount inside the first), so Files, the file dialogs and loaded apps reach it without knowing about it.
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "miniz.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "board.h"
#include "boot.h"
#include "comp.h"
#include "input.h"
#include "os.h"
#if BOARD_HAS_SD
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_protocol_defs.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "soc/sdmmc_struct.h"
#include "soc/sdmmc_reg.h"
#include "esp_timer.h"
#endif

static wl_handle_t s_wl = WL_INVALID_HANDLE;
static bool s_mounted;

static bool s_new_firmware;   // this firmware has not written its bundled files to the drive yet

#if BOARD_HAS_SD
static void sd_task(void *arg);
static TaskHandle_t s_sd_task;
static SemaphoreHandle_t s_sd_eject_done;
#endif

// The files the firmware carries are compressed (tools/pack_bundle.py): their size (4 bytes,
// little-endian), then a zlib stream. They are inflated straight into the file with the decompressor in
// the chip's ROM, through its 32 KB window, so even the largest needs no more memory than that.
static void restore_file(const char *path, const uint8_t *packed, const uint8_t *end, bool if_differs)
{
    size_t len = packed[0] | packed[1] << 8 | packed[2] << 16 | (size_t)packed[3] << 24;
    struct stat st;
    if (stat(path, &st) == 0 && (!if_differs || ((size_t)st.st_size == len && !s_new_firmware))) return;
    tinfl_decompressor *r = malloc(sizeof(*r));
    uint8_t *win = malloc(TINFL_LZ_DICT_SIZE);
    FILE *f = r && win ? fopen(path, "wb") : NULL;
    bool ok = false;
    if (f) {
        tinfl_init(r);
        const uint8_t *in = packed + 4;
        size_t pos = 0, written = 0;
        for (;;) {
            size_t in_n = end - in, out_n = TINFL_LZ_DICT_SIZE - pos;
            tinfl_status st2 = tinfl_decompress(r, in, &in_n, win, win + pos, &out_n, TINFL_FLAG_PARSE_ZLIB_HEADER);
            in += in_n;
            if (out_n && fwrite(win + pos, 1, out_n, f) != out_n) break;
            written += out_n;
            pos = (pos + out_n) & (TINFL_LZ_DICT_SIZE - 1);
            if (st2 == TINFL_STATUS_DONE) { ok = written == len; break; }
            if (st2 != TINFL_STATUS_HAS_MORE_OUTPUT) break;
        }
        fclose(f);
        // a half-written program is worse than none: the next start puts it back
        if (!ok) { ESP_LOGE("disk", "could not restore %s", path); unlink(path); }
    }
    free(win);
    free(r);
}

// a packed file the build embedded (main/CMakeLists.txt): Doom.elf is _binary_Doom_elf_z_start...
#define PACKED(sym) \
    extern const uint8_t sym##_start[] asm("_binary_" #sym "_z_start"); \
    extern const uint8_t sym##_end[] asm("_binary_" #sym "_z_end")

bool storage_init(void)
{
    const esp_vfs_fat_mount_config_t cfg = {
        .max_files = 8,
        .format_if_mount_failed = true,
        .allocation_unit_size = 4096,
    };
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(DISK_ROOT, "storage", &cfg, &s_wl);
    s_mounted = err == ESP_OK;
    boot_sub(BOOT_STAGE_DRIVE, 1, 7, s_mounted ? "mounted" : "mount failed");
    if (!s_mounted) ESP_LOGE("disk", "mount failed: %s", esp_err_to_name(err));
    else {
        // A blank drive (first boot, or reformatted after a power cut damaged it) gets its
        // folders and the welcome file back, so the OS always comes up usable.
        PACKED(Welcome_txt);
        struct stat st;
        // Each firmware build stamps the drive; a different stamp means the bundled programs
        // on the drive may be older than the ones in this firmware.
        char stamp[65] = "", have[65] = "";
        boot_sub(BOOT_STAGE_DRIVE, 2, 7, "checking the drive's stamp");
        esp_app_get_elf_sha256(stamp, sizeof(stamp));
        FILE *sf = fopen(DISK_ROOT "/System/firmware.id", "rb");
        if (sf) { size_t k = fread(have, 1, 64, sf); have[k] = 0; fclose(sf); }
        s_new_firmware = strcmp(stamp, have) != 0;
        // "blank" = the sample files of this firmware were never installed on this drive
        bool blank = stat(DISK_ROOT "/System/samples-2", &st) != 0;
        boot_sub(BOOT_STAGE_DRIVE, 3, 7, "folders");
        mkdir(DISK_ROOT "/Documents", 0777);
        if (blank) {
            restore_file(DISK_ROOT "/Documents/Welcome.txt", Welcome_txt_start, Welcome_txt_end, false);
        }
        mkdir(DISK_ROOT "/Pictures", 0777);
        mkdir(DISK_ROOT "/Music", 0777);
        mkdir(DISK_ROOT "/Apps", 0777);
        mkdir(DISK_ROOT "/System", 0777);
#if BOARD_HAS_SD
        mkdir(SD_ROOT, 0777);    // the folder the card is mounted on
#endif
        mkdir(USB_ROOT, 0777);   // and the ones a USB stick, floppy disk or CD is mounted on
        mkdir(FLOPPY_ROOT, 0777);
        mkdir(CD_ROOT, 0777);
        // The bundled programs are kept in the firmware too and put back if missing or outdated.
        // One block of the boot bar per program: after a firmware update these are rewritten, which
        // is the part of the boot the user notices (Doom.elf alone is most of a megabyte).
        #define BUNDLED(sym, file) do { \
            PACKED(sym##_elf); \
            char what[32]; \
            snprintf(what, sizeof(what), "restoring %s", #file); \
            boot_sub(BOOT_STAGE_DRIVE, k < 7 ? k + 1 : 7, 7, what); k++; \
            restore_file(DISK_ROOT "/Apps/" file, sym##_elf_start, sym##_elf_end, true); } while (0)
        int k = 3;      // "folders" was block 3, so the programs are blocks 4..7 of the drive stage
        BUNDLED(Snake, "Snake.elf");
        BUNDLED(Hello, "Hello.elf");
        BUNDLED(CrashTest, "CrashTest.elf");
#if BOARD_HAS_AUDIO
        BUNDLED(Player, "Player.elf");      // the music player: WAV, MP3 and audio CDs
#endif
        BUNDLED(Doom, "Doom.elf");
        BUNDLED(Browser, "Browser.elf");    // the web browser (apps/Browser.c)
#if CONFIG_IDF_TARGET_ESP32P4
        BUNDLED(WLED, "WLED.elf");          // LED strips on the expansion header (apps/wled)
        // the page engine, which the Browser and WLED load (apps/web/web_lib.h), and the fonts it draws
        // with (apps/web/font.c); kept current like the programs
        PACKED(Web_lib);
        restore_file(DISK_ROOT "/System/Web.lib", Web_lib_start, Web_lib_end, true);
        mkdir(DISK_ROOT "/System/Fonts", 0777);
        PACKED(Sans_ttf);
        PACKED(Sans_Bold_ttf);
        PACKED(Mono_ttf);
        PACKED(OFL_txt);
        restore_file(DISK_ROOT "/System/Fonts/Sans.ttf", Sans_ttf_start, Sans_ttf_end, true);
        restore_file(DISK_ROOT "/System/Fonts/Sans-Bold.ttf", Sans_Bold_ttf_start, Sans_Bold_ttf_end, true);
        restore_file(DISK_ROOT "/System/Fonts/Mono.ttf", Mono_ttf_start, Mono_ttf_end, true);
        restore_file(DISK_ROOT "/System/Fonts/OFL.txt", OFL_txt_start, OFL_txt_end, true);
#endif
        PACKED(Bevel_bmp);
        if (s_new_firmware) {
            sf = fopen(DISK_ROOT "/System/firmware.id", "wb");
            if (sf) { fwrite(stamp, 1, strlen(stamp), sf); fclose(sf); }
        }
        if (blank) {
            restore_file(DISK_ROOT "/Pictures/Bevel.bmp", Bevel_bmp_start, Bevel_bmp_end, false);
            boot_sub(BOOT_STAGE_DRIVE, 7, 7, "sample files");
#if BOARD_HAS_AUDIO
            PACKED(Chime_wav);
            restore_file(DISK_ROOT "/Music/Chime.wav", Chime_wav_start, Chime_wav_end, false);
#endif
            FILE *m = fopen(DISK_ROOT "/System/samples-2", "wb");
            if (m) fclose(m);
        }
    }
#if BOARD_HAS_SD
    s_sd_eject_done = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(sd_task, "sdcard", 4096, NULL, 2, &s_sd_task, SYS_CORE);
#endif
    return s_mounted;
}

bool storage_ok(void) { return s_mounted; }

// ---------------------------------------------------------------- SD card
#if BOARD_HAS_SD

static sdmmc_card_t *s_card;
static sd_pwr_ctrl_handle_t s_sd_pwr;
static volatile bool s_sd_mounted;
static volatile bool s_sd_eject_req;
static volatile bool s_sd_ejected;      // stays unmounted until the card has been taken out

// The card shares the P4's one SDMMC controller with the ESP32-C6's SDIO link (slot 1), and under Wi-Fi
// traffic a write now and then broke: a response timeout came in outside any command
// ("handle_idle_state_events unhandled: 00000100"), the card was left in its receive state, and the
// next write timed out after 5 s. A multi-block read or write ends with a stop command (CMD12) that the
// controller sends by itself after the data, but ESP-IDF's driver counts the transfer as done at the
// end of the data and hands the controller to the other slot right then. So every command of either
// slot goes through this one lock, and after a multi-block transfer the lock is held until the
// controller reports the stop command done (ACD: never enabled as an interrupt, so the ISR leaves its
// raw bit alone; it takes microseconds). Whether that was the cause is not settled (a stop command
// that reached the card garbled was seen once since), so the last commands are kept, printed when a
// transfer fails. Linked in place of ESP-IDF's sdmmc_host_do_transaction (main/CMakeLists.txt), which
// both cards were set up with.
static StaticSemaphore_t s_bus_lock_buf;
static SemaphoreHandle_t s_bus_lock;
static uint32_t s_stop_waits_missed;
static int s_busy_polls;     // status asks in a row that found the card still busy

typedef struct { int64_t t; uint32_t arg, rsp, stop_rsp, len; uint16_t us; uint8_t slot, op; int16_t err; } sd_trace_t;
#define SD_TRACE_N 16
static sd_trace_t s_trace[SD_TRACE_N];
static unsigned s_trace_n;

static void sd_trace_dump(void)
{
    sd_trace_t tr[SD_TRACE_N];
    xSemaphoreTake(s_bus_lock, portMAX_DELAY);
    unsigned n = s_trace_n;
    memcpy(tr, s_trace, sizeof(tr));
    xSemaphoreGive(s_bus_lock);
    int64_t now = esp_timer_get_time();
    for (unsigned i = n > SD_TRACE_N ? n - SD_TRACE_N : 0; i < n; i++) {
        const sd_trace_t *e = &tr[i % SD_TRACE_N];
        ESP_LOGW("disk", "  -%lldus slot %d CMD%d arg %08x len %u -> 0x%x rsp %08x stop %08x in %uus", now - e->t, e->slot,
                 e->op, (unsigned)e->arg, (unsigned)e->len, e->err, (unsigned)e->rsp, (unsigned)e->stop_rsp, e->us);
    }
}

__attribute__((constructor)) static void sd_bus_lock_init(void) { s_bus_lock = xSemaphoreCreateMutexStatic(&s_bus_lock_buf); }

esp_err_t __real_sdmmc_host_do_transaction(int slot, sdmmc_command_t *cmd);
esp_err_t __wrap_sdmmc_host_do_transaction(int slot, sdmmc_command_t *cmd)
{
    bool auto_stop = cmd->data && cmd->datalen > 0 &&
                     (cmd->opcode == MMC_WRITE_BLOCK_MULTIPLE || cmd->opcode == MMC_READ_BLOCK_MULTIPLE);
    // After a write ESP-IDF asks the card for its status until it is done programming, back to back for
    // the first 100 ms: a core kept busy, and the controller with it, for as long as the card takes
    // (about 10 asks a write, and now and then hundreds of ms). Past the first few asks, one per tick.
    bool status = cmd->opcode == MMC_SEND_STATUS;
    if (status && s_busy_polls >= 8) vTaskDelay(1);
    xSemaphoreTake(s_bus_lock, portMAX_DELAY);
    if (auto_stop) SDMMC.rintsts.val = SDMMC_INTMASK_ACD;
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = __real_sdmmc_host_do_transaction(slot, cmd);
    if (auto_stop) {
        int64_t until = esp_timer_get_time() + 10000;
        while (!(SDMMC.rintsts.val & SDMMC_INTMASK_ACD) && esp_timer_get_time() < until) {}
        if (SDMMC.rintsts.val & SDMMC_INTMASK_ACD) SDMMC.rintsts.val = SDMMC_INTMASK_ACD;
        else if (e == ESP_OK && s_stop_waits_missed++ < 5)
            ESP_LOGW("disk", "SD stop command not reported done (opcode %d)", (int)cmd->opcode);
    }
    int64_t t1 = esp_timer_get_time();
    s_trace[s_trace_n++ % SD_TRACE_N] = (sd_trace_t){
        .t = t0, .arg = cmd->arg, .rsp = cmd->response[0], .stop_rsp = auto_stop ? SDMMC.resp[1] : 0,
        .us = (uint16_t)(t1 - t0 > 65535 ? 65535 : t1 - t0), .len = (uint32_t)cmd->datalen,
        .slot = (uint8_t)slot, .op = (uint8_t)cmd->opcode, .err = (int16_t)e};
    if (status) s_busy_polls = e == ESP_OK && !(cmd->response[0] & MMC_R1_READY_FOR_DATA) ? s_busy_polls + 1 : 0;
    xSemaphoreGive(s_bus_lock);
    return e;
}

// The card's sectors for FAT: ESP-IDF's own driver (diskio_sdmmc.c), plus a recovery for a transfer
// that breaks anyway: the card may then be left in a transfer, refusing every later command. So after
// a failed transfer the card gets the stop command (CMD12), is waited for until it is ready again, and
// the transfer is tried again.
static sdmmc_card_t *s_wrap_card[FF_VOLUMES];

static esp_err_t sd_cmd(sdmmc_card_t *c, uint32_t opcode, uint32_t arg, int flags, uint32_t *r1)
{
    sdmmc_command_t cmd = {.opcode = opcode, .arg = arg, .flags = flags, .timeout_ms = 1000};
    esp_err_t e = c->host.do_transaction(c->host.slot, &cmd);
    if (r1) *r1 = cmd.response[0];
    return e;
}

// Back to the transfer state, from wherever a broken transfer left the card. True when it got there.
static bool sd_unstick(sdmmc_card_t *c)
{
    uint32_t r1 = 0;
    sd_cmd(c, MMC_STOP_TRANSMISSION, 0, SCF_CMD_AC | SCF_RSP_R1B | SCF_WAIT_BUSY, NULL);  // refused if it was not in a transfer
    for (int i = 0; i < 50; i++) {
        if (sd_cmd(c, MMC_SEND_STATUS, (uint32_t)c->rca << 16, SCF_CMD_AC | SCF_RSP_R1, &r1) == ESP_OK &&
            MMC_R1_CURRENT_STATE_STATUS(r1) == MMC_R1_CURRENT_STATE_TRAN && (r1 & MMC_R1_READY_FOR_DATA)) return true;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGE("disk", "SD card did not recover (status 0x%08x)", (unsigned)r1);
    return false;
}

static DRESULT sd_transfer(BYTE pdrv, BYTE *buf, DWORD sector, UINT count, bool write)
{
    sdmmc_card_t *c = s_wrap_card[pdrv];
    for (int tries = 0;; tries++) {
        esp_err_t e = write ? sdmmc_write_sectors(c, buf, sector, count) : sdmmc_read_sectors(c, buf, sector, count);
        if (e == ESP_OK) {
            if (tries) ESP_LOGW("disk", "SD %s of %u sectors at %u went through on try %d", write ? "write" : "read",
                                (unsigned)count, (unsigned)sector, tries + 1);
            return RES_OK;
        }
        ESP_LOGW("disk", "SD %s of %u sectors at %u failed (0x%x)", write ? "write" : "read", (unsigned)count, (unsigned)sector, e);
        if (!tries) sd_trace_dump();
        if (tries >= 2 || !sd_unstick(c)) return RES_ERROR;
    }
}

static DSTATUS sd_dio_status(BYTE pdrv) { return 0; }
static DSTATUS sd_dio_init(BYTE pdrv) { return sdmmc_get_status(s_wrap_card[pdrv]) == ESP_OK ? 0 : STA_NOINIT; }
static DRESULT sd_dio_read(BYTE pdrv, BYTE *buf, DWORD sector, UINT count) { return sd_transfer(pdrv, buf, sector, count, false); }
static DRESULT sd_dio_write(BYTE pdrv, const BYTE *buf, DWORD sector, UINT count) { return sd_transfer(pdrv, (BYTE *)buf, sector, count, true); }
static DRESULT sd_dio_ioctl(BYTE pdrv, BYTE cmd, void *buf)
{
    sdmmc_card_t *c = s_wrap_card[pdrv];
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_COUNT: *(DWORD *)buf = c->csd.capacity; return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buf = c->csd.sector_size; return RES_OK;
#if FF_USE_TRIM
    case CTRL_TRIM: {
        if (sdmmc_can_trim(c) != ESP_OK) return RES_PARERR;
        DWORD first = ((DWORD *)buf)[0], last = ((DWORD *)buf)[1];
        sdmmc_erase_arg_t how = sdmmc_can_discard(c) == ESP_OK ? SDMMC_DISCARD_ARG : SDMMC_ERASE_ARG;
        return sdmmc_erase_sectors(c, first, last - first + 1, how) == ESP_OK ? RES_OK : RES_ERROR;
    }
#endif
    }
    return RES_ERROR;
}

// After the mount: the same drive number, our functions.
static void sd_diskio_wrap(sdmmc_card_t *c)
{
    static const ff_diskio_impl_t impl = {
        .init = sd_dio_init, .status = sd_dio_status, .read = sd_dio_read, .write = sd_dio_write, .ioctl = sd_dio_ioctl,
    };
    BYTE pdrv = ff_diskio_get_pdrv_card(c);
    if (pdrv >= FF_VOLUMES) { ESP_LOGW("disk", "SD card's drive not found: no recovery for it"); return; }
    s_wrap_card[pdrv] = c;
    ff_diskio_register(pdrv, &impl);
}

static bool sd_try_mount(void)
{
    if (!s_sd_pwr) {
        // the slot is powered from one of the P4's own regulators
        const sd_pwr_ctrl_ldo_config_t ldo = {.ldo_chan_id = BOARD_SD_LDO_CHAN};
        if (sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_sd_pwr) != ESP_OK) return false;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;          // slot 1 is the ESP32-C6 (Wi-Fi)
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = s_sd_pwr;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = BOARD_SD_CLK; slot.cmd = BOARD_SD_CMD;
    slot.d0 = BOARD_SD_D0; slot.d1 = BOARD_SD_D1; slot.d2 = BOARD_SD_D2; slot.d3 = BOARD_SD_D3;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_mount_config_t cfg = {.max_files = 6, .format_if_mount_failed = false};
    esp_log_level_set("vfs_fat_sdmmc", ESP_LOG_NONE);   // an empty slot is not an error worth a log line every few seconds
    esp_log_level_set("sdmmc_common", ESP_LOG_NONE);
    esp_log_level_set("sdmmc_sd", ESP_LOG_NONE);
    if (esp_vfs_fat_sdmmc_mount(SD_ROOT, &host, &slot, &cfg, &s_card) != ESP_OK) return false;
    sd_diskio_wrap(s_card);
    return true;
}

static void sd_changed(void *arg) { extern void files_refresh_all(void); files_refresh_all(); }

// There is no card-detect switch: look for a card every few seconds, and check that a mounted one
// still answers.
static void sd_task(void *arg)
{
    // The card slot and the ESP32-C6 (Wi-Fi) share the P4's one SDMMC controller. Initialising a
    // card while ESP-Hosted is still bringing up its own slot corrupted memory once during the
    // port (a network frame from the C6 landed in this task's stack), so the first look at the
    // card slot waits until that link is up.
    while (!os_c6_link_up && os_uptime_ms() < 8000) vTaskDelay(pdMS_TO_TICKS(100));
    vTaskDelay(pdMS_TO_TICKS(300));
    int misses = 0;
    for (;;) {
        if (s_sd_eject_req) {
            s_sd_eject_req = false;
            if (s_sd_mounted) {
                s_sd_mounted = false;
                s_sd_ejected = true;
                misses = 0;
                esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card);
                s_card = NULL;
                ESP_LOGI("disk", "SD card ejected");
                ev_call(sd_changed, NULL);
            }
            xSemaphoreGive(s_sd_eject_done);
        } else if (s_sd_ejected) {
            // Without a card-detect switch, the only way to see that the card has left is to try it.
            // A mount only reads, and nothing is shown while s_sd_mounted is false. Two misses in a
            // row, so that one bad read does not bring an ejected card back.
            if (sd_try_mount()) {
                esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card);
                s_card = NULL;
                misses = 0;
            } else if (++misses >= 2) {
                s_sd_ejected = false;
            }
        } else if (!s_sd_mounted) {
            if (sd_try_mount()) {
                s_sd_mounted = true;
                ESP_LOGI("disk", "SD card mounted: %s, %llu MB", s_card->cid.name,
                         (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size >> 20);
                ev_call(sd_changed, NULL);
            }
        } else if (sdmmc_get_status(s_card) != ESP_OK) {
            esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card);
            s_card = NULL;
            s_sd_mounted = false;
            ESP_LOGI("disk", "SD card removed");
            ev_call(sd_changed, NULL);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(s_sd_mounted ? 2000 : 3000));    // an eject request ends the wait
    }
}

bool storage_sd_ok(void) { return s_sd_mounted; }

static bool sd_eject(void)
{
    if (!s_sd_mounted) return false;
    xSemaphoreTake(s_sd_eject_done, 0);
    s_sd_eject_req = true;
    xTaskNotifyGive(s_sd_task);
    return xSemaphoreTake(s_sd_eject_done, pdMS_TO_TICKS(8000)) == pdTRUE;
}

void os_sd_summary(char *buf, int n)
{
    uint64_t t, f;
    if (s_sd_ejected) { snprintf(buf, n, "ejected, take the card out"); return; }
    if (!s_sd_mounted || esp_vfs_fat_info(SD_ROOT, &t, &f) != ESP_OK) { snprintf(buf, n, "no card"); return; }
    char a[20], b[20];
    os_fmt_size(a, sizeof(a), f);
    os_fmt_size(b, sizeof(b), t);
    snprintf(buf, n, "%s free of %s", a, b);
}
#else
bool storage_sd_ok(void) { return false; }
void os_sd_summary(char *buf, int n) { snprintf(buf, n, "no card reader on this board"); }
#endif

bool storage_df(uint64_t *total, uint64_t *free_bytes)
{
    if (!s_mounted) return false;
    return esp_vfs_fat_info(DISK_ROOT, total, free_bytes) == ESP_OK;
}

bool storage_is_mount_point(const char *path)
{
#if BOARD_HAS_SD
    if (!strcmp(path, SD_ROOT)) return true;
#endif
    return !strcmp(path, DISK_ROOT) || !strcmp(path, USB_ROOT) || !strcmp(path, FLOPPY_ROOT) || !strcmp(path, CD_ROOT);
}

static bool path_under(const char *path, const char *root)
{
    size_t n = strlen(root);
    return !strncmp(path, root, n) && (path[n] == '/' || !path[n]);
}

// The volumes mounted inside the drive, and whether each is there now.
static const struct { const char *root, *name; bool (*ok)(void); } s_volumes[] = {
#if BOARD_HAS_SD
    {SD_ROOT, "SD card", storage_sd_ok},
#endif
    {USB_ROOT, "USB stick", storage_usb_ok},
    {FLOPPY_ROOT, "floppy disk", storage_floppy_ok},
    {CD_ROOT, "CD", storage_cd_ok},
};
#define NVOLUMES (sizeof(s_volumes) / sizeof(s_volumes[0]))

const char *storage_volume_of(const char *path)
{
    for (size_t i = 0; i < NVOLUMES; i++)
        if (s_volumes[i].ok() && path_under(path, s_volumes[i].root)) return s_volumes[i].root;
    return NULL;
}

const char *storage_volume_name(const char *volume)
{
    for (size_t i = 0; i < NVOLUMES; i++) if (!strcmp(volume, s_volumes[i].root)) return s_volumes[i].name;
    return "drive";
}

bool storage_path_gone(const char *path)
{
    for (size_t i = 0; i < NVOLUMES; i++)
        if (!s_volumes[i].ok() && path_under(path, s_volumes[i].root)) return true;
    return false;
}

bool storage_eject(const char *volume)
{
#if BOARD_HAS_SD
    if (!strcmp(volume, SD_ROOT)) return sd_eject();
#endif
    if (!strcmp(volume, USB_ROOT)) return usb_storage_eject();
    return usb_storage_eject_volume(volume);
}

bool storage_df_path(const char *path, uint64_t *total, uint64_t *free_bytes)
{
    const char *volume = storage_volume_of(path);
    // the floppy and the CD: as of the storage task's last look, so a repaint never waits for the drive
    if (volume && !strcmp(volume, FLOPPY_ROOT)) return storage_floppy_df(total, free_bytes);
    if (volume && !strcmp(volume, CD_ROOT)) return storage_cd_df(total, free_bytes);
    if (volume) return esp_vfs_fat_info(volume, total, free_bytes) == ESP_OK;
    return storage_df(total, free_bytes);
}

void os_shutdown_prepare(void)
{
    extern bool settings_save(void);
    settings_save();
}

void storage_unmount(void)
{
    usb_storage_eject();
    usb_storage_eject_volume(FLOPPY_ROOT);      // writes out what the floppy still holds in its cache
#if BOARD_HAS_SD
    if (s_sd_mounted) { s_sd_mounted = false; esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card); s_card = NULL; }
#endif
    if (!s_mounted) return;
    esp_vfs_fat_spiflash_unmount_rw_wl(DISK_ROOT, s_wl);
    s_mounted = false;
}

void os_fmt_size(char *buf, int n, uint64_t bytes)
{
    if (bytes < 1024) snprintf(buf, n, "%u bytes", (unsigned)bytes);
    else if (bytes < 1024 * 1024) snprintf(buf, n, "%u.%u KB", (unsigned)(bytes / 1024), (unsigned)(bytes % 1024 * 10 / 1024));
    else if (bytes < (1ull << 30)) snprintf(buf, n, "%u.%u MB", (unsigned)(bytes >> 20), (unsigned)((bytes & 0xFFFFF) * 10 >> 20));
    else snprintf(buf, n, "%u.%u GB", (unsigned)(bytes >> 30), (unsigned)(((bytes >> 20) & 0x3FF) * 10 >> 10));
}

void os_disk_summary(char *buf, int n)
{
    uint64_t t, f;
    if (!storage_df(&t, &f)) { snprintf(buf, n, "not mounted"); return; }
    char a[20], b[20];
    os_fmt_size(a, sizeof(a), f);
    os_fmt_size(b, sizeof(b), t);
    snprintf(buf, n, "%s free of %s (flash)", a, b);
}

void *os_grow(void *old, size_t old_bytes, size_t new_bytes)
{
    void *n = heap_caps_malloc(new_bytes, MALLOC_CAP_SPIRAM);
    if (!n) return NULL;
    if (old) {
        // copy in slices so this task can be preempted and the bus is shared fairly
        for (size_t off = 0; off < old_bytes; off += 16384) {
            size_t k = old_bytes - off < 16384 ? old_bytes - off : 16384;
            memcpy((char *)n + off, (char *)old + off, k);
        }
        free(old);
    }
    return n;
}
