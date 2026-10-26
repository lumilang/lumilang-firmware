/* display-fleet#3255 PLG-111 proof: a hardcoded stand-in discovery through cap_ble_mitm_plan,
 * cap_ble_mitm_mirror_register and a relay session over connection 0 (no real link exists here) - proves the
 * dynamic-service and relay-glue paths compile, link and run without crashing on esp32s3, not that a real phone
 * or peripheral sees anything through them (no second BLE peer was reachable, same gap ble-mitm-spike left
 * open). Compiled only under CAP_BLE_MITM_MIRROR_PROOF. @req PLG-111 @req PLG-112 */
#include <inttypes.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_uuid.h"
#include "nimble/ble.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "cap_ble_mitm_mirror.h"
#include "cap_ble_mitm_relay.h"

static const char *TAG = "cap.ble.mitm_mirror_proof";
static const char s_device_name[] = "mitm-mirror-proof";
static cap_ble_mitm_relay_t s_relay;   /* attached by pointer (cap_ble_mitm_mirror_attach_relay): must outlive the task */
static bool s_phone_encrypted;         /* the phone's own bond, independent of the central-side one (PLG-112) */

static void start_advertising(void);

/* The phone-facing side of PLG-112's own floor: ble_hs_cfg (set once, ble_backend_nimble.c's on_sync) carries no
 * input or output capability, so the phone is paired Just Works or not at all - a phone whose own stack still
 * asks for a passkey or numeric comparison is dropped, never silently paired or left waiting on I/O that never
 * comes. This bond and the central-side one (cap_ble_security_start) share no key material; each pairs with
 * the panel on its own terms. */
static int gap_event(struct ble_gap_event *event, void *argument)
{
    (void) argument;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
    case BLE_GAP_EVENT_DISCONNECT:
        s_phone_encrypted = false;
        start_advertising();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        s_phone_encrypted = event->enc_change.status == 0;
        ESP_LOGI(TAG, "phone bond %s, code %d", s_phone_encrypted ? "established" : "failed",
                 event->enc_change.status);
        break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action != BLE_SM_IOACT_NONE) {
            ESP_LOGW(TAG, "phone wants a pairing method with no input or output here, action %d: ending the link",
                     event->passkey.params.action);
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    default: break;
    }
    return 0;
}

static void start_advertising(void)
{
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (const uint8_t *) s_device_name,
        .name_len = sizeof s_device_name - 1,
        .name_is_complete = 1,
    };
    int code = ble_gap_adv_set_fields(&fields);
    if (code) { ESP_LOGW(TAG, "adv fields refused, code %d", code); return; }
    uint8_t own_address_type;
    code = ble_hs_id_infer_auto(0, &own_address_type);
    struct ble_gap_adv_params parameters = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
    if (code == 0) code = ble_gap_adv_start(own_address_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    if (code) ESP_LOGW(TAG, "advertise refused, code %d", code);
}

/* The hardcoded stand-in for what cap_ble_services_read/cap_ble_characteristics_read would have returned from a
 * real central-side discovery (PLG-110): one granted service, two characteristics. */
static int32_t fake_discovered_plan(cap_ble_mitm_mirror_t *out)
{
    static const uint8_t SERVICE_UUID[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                             0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    static const uint8_t CHARACTERISTIC_UUID[16] = {0xf0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                                     0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    cap_ble_service_t services[1] = {{.granted = true}};
    services[0].uuid.length = 16;
    for (size_t byte = 0; byte < 16; byte++) services[0].uuid.bytes[byte] = SERVICE_UUID[byte];
    cap_ble_characteristic_t characteristics[2] = {
        {.service = 0, .properties = CAP_BLE_PROPERTY_READ | CAP_BLE_PROPERTY_WRITE | CAP_BLE_PROPERTY_NOTIFY},
        {.service = 0, .properties = CAP_BLE_PROPERTY_READ},
    };
    characteristics[0].uuid.length = characteristics[1].uuid.length = 16;
    for (size_t byte = 0; byte < 16; byte++) {
        characteristics[0].uuid.bytes[byte] = CHARACTERISTIC_UUID[byte];
        characteristics[1].uuid.bytes[byte] = CHARACTERISTIC_UUID[15 - byte];
    }
    return cap_ble_mitm_plan(services, 1, characteristics, 2, out);
}

static void proof_task(void *argument)
{
    (void) argument;
    while (!ble_hs_synced()) vTaskDelay(pdMS_TO_TICKS(200));
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(s_device_name);
    cap_ble_mitm_mirror_t plan;
    int32_t planned = fake_discovered_plan(&plan);
    if (planned) {
        ESP_LOGE(TAG, "the fake discovered table was refused, code %d", (int) planned);
    } else {
        int registered = cap_ble_mitm_mirror_register(&plan);
        if (registered) ESP_LOGE(TAG, "dynamic registration failed, code %d", registered);
        else {
            ESP_LOGI(TAG, "mirrored %u characteristic(s) via ble_gatts_add_dynamic_svcs", plan.characteristic_count);
            int32_t relay_started = cap_ble_mitm_relay_start(0, &plan, &s_relay);   /* no real connection 0 here */
            if (relay_started) ESP_LOGE(TAG, "relay session refused, code %" PRId32, relay_started);
            else {
                cap_ble_mitm_mirror_attach_relay(&s_relay);
                cap_ble_mitm_mirror_announce_updates();   /* proves the poll-and-announce path runs, nothing to poll here */
            }
            start_advertising();
        }
    }
    vTaskDelete(NULL);
}

/* Self-starting: nothing else calls this, so a constructor anchors it against --gc-sections (WHOLE_ARCHIVE,
 * CMakeLists.txt), the same reason ble_mitm_spike.c needed one. */
__attribute__((constructor)) static void start_automatically(void)
{
    xTaskCreate(proof_task, "ble_mitm_mirror_proof", 3072, NULL, tskIDLE_PRIORITY + 1, NULL);
}
