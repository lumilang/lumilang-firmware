#pragma once
#include "esp_err.h"
#define ESP_RETURN_ON_FALSE(condition, code, tag, ...) do { if (!(condition)) { return (code); } } while (0)
#define ESP_ERROR_CHECK_WITHOUT_ABORT(expression) ((void) (expression))
