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
 * Never run against a renderer.
 */
/* @req PLG-3 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "plug.h"
#include "upnp_av.h"

static const char *TAG = "dlna";

extern const char dlna_view_start[] asm("_binary_dlna_lumi_json_start");

static upnp_av_device_t s_dev;

static esp_err_t init(void)
{
    printf("@@USES {\"id\":\"dlna-renderer\",\"cap\":\"upnp.av\",\"shared\":\"%p\"}\n",
           upnp_av_shared());

    esp_err_t err = upnp_av_discover(&s_dev, 800);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no renderer yet (%s)", esp_err_to_name(err));
    }
    return ESP_OK;
}

static const char *view(void)
{
    return dlna_view_start;
}

static void event(const char *verb)
{
    ESP_LOGI(TAG, "%s", verb);
    if (!strcmp(verb, "stop")) {
        upnp_av_action(&s_dev, "AVTransport", "Stop", NULL);
    } else if (!strcmp(verb, "mute")) {
        upnp_av_action(&s_dev, "RenderingControl", "SetMute",
                       "<Channel>Master</Channel><DesiredMute>1</DesiredMute>");
    }
}

const plug_api_t dlna_renderer_api = {
    .init  = init,
    .view  = view,
    .event = event,
};
