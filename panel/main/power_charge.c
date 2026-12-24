/* @req PWR-14 */
#include "power_charge.h"

void power_charge_add(power_charge_window_t *window, int charging, int external)
{
    if (window->samples && charging != window->charging && window->changes < UINT8_MAX) window->changes++;
    if (window->samples < UINT8_MAX) window->samples++;
    window->charging = (int8_t) charging;
    window->external = (int8_t) external;
}

power_charge_facts_t power_charge_facts(const power_charge_window_t *window, power_charge_facts_t before)
{
    if (!window->samples) return before;
    bool blinks = window->changes >= 2;
    return (power_charge_facts_t) { blinks ? 0 : window->charging, window->external, blinks ? 1 : before.fault < 0 ? -1 : 0 };
}
