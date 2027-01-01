/* @req PROV-1 @req UI-210 */
#include "boot_screen.h"

boot_screen_t boot_screen_choose(bool configured, bool have_credentials)
{
    if (!configured) {
        return BOOT_NEEDS_CONFIG;
    }
    return have_credentials ? BOOT_CONNECT : BOOT_OWN_SCREEN;
}

bool boot_screen_holds(bool network_expected, uint32_t shown_ms, bool network_up, uint32_t network_up_ms)
{
    if (!network_expected) return false;
    return network_up ? network_up_ms < BOOT_SERVER_LIMIT_MS : shown_ms < BOOT_JOIN_LIMIT_MS;
}

const char *boot_screen_status(uint32_t shown_ms, bool network_up, bool own_server, bool german)
{
    if (shown_ms < BOOT_STATUS_AFTER_MS) return "";
    if (network_up && own_server) return german ? "Verbinde mit dem MQTT-Server…" : "Connecting to the MQTT server…";
    if (network_up) return german ? "Verbinde mit Home Assistant…" : "Connecting to Home Assistant…";
    return german ? "Verbinde mit dem WLAN…" : "Joining Wi-Fi…";
}

bool boot_screen_on_start(power_wake_t wake)
{
    return wake == POWER_WAKE_FIRST;
}
