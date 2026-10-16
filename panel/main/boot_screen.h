#pragma once
/* @req PROV-1
 * Which screen a boot opens on: a pure rule, so panel/test/test_boot_screen.c asks every case. */
#include <stdbool.h>

typedef enum {
    BOOT_NEEDS_CONFIG,   /* nothing stored: the console waits for a setup line and drives nothing */
    BOOT_CONNECT,        /* credentials stored: the radio joins them behind the lock screen */
    BOOT_OWN_SCREEN,     /* configured, no credentials: works offline; the picker waits to be asked */
} boot_screen_t;

boot_screen_t boot_screen_choose(bool configured, bool have_credentials);
