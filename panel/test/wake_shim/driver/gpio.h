#pragma once
#include "../wake_trace.h"
typedef int gpio_num_t;  // namecheck: ok ESP-IDF API shimmed
#define GPIO_NUM_MAX 49  // namecheck: ok ESP-IDF API shimmed
static inline void gpio_pullup_en(gpio_num_t pin) { wake_trace("gpio_pullup_en %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void gpio_pullup_dis(gpio_num_t pin) { wake_trace("gpio_pullup_dis %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void gpio_pulldown_en(gpio_num_t pin) { wake_trace("gpio_pulldown_en %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void gpio_hold_en(gpio_num_t pin) { wake_trace("gpio_hold_en %d", pin); }  // namecheck: ok ESP-IDF API shimmed
static inline void gpio_hold_dis(gpio_num_t pin) { wake_trace("gpio_hold_dis %d", pin); }  // namecheck: ok ESP-IDF API shimmed
