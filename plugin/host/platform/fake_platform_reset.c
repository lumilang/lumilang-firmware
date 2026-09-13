/* @req PLG-30
 * @req PLAB-16
 *
 * One call that puts every platform double back to refusing, plus the two
 * bindings small enough to have no file of their own.
 *
 * Weak, for the same reason plugin/host/fakes/fake_reset.c is: an OS build
 * that links some of these doubles and not others still links, and the ones
 * that are not in the image resolve to a no-op instead of dragging the whole
 * platform in behind them.
 */
#include <stdio.h>

#include "esp_system.h"
#include "freertos/task.h"
#include "platform.h"

#define WEAK __attribute__((weak))

WEAK void fake_nvs_reset(void)   {}
WEAK void fake_wifi_reset(void)  {}
WEAK void fake_httpd_reset(void) {}
WEAK void fake_ota_reset(void)   {}
WEAK void fake_time_reset(void)  {}
WEAK void fake_uart_reset(void)  {}

void fake_platform_reset_all(void)
{
    fake_nvs_reset();
    fake_wifi_reset();
    fake_httpd_reset();
    fake_ota_reset();
    fake_time_reset();
    fake_uart_reset();
}

/* ------------------------------------------------------------- esp_restart
 *
 * @mirrors components/esp_system/include/esp_system.h
 *   accept  esp_restart()  -> does not return to its caller
 *
 * The one property every caller was written against is that the code after it
 * does not run: panel_wifi.c stores credentials and restarts into them,
 * panel_ota.c installs and restarts into the new image, and panel_setup.c
 * restarts to pick up a configuration. A double that returned would run the
 * lines after the call, which on a device are unreachable.
 *
 * So it records the fact and ends the calling task. It does not re-enter
 * app_main(): a harness that did would be modelling a bootloader, and what
 * a restart leaves behind - which NVS keys survived it - is already
 * observable through fake_nvs_restart(). A restart from the thread driving
 * the harness has no task to end and returns, which is why the driver checks
 * fake_restart_count() rather than assuming it was never called.
 */
static int  s_restarts;
static char s_reason[64];

void esp_restart(void)
{
    s_restarts++;
    snprintf(s_reason, sizeof(s_reason), "%s", "the OS asked");
    vTaskDelete(NULL);              /* does not return, on a task */
}

int         fake_restart_count(void)  { return s_restarts; }
const char *fake_restart_reason(void) { return s_reason; }

/* ------------------------------------------------------ esp_get_free_heap_size
 *
 * @mirrors components/esp_system/include/esp_system.h
 *   accept  esp_get_free_heap_size()  -> a fixed constant
 *
 * PLG-60 wants a before/after delta around cap_wasm_open() so what a
 * wasm-hosted plugin's asyncified module costs is a number in the log
 * rather than an estimate. A host has no module linear memory to allocate,
 * so there is nothing real to take a delta of; a fixed constant is honest
 * about that and lets the diagnostic line that reads it link and run. A
 * figure anyone means to read is taken on the device or QEMU, never here.
 */
size_t esp_get_free_heap_size(void) { return 200000; }

/* ---------------------------------------------- cap_control's console notes
 *
 * On tiers 1 and 2 the leaf under cap_control is
 * plugin/host/core/host_console.c, which records notes instead of drawing
 * them. On this tier it is panel/main/net_console.c - the *real* console
 * strip, compiled unchanged, because the OS carries one and linking both
 * would mean two definitions of net_console_log() and a choice about which
 * console a note went to.
 *
 * So a note here lands on the panel, where it can be seen in the tree dump
 * and the PNG, and there is no recorder to read it back from. These four say
 * so rather than answering with an empty ring that would read as "no notes
 * were written". Weak, so a build that does link host_console.c gets that
 * one.
 */
WEAK int         fake_control_note_count(void)  { return -1; }
WEAK const char *fake_control_note_at(int i)    { (void) i; return NULL; }
WEAK const char *fake_control_last_note(void)   { return NULL; }
WEAK void        fake_control_forget_notes(void) {}
