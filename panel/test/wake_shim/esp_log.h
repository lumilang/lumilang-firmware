#pragma once
#include "wake_trace.h"
#define ESP_LOGI(tag, ...) do { (void) (tag); } while (0)  // namecheck: ok ESP-IDF API shimmed
#define ESP_LOGE(tag, ...) do { (void) (tag); } while (0)  // namecheck: ok ESP-IDF API shimmed
#define ESP_LOGW(tag, ...) do { (void) (tag); wake_trace(__VA_ARGS__); } while (0)  // namecheck: ok ESP-IDF API shimmed
