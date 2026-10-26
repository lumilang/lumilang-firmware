/* cap_ble on the panel: NimBLE as an observer and a GATT client (sdkconfig.ble). The stack starts on the first scan
 * or connect, not at boot, so an image that never uses BLE never powers the radio for it; once up it stays up. A scan
 * or connect asked for before the host has synced with its controller begins from the sync callback. On esp32p4 the
 * controller is the ESP32-C6's, bound over esp_hosted before the stack starts.
 * @req PLG-109 @req PLG-110 @req HW-189 */
#include <stdbool.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "nimble/ble.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#include "ble_backend.h"
#include "cap_ble.h"

#if CONFIG_ESP_HOSTED_HOST_FEAT_BT
#include "esp_hosted.h"
#include "esp_hosted_bt_host_stack.h"
#endif

static const char *TAG = "cap.ble";

typedef enum { PENDING_NONE, PENDING_SCAN, PENDING_LINK } pending_t;

static portMUX_TYPE s_table_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_stack_lock = portMUX_INITIALIZER_UNLOCKED;   /* everything below it */
static bool s_initialised, s_synced, s_attempting;
static pending_t s_pending;
static uint32_t s_pending_ms;                 /* the scan's duration, or the connect's timeout */
static bool s_pending_active;                 /* the scan sends scan requests */
static ble_addr_t s_pending_peer;
static uint16_t s_handle = BLE_HS_CONN_HANDLE_NONE;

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

/* Discovery for `duration_ms`, passive or sending scan requests; the stack's code (0 began). */
static int discover(uint32_t duration_ms, bool active)
{
    uint8_t own_address_type;
    int code = ble_hs_id_infer_auto(0, &own_address_type);
    const struct ble_gap_disc_params parameters = {.passive = !active, .filter_duplicates = 1};
    if (code == 0) code = ble_gap_disc(own_address_type, (int32_t) duration_ms, &parameters, gap_event, NULL);
    if (code == 0) cap_ble_backend_began();
    else ESP_LOGW(TAG, "discovery refused by the stack, code %d", code);
    return code;
}

/* The ATT error inside a NimBLE status, or 0. */
static uint8_t att_of(int status)
{
    return status > BLE_HS_ERR_ATT_BASE && status < BLE_HS_ERR_ATT_BASE + 0x100 ? (uint8_t) (status - BLE_HS_ERR_ATT_BASE) : 0;
}

/* Up to CAP_BLE_VALUE_MAX bytes of `chain` into `out`; the whole length. cap_ble.c reads no further than that. */
static size_t flatten(const struct os_mbuf *chain, uint8_t out[CAP_BLE_VALUE_MAX])
{
    size_t length = OS_MBUF_PKTLEN(chain);
    os_mbuf_copydata(chain, 0, (int) (length < CAP_BLE_VALUE_MAX ? length : CAP_BLE_VALUE_MAX), out);
    return length;
}

static void uuid_bytes(const ble_uuid_any_t *uuid, uint8_t out[16], size_t *length)
{
    if (uuid->u.type == BLE_UUID_TYPE_16) {
        out[0] = (uint8_t) uuid->u16.value;
        out[1] = (uint8_t) (uuid->u16.value >> 8);
        *length = 2;
    } else if (uuid->u.type == BLE_UUID_TYPE_32) {
        for (size_t byte = 0; byte < 4; byte++) out[byte] = (uint8_t) (uuid->u32.value >> (8 * byte));
        *length = 4;
    } else {
        memcpy(out, uuid->u128.value, 16);   /* NimBLE keeps it least significant byte first, as on air */
        *length = 16;
    }
}

