#pragma once
#include "esp_err.h"
#define ESP_RETURN_ON_FALSE(condition, code, tag, ...) do { if (!(condition)) { return (code); } } while (0)
#define ESP_ERROR_CHECK_WITHOUT_ABORT(expression) ((void) (expression))
#define ESP_RETURN_ON_ERROR(expression, tag, ...) do { esp_err_t result_ = (expression); if (result_ != ESP_OK) { return result_; } } while (0)
