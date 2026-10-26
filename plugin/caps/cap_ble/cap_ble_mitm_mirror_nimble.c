/* Registers a cap_ble_mitm_mirror_t as the peripheral role's GATT table through NimBLE's dynamic-service
 * extension (CONFIG_BT_NIMBLE_DYNAMIC_SERVICE, ble_gatts_add_dynamic_svcs), and wires its access callback to the
 * attached relay (cap_ble_mitm_relay.c): a read answers the relay's cache, a write forwards to the real
 * peripheral over the connection PLG-114 already granted. No relay attached: reads answer empty, writes are
 * refused - never a fabricated value. Every op that reaches the real peripheral or the phone is also appended
 * to the capture ring (cap_ble_mitm_capture.c, PLG-113). @req PLG-111 @req PLG-112 @req PLG-113 */
#include "cap_ble_mitm_mirror.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "os/os_mbuf.h"
#include "host/ble_uuid.h"

#include "cap_ble_mitm_relay.h"

static const char *TAG = "cap.ble.mitm_mirror";

static ble_uuid_any_t s_service_uuid;
static ble_uuid_any_t s_characteristic_uuids[CAP_BLE_MITM_CHARACTERISTICS_MAX];
static uint16_t s_value_handles[CAP_BLE_MITM_CHARACTERISTICS_MAX];
static struct ble_gatt_chr_def s_characteristics[CAP_BLE_MITM_CHARACTERISTICS_MAX + 1];
static struct ble_gatt_svc_def s_services[2];
static cap_ble_mitm_relay_t *s_relay;   /* the one active relay session; cap_ble_mitm_mirror_attach_relay() sets it */
static cap_ble_mitm_capture_t s_capture;   /* every op through this mirror, both directions; reset on each attach */

static uint32_t now_ms(void) { return (uint32_t) (esp_timer_get_time() / 1000); }

static uint32_t nimble_flags(uint8_t properties)
{
    uint32_t flags = 0;
    if (properties & CAP_BLE_PROPERTY_READ) flags |= BLE_GATT_CHR_F_READ;
    if (properties & CAP_BLE_PROPERTY_WRITE) flags |= BLE_GATT_CHR_F_WRITE;
    if (properties & CAP_BLE_PROPERTY_WRITE_NO_RESPONSE) flags |= BLE_GATT_CHR_F_WRITE_NO_RSP;
    if (properties & CAP_BLE_PROPERTY_NOTIFY) flags |= BLE_GATT_CHR_F_NOTIFY;
    if (properties & CAP_BLE_PROPERTY_INDICATE) flags |= BLE_GATT_CHR_F_INDICATE;
    return flags;
}

/* A read answers the relay's cache (the real peripheral's last known value); a write forwards to the real
 * peripheral and is refused, not acknowledged, when the relay refuses it (no attached relay, a bad mirror
 * index, or the real device's own answer - PAIRING or ENCRYPTION included, per PLG-112, never faked). */
static int characteristic_access(uint16_t connection_handle, uint16_t attribute_handle,
                                  struct ble_gatt_access_ctxt *context, void *argument)
{
    (void) connection_handle, (void) attribute_handle;
    uint8_t mirror_index = (uint8_t) (size_t) argument;
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t value[CAP_BLE_VALUE_MAX];
        int32_t length = s_relay ? cap_ble_mitm_relay_cached_value(s_relay, mirror_index, value, sizeof value) : 0;
        if (length > 0) cap_ble_mitm_capture_append(&s_capture, CAP_BLE_MITM_CAPTURE_PHONE_READ, mirror_index,
                                                    now_ms(), value, (size_t) length);
        return os_mbuf_append(context->om, value, length > 0 ? (uint16_t) length : 0);
    }
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t length = OS_MBUF_PKTLEN(context->om);
        uint8_t data[CAP_BLE_VALUE_MAX];
        uint16_t copy = length < sizeof data ? length : (uint16_t) sizeof data;
        if (!s_relay || os_mbuf_copydata(context->om, 0, copy, data)) return BLE_ATT_ERR_UNLIKELY;
        int32_t forwarded = cap_ble_mitm_relay_write(s_relay, mirror_index, data, copy, true, "cap_ble_mitm");
        if (forwarded > 0)
            cap_ble_mitm_capture_append(&s_capture, CAP_BLE_MITM_CAPTURE_PHONE_WRITE, mirror_index, now_ms(), data,
                                        copy);
        return forwarded > 0 ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

