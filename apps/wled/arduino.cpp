// The Arduino core functions WLED calls, on the Bevel OS program interface: time, pins (only the
// expansion header's, claimed from the OS), PWM, memory, the ESP object, and the C++ runtime pieces a
// program built without libstdc++ needs.
#include "Arduino.h"
#include "driver/ledc.h"
#include "mbedtls/sha1.h"
#include <new>

extern "C" const bevel_api_t *bv = nullptr;
bool bevelRestartRequested = false;

// ---------------------------------------------------------------- time

unsigned long millis(void) { return (unsigned long)(esp_timer_get_time() / 1000); }
unsigned long micros(void) { return (unsigned long)esp_timer_get_time(); }
void delay(unsigned long ms) { if (bv) bv->sleep_ms((int)ms); }
void yield(void) {}
void delayMicroseconds(unsigned int us)
{
    int64_t end = esp_timer_get_time() + us;
    if (us > 2000 && bv) bv->sleep_ms(us / 1000 - 1);
    while (esp_timer_get_time() < end) { }
}

uint32_t esp_random(void) { return bv ? bv->random() : 4; }
long random(long howbig) { return howbig > 0 ? (long)(esp_random() % (uint32_t)howbig) : 0; }
long random(long howsmall, long howbig) { return howsmall >= howbig ? howsmall : howsmall + random(howbig - howsmall); }

// ---------------------------------------------------------------- pins: the expansion header only

static bv_pin_t s_pins[32];
static int s_npins = -1;
static unsigned long s_pins_at;

static const bv_pin_t *pin_info(int gpio)
{
    if (!bv) return nullptr;
    unsigned long now = millis();
    if (s_npins < 0 || now - s_pins_at > 250) {       // the system's use of a pin can change (sound output)
        s_npins = bv->pin_list(s_pins, 32);
        if (s_npins > 32) s_npins = 32;
        s_pins_at = now;
    }
    for (int i = 0; i < s_npins; i++) if (s_pins[i].gpio == gpio) return &s_pins[i];
    return nullptr;
}
static void pins_changed() { s_npins = -1; }

bool bevelPinUsable(uint8_t gpio)
{
    const bv_pin_t *p = pin_info(gpio);
    return p && (p->state == BV_PIN_FREE || p->state == BV_PIN_MINE);
}
bool bevelPinClaim(uint8_t gpio)
{
    if (!bv) return false;
    bool ok = bv->pin_claim(gpio) == BV_PIN_OK;
    pins_changed();
    return ok;
}
void bevelPinRelease(uint8_t gpio)
{
    if (!bv) return;
    bv->pin_release(gpio);
    pins_changed();
}

bool digitalPinIsValid(int pin) { return pin_info(pin) != nullptr; }
bool digitalPinCanOutput(int pin) { const bv_pin_t *p = pin_info(pin); return p && (p->caps & BV_PINCAP_OUT); }

void pinMode(uint8_t pin, uint8_t mode)
{
    if (!bv) return;
    int m = BV_PIN_IN;
    switch (mode) {
        case INPUT_PULLUP: m = BV_PIN_IN_PULLUP; break;
        case INPUT_PULLDOWN: m = BV_PIN_IN_PULLDOWN; break;
        case OUTPUT: m = BV_PIN_OUT; break;
        case OUTPUT_OPEN_DRAIN: m = BV_PIN_OUT_OD; break;
    }
    bv->pin_mode(pin, m);
}
void digitalWrite(uint8_t pin, uint8_t val) { if (bv) bv->pin_write(pin, val); }
int digitalRead(uint8_t pin) { int v = bv ? bv->pin_read(pin) : -1; return v < 0 ? LOW : v; }
int analogRead(uint8_t pin) { return 0; }   // no analog inputs on the header
void analogWrite(uint8_t pin, int value) { if (bv) bv->pin_pwm(pin, 1000, 8, value < 0 ? 0 : value > 255 ? 255 : value); }

