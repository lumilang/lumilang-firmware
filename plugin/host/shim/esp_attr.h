#pragma once
/* A host places no variable: what a chip keeps across a reset starts at zero here, as after a power-on. */
#define RTC_NOINIT_ATTR   // namecheck: ok ESP-IDF names it
