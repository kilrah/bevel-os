// Hardware for programs (bevel.h API version 5): the pins of the board's expansion header, PWM on them,
// and addressable LED strips sent out on RMT channels.
//
// A program sees only the header. Each pin there is free, held by one program, or in use by the
// system; the system's uses are fixed (the display's reset line, the shared I2C bus) or depend on a
// setting (GPIO1-4 carry the sound output while the external DAC is chosen). A program claims a pin
// before driving it, and everything it holds is released when it ends (periph_release_owner).
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/rmt_tx.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "board.h"
#include "audio.h"
#include "app_periph.h"

static const char *TAG = "periph";

#if CONFIG_IDF_TARGET_ESP32P4
// JP1, the 2x13 header (the board doc's JP1 table): its GPIO pins, by header pin number
static const struct { int8_t gpio; uint8_t header; } s_header[] = {
    {1, 7}, {2, 9}, {47, 10}, {3, 11}, {46, 12}, {4, 13}, {45, 14}, {5, 15}, {20, 17}, {32, 19}, {33, 21},
    {BOARD_PIN_I2C_SDA, 23}, {BOARD_PIN_I2C_SCL, 25},
};
#define NHDR ((int)(sizeof(s_header) / sizeof(s_header[0])))
#else
// the S3 VGA board has no header of its own: programs get no pins
static const struct { int8_t gpio; uint8_t header; } s_header[1] = {{-1, 0}};
#define NHDR 0
#endif

#define MAX_GPIO 64
static struct { void *owner; char name[28]; } s_claim[MAX_GPIO];
static SemaphoreHandle_t s_lock;

static void lock(void)
{
    if (!s_lock) {
        static StaticSemaphore_t buf;
        s_lock = xSemaphoreCreateMutexStatic(&buf);   // first use is from a program's task, never in parallel at boot
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_lock); }

static int header_index(int gpio)
{
    for (int i = 0; i < NHDR; i++) if (s_header[i].gpio == gpio) return i;
    return -1;
}

// What the system uses a header pin for, or NULL if it is free for programs
static const char *system_use(int gpio)
{
#if CONFIG_IDF_TARGET_ESP32P4
    if (gpio == BOARD_PIN_LCD_RST) return "display reset";
    if (gpio == BOARD_PIN_I2C_SDA || gpio == BOARD_PIN_I2C_SCL) return "I2C bus";
#if BOARD_HAS_AUDIO
    if ((gpio == BOARD_I2S_WS || gpio == BOARD_I2S_DOUT || gpio == BOARD_I2S_BCLK || gpio == BOARD_I2S_MCLK)
        && audio_uses_external_pins()) return "sound output (DAC)";
#endif
#endif
    return NULL;
}

bool periph_pin_holder(int gpio, char *name, int size)
{
    if (gpio < 0 || gpio >= MAX_GPIO || !s_claim[gpio].owner) return false;
    if (name) snprintf(name, size, "%s", s_claim[gpio].name);
    return true;
}

int periph_pin_list(void *owner, bv_pin_t *out, int max)
{
    lock();
    for (int i = 0; i < NHDR && i < max; i++) {
        int g = s_header[i].gpio;
        bv_pin_t *p = &out[i];
        memset(p, 0, sizeof(*p));
        p->gpio = g;
        p->header = s_header[i].header;
        p->caps = BV_PINCAP_IN | BV_PINCAP_OUT | BV_PINCAP_PWM | BV_PINCAP_LED;
        const char *sys = system_use(g);
        if (s_claim[g].owner == owner) { p->state = BV_PIN_MINE; strlcpy(p->user, s_claim[g].name, sizeof(p->user)); }
        else if (s_claim[g].owner) { p->state = BV_PIN_TAKEN; strlcpy(p->user, s_claim[g].name, sizeof(p->user)); }
        else if (sys) { p->state = BV_PIN_SYSTEM; strlcpy(p->user, sys, sizeof(p->user)); }
        else p->state = BV_PIN_FREE;
    }
    unlock();
    return NHDR;
}

