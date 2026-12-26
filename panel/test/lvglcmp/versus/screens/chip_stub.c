/* The raw arm of the chip app draws tier widgets; the versus screens have none. */
#include <stdbool.h>
#include <stdint.h>
#include "touch_pointer.h"
void raw_tier_screen(void);
void raw_tier_screen(void) {}
void touch_pointer_open(void (*sample)(int32_t x, int32_t y, bool down)) { (void) sample; }   /* the chip app has its own pointer */
