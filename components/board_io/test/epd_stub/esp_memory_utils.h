#pragma once
#include <stdbool.h>
#include "epd_stub.h"
static inline bool esp_ptr_dma_capable(const void *pointer) { (void) pointer; return epd_stub_dma_capable; }
