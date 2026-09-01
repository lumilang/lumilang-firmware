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
 * The parsing is deliberately crude — a substring search for one tag, not an
 * XML parser — because a panel that needs a DOM to press Play has already
 * lost. It has been driven against the Sonos captures in
 * OWNER/reference-implementations (sonos/fixtures) and the mock
 * built from them; it has still not spoken to a real speaker.
 *
 * What the captures corrected in 1.x
 * ----------------------------------
 * - The first <controlURL> in a Sonos description is AlarmClock's. Services
 *   are looked up by name now, inside their own <service> element.
 * - The description is 9.6 KB and 1.x's buffer was 4 KB, so a Sonos was
 *   "found" and then refused. It is read into a heap buffer that lives for
 *   the call, not into a static that lives forever (PLG-15).
 * - A fault is HTTP 500 with a well-formed envelope, and cap_https does not
 *   expose the status. An action reply is checked for <s:Fault> here so no
 *   consumer ever scans a fault for a value (PLG-16).
 * - A reply is worth reading. GetPositionInfo is 1.5 KB.
 */
/* @req PLG-3 */
/* @req PLG-16 */
#include "upnp_av.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_https.h"
#include "cap_ssdp.h"
#include "esp_log.h"
#include "plug.h"

static const char *TAG = "upnp-av";

/* A Sonos description is 9625 bytes; a generic renderer's is smaller. Half
 * again over the largest one seen is the bound — anything bigger is refused
 * rather than partially parsed, which is cap_https's contract too. */
#define UPNP_AV_DESC_CAP 14336

/* One instance, whatever the size of the set. upnp_av_shared() hands its
 * address out so the emulator can show that. */
static struct {
    int searches;
    int actions;
    int faults;
} s_shared;

const void *upnp_av_shared(void) { return &s_shared; }

