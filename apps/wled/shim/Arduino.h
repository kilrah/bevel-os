// A small Arduino core for WLED as a Bevel OS program. Everything below goes through the OS's
// program interface (apps/bevel.h): there is no direct access to the hardware.
#pragma once
#include <stdint.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include <algorithm>
#include <functional>
#include <utility>
#include "bevel.h"

extern "C" const bevel_api_t *bv;   // set by app_main before WLED starts

#ifndef ARDUINO
#define ARDUINO 10819
#endif
#define ESP_ARDUINO_VERSION_MAJOR 3
#define ESP_ARDUINO_VERSION_MINOR 0
#define ESP_ARDUINO_VERSION_PATCH 0
#define ESP_ARDUINO_VERSION_VAL(major, minor, patch) ((major << 16) | (minor << 8) | (patch))
#define ESP_ARDUINO_VERSION ESP_ARDUINO_VERSION_VAL(3, 0, 0)
#define ESP_IDF_VERSION_MAJOR 5
#define ESP_IDF_VERSION_MINOR 0
#define ESP_IDF_VERSION_VAL(major, minor, patch) ((major << 16) | (minor << 8) | (patch))
#define ESP_IDF_VERSION ESP_IDF_VERSION_VAL(5, 0, 0)
#define SOC_RMT_TX_CANDIDATES_PER_GROUP 4
#define SOC_I2S_NUM 0
#define SOC_TOUCH_SENSOR_NUM 0
#define SOC_ADC_MAX_CHANNEL_NUM 0
#define GPIO_PIN_COUNT 55
#define NUM_DIGITAL_PINS GPIO_PIN_COUNT
#define LED_BUILTIN -1

typedef uint8_t byte;
typedef bool boolean;
typedef uint16_t word;
static inline uint16_t makeWord(uint16_t w) { return w; }
static inline uint16_t makeWord(uint8_t h, uint8_t l) { return (uint16_t)((h << 8) | l); }
#define word(...) makeWord(__VA_ARGS__)

// program memory is ordinary memory here
#define PROGMEM
#define PGM_P const char *
#define PGM_VOID_P const void *
#define PSTR(s) (s)
class __FlashStringHelper;
#define F(s) (reinterpret_cast<const __FlashStringHelper *>(s))
#define FPSTR(p) (reinterpret_cast<const __FlashStringHelper *>(p))
#define pgm_read_byte(a) (*(const uint8_t *)(a))
#define pgm_read_word(a) (*(const uint16_t *)(a))
#define pgm_read_dword(a) (*(const uint32_t *)(a))
#define pgm_read_float(a) (*(const float *)(a))
#define pgm_read_ptr(a) (*(void * const *)(a))
#define pgm_read_byte_near(a) pgm_read_byte(a)
#define pgm_read_word_near(a) pgm_read_word(a)
#define memcpy_P memcpy
#define memcmp_P memcmp
#define strcpy_P strcpy
#define strncpy_P strncpy
#define strcat_P strcat
#define strlen_P strlen
#define strnlen_P strnlen
#define strcmp_P strcmp
#define strncmp_P strncmp
#define strcasecmp_P strcasecmp
#define strncasecmp_P strncasecmp
#define strstr_P strstr
#define strchr_P strchr
#define strrchr_P strrchr
#define strlcpy_P strlcpy
#define sprintf_P sprintf
#define snprintf_P snprintf
#define vsnprintf_P vsnprintf
#define sscanf_P sscanf

#define HIGH 1
#define LOW 0
#define INPUT 0x01
#define OUTPUT 0x03
#define PULLUP 0x04
#define INPUT_PULLUP 0x05
#define PULLDOWN 0x08
#define INPUT_PULLDOWN 0x09
#define OPEN_DRAIN 0x10
#define OUTPUT_OPEN_DRAIN 0x13
#define ANALOG 0xC0
#define RISING 0x01
#define FALLING 0x02
#define CHANGE 0x03

#define PI 3.1415926535897932384626433832795
#define HALF_PI 1.5707963267948966192313216916398
#define TWO_PI 6.283185307179586476925286766559
#define DEG_TO_RAD 0.017453292519943295769236907684886
#define RAD_TO_DEG 57.295779513082320876798154814105
#define radians(deg) ((deg) * DEG_TO_RAD)
#define degrees(rad) ((rad) * RAD_TO_DEG)
#define sq(x) ((x) * (x))
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#define lowByte(w) ((uint8_t)((w) & 0xff))
#define highByte(w) ((uint8_t)((w) >> 8))
#define bitRead(value, bit) (((value) >> (bit)) & 0x01)
#define bitSet(value, bit) ((value) |= (1UL << (bit)))
#define bitClear(value, bit) ((value) &= ~(1UL << (bit)))
#define bitWrite(value, bit, bitvalue) ((bitvalue) ? bitSet(value, bit) : bitClear(value, bit))
#define bit(b) (1UL << (b))
#define _BV(b) (1UL << (b))
#define digitalPinToInterrupt(p) (p)
#define interrupts()
#define noInterrupts()
#define IRAM_ATTR
#define DRAM_ATTR
#define RTC_DATA_ATTR
#define RTC_NOINIT_ATTR
#define WORD_ALIGNED_ATTR __attribute__((aligned(4)))
#define ICACHE_RAM_ATTR

