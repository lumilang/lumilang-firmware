#pragma once
#include "epd_stub.h"
#define ESP_LOGE(tag, ...) ((void) (tag))
#define ESP_LOGW(tag, ...) (epd_stub_warnings++)
#define ESP_LOGI(tag, ...) ((void) (tag), epd_stub_info(__VA_ARGS__))
#define ESP_LOGD(tag, ...) ((void) (tag))