/* The one active relay session the access callback above forwards through; NULL detaches it (reads answer
 * empty, writes are refused) without unregistering the mirrored table itself. A new relay starts a fresh
 * capture; detaching keeps what was already captured, for a later export to still read. */
void cap_ble_mitm_mirror_attach_relay(cap_ble_mitm_relay_t *relay)
{
    s_relay = relay;
    if (relay) cap_ble_mitm_capture_reset(&s_capture);
}

/* Polls the attached relay for the real peripheral's notifications (cap_ble_mitm_relay_poll), announces each
 * updated characteristic to whichever phone is subscribed (ble_gatts_chr_updated reads the access callback's own
 * cache) and captures it; call periodically from the relay's own task. A no-op with no relay attached. */
void cap_ble_mitm_mirror_announce_updates(void)
{
    if (!s_relay) return;
    uint8_t indices[CAP_BLE_MITM_CHARACTERISTICS_MAX];   // namecheck: ok plural of index, missing from the wordlist
    int32_t updated = cap_ble_mitm_relay_poll(s_relay, indices, sizeof indices);
    for (int32_t index = 0; index < updated; index++) {
        uint8_t value[CAP_BLE_VALUE_MAX];
        int32_t length = cap_ble_mitm_relay_cached_value(s_relay, indices[index], value, sizeof value);
        if (length > 0)
            cap_ble_mitm_capture_append(&s_capture, CAP_BLE_MITM_CAPTURE_PERIPHERAL_NOTIFY, indices[index], now_ms(),
                                        value, (size_t) length);
        ble_gatts_chr_updated(s_value_handles[indices[index]]);
    }
}

const cap_ble_mitm_capture_t *cap_ble_mitm_mirror_capture(void) { return &s_capture; }

/* Builds and registers `plan`'s table; 0, or NimBLE's own refusal code (BLE_HS_ENOMEM, a malformed UUID, ...). The
 * tables above are static and sized to CAP_BLE_MITM_CHARACTERISTICS_MAX: plan->characteristic_count past that is
 * cap_ble_mitm_plan's own refusal, never reached here. */
int cap_ble_mitm_mirror_register(const cap_ble_mitm_mirror_t *plan)
{
    if (!plan || !plan->characteristic_count || plan->characteristic_count > CAP_BLE_MITM_CHARACTERISTICS_MAX)
        return -1;
    for (size_t index = 0; index < CAP_BLE_MITM_CHARACTERISTICS_MAX + 1; index++)
        s_characteristics[index] = (struct ble_gatt_chr_def) {0};   // namecheck: ok NimBLE's own struct tag
    int code = ble_uuid_init_from_buf(&s_service_uuid, plan->characteristics[0].service_uuid.bytes,
                                      plan->characteristics[0].service_uuid.length);
    for (size_t index = 0; !code && index < plan->characteristic_count; index++) {
        code = ble_uuid_init_from_buf(&s_characteristic_uuids[index], plan->characteristics[index].uuid.bytes,
                                      plan->characteristics[index].uuid.length);
        s_characteristics[index] = (struct ble_gatt_chr_def) {   // namecheck: ok NimBLE's own struct tag
            .uuid = &s_characteristic_uuids[index].u,
            .access_cb = characteristic_access,
            .arg = (void *) index,
            .val_handle = &s_value_handles[index],
            .flags = nimble_flags(plan->characteristics[index].properties),
        };
    }
    if (code) {
        ESP_LOGW(TAG, "mirror: a mirrored UUID was malformed, code %d", code);
        return code;
    }
    s_services[0] = (struct ble_gatt_svc_def) {   // namecheck: ok NimBLE's own struct tag
        .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_service_uuid.u, .characteristics = s_characteristics,
    };
    s_services[1] = (struct ble_gatt_svc_def) {0};   // namecheck: ok NimBLE's own struct tag
    code = ble_gatts_count_cfg(s_services);
    if (!code) code = ble_gatts_add_dynamic_svcs(s_services);
    if (code) ESP_LOGW(TAG, "mirror: dynamic service registration refused, code %d", code);
    return code;
}