int periph_pin_claim(void *owner, const char *name, int gpio)
{
    if (header_index(gpio) < 0) return BV_PIN_ERR_NONE;
    lock();
    int r = BV_PIN_OK;
    if (s_claim[gpio].owner == owner) r = BV_PIN_OK;
    else if (s_claim[gpio].owner) r = BV_PIN_ERR_TAKEN;
    else if (system_use(gpio)) r = BV_PIN_ERR_SYSTEM;
    else {
        s_claim[gpio].owner = owner;
        strlcpy(s_claim[gpio].name, name, sizeof(s_claim[gpio].name));
        gpio_reset_pin(gpio);             // whatever was routed to it before (the I2S output, say) lets go
        gpio_set_direction(gpio, GPIO_MODE_INPUT);
    }
    unlock();
    if (r == BV_PIN_OK) ESP_LOGI(TAG, "GPIO%d claimed by %s", gpio, name);
    return r;
}

static bool mine(void *owner, int gpio) { return gpio >= 0 && gpio < MAX_GPIO && owner && s_claim[gpio].owner == owner; }

// ---------------------------------------------------------------- PWM (LEDC)

// Channel 0 and timer 1 drive the display's backlight; programs get the rest.
#define PWM_CH_FIRST 1
#define PWM_CH_COUNT 7
static const ledc_timer_t s_timers[] = {LEDC_TIMER_0, LEDC_TIMER_2, LEDC_TIMER_3};
static struct { int8_t gpio; int8_t timer; } s_pwm[PWM_CH_COUNT] = {[0 ... PWM_CH_COUNT - 1] = {-1, -1}};
static struct { uint32_t freq; uint8_t bits; uint8_t users; } s_tim[3];

static void pwm_stop_locked(int gpio)
{
    for (int c = 0; c < PWM_CH_COUNT; c++) {
        if (s_pwm[c].gpio != gpio) continue;
        ledc_stop(LEDC_LOW_SPEED_MODE, PWM_CH_FIRST + c, 0);
        if (s_pwm[c].timer >= 0 && s_tim[s_pwm[c].timer].users) s_tim[s_pwm[c].timer].users--;
        s_pwm[c].gpio = s_pwm[c].timer = -1;
        gpio_reset_pin(gpio);
    }
}

int periph_pin_pwm(void *owner, int gpio, int freq, int bits, uint32_t duty)
{
    if (!mine(owner, gpio)) return -1;
    lock();
    int r = -1;
    if (freq <= 0) { pwm_stop_locked(gpio); unlock(); return 0; }
    if (bits < 1) bits = 1;
    if (bits > SOC_LEDC_TIMER_BIT_WIDTH) bits = SOC_LEDC_TIMER_BIT_WIDTH;
    uint32_t max = (1u << bits) - 1;
    if (duty > max + 1) duty = max + 1;
    int c;
    for (c = 0; c < PWM_CH_COUNT; c++) if (s_pwm[c].gpio == gpio) break;
    if (c < PWM_CH_COUNT && (s_tim[s_pwm[c].timer].freq != (uint32_t)freq || s_tim[s_pwm[c].timer].bits != bits)) {
        pwm_stop_locked(gpio);           // another frequency or resolution: set it up again
        c = PWM_CH_COUNT;
    }
    if (c == PWM_CH_COUNT) {
        for (c = 0; c < PWM_CH_COUNT && s_pwm[c].gpio >= 0; c++) { }
        int t;
        for (t = 0; t < 3; t++) if (s_tim[t].users && s_tim[t].freq == (uint32_t)freq && s_tim[t].bits == bits) break;
        if (t == 3) for (t = 0; t < 3 && s_tim[t].users; t++) { }
        if (c == PWM_CH_COUNT || t == 3) { unlock(); ESP_LOGW(TAG, "no PWM channel or timer left for GPIO%d", gpio); return -1; }
        if (!s_tim[t].users) {
            ledc_timer_config_t tc = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = bits, .timer_num = s_timers[t],
                                      .freq_hz = freq, .clk_cfg = LEDC_AUTO_CLK};
            if (ledc_timer_config(&tc) != ESP_OK) { unlock(); return -1; }
            s_tim[t].freq = freq;
            s_tim[t].bits = bits;
        }
        ledc_channel_config_t cc = {.gpio_num = gpio, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = PWM_CH_FIRST + c,
                                    .timer_sel = s_timers[t], .duty = duty, .hpoint = 0};
        if (ledc_channel_config(&cc) != ESP_OK) { unlock(); return -1; }
        s_tim[t].users++;
        s_pwm[c].gpio = gpio;
        s_pwm[c].timer = t;
        r = 0;
    } else {
        r = ledc_set_duty(LEDC_LOW_SPEED_MODE, PWM_CH_FIRST + c, duty) == ESP_OK
            && ledc_update_duty(LEDC_LOW_SPEED_MODE, PWM_CH_FIRST + c) == ESP_OK ? 0 : -1;
    }
    unlock();
    return r;
}

