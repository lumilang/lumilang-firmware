#pragma once
#include "driver/gpio.h"
typedef int esp_err_t;  // namecheck: ok ESP-IDF API shimmed
#define ESP_OK 0  // namecheck: ok ESP-IDF API shimmed
typedef enum { ESP_SLEEP_WAKEUP_TIMER = 4, ESP_SLEEP_WAKEUP_EXT1 = 3, ESP_SLEEP_WAKEUP_GPIO = 7 } esp_sleep_source_t;  // namecheck: ok ESP-IDF API shimmed
typedef enum { ESP_EXT1_WAKEUP_ANY_LOW, ESP_EXT1_WAKEUP_ANY_HIGH } esp_sleep_ext1_wakeup_mode_t;  // namecheck: ok ESP-IDF API shimmed
typedef enum { ESP_GPIO_WAKEUP_GPIO_LOW, ESP_GPIO_WAKEUP_GPIO_HIGH } esp_deepsleep_gpio_wake_up_mode_t;  // namecheck: ok ESP-IDF API shimmed
static inline esp_err_t esp_sleep_enable_timer_wakeup(uint64_t microseconds) { wake_trace("esp_sleep_enable_timer_wakeup %llu", (unsigned long long) microseconds); return ESP_OK; }  // namecheck: ok ESP-IDF API shimmed
static inline esp_err_t esp_sleep_disable_wakeup_source(esp_sleep_source_t source) { wake_trace("esp_sleep_disable_wakeup_source %d", source); return ESP_OK; }  // namecheck: ok ESP-IDF API shimmed
static inline esp_err_t esp_sleep_enable_ext1_wakeup_io(uint64_t mask, esp_sleep_ext1_wakeup_mode_t mode) { wake_trace("esp_sleep_enable_ext1_wakeup_io 0x%llx %d", (unsigned long long) mask, mode); return ESP_OK; }  // namecheck: ok ESP-IDF API shimmed
static inline esp_err_t esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(uint64_t mask, esp_deepsleep_gpio_wake_up_mode_t mode) { wake_trace("esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown 0x%llx %d", (unsigned long long) mask, mode); return ESP_OK; }  // namecheck: ok ESP-IDF API shimmed
static inline uint32_t esp_sleep_get_wakeup_causes(void) { return wake_trace_causes; }  // namecheck: ok ESP-IDF API shimmed
static inline uint64_t esp_sleep_get_ext1_wakeup_status(void) { return wake_trace_pad_status; }  // namecheck: ok ESP-IDF API shimmed
static inline uint64_t esp_sleep_get_gpio_wakeup_status(void) { return wake_trace_pad_status; }  // namecheck: ok ESP-IDF API shimmed
static inline int esp_sleep_is_valid_wakeup_gpio(gpio_num_t pin) { return pin >= 0 && pin <= 21; }  // namecheck: ok ESP-IDF API shimmed