static int link_event(struct ble_gap_event *event, void *argument)
{
    (void) argument;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        int status = event->connect.status;
        portENTER_CRITICAL(&s_stack_lock);
        s_attempting = false;
        if (status == 0) s_handle = event->connect.conn_handle;
        portEXIT_CRITICAL(&s_stack_lock);
        if (status) ESP_LOGW(TAG, "connect failed, code %d", status);
        cap_ble_backend_connected(status == BLE_HS_ETIMEOUT ? CAP_BLE_ERR_TIMEOUT : status,
                                  status ? 0 : ble_att_mtu(event->connect.conn_handle));
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
        int reason = event->disconnect.reason;
        portENTER_CRITICAL(&s_stack_lock);
        s_handle = BLE_HS_CONN_HANDLE_NONE;
        portEXIT_CRITICAL(&s_stack_lock);
        bool hci = reason >= BLE_HS_ERR_HCI_BASE && reason < BLE_HS_ERR_HCI_BASE + 0x100;
        ESP_LOGI(TAG, "link ended, reason 0x%x", reason);
        cap_ble_backend_disconnected(hci ? reason - BLE_HS_ERR_HCI_BASE : -1, reason);
        break;
    }
    case BLE_GAP_EVENT_MTU: cap_ble_backend_mtu(event->mtu.value); break;
    case BLE_GAP_EVENT_ENC_CHANGE: cap_ble_backend_security_changed(event->enc_change.status); break;
    /* Just Works only (sm_io_cap NO_IO, sm_mitm off, below): a peer whose own capability still asks for a
     * passkey or numeric comparison is dropped, not silently paired or stalled waiting on I/O this panel
     * has none of (PLG-112). */
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action != BLE_SM_IOACT_NONE) {
            ESP_LOGW(TAG, "peer wants a pairing method with no input or output here, action %d: ending the link",
                     event->passkey.params.action);
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint8_t value[CAP_BLE_VALUE_MAX];
        size_t length = flatten(event->notify_rx.om, value);
        cap_ble_backend_notification(event->notify_rx.attr_handle, value, length, event->notify_rx.indication);
        break;
    }
    default: break;
    }
    return 0;
}

/* Connect to the pending peer; the stack's code (0 began). */
static int link_now(void)
{
    uint8_t own_address_type;
    portENTER_CRITICAL(&s_stack_lock);
    ble_addr_t peer = s_pending_peer;
    uint32_t timeout = s_pending_ms;
    s_attempting = true;
    portEXIT_CRITICAL(&s_stack_lock);
    int code = ble_hs_id_infer_auto(0, &own_address_type);
    if (code == 0) code = ble_gap_connect(own_address_type, &peer, (int32_t) timeout, NULL, link_event, NULL);
    if (code) {
        portENTER_CRITICAL(&s_stack_lock);
        s_attempting = false;
        portEXIT_CRITICAL(&s_stack_lock);
        ESP_LOGW(TAG, "connect refused by the stack, code %d", code);
    }
    return code;
}

static void on_sync(void)
{
    /* Just Works only, this capability's own floor (PLG-112): no input or output capability, so NimBLE always
     * selects Just Works over legacy or secure-connections pairing rather than asking this panel for a passkey
     * it has no way to show or read; sm_mitm stays off because MITM protection needs exactly the I/O this has
     * none of. cap_ble_security_start() (PLG-111's relay) is the only caller that ever asks for pairing; a plain
     * client (PLG-110) still never does, so nothing here changes without it. */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    portENTER_CRITICAL(&s_stack_lock);
    s_synced = true;
    pending_t pending = s_pending;
    s_pending = PENDING_NONE;
    uint32_t duration = s_pending_ms;
    bool active = s_pending_active;
    portEXIT_CRITICAL(&s_stack_lock);
    ESP_LOGI(TAG, "host synced with its controller");
    if (pending == PENDING_SCAN) {
        int code = discover(duration, active);
        if (code) cap_ble_backend_ended(code);
    } else if (pending == PENDING_LINK) {
        int code = link_now();
        if (code) cap_ble_backend_connected(code, 0);
    }
}

static void on_reset(int reason)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_synced = s_attempting = false;
    s_handle = BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&s_stack_lock);
    ESP_LOGW(TAG, "host reset, reason %d", reason);
    int32_t code = reason ? reason : CAP_BLE_ERR_STACK;
    cap_ble_backend_ended(code);   /* a scan or a link in flight is lost with it */
    cap_ble_backend_disconnected(-1, code);
}

static void host_task(void *argument)
{
    (void) argument;
    nimble_port_run();   /* returns only after nimble_port_stop(), which nothing calls */
    nimble_port_freertos_deinit();
}

