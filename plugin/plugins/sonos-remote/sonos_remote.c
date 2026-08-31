/*
 * A Sonos remote.
 *
 * The plugin is the part that is genuinely about Sonos: a screen with three
 * transport keys and a volume slider, and a mapping from the verbs that screen
 * emits to AVTransport actions. Discovery, the HTTP client, the SOAP envelope
 * and the TLS underneath it are not about Sonos at all, so none of them are
 * here — they arrive as the `upnp.av` capability, which the manifest asks for
 * by name and version and the composer resolves before this ever compiles.
 *
 * The four entry points below are the entire contract with the core. This file
 * includes plug.h and the header of the one capability it declared, and
 * nothing else; plugin/test/test_boundaries.py fails the build if that stops
 * being true.
 *
 * Never run against a Sonos. Under QEMU discovery fails immediately because
 * the emulated ESP32-C3 has no network interface, and the panel says so.
 */
/* @req PLG-2 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "plug.h"
#include "upnp_av.h"

static const char *TAG = "sonos";

extern const char sonos_view_start[] asm("_binary_sonos_lumi_json_start");

static upnp_av_device_t s_dev;

static esp_err_t init(void)
{
    /* Print the shared library's state address: two plugins in one image print
     * the same value, which is the runtime half of the sharing claim. */
    printf("@@USES {\"id\":\"sonos-remote\",\"cap\":\"upnp.av\",\"shared\":\"%p\"}\n",
           upnp_av_shared());

    esp_err_t err = upnp_av_discover(&s_dev, 800);
    if (err != ESP_OK) {
        /* Not a failure of the plugin: an empty network is a normal state for
         * a panel on a wall, and the screen already says "no renderer found". */
        ESP_LOGW(TAG, "no renderer yet (%s)", esp_err_to_name(err));
    }
    return ESP_OK;
}

static const char *view(void)
{
    return sonos_view_start;
}

static void event(const char *verb)
{
    ESP_LOGI(TAG, "%s", verb);
    if (!strcmp(verb, "play")) {
        upnp_av_action(&s_dev, "AVTransport", "Play", "<Speed>1</Speed>");
    } else if (!strcmp(verb, "next")) {
        upnp_av_action(&s_dev, "AVTransport", "Next", NULL);
    } else if (!strcmp(verb, "prev")) {
        upnp_av_action(&s_dev, "AVTransport", "Previous", NULL);
    }
}

const plug_api_t sonos_remote_api = {
    .init  = init,
    .view  = view,
    .event = event,
};
