#pragma once
typedef enum { NO_MEAN = 0, POWERON_RESET = 1, SW_RESET = 3, SW_CPU_RESET = 12 } RESET_REASON;
static inline RESET_REASON rtc_get_reset_reason(int) { return POWERON_RESET; }
typedef enum { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO } esp_reset_reason_t;
static inline esp_reset_reason_t esp_reset_reason(void) { return ESP_RST_POWERON; }