#if CONFIG_ESP_HOSTED_HOST_FEAT_BT
/* NimBLE bound to the C6's controller over esp_hosted's HCI pipe; ESP_OK when bound. @req HW-189 */
static esp_err_t hosted_controller(void)
{
    esp_hosted_coprocessor_fwver_t version;
    if (esp_hosted_get_coprocessor_fwversion(&version) != ESP_OK) {
        ESP_LOGW(TAG, "the coprocessor did not say its firmware version: no BLE through it");
        return ESP_FAIL;
    }
    /* A slave before 2.5.2 starts its controller at boot and has no request to start it: asking would time out. */
    uint32_t version_number = version.major1 << 16 | version.minor1 << 8 | version.patch1;
    esp_hosted_bt_host_stack_cfg_t setup = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    setup.bring_up_controller = version_number >= (2u << 16 | 5u << 8 | 2u);
    setup.controller_ready_timeout_ms = 100;   /* the C6 is long up by the first scan; this bounds the caller's wait */
    esp_err_t bound = esp_hosted_bt_host_stack_setup(&setup);
    ESP_LOGI(TAG, "coprocessor firmware %u.%u.%u, controller started %s: %s", (unsigned) version.major1,
             (unsigned) version.minor1, (unsigned) version.patch1, setup.bring_up_controller ? "on request" : "at its boot",
             esp_err_to_name(bound));
    return bound;
}
#endif

/* `pending` (its duration or timeout `milliseconds`) kept for the sync callback while the host is not synced, the
 * stack started the first time: true when the caller may act now; *refused NO_RADIO when the stack would not start. */
static bool stack_ready(pending_t pending, uint32_t milliseconds, int32_t *refused)
{
    *refused = 0;
#ifdef CAP_BLE_EMULATOR
    (void) pending, (void) milliseconds;
    ESP_LOGW(TAG, "no BLE radio under QEMU: the controller is not modelled");
    *refused = CAP_BLE_ERR_NO_RADIO;
    return false;
#endif
    if (!s_initialised) {   /* cap_ble serialises starts: one scan or connect is live at a time */
#if CONFIG_ESP_HOSTED_HOST_FEAT_BT
        if (hosted_controller() != ESP_OK) {
            *refused = CAP_BLE_ERR_NO_RADIO;
            return false;
        }
#endif
        esp_err_t made = nimble_port_init();
        if (made != ESP_OK) {
            ESP_LOGW(TAG, "the BLE stack would not start: %s", esp_err_to_name(made));
            *refused = CAP_BLE_ERR_NO_RADIO;
            return false;
        }
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.reset_cb = on_reset;
        s_initialised = true;
        s_pending = pending;
        s_pending_ms = milliseconds;
        nimble_port_freertos_init(host_task);
        return false;
    }
    portENTER_CRITICAL(&s_stack_lock);
    bool synced = s_synced;
    if (!synced) {
        s_pending = pending;
        s_pending_ms = milliseconds;
    }
    portEXIT_CRITICAL(&s_stack_lock);
    return synced;
}

static int32_t start(uint32_t duration_ms, bool active)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_pending_active = active;   /* on_sync reads it when the scan waits for the stack */
    portEXIT_CRITICAL(&s_stack_lock);
    int32_t refused;
    bool now = stack_ready(PENDING_SCAN, duration_ms, &refused);
    if (refused) return refused;
    return !now || discover(duration_ms, active) == 0 ? 0 : CAP_BLE_ERR_STACK;
}

static void stop(void)
{
    portENTER_CRITICAL(&s_stack_lock);
    if (s_pending == PENDING_SCAN) s_pending = PENDING_NONE;
    bool synced = s_synced;
    portEXIT_CRITICAL(&s_stack_lock);
    if (synced) ble_gap_disc_cancel();   /* BLE_HS_EALREADY when none runs: nothing to do */
}

static int32_t open_link(const uint8_t address[6], uint8_t address_type, uint32_t timeout_ms)
{
    portENTER_CRITICAL(&s_stack_lock);
    s_pending_peer.type = address_type;
    memcpy(s_pending_peer.val, address, 6);
    s_pending_ms = timeout_ms;   /* link_now() reads both, now or from on_sync */
    portEXIT_CRITICAL(&s_stack_lock);
    int32_t refused;
    bool now = stack_ready(PENDING_LINK, timeout_ms, &refused);
    if (refused) return refused;
    return !now || link_now() == 0 ? 0 : CAP_BLE_ERR_STACK;
}

