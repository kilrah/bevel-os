// Hardware for programs: expansion header pins, PWM and LED strips (app_periph.c). The owner is the
// program (app_loader.c's app_t); everything it holds is released with periph_release_owner().
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../apps/bevel.h"

void periph_init(void);
int  periph_pin_list(void *owner, bv_pin_t *out, int max);
int  periph_pin_claim(void *owner, const char *name, int gpio);
void periph_pin_release(void *owner, int gpio);
int  periph_pin_mode(void *owner, int gpio, int mode);
void periph_pin_write(void *owner, int gpio, int level);
int  periph_pin_read(void *owner, int gpio);
int  periph_pin_pwm(void *owner, int gpio, int freq, int bits, uint32_t duty);
int  periph_led_open(void *owner, int gpio, const bv_led_timing_t *t);
int  periph_led_write(void *owner, int strip, const uint8_t *bytes, int len);
int  periph_led_busy(void *owner, int strip);
void periph_led_close(void *owner, int strip);
void periph_release_owner(void *owner);
// Which program holds a pin (its name in name), for the system's own users of the header (audio.c)
bool periph_pin_holder(int gpio, char *name, int size);
