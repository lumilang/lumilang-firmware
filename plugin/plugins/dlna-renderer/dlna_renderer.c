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
 * Discovery is submitted, not run in init(): init() is on the boot path and a
 * search waits its whole timeout when nobody answers, which is the common
 * case on the bench and the first minute after a power cut at home.
 *
 * There is no task here (PLG-31). Both of the things this plugin does block -
 * a search waits 800 ms for a renderer that may not exist, and a SOAP action
 * is an HTTP round trip - so both are plug_submit()ed and neither is on the
 * UI thread. `stop` and `mute` used to be called straight out of event(),
 * which meant a tap froze the panel for the length of a round trip against a
 * renderer that had gone; that is the bug this shape removes rather than
 * documents.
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

static const char *const k_services[] = { "AVTransport", "RenderingControl",
                                          NULL };

/* The renderer this control is pointed at. Job-owned: every read and write of
 * it is inside a job, and the runtime runs one of those at a time, so the
 * exclusion is real rather than a convention. */
static upnp_av_device_t s_dev;

/* The one thing the UI task needs to know about it, taken in tick(). */
static bool s_found;

/* Published after every job, so that view() stops asking once a renderer has
 * answered and starts again if one is lost. One bool is the whole snapshot:
 * a plugin that publishes what the screen needs and no more is a plugin whose
 * handoff nobody has to think about. */
static void tell(void)
{
    bool found = s_dev.found;
    plug_publish(&found, sizeof(found));
}

static void search_job(void *arg)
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
    tell();
}

/* `arg` is the verb, which is a string literal from a closed vocabulary and so
 * outlives the job without being copied. */
static void action_job(void *arg)
{
    const char *verb = arg;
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
    tell();
}

static esp_err_t init(void)
{
    printf("@@USES {\"id\":\"dlna-renderer\",\"cap\":\"upnp.av\",\"shared\":\"%p\"}\n",
           upnp_av_shared());
    return ESP_OK;
}

static const char *view(void)
{
    if (!s_found) {
        /* Refused while a job is already in flight, which is what the
         * s_searching flag was doing by hand. */
        plug_submit(search_job, NULL);
    }
    return dlna_view_start;
}

/* The whole of this plugin's UI task time: take what a job left, if anything. */
static void tick(void)
{
    size_t n = 0;
    const bool *found = plug_take(&n);
    if (found && n == sizeof(*found)) {
        s_found = *found;
    }
}

static void event(const char *verb)
{
    ESP_LOGI(TAG, "%s", verb);
    if (strcmp(verb, "stop") && strcmp(verb, "mute")) {
        return;
    }
    /* Submitted rather than called: a SOAP action against a renderer that has
     * been unplugged waits out the HTTP timeout, and the panel has to keep
     * drawing through it. Refused while one is in flight, which drops the
     * second of two fast taps rather than queueing an action somebody has
     * stopped wanting. */
    if (!plug_submit(action_job, (void *) (strcmp(verb, "stop") ? "mute" : "stop"))) {
        ESP_LOGW(TAG, "%s dropped: the renderer is busy", verb);
    }
}

const plug_api_t dlna_renderer_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .tick  = tick,
};