// LEDC channels: WLED's own numbering, mapped to the pins they drive
static struct { uint32_t freq; uint8_t bits; int8_t pin; } s_ledc[LEDC_CHANNEL_MAX];

uint32_t ledcSetup(uint8_t ch, uint32_t freq, uint8_t bits)
{
    if (ch >= LEDC_CHANNEL_MAX) return 0;
    s_ledc[ch].freq = freq;
    s_ledc[ch].bits = bits;
    return freq;
}
void ledcAttachPin(uint8_t pin, uint8_t ch)
{
    if (ch >= LEDC_CHANNEL_MAX) return;
    s_ledc[ch].pin = pin;
    if (bv) bv->pin_pwm(pin, s_ledc[ch].freq, s_ledc[ch].bits, 0);
}
void ledcDetachPin(uint8_t pin)
{
    for (int i = 0; i < LEDC_CHANNEL_MAX; i++) if (s_ledc[i].pin == (int8_t)pin) s_ledc[i].pin = -1;
    if (bv) bv->pin_pwm(pin, 0, 0, 0);
}
void ledcWrite(uint8_t ch, uint32_t duty)
{
    if (ch >= LEDC_CHANNEL_MAX || s_ledc[ch].pin < 0 || !s_ledc[ch].freq || !bv) return;
    bv->pin_pwm(s_ledc[ch].pin, s_ledc[ch].freq, s_ledc[ch].bits, duty);
}

// ---------------------------------------------------------------- memory: all of it the program's own

void *ps_malloc(size_t n) { return malloc(n); }
void *ps_calloc(size_t n, size_t s) { return calloc(n, s); }
void *ps_realloc(void *p, size_t n) { return realloc(p, n); }
void *heap_caps_malloc(size_t n, uint32_t) { return malloc(n); }
void *heap_caps_calloc(size_t n, size_t s, uint32_t) { return calloc(n, s); }
void *heap_caps_realloc(void *p, size_t n, uint32_t) { return realloc(p, n); }
void heap_caps_free(void *p) { free(p); }
void *heap_caps_malloc_prefer(size_t n, int, ...) { return malloc(n); }

void *operator new(size_t n) { return malloc(n ? n : 1); }
void *operator new[](size_t n) { return malloc(n ? n : 1); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return malloc(n ? n : 1); }
void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }

extern "C" {
void *__dso_handle = nullptr;
int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
int atexit(void (*)(void)) { return 0; }
void __cxa_pure_virtual(void) { if (bv) bv->log("WLED: pure virtual call"); exit(1); }
}

// libstdc++'s error paths (no exceptions here): end the program with a message
static void fatal(const char *what)
{
    if (bv) { bv->log(what); bv->msgbox("WLED", what, BV_MB_OK); }
    exit(1);
}
namespace std {
void __throw_bad_alloc() { fatal("WLED: out of memory"); }
void __throw_length_error(const char *s) { fatal(s); }
void __throw_out_of_range_fmt(const char *s, ...) { fatal(s); }
void __throw_out_of_range(const char *s) { fatal(s); }
void __throw_logic_error(const char *s) { fatal(s); }
void __throw_invalid_argument(const char *s) { fatal(s); }
void __throw_bad_function_call() { fatal("WLED: bad function call"); }
void __throw_bad_array_new_length() { fatal("WLED: bad array length"); }
void __throw_system_error(int) { fatal("WLED: system error"); }
void __throw_bad_weak_ptr() { fatal("WLED: bad weak pointer"); }
}

// ---------------------------------------------------------------- the ESP object

EspClass ESP;
uint32_t EspClass::getFreeHeap() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }
uint32_t EspClass::getHeapSize() { return heap_caps_get_total_size(MALLOC_CAP_INTERNAL); }
uint32_t EspClass::getMaxAllocHeap() { return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL); }
uint32_t EspClass::getPsramSize() { return heap_caps_get_total_size(MALLOC_CAP_SPIRAM); }
uint32_t EspClass::getFreePsram() { return heap_caps_get_free_size(MALLOC_CAP_SPIRAM); }
uint64_t EspClass::getEfuseMac()
{
    uint8_t mac[6] = {0};
    char ip[20];
    if (bv) bv->net_addr(ip, sizeof(ip), mac);
    uint64_t v = 0;
    for (int i = 5; i >= 0; i--) v = (v << 8) | mac[i];
    return v;
}
// "Restart" ends the program, and the OS starts it again: WLED does this after settings that need it
void EspClass::restart() { bevelRestartRequested = true; }