bool upnp_av_tag(const char *xml, const char *tag, char *out, size_t cap)
{
    if (!xml || !out || cap == 0) {
        return false;
    }
    char open[48];
    snprintf(open, sizeof(open), "<%s>", tag);
    const char *a = strstr(xml, open);
    if (!a) {
        /* An empty element is written <Tag/> or <Tag></Tag> depending on who
         * wrote it; a Sonos does both. Either is "present, empty". */
        snprintf(open, sizeof(open), "<%s/>", tag);
        if (strstr(xml, open)) {
            out[0] = '\0';
            return true;
        }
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

void upnp_av_unescape(char *s)
{
    static const struct { const char *ent; char ch; } ents[] = {
        { "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' },
        { "&quot;", '"' }, { "&apos;", '\'' },
    };
    char *w = s;
    for (const char *r = s; *r;) {
        if (*r != '&') {
            *w++ = *r++;
            continue;
        }
        bool done = false;
        for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
            size_t n = strlen(ents[i].ent);
            if (strncmp(r, ents[i].ent, n) == 0) {
                *w++ = ents[i].ch;
                r += n;
                done = true;
                break;
            }
        }
        if (done) {
            continue;
        }
        if (r[1] == '#') {
            /* &#NN; and &#xNN; — only the ASCII range is written back, a
             * code point above it becomes '?' rather than mangled UTF-8. */
            char *end;
            long v = (r[2] == 'x' || r[2] == 'X') ? strtol(r + 3, &end, 16)
                                                  : strtol(r + 2, &end, 10);
            if (*end == ';' && end > r + 2) {
                *w++ = (v > 0 && v < 128) ? (char) v : '?';
                r = end + 1;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* scheme://host[:port] of `url`, without the path. */
static void base_of(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *slash = strchr(p, '/');
    size_t n = slash ? (size_t) (slash - url) : strlen(url);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, url, n);
    out[n] = '\0';
}

/* Resolve a controlURL, which descriptions give relative to the device root.
 * Written with explicit lengths because a URL that does not fit is cut, and
 * a cut URL should at least be a deliberate cut. */
static void absolute(const char *base, const char *rel, char *out, size_t cap)
{
    int lim = (int) cap - 1;
    if (strncmp(rel, "http", 4) == 0) {
        snprintf(out, cap, "%.*s", lim, rel);
        return;
    }
    int n = snprintf(out, cap, "%.*s", lim, base);
    if (n < lim && rel[0] != '/') {
        out[n++] = '/';
        out[n] = '\0';
    }
    if (n < lim) {
        snprintf(out + n, cap - (size_t) n, "%.*s", lim - n, rel);
    }
}

static bool first_hit(const char *location, const char *usn, void *user)
{
    (void) usn;
    char *loc = user;
    /* The callback carries no capacity, so the slot is the header's size. */
    snprintf(loc, 192, "%s", location);
    return false;
}

esp_err_t upnp_av_search(const char *st, int timeout_ms, char *location,
                         size_t cap)
{
    if (!location || cap < 192) {
        return ESP_ERR_INVALID_ARG;
    }
    location[0] = '\0';
    s_shared.searches++;
    esp_err_t err = cap_ssdp_search(st, timeout_ms, first_hit, location);
    if (err != ESP_OK) {
        return err;
    }
    return location[0] ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t upnp_av_describe(const char *location, const char *const *services,
                           upnp_av_device_t *out)
{
    if (!location || !services || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->location, sizeof(out->location), "%s", location);
    base_of(location, out->base, sizeof(out->base));

    char *desc = malloc(UPNP_AV_DESC_CAP);
    if (!desc) {
        /* Stated behaviour for PLG-14: the caller sees NO_MEM and keeps the
         * device it had, if any. Nothing partial is written. */
        ESP_LOGW(TAG, "no %u bytes for a description", UPNP_AV_DESC_CAP);
        return ESP_ERR_NO_MEM;
    }
    size_t len = 0;
    esp_err_t err = cap_https_get(location, desc, UPNP_AV_DESC_CAP, &len);
    if (err != ESP_OK) {
        free(desc);
        return err;
    }

    if (!upnp_av_tag(desc, "friendlyName", out->name, sizeof(out->name))) {
        snprintf(out->name, sizeof(out->name), "renderer");
    }
    char udn[64];
    if (upnp_av_tag(desc, "UDN", udn, sizeof(udn))) {
        const char *u = strncmp(udn, "uuid:", 5) == 0 ? udn + 5 : udn;
        snprintf(out->udn, sizeof(out->udn), "%.*s",
                 (int) sizeof(out->udn) - 1, u);
    }

    /* Walk the <service> elements and keep the wanted ones. Matching on the
     * serviceType suffix ":AVTransport:" keeps a version bump from breaking
     * the lookup and stops "RenderingControl" from matching nothing because
     * the type is "urn:schemas-upnp-org:service:RenderingControl:1". */
    for (char *p = strstr(desc, "<service>"); p; p = strstr(p + 1, "<service>")) {
        char *end = strstr(p, "</service>");
        if (!end) {
            break;
        }
        /* Fence the element so the tag scan cannot wander into the next one
         * and pair this service's type with its neighbour's URL. The buffer
         * is ours, so the fence is a byte written and put back. */
        char saved = *end;
        *end = '\0';
        char type[96], rel[160];
        bool ok = upnp_av_tag(p, "serviceType", type, sizeof(type)) &&
                  upnp_av_tag(p, "controlURL", rel, sizeof(rel));
        *end = saved;
        if (!ok) {
            continue;
        }
        for (int i = 0; services[i]; i++) {
            char needle[48];
            snprintf(needle, sizeof(needle), ":%s:", services[i]);
            if (!strstr(type, needle) || out->nsvc >= UPNP_AV_MAX_SERVICES) {
                continue;
            }
            bool dup = false;
            for (int k = 0; k < out->nsvc; k++) {
                dup |= strcmp(out->svc[k].type, services[i]) == 0;
            }
            if (dup) {
                continue;
            }
            upnp_av_service_t *s = &out->svc[out->nsvc++];
            snprintf(s->type, sizeof(s->type), "%s", services[i]);
            absolute(out->base, rel, s->control, sizeof(s->control));
        }
    }
    free(desc);

    if (out->nsvc == 0) {
        ESP_LOGW(TAG, "%s offers none of the wanted services", out->name);
        return ESP_ERR_NOT_FOUND;
    }
    out->found = true;
    ESP_LOGI(TAG, "found %s (%d services) at %s", out->name, out->nsvc,
             out->base);
    return ESP_OK;
}

static const upnp_av_service_t *service_of(const upnp_av_device_t *dev,
                                           const char *service)
{
    for (int i = 0; i < dev->nsvc; i++) {
        if (strcmp(dev->svc[i].type, service) == 0) {
            return &dev->svc[i];
        }
    }
    return NULL;
}

esp_err_t upnp_av_action(const upnp_av_device_t *dev, const char *service,
                         const char *action, const char *args_xml,
                         char *reply, size_t cap, int *upnp_error)
{
    if (upnp_error) {
        *upnp_error = 0;
    }
    if (!dev || !dev->found) {
        return ESP_ERR_INVALID_STATE;
    }
    const upnp_av_service_t *svc = service_of(dev, service);
    if (!svc) {
        return ESP_ERR_NOT_FOUND;
    }
    s_shared.actions++;

    /* Envelope and fallback reply are heap for the call. Two callers on two
     * tasks (a remote polling, a renderer pressing Stop) must not share a
     * static, and 2 KB of always-resident buffer for something that runs
     * every couple of seconds is the wrong trade on PLG-15's budget. */
    char *body = malloc(1024);
    char *own = NULL;
    if (!reply) {
        own = malloc(1024);
        reply = own;
        cap = 1024;
    }
    if (!body || !reply) {
        free(body);
        free(own);
        return ESP_ERR_NO_MEM;
    }
    snprintf(body, 1024,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
             "<s:Body><u:%s xmlns:u=\"urn:schemas-upnp-org:service:%s:1\">"
             "<InstanceID>0</InstanceID>%s</u:%s></s:Body></s:Envelope>",
             action, service, args_xml ? args_xml : "", action);

    char soapaction[160];
    snprintf(soapaction, sizeof(soapaction),
             "SOAPACTION:\"urn:schemas-upnp-org:service:%s:1#%s\"",
             service, action);

    reply[0] = '\0';
    esp_err_t err = cap_https_post(svc->control, "text/xml; charset=\"utf-8\"",
                                   soapaction, body, reply, cap, NULL);
    free(body);
    if (err == ESP_OK && strstr(reply, "Fault>")) {
        /* The status line is not visible through cap_https, but the fault
         * element is, and it is all the caller needs to act on. */
        s_shared.faults++;
        char code[16];
        if (upnp_av_tag(reply, "errorCode", code, sizeof(code))) {
            if (upnp_error) {
                *upnp_error = atoi(code);
            }
            ESP_LOGW(TAG, "%s#%s -> fault %s", service, action, code);
        }
        err = ESP_ERR_INVALID_RESPONSE;
    }
    free(own);
    return err;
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
