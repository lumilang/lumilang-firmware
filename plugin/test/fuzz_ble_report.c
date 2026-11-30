/* @req SEC-2 @req PLG-109. Any advertisements from the air, through cap_ble.c's scan: input is a run of
 * address, kind, length and that many bytes. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cap_ble.h"
#include "fakes.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    fake_ble_reset();
    cap_ble_scan_request_t request = {.duration_ms = 30000, .min_rssi = -127, .mode = CAP_BLE_SCAN_ACTIVE};
    int32_t scan = cap_ble_scan_start(&request, "fuzz");
    for (size_t at = 0; at + 3 <= size;) {
        uint8_t address[6] = {(uint8_t) (data[at] & 3), 1, 2, 3, 4, 5};
        uint8_t kind = data[at + 1] % 5;
        size_t length = data[at + 2];
        at += 3;
        length = length < size - at ? length : size - at;
        uint8_t *advertisement = malloc(length ? length : 1);
        memcpy(advertisement, data + at, length);
        fake_ble_hear(address, 0, kind, -40, advertisement, length);
        cap_ble_advert_t advert;
        cap_ble_advert_parse(advertisement, length, &advert);
        free(advertisement);
        at += length;
    }
    cap_ble_device_t devices[8];
    uint32_t next = 0;
    int32_t count = cap_ble_scan_read(scan, 0, devices, 8, &next);
    for (int32_t index = 0; index < count; index++) {
        char *json = malloc(CAP_BLE_DEVICE_JSON_MAX);
        if (cap_ble_device_json(&devices[index], json, CAP_BLE_DEVICE_JSON_MAX) < 0) {
            abort();   /* the bound holds every device */
        }
        free(json);
    }
    cap_ble_scan_stop(scan, "fuzz");
    fake_ble_end(0);
    return 0;
}