// ---------------------------------------------------------------- C library extras

static char *num_to_str(unsigned long v, bool neg, char *str, int base)
{
    char tmp[34];
    int n = 0;
    if (base < 2 || base > 36) { str[0] = 0; return str; }
    do { int d = v % base; tmp[n++] = d < 10 ? '0' + d : 'a' + d - 10; v /= base; } while (v);
    char *p = str;
    if (neg) *p++ = '-';
    while (n) *p++ = tmp[--n];
    *p = 0;
    return str;
}
char *itoa(int value, char *str, int base) { return base == 10 && value < 0 ? num_to_str(-(long)value, true, str, 10) : num_to_str((unsigned)value, false, str, base); }
char *ltoa(long value, char *str, int base) { return base == 10 && value < 0 ? num_to_str(-value, true, str, 10) : num_to_str((unsigned long)value, false, str, base); }
char *utoa(unsigned value, char *str, int base) { return num_to_str(value, false, str, base); }
char *ultoa(unsigned long value, char *str, int base) { return num_to_str(value, false, str, base); }
char *dtostrf(double val, signed char width, unsigned char prec, char *s)
{
    sprintf(s, "%*.*f", width, prec, val);
    return s;
}

// ---------------------------------------------------------------- SHA-1 (WLED's device id)

#define ROL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
static void sha1_block(mbedtls_sha1_context *c, const uint8_t *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (b[4 * i] << 24) | (b[4 * i + 1] << 16) | (b[4 * i + 2] << 8) | b[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = c->h[0], bb = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (bb & cc) | (~bb & d); k = 0x5A827999; }
        else if (i < 40) { f = bb ^ cc ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (bb & cc) | (bb & d) | (cc & d); k = 0x8F1BBCDC; }
        else { f = bb ^ cc ^ d; k = 0xCA62C1D6; }
        uint32_t t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = ROL(bb, 30); bb = a; a = t;
    }
    c->h[0] += a; c->h[1] += bb; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}
void mbedtls_sha1_init(mbedtls_sha1_context *c) { memset(c, 0, sizeof(*c)); }
void mbedtls_sha1_free(mbedtls_sha1_context *c) {}
int mbedtls_sha1_starts_ret(mbedtls_sha1_context *c)
{
    static const uint32_t init[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    memcpy(c->h, init, sizeof(init));
    c->bits = 0;
    c->len = 0;
    return 0;
}
int mbedtls_sha1_update_ret(mbedtls_sha1_context *c, const unsigned char *in, size_t len)
{
    c->bits += (uint64_t)len * 8;
    while (len--) {
        c->buf[c->len++] = *in++;
        if (c->len == 64) { sha1_block(c, c->buf); c->len = 0; }
    }
    return 0;
}
int mbedtls_sha1_finish_ret(mbedtls_sha1_context *c, unsigned char out[20])
{
    uint64_t bits = c->bits;
    uint8_t pad = 0x80;
    mbedtls_sha1_update_ret(c, &pad, 1);
    pad = 0;
    while (c->len != 56) mbedtls_sha1_update_ret(c, &pad, 1);
    uint8_t lb[8];
    for (int i = 0; i < 8; i++) lb[i] = bits >> (56 - 8 * i);
    mbedtls_sha1_update_ret(c, lb, 8);
    for (int i = 0; i < 5; i++) { out[4 * i] = c->h[i] >> 24; out[4 * i + 1] = c->h[i] >> 16; out[4 * i + 2] = c->h[i] >> 8; out[4 * i + 3] = c->h[i]; }
    return 0;
}
