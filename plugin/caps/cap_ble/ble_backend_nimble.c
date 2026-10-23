/* cap_ble on the panel: NimBLE as an observer (sdkconfig.ble). The stack starts on the first scan, not at boot,
 * so an image that never scans never powers the radio for BLE; once up it stays up. A scan asked for before the
 * host has synced with its controller begins from the sync callback. @req PLG-109 */
#include <stdbool.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#include "ble_backend.h"
#include "cap_ble.h"

static const char *TAG = "cap.ble";

static portMUX_TYPE s_table_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_stack_lock = portMUX_INITIALIZER_UNLOCKED;   /* the three flags below */
static bool s_initialised, s_synced, s_pending;
static uint32_t s_pending_duration;

static int gap_event(struct ble_gap_event *event, void *argument)
{
    (void) argument;
    if (event->type == BLE_GAP_EVENT_DISC) {
        const struct ble_gap_disc_desc *found = &event->disc;
        cap_ble_report_t report = {.address_type = found->addr.type, .event_type = found->event_type,
                                   .rssi = found->rssi, .data = found->data, .length = found->length_data};
        memcpy(report.address, found->addr.val, sizeof report.address);
        cap_ble_backend_report(&report);
    } else if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        cap_ble_backend_ended(event->disc_complete.reason);
    }
    return 0;
}

/* Passive discovery for `duration_ms`; the stack's code (0 began). */
static int discover(uint32_t duration_ms)
{
    uint8_t own_address_type;
    int code = ble_hs_id_infer_auto(0, &own_address_type);
    const struct ble_gap_disc_params parameters = {.passive = 1, .filter_duplicates = 1};
    if (code == 0) code = ble_gap_disc(own_address_type, (int32_t) duration_ms, &parameters, gap_event, NULL);
    if (code == 0) cap_ble_backend_began();
    else ESP_LOGW(TAG, "discovery refused by the stack, code %d", code);
    return code;
}

static void on_sync(void)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_synced = true;
    bool pending = s_pending;
    s_pending = false;
    uint32_t duration = s_pending_duration;
    portEXIT_CRITICAL(&s_stack_lock);
    ESP_LOGI(TAG, "host synced with its controller");
    int code = pending ? discover(duration) : 0;
    if (code) cap_ble_backend_ended(code);
}

static void on_reset(int reason)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_synced = false;
    portEXIT_CRITICAL(&s_stack_lock);
    ESP_LOGW(TAG, "host reset, reason %d", reason);
    cap_ble_backend_ended(reason ? reason : CAP_BLE_ERR_STACK);   /* a scan in flight is lost with it */
}

static void host_task(void *argument)
{
    (void) argument;
    nimble_port_run();   /* returns only after nimble_port_stop(), which nothing calls */
    nimble_port_freertos_deinit();
}

static int32_t start(uint32_t duration_ms)
{
#ifdef CAP_BLE_EMULATOR
    (void) duration_ms;
    ESP_LOGW(TAG, "no BLE radio under QEMU: the controller is not modelled");
    return CAP_BLE_ERR_NO_RADIO;
#endif
    if (!s_initialised) {   /* cap_ble serialises starts: one is live at a time */
        esp_err_t made = nimble_port_init();
        if (made != ESP_OK) {
            ESP_LOGW(TAG, "the BLE stack would not start: %s", esp_err_to_name(made));
            return CAP_BLE_ERR_NO_RADIO;
        }
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.reset_cb = on_reset;
        s_initialised = true;
        s_pending = true;
        s_pending_duration = duration_ms;
        nimble_port_freertos_init(host_task);
        return 0;
    }
    portENTER_CRITICAL(&s_stack_lock);
    bool synced = s_synced;
    if (!synced) {
        s_pending = true;
        s_pending_duration = duration_ms;
    }
    portEXIT_CRITICAL(&s_stack_lock);
    return !synced || discover(duration_ms) == 0 ? 0 : CAP_BLE_ERR_STACK;
}

static void stop(void)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_pending = false;
    bool synced = s_synced;
    portEXIT_CRITICAL(&s_stack_lock);
    if (synced) ble_gap_disc_cancel();   /* BLE_HS_EALREADY when none runs: nothing to do */
}

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

static void *allocate(size_t bytes)
{
    void *table = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return table ? table : heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void lock(void) { portENTER_CRITICAL(&s_table_lock); }

static void unlock(void) { portEXIT_CRITICAL(&s_table_lock); }

const cap_ble_backend_t *cap_ble_platform(void)
{
    static const cap_ble_backend_t backend = {start, stop, now_ms, allocate, lock, unlock};
    return &backend;
}
