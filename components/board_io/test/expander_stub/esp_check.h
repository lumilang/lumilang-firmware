#pragma once
/* @req HW-67. What board_io_expander.c uses of ESP-IDF's esp_check.h; the rest of IDF is probe/test/host/idf's. */
#include "esp_err.h"
#define ESP_RETURN_ON_ERROR(expression, tag, ...) do { (void) (tag); esp_err_t returned = (expression); if (returned != ESP_OK) { return returned; } } while (0)
#define ESP_RETURN_ON_FALSE(condition, code, tag, ...) do { (void) (tag); if (!(condition)) { return (code); } } while (0)