using std::min;
using std::max;

static inline long map(long x, long in_min, long in_max, long out_min, long out_max)
{
    if (in_max == in_min) return out_min;
    return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

extern "C" {
unsigned long millis(void);
unsigned long micros(void);
void delay(unsigned long ms);
void delayMicroseconds(unsigned int us);
void yield(void);
void pinMode(uint8_t pin, uint8_t mode);
void digitalWrite(uint8_t pin, uint8_t val);
int digitalRead(uint8_t pin);
int analogRead(uint8_t pin);
void analogWrite(uint8_t pin, int value);
bool digitalPinIsValid(int pin);
bool digitalPinCanOutput(int pin);
uint32_t esp_random(void);
void *ps_malloc(size_t n);
void *ps_calloc(size_t n, size_t s);
void *ps_realloc(void *p, size_t n);
char *itoa(int value, char *str, int base);
char *utoa(unsigned value, char *str, int base);
char *ltoa(long value, char *str, int base);
char *ultoa(unsigned long value, char *str, int base);
char *dtostrf(double val, signed char width, unsigned char prec, char *s);
size_t strlcpy(char *dst, const char *src, size_t size);
size_t strlcat(char *dst, const char *src, size_t size);
int64_t esp_timer_get_time(void);
}
static inline bool psramFound(void) { return true; }
static inline int8_t digitalPinToTouchChannel(uint8_t) { return -1; }
static inline int8_t digitalPinToAnalogChannel(uint8_t) { return -1; }
static inline uint16_t touchRead(uint8_t) { return 0; }
static inline void analogReadResolution(uint8_t) {}
static inline void analogSetPinAttenuation(uint8_t, int) {}
static inline void touchAttachInterrupt(uint8_t, void (*)(void), uint16_t) {}
static inline uint32_t htonl(uint32_t x) { return __builtin_bswap32(x); }
static inline uint16_t htons(uint16_t x) { return __builtin_bswap16(x); }
static inline uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }
static inline uint16_t ntohs(uint16_t x) { return __builtin_bswap16(x); }
// the I2C and SPI pins WLED offers as defaults: none (the board's I2C bus is the system's)
static const int8_t SDA = -1, SCL = -1, MOSI = -1, MISO = -1, SCK = -1, SS = -1;
#define SOC_DRAM_LOW 0
#define SOC_DRAM_HIGH 0
#define RX -1
#define TX -1
long random(long howbig);
long random(long howsmall, long howbig);
static inline void randomSeed(unsigned long) {}
static inline void attachInterrupt(uint8_t, std::function<void(void)>, int) {}
static inline void detachInterrupt(uint8_t) {}

// ESP-IDF heap capabilities, mapped to the program's allocator (PSRAM)
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_32BIT (1 << 1)
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT (1 << 12)
extern "C" {
void *heap_caps_malloc(size_t n, uint32_t caps);
void *heap_caps_calloc(size_t n, size_t s, uint32_t caps);
void *heap_caps_realloc(void *p, size_t n, uint32_t caps);
void *heap_caps_malloc_prefer(size_t n, int num, ...);
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
size_t heap_caps_get_total_size(uint32_t caps);
void heap_caps_free(void *p);
}

// FreeRTOS, as far as WLED uses it: all of WLED runs on the program's main thread, so the locks
// are never contended and the task it would start is not needed
typedef void *SemaphoreHandle_t;
typedef void *TaskHandle_t;
typedef int BaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
#define portENTER_CRITICAL_ISR(m) ((void)(m))
#define portEXIT_CRITICAL_ISR(m) ((void)(m))
static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return (SemaphoreHandle_t)1; }
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }
static inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
static inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t) { return pdTRUE; }
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
static inline void vTaskDelay(TickType_t t) { delay(t); }
static inline TaskHandle_t xTaskGetCurrentTaskHandle(void) { return nullptr; }
static inline BaseType_t xTaskCreatePinnedToCore(void (*)(void *), const char *, uint32_t, void *, int, TaskHandle_t *h, int)
{
    if (h) *h = nullptr;
    return 0;   // no second task: callers fall back
}
static inline void vTaskDelete(TaskHandle_t) {}

static inline bool isDigit(int c) { return isdigit(c); }
static inline bool isAlpha(int c) { return isalpha(c); }
static inline bool isAlphaNumeric(int c) { return isalnum(c); }
static inline bool isSpace(int c) { return isspace(c); }
static inline bool isHexadecimalDigit(int c) { return isxdigit(c); }
static inline bool isUpperCase(int c) { return isupper(c); }
static inline bool isLowerCase(int c) { return islower(c); }
static inline bool isPrintable(int c) { return isprint(c); }

#include "WString.h"
#include "Print.h"
#include "Stream.h"
#include "IPAddress.h"
#include "HardwareSerial.h"
#include "Esp.h"
#include "FS.h"
