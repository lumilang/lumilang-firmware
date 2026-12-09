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

static void (*s_restart_hook)(void);

void fake_restart_on(void (*hook)(void)) { s_restart_hook = hook; }

void esp_restart(void)
{
    s_restarts++;
    snprintf(s_reason, sizeof(s_reason), "%s", "the OS asked");
    if (s_restart_hook) s_restart_hook();   /* a phone restarts its process: ending the task alone leaves a frozen panel */
    vTaskDelete(NULL);              /* does not return, on a task */
}

int         fake_restart_count(void)  { return s_restarts; }
const char *fake_restart_reason(void) { return s_reason; }

/* ------------------------------------------------------ esp_get_free_heap_size
 *
 * @mirrors components/esp_system/include/esp_system.h
 *   accept  esp_get_free_heap_size()  -> a fixed constant
 *
 * The host has no internal-RAM budget to spend from, so there is nothing
 * honest to subtract. A diagnostic read, changing nothing: the real figure
 * is `plugc.py ram`'s job (RAM-MEASURING.md), on the target it is about.
 * This is the strong definition; plugin/host/core/host_shim.c carries the
 * same answer marked `__attribute__((weak))` for tier 1/2, which never
 * links this file on its own - but compose_os() and android/mkapk.py link
 * both directories together, and only one of the two copies may be
 * non-weak or that link fails outright (found by CI, not by inspection).
 */
size_t esp_get_free_heap_size(void) { return 200000; }

/* ------------------------------------- what the control channel's HEALTH reads
 *
 * @mirrors components/esp_system/include/esp_system.h
 *   accept  esp_get_minimum_free_heap_size()  -> the same fixed constant
 *   accept  esp_reset_reason()                -> ESP_RST_POWERON
 *
 * Needed once the APK linked panel/main/ctrl_channel.c (DEV-17). A process
 * has no heap low-water mark and no reset cause worth inventing.
 */
size_t esp_get_minimum_free_heap_size(void) { return 200000; }
esp_reset_reason_t esp_reset_reason(void) { return ESP_RST_POWERON; }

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
