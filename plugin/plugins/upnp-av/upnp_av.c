/*
 * upnp-av — the shared half of every "control the box in the living room"
 * plugin.
 *
 * Sonos and a generic DLNA renderer differ in what they put on screen and
 * which actions they send. They do not differ in how a renderer is found, how
 * its description is parsed, or how a SOAP envelope is shaped, and that is
 * several kilobytes plus everything it drags in — SSDP, an HTTP client, TLS,
 * the certificate bundle. Two plugins carrying their own copy of that is the
 * waste the user asked about; one component that both depend on is the fix,
 * and on a statically linked image the linker enforces it for free.
 *
 * Untested against real hardware. The envelope shape follows the UPnP AV
 * specification and the parsing is deliberately crude — a substring search for
 * one tag, not an XML parser — because a panel that needs a DOM to press Play
 * has already lost. Nothing here has spoken to a Sonos.
 */
/* @req PLG-3 */
#include "upnp_av.h"

#include <stdio.h>
#include <string.h>

#include "cap_https.h"
#include "cap_ssdp.h"
#include "esp_log.h"
#include "plug.h"

static const char *TAG = "upnp-av";

/* One instance, whatever the size of the set. upnp_av_shared() hands its
 * address out so the emulator can show that. */
static struct {
    int discoveries;
    int actions;
} s_shared;

const void *upnp_av_shared(void) { return &s_shared; }

/* Pull the text of the first <tag>...</tag> out of a description document. */
static bool tag_text(const char *xml, const char *tag, char *out, size_t cap)
{
    char open[48];
    snprintf(open, sizeof(open), "<%s>", tag);
    const char *a = strstr(xml, open);
    if (!a) {
        return false;
    }
    a += strlen(open);
    const char *b = strchr(a, '<');
    if (!b) {
        return false;
    }
    size_t n = (size_t) (b - a);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, a, n);
    out[n] = '\0';
    return true;
}

/* Resolve a controlURL, which descriptions give relative to the device root. */
static void absolute(const char *base, const char *rel, char *out, size_t cap)
{
    if (strncmp(rel, "http", 4) == 0) {
        snprintf(out, cap, "%s", rel);
        return;
    }
    const char *slash = strchr(base + 8, '/');
    size_t root = slash ? (size_t) (slash - base) : strlen(base);
    snprintf(out, cap, "%.*s%s%s", (int) root, base,
             rel[0] == '/' ? "" : "/", rel);
}

static bool first_hit(const char *location, const char *usn, void *user)
{
    (void) usn;
    upnp_av_device_t *d = user;
    snprintf(d->location, sizeof(d->location), "%s", location);
    d->found = true;
    return false;
}

esp_err_t upnp_av_discover(upnp_av_device_t *out, int timeout_ms)
{
    memset(out, 0, sizeof(*out));
    s_shared.discoveries++;

    esp_err_t err = cap_ssdp_search("urn:schemas-upnp-org:device:MediaRenderer:1",
                                    timeout_ms, first_hit, out);
    if (err != ESP_OK || !out->found) {
        return err == ESP_OK ? ESP_ERR_NOT_FOUND : err;
    }

    static char desc[4096];
    size_t len = 0;
    err = cap_https_get(out->location, desc, sizeof(desc), &len);
    if (err != ESP_OK) {
        return err;
    }
    if (!tag_text(desc, "friendlyName", out->name, sizeof(out->name))) {
        snprintf(out->name, sizeof(out->name), "renderer");
    }
    char rel[160];
    if (tag_text(desc, "controlURL", rel, sizeof(rel))) {
        absolute(out->location, rel, out->control, sizeof(out->control));
    }
    ESP_LOGI(TAG, "found %s at %s", out->name, out->control);
    return ESP_OK;
}

esp_err_t upnp_av_action(const upnp_av_device_t *dev, const char *service,
                         const char *action, const char *args_xml)
{
    if (!dev || !dev->found || !dev->control[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    s_shared.actions++;

    static char body[1024];
    snprintf(body, sizeof(body),
             "<?xml version=\"1.0\"?>"
             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
             "<s:Body><u:%s xmlns:u=\"urn:schemas-upnp-org:service:%s:1\">"
             "<InstanceID>0</InstanceID>%s</u:%s></s:Body></s:Envelope>",
             action, service, args_xml ? args_xml : "", action);

    char soapaction[160];
    snprintf(soapaction, sizeof(soapaction),
             "SOAPAction:\"urn:schemas-upnp-org:service:%s:1#%s\"",
             service, action);

    static char reply[1024];
    return cap_https_post(dev->control, "text/xml; charset=\"utf-8\"",
                          soapaction, body, reply, sizeof(reply), NULL);
}

/* ---- the plugin side -------------------------------------------------- */

static esp_err_t init(void)
{
    printf("@@LIB {\"id\":\"upnp-av\",\"shared\":\"%p\"}\n", upnp_av_shared());
    return ESP_OK;
}

const plug_api_t upnp_av_api = {
    .init = init,
};
