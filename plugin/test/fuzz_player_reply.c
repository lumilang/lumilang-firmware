/* @req SEC-2. Any bytes as a UPnP or Sonos device's description and answers, through upnp_av*.c and sonos_parse.c. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cap_https.h"
#include "cap_ssdp.h"
#include "esp_log.h"
#include "sonos_parse.h"
#include "upnp_av.h"
#include "upnp_av_text.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;
static const uint8_t *s_data;
static size_t s_size;

static esp_err_t answer(char *buffer, size_t capacity, size_t *length)
{
    if (s_size >= capacity) {
        buffer[0] = '\0';
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(buffer, s_data, s_size);
    buffer[s_size] = '\0';
    if (length) *length = s_size;
    return ESP_OK;
}

esp_err_t cap_https_get(const char *url, char *buffer, size_t capacity, size_t *length)
{
    (void) url;
    return answer(buffer, capacity, length);
}

esp_err_t cap_https_post(const char *url, const char *content_type, const char *extra_header, const char *body,
                         char *buffer, size_t capacity, size_t *length)
{
    (void) url, (void) content_type, (void) extra_header, (void) body;
    return answer(buffer, capacity, length);
}

esp_err_t cap_ssdp_search(const char *target, int timeout_ms, cap_ssdp_hit_t callback, void *user)
{
    (void) target, (void) timeout_ms, (void) callback, (void) user;
    return ESP_ERR_NOT_FOUND;
}

const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    s_data = data;
    s_size = size;
    static const char *const services[] = {"AVTransport", "RenderingControl", "ZoneGroupTopology", "DeviceProperties", NULL};
    upnp_av_device_t device;
    upnp_av_describe("http://192.168.1.2:1400/xml/device_description.xml", services, &device);
    device.found = true;
    char *reply = malloc(2048);
    int code = 0;
    upnp_av_action(&device, "AVTransport", "GetPositionInfo", NULL, reply, 2048, &code);
    free(reply);

    char *text = strndup((const char *) data, size);
    char value[64], tiny[2], location[192], zone[64], title[28], artist[64], art[192], name[32], line[64], uuid[48];
    upnp_av_tag(text, "TrackURI", value, sizeof value);
    upnp_av_tag(text, "TrackURI", tiny, sizeof tiny);
    uav_base_of(text, value, sizeof value);
    uav_absolute(text, text, location, sizeof location);
    uav_absolute("http://host", text, tiny, sizeof tiny);
    sonos_member_uuid(text, uuid, sizeof uuid);
    sonos_topology_member(text, "RINCON_1", location, sizeof location, zone, sizeof zone);
    sonos_zone_name(text, text, name, sizeof name);
    sonos_art_line(false, 4096, data, size, line, sizeof line);
    sonos_now_playing(text, title, sizeof title, artist, sizeof artist, art, sizeof art);
    free(text);
    return 0;
}
