#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM  (1 << 10)
#define MALLOC_CAP_DEFAULT (1 << 12)
#define heap_caps_malloc_prefer(size, n, ...) malloc(size)
