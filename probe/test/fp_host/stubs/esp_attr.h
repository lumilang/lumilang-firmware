/* The host has no IRAM. */
#pragma once
#define IRAM_ATTR
#define NOINLINE_ATTR __attribute__((noinline))
