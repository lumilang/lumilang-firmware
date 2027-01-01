/* @req PROV-1 @req UI-210
 * The first screen of a boot: only a missing configuration or stored credentials differ; and when the boot screen
 * gives way to the panel's own screen, which starts show it at all, and what it says.
 *
 *     cc -Wall -Wextra -Werror -o test_boot_screen test_boot_screen.c ../main/boot_screen.c -I../main && ./test_boot_screen
 */
#include <stdio.h>
#include <string.h>

#include "boot_screen.h"

static int fails;

static void expect(bool configured, bool credentials, boot_screen_t want, const char *what)
{
    if (boot_screen_choose(configured, credentials) != want) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

static void on_start(power_wake_t wake, bool want, const char *what)
{
    if (boot_screen_on_start(wake) != want) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

static void holds(bool expected, uint32_t shown_ms, bool up, uint32_t up_ms, bool want, const char *what)
{
    if (boot_screen_holds(expected, shown_ms, up, up_ms) != want) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

static void says(uint32_t shown_ms, bool up, bool own, bool german, const char *want, const char *what)
{
    if (strcmp(boot_screen_status(shown_ms, up, own, german), want)) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

int main(void)
{
    says(0, false, false, false, "", "a start says nothing at first");
    says(BOOT_STATUS_AFTER_MS - 1, true, false, false, "", "nor while it is no longer than usual");
    says(BOOT_STATUS_AFTER_MS, false, false, false, "Joining Wi-Fi…", "a long join is named");
    says(BOOT_STATUS_AFTER_MS, true, false, false, "Connecting to Home Assistant…", "a long wait for the server is named");
    says(BOOT_STATUS_AFTER_MS, false, false, true, "Verbinde mit dem WLAN…", "the join in German");
    says(BOOT_STATUS_AFTER_MS, true, false, true, "Verbinde mit Home Assistant…", "the server in German");
    says(BOOT_STATUS_AFTER_MS, true, true, false, "Connecting to the MQTT server…", "a person's own server is not called Home Assistant");
    says(BOOT_STATUS_AFTER_MS, true, true, true, "Verbinde mit dem MQTT-Server…", "nor in German");
    on_start(POWER_WAKE_FIRST, true, "a cold start (power on, a reset, an update) shows the boot screen");
    on_start(POWER_WAKE_TIMER, false, "a timer wake from deep sleep keeps the last image");
    on_start(POWER_WAKE_KEY, false, "a button wake from deep sleep keeps the last image");
    holds(false, 0, false, 0, false, "no network to wait for gives way at once");
    holds(true, 0, false, 0, true, "a join holds it at first");
    holds(true, BOOT_JOIN_LIMIT_MS - 1, false, 0, true, "a join holds it up to its limit");
    holds(true, BOOT_JOIN_LIMIT_MS, false, 0, false, "a join past its limit gives way");
    holds(true, 40000, true, 0, true, "a network just up holds it, however long the join took");
    holds(true, 40000, true, BOOT_SERVER_LIMIT_MS - 1, true, "no server yet holds it up to the second limit");
    holds(true, 40000, true, BOOT_SERVER_LIMIT_MS, false, "no server past the second limit gives way");
    expect(false, false, BOOT_NEEDS_CONFIG, "no configuration waits for a setup line");
    expect(false, true, BOOT_NEEDS_CONFIG, "credentials do not stand in for a configuration");
    expect(true, true, BOOT_CONNECT, "credentials connect");
    expect(true, false, BOOT_OWN_SCREEN, "configured without credentials shows its own screen, not the picker");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
