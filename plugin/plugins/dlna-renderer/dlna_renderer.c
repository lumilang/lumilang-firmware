/*
 * A generic DLNA renderer control.
 *
 * It exists in this tree to be the second consumer of `upnp.av`. Everything
 * expensive it needs — discovery, HTTP, TLS, the certificate bundle — is
 * already in any image that also carries sonos-remote, so the marginal cost of
 * adding this plugin to that image is roughly this file. plugin/DESIGN.md
 * measures exactly that rather than asserting it.
 *
 * It knows nothing about sonos-remote and cannot: it includes plug.h and
 * upnp_av.h, and a plugin reaching into another plugin's directory is what
 * plugin/test/test_boundaries.py is watching for.
 *
 * Discovery runs on a task, not in init(): init() is on the boot path and a
 * search waits its whole timeout when nobody answers, which is the common
 * case on the bench and the first minute after a power cut at home.
 *
 * Never run against a renderer.
 */
/* @req PLG-3 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "plug.h"
#include "upnp_av.h"

static const char *TAG = "dlna";

extern const char dlna_view_start[] asm("_binary_dlna_lumi_json_start");

static const char *const k_services[] = { "AVTransport", "RenderingControl",
                                          NULL };

static upnp_av_device_t s_dev;
static volatile bool s_searching;

static void search_task(void *arg)
{
    (void) arg;
    char location[192];
    esp_err_t err = upnp_av_search("urn:schemas-upnp-org:device:MediaRenderer:1",
                                   800, location, sizeof(location));
    if (err == ESP_OK) {
        err = upnp_av_describe(location, k_services, &s_dev);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no renderer yet (%s)", esp_err_to_name(err));
    }
    s_searching = false;
    vTaskDelete(NULL);
}

static esp_err_t init(void)
{
    printf("@@USES {\"id\":\"dlna-renderer\",\"cap\":\"upnp.av\",\"shared\":\"%p\"}\n",
           upnp_av_shared());
    return ESP_OK;
}

static const char *view(void)
{
    if (!s_dev.found && !s_searching) {
        s_searching = true;
        if (xTaskCreate(search_task, "dlna", 4096, NULL, 4, NULL) != pdPASS) {
            s_searching = false;
        }
    }
    return dlna_view_start;
}

static void event(const char *verb)
{
    ESP_LOGI(TAG, "%s", verb);
    esp_err_t err = ESP_OK;
    if (!strcmp(verb, "stop")) {
        err = upnp_av_action(&s_dev, "AVTransport", "Stop", NULL, NULL, 0, NULL);
    } else if (!strcmp(verb, "mute")) {
        err = upnp_av_action(&s_dev, "RenderingControl", "SetMute",
                             "<Channel>Master</Channel><DesiredMute>1</DesiredMute>",
                             NULL, 0, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: %s", verb, esp_err_to_name(err));
    }
}

const plug_api_t dlna_renderer_api = {
    .init  = init,
    .view  = view,
    .event = event,
};
