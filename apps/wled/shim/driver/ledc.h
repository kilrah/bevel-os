// LEDC (PWM) for WLED's analog buses: channels are WLED's bookkeeping, the PWM itself is the OS's
// (bevel.h pin_pwm on a claimed pin)
#pragma once
#include <stdint.h>
#define LEDC_CHANNEL_MAX 8
#define LEDC_SPEED_MODE_MAX 1
#define LEDC_TIMER_MAX 4
typedef int ledc_mode_t;
typedef int ledc_timer_t;
typedef int ledc_channel_t;
uint32_t ledcSetup(uint8_t channel, uint32_t freq, uint8_t bits);
void ledcAttachPin(uint8_t pin, uint8_t channel);
void ledcDetachPin(uint8_t pin);
void ledcWrite(uint8_t channel, uint32_t duty);
static inline int ledc_timer_rst(ledc_mode_t, ledc_timer_t) { return 0; }