static void close_link(void)
{
    portENTER_CRITICAL(&s_stack_lock);
    bool waiting = s_pending == PENDING_LINK, attempting = s_attempting;
    if (waiting) s_pending = PENDING_NONE;
    uint16_t handle = s_handle;
    portEXIT_CRITICAL(&s_stack_lock);
    if (waiting) cap_ble_backend_connected(CAP_BLE_ERR_STACK, 0);   /* never began: nothing will report it */
    else if (attempting) ble_gap_conn_cancel();
    else if (handle != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
}

static uint16_t link_handle(void)
{
    portENTER_CRITICAL(&s_stack_lock);
    uint16_t handle = s_handle;
    portEXIT_CRITICAL(&s_stack_lock);
    return handle;
}

/* A discovery callback's end: 0 when the procedure completed. */
static int32_t discovery_status(int status) { return status == BLE_HS_EDONE ? 0 : status; }

static int on_service(uint16_t connection, const struct ble_gatt_error *error, const struct ble_gatt_svc *service,
                      void *argument)
{
    (void) connection, (void) argument;
    uint8_t uuid[16];
    size_t length;
    if (error->status == 0) {
        uuid_bytes(&service->uuid, uuid, &length);
        cap_ble_backend_service(uuid, length, service->start_handle, service->end_handle);
    } else {
        cap_ble_backend_discovered(discovery_status(error->status));
    }
    return 0;
}

static int on_characteristic(uint16_t connection, const struct ble_gatt_error *error,
                             const struct ble_gatt_chr *characteristic, void *argument)
{
    (void) connection, (void) argument;
    uint8_t uuid[16];
    size_t length;
    if (error->status == 0) {
        uuid_bytes(&characteristic->uuid, uuid, &length);
        cap_ble_backend_characteristic(uuid, length, characteristic->val_handle, characteristic->properties);
    } else {
        cap_ble_backend_discovered(discovery_status(error->status));
    }
    return 0;
}

static int on_descriptor(uint16_t connection, const struct ble_gatt_error *error, uint16_t value_handle,
                         const struct ble_gatt_dsc *descriptor, void *argument)
{
    (void) connection, (void) value_handle, (void) argument;
    uint8_t uuid[16];
    size_t length;
    if (error->status == 0) {
        uuid_bytes(&descriptor->uuid, uuid, &length);
        cap_ble_backend_descriptor(uuid, length, descriptor->handle);
    } else {
        cap_ble_backend_discovered(discovery_status(error->status));
    }
    return 0;
}

static int on_read(uint16_t connection, const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
                   void *argument)
{
    (void) connection, (void) argument;
    if (error->status == 0 && attribute) {
        uint8_t value[CAP_BLE_VALUE_MAX];
        size_t length = flatten(attribute->om, value);
        cap_ble_backend_value(attribute->offset, value, length);
    } else if (error->status == BLE_HS_EDONE || error->status == BLE_HS_ATT_ERR(BLE_ATT_ERR_ATTR_NOT_LONG)) {
        cap_ble_backend_completed(0, 0);
    } else {
        cap_ble_backend_completed(error->status, att_of(error->status));
    }
    return 0;
}

static int on_write(uint16_t connection, const struct ble_gatt_error *error, struct ble_gatt_attr *attribute,
                    void *argument)
{
    (void) connection, (void) attribute, (void) argument;
    cap_ble_backend_completed(error->status, att_of(error->status));
    return 0;
}

static int32_t discover_services(void) { return ble_gattc_disc_all_svcs(link_handle(), on_service, NULL); }

static int32_t discover_characteristics(uint16_t start_handle, uint16_t end_handle)
{
    return ble_gattc_disc_all_chrs(link_handle(), start_handle, end_handle, on_characteristic, NULL);
}

static int32_t discover_descriptors(uint16_t start_handle, uint16_t end_handle)
{
    return ble_gattc_disc_all_dscs(link_handle(), start_handle, end_handle, on_descriptor, NULL);
}

static int32_t read_value(uint16_t handle) { return ble_gattc_read_long(link_handle(), handle, 0, on_read, NULL); }

static int32_t write_value(uint16_t handle, const uint8_t *data, size_t length, bool response)
{
    return response ? ble_gattc_write_flat(link_handle(), handle, data, (uint16_t) length, on_write, NULL)
                    : ble_gattc_write_no_rsp_flat(link_handle(), handle, data, (uint16_t) length);
}

static int32_t start_security(void) { return ble_gap_security_initiate(link_handle()); }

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
    static const cap_ble_backend_t backend = {start, stop, now_ms, allocate, lock, unlock, open_link, close_link,
                                              discover_services, discover_characteristics, discover_descriptors,
                                              read_value, write_value, start_security};
    return &backend;
}
