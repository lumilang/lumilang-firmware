#pragma once
/* @req PLG-30
 *
 * The parts of a scenario that are the same whichever driver is running it.
 *
 * There are two mains on this tier now - host_os.c boots the OS once and
 * photographs it, host_scenario.c boots it and then uses it - and exactly one
 * board description between them. A second copy of that pin map would be a
 * second answer to what a provisioned board is, and the first time the two
 * disagreed the difference would show up as a scenario that behaves one way
 * under one driver and another way under the other, which is the hardest kind
 * of difference to see.
 */
#include <stdint.h>

/* A board the probe has measured, written straight into the store.
 *
 * Every key is one panel_config.c reads, and they are written from here rather
 * than through panel_config_store() on purpose: a scenario that had to go
 * through the OS's own writer could only ever describe boards that writer can
 * produce, and the interesting cases - a namespace with no `id`, an rgb map
 * with no pixel clock, a width of zero - are exactly the ones it cannot.
 */
void host_os_store_board(int32_t w, int32_t h, const char *id);

/* How much of LVGL's own pool is in use, as a percentage.
 *
 * Not the host's heap: CONFIG_LV_MEM_SIZE_KILOBYTES comes out of the target's
 * sdkconfig through plugin/host/lvconf.py, so LVGL here allocates from a pool
 * of exactly the size it has on the panel, and a screen that does not fit
 * there does not fit there either.
 */
int32_t host_os_lv_used_pct(void);
