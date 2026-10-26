/* Registers a cap_ble_mitm_mirror_t as the peripheral role's GATT table through NimBLE's dynamic-service
 * extension (CONFIG_BT_NIMBLE_DYNAMIC_SERVICE, ble_gatts_add_dynamic_svcs): proves the table's shape can be built
 * at connect time instead of compiled in. Served values are placeholders, one byte, not yet wired to the real
 * peripheral's live reads/writes - that forwarding is the relay core's next increment, not this one. @req PLG-111
 */
#include "cap_ble_mitm_mirror.h"

#include "esp_log.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "os/os_mbuf.h"
#include "host/ble_uuid.h"

static const char *TAG = "cap.ble.mitm_mirror";

static ble_uuid_any_t s_service_uuid;
static ble_uuid_any_t s_characteristic_uuids[CAP_BLE_MITM_CHARACTERISTICS_MAX];
static uint16_t s_value_handles[CAP_BLE_MITM_CHARACTERISTICS_MAX];
static uint8_t s_values[CAP_BLE_MITM_CHARACTERISTICS_MAX][1];
static struct ble_gatt_chr_def s_characteristics[CAP_BLE_MITM_CHARACTERISTICS_MAX + 1];
static struct ble_gatt_svc_def s_services[2];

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

static int characteristic_access(uint16_t connection_handle, uint16_t attribute_handle,
                                  struct ble_gatt_access_ctxt *context, void *argument)
{
    (void) connection_handle, (void) attribute_handle;
    uint8_t *value = s_values[(size_t) argument];
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) return os_mbuf_append(context->om, value, 1);
    if (context->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t length = OS_MBUF_PKTLEN(context->om);
        return os_mbuf_copydata(context->om, 0, length < 1 ? length : 1, value);
    }
    return BLE_ATT_ERR_UNLIKELY;
}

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
