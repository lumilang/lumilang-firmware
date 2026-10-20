// namecheck: ok ESP-IDF header name shimmed
#pragma once
#include "gpio.h"
typedef enum { RTC_GPIO_MODE_INPUT_ONLY } rtc_gpio_mode_t;  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_init(gpio_num_t pin) { wake_trace("rtc_gpio_init %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_deinit(gpio_num_t pin) { wake_trace("rtc_gpio_deinit %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_set_direction(gpio_num_t pin, rtc_gpio_mode_t mode) { wake_trace("rtc_gpio_set_direction %d %d", pin, mode); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_pulldown_dis(gpio_num_t pin) { wake_trace("rtc_gpio_pulldown_dis %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_pulldown_en(gpio_num_t pin) { wake_trace("rtc_gpio_pulldown_en %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_pullup_en(gpio_num_t pin) { wake_trace("rtc_gpio_pullup_en %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void rtc_gpio_pullup_dis(gpio_num_t pin) { wake_trace("rtc_gpio_pullup_dis %d", pin); }  // namecheck: ok ESP-IDF API shimmed
