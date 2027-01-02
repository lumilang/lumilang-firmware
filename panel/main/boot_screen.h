#pragma once
/* @req PROV-1
 * Which screen a boot opens on: a pure rule, so panel/test/test_boot_screen.c asks every case. */
#include <stdbool.h>
#include <stdint.h>

#include "power_state.h"

typedef enum {
    BOOT_NEEDS_CONFIG,   /* nothing stored: the console waits for a setup line and drives nothing */
    BOOT_CONNECT,        /* credentials stored: the radio joins them behind the home app */
    BOOT_OWN_SCREEN,     /* configured, no credentials: works offline; the picker waits to be asked */
} boot_screen_t;

boot_screen_t boot_screen_choose(bool configured, bool have_credentials);

/* @req UI-210: the boot screen gives way to the panel's own screen when no network is expected, when the join outlasts
 * the first limit, or when the network is up and no server has answered within the second. */
#define BOOT_JOIN_LIMIT_MS 15000
#define BOOT_SERVER_LIMIT_MS 15000
/* @req UI-210: a start that goes well has its first screen by now; from here on the boot screen says what it waits for. */
#define BOOT_STATUS_AFTER_MS 5000

bool boot_screen_holds(bool network_expected, uint32_t shown_ms, bool network_up, uint32_t network_up_ms);
/* The boot screen's one line, "" while a start is no longer than usual. */
const char *boot_screen_status(uint32_t shown_ms, bool network_up, bool own_server, bool german);
/* @req UI-210: only a cold start (power on, a reset, an update) shows it; a wake from deep sleep keeps the glass's last image. */
bool boot_screen_on_start(power_wake_t wake);