// ---------------------------------------------------------------- plain GPIO

int periph_pin_mode(void *owner, int gpio, int mode)
{
    if (!mine(owner, gpio)) return -1;
    lock();
    pwm_stop_locked(gpio);
    unlock();
    gpio_config_t c = {.pin_bit_mask = 1ULL << gpio};
    switch (mode) {
        case BV_PIN_IN_PULLUP: c.mode = GPIO_MODE_INPUT; c.pull_up_en = 1; break;
        case BV_PIN_IN_PULLDOWN: c.mode = GPIO_MODE_INPUT; c.pull_down_en = 1; break;
        case BV_PIN_OUT: c.mode = GPIO_MODE_INPUT_OUTPUT; break;
        case BV_PIN_OUT_OD: c.mode = GPIO_MODE_INPUT_OUTPUT_OD; break;
        default: c.mode = GPIO_MODE_INPUT; break;
    }
    return gpio_config(&c) == ESP_OK ? 0 : -1;
}

void periph_pin_write(void *owner, int gpio, int level) { if (mine(owner, gpio)) gpio_set_level(gpio, level ? 1 : 0); }
int periph_pin_read(void *owner, int gpio) { return mine(owner, gpio) ? gpio_get_level(gpio) : -1; }

// ---------------------------------------------------------------- LED strips (RMT)

#define MAX_STRIPS 4
#define RMT_HZ 40000000          // 25 ns ticks
typedef struct {
    void *owner;
    int gpio;
    rmt_channel_handle_t ch;
    rmt_encoder_handle_t enc;
    uint8_t *buf;                // the frame being sent: the program's bytes are copied here
    int cap;
    uint16_t reset_us;
    volatile bool busy;
    volatile int64_t done_at;
} strip_t;
static strip_t s_strip[MAX_STRIPS];

static bool strip_done(rmt_channel_handle_t ch, const rmt_tx_done_event_data_t *ev, void *arg)
{
    strip_t *s = arg;
    s->done_at = esp_timer_get_time();
    s->busy = false;
    return false;
}

static uint16_t ticks(uint16_t ns) { uint32_t t = ((uint32_t)ns * (RMT_HZ / 1000000) + 500) / 1000; return t ? t : 1; }

static void strip_free(strip_t *s)
{
    if (s->ch) {
        rmt_tx_wait_all_done(s->ch, 100);
        rmt_disable(s->ch);
        rmt_del_channel(s->ch);
    }
    if (s->enc) rmt_del_encoder(s->enc);
    free(s->buf);
    if (s->gpio >= 0) { gpio_reset_pin(s->gpio); gpio_set_direction(s->gpio, GPIO_MODE_INPUT); }
    memset(s, 0, sizeof(*s));
    s->gpio = -1;
}

int periph_led_open(void *owner, int gpio, const bv_led_timing_t *t)
{
    if (!mine(owner, gpio) || !t) return -1;
    lock();
    pwm_stop_locked(gpio);
    int i;
    for (i = 0; i < MAX_STRIPS && s_strip[i].owner; i++) { }
    if (i == MAX_STRIPS) { unlock(); return -1; }
    strip_t *s = &s_strip[i];
    s->owner = owner;
    s->gpio = gpio;
    s->reset_us = t->reset_us;
    unlock();
    // one channel can take DMA on the P4, which keeps long strips free of glitches under load; the
    // others refill the channel's memory from an interrupt
    rmt_tx_channel_config_t cc = {.gpio_num = gpio, .clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = RMT_HZ,
                                  .mem_block_symbols = 1024, .trans_queue_depth = 1, .flags.with_dma = true};
    esp_err_t err = rmt_new_tx_channel(&cc, &s->ch);
    if (err != ESP_OK) {
        cc.flags.with_dma = false;
        cc.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
        err = rmt_new_tx_channel(&cc, &s->ch);
    }
    rmt_bytes_encoder_config_t ec = {
        .bit0 = {.level0 = 1, .duration0 = ticks(t->t0h), .level1 = 0, .duration1 = ticks(t->t0l)},
        .bit1 = {.level0 = 1, .duration0 = ticks(t->t1h), .level1 = 0, .duration1 = ticks(t->t1l)},
        .flags.msb_first = 1,
    };
    rmt_tx_event_callbacks_t cb = {.on_trans_done = strip_done};
    if (err != ESP_OK || rmt_new_bytes_encoder(&ec, &s->enc) != ESP_OK
        || rmt_tx_register_event_callbacks(s->ch, &cb, s) != ESP_OK || rmt_enable(s->ch) != ESP_OK) {
        ESP_LOGW(TAG, "no LED strip on GPIO%d: %s", gpio, esp_err_to_name(err));
        lock();
        strip_free(s);
        unlock();
        return -1;
    }
    ESP_LOGI(TAG, "LED strip %d on GPIO%d%s", i, gpio, cc.flags.with_dma ? " (DMA)" : "");
    return i;
}

static strip_t *strip_of(void *owner, int n)
{
    return n >= 0 && n < MAX_STRIPS && owner && s_strip[n].owner == owner && s_strip[n].ch ? &s_strip[n] : NULL;
}

int periph_led_write(void *owner, int n, const uint8_t *bytes, int len)
{
    strip_t *s = strip_of(owner, n);
    if (!s || len <= 0) return -1;
    if (rmt_tx_wait_all_done(s->ch, 1000) != ESP_OK) return -1;
    if (len > s->cap) {
        uint8_t *nb = heap_caps_realloc(s->buf, len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!nb) nb = heap_caps_realloc(s->buf, len, MALLOC_CAP_8BIT);
        if (!nb) return -1;
        s->buf = nb;
        s->cap = len;
    }
    memcpy(s->buf, bytes, len);
    int64_t wait = s->done_at + s->reset_us - esp_timer_get_time();     // the latch gap after the last frame
    if (s->done_at && wait > 0) esp_rom_delay_us((uint32_t)wait);
    rmt_transmit_config_t tc = {.loop_count = 0};
    s->busy = true;
    if (rmt_transmit(s->ch, s->enc, s->buf, len, &tc) != ESP_OK) { s->busy = false; return -1; }
    return 0;
}

int periph_led_busy(void *owner, int n)
{
    strip_t *s = strip_of(owner, n);
    return s && (s->busy || (esp_timer_get_time() - s->done_at) < s->reset_us);
}

void periph_led_close(void *owner, int n)
{
    strip_t *s = strip_of(owner, n);
    if (!s) return;
    lock();
    strip_free(s);
    unlock();
}

void periph_pin_release(void *owner, int gpio)
{
    if (!mine(owner, gpio)) return;
    lock();
    for (int i = 0; i < MAX_STRIPS; i++) if (s_strip[i].owner == owner && s_strip[i].gpio == gpio) strip_free(&s_strip[i]);
    pwm_stop_locked(gpio);
    s_claim[gpio].owner = NULL;
    s_claim[gpio].name[0] = 0;
    gpio_reset_pin(gpio);
    gpio_set_direction(gpio, GPIO_MODE_INPUT);
    unlock();
    ESP_LOGI(TAG, "GPIO%d released", gpio);
}

// A program ended: its strips, PWM and pins go back
void periph_release_owner(void *owner)
{
    if (!owner) return;
    for (int g = 0; g < MAX_GPIO; g++) if (s_claim[g].owner == owner) periph_pin_release(owner, g);
    lock();
    for (int i = 0; i < MAX_STRIPS; i++) if (s_strip[i].owner == owner) strip_free(&s_strip[i]);
    unlock();
}

void periph_init(void)
{
    for (int i = 0; i < MAX_STRIPS; i++) s_strip[i].gpio = -1;
}
