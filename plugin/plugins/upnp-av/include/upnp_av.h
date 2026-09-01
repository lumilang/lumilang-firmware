#pragma once
/*
 * Capability `upnp.av`, published by the upnp-av plugin.
 *
 * A library here is a plugin like any other: it has a manifest, a directory
 * and the same entry points, and it happens to publish a capability instead
 * of a screen. Consumers ask for `upnp.av ^2.0` exactly the way they ask for
 * `ssdp ^1.0`, so there is one integration mechanism rather than a core one
 * and a plugin-to-plugin one. A second path is how this rots.
 *
 * What 2.0 changed, and why it is a major
 * ---------------------------------------
 * 1.x could send an action and could not read the answer, took the first
 * controlURL in a description as *the* control URL, and reported a SOAP fault
 * as success. Against a Sonos each of those is fatal: its description lists
 * sixteen services and the first is AlarmClock, every Get* action exists to
 * be read, and a fault arrives as HTTP 500 with a perfectly well-formed
 * envelope that a caller trusting ESP_OK would then scan for a value that is
 * not there. The reference captures in OWNER/reference-implementations
 * (sonos/fixtures) are what forced the shape below.
 *
 * Discovery is split into search and describe because the two have different
 * sources: SSDP gives a location, but so does a Sonos group topology, and a
 * remote that follows a group coordinator must be able to describe a device
 * it never searched for.
 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* How many services a consumer may ask a description for. Sonos needs four
 * (AVTransport, RenderingControl, ZoneGroupTopology, DeviceProperties); a
 * generic renderer needs two. Bounded because a device struct is something a
 * plugin holds statically and PLG-15 caps what a plugin may hold. */
#define UPNP_AV_MAX_SERVICES 6

typedef struct {
    char type[32];          /* short service name: "AVTransport" */
    char control[128];      /* its controlURL, made absolute */
} upnp_av_service_t;

typedef struct {
    char location[192];     /* the description URL this came from */
    char base[80];          /* scheme://host:port, for the device's relative URLs */
    char name[64];          /* friendlyName, for the panel to show */
    char udn[48];           /* UDN without the "uuid:" prefix */
    upnp_av_service_t svc[UPNP_AV_MAX_SERVICES];
    int  nsvc;
    bool found;
} upnp_av_device_t;

/* One SSDP round for search target `st`; the first responder's LOCATION lands
 * in `location`. ESP_ERR_NOT_FOUND when nothing answered in `timeout_ms`.
 * Rounds are short and repeatable on purpose: a speaker that is playing drops
 * a quarter of its SSDP replies, and the losses are independent per round. */
esp_err_t upnp_av_search(const char *st, int timeout_ms, char *location,
                         size_t cap);

/* Fetch `location` and read the device out of it, keeping the control URLs
 * of the services named in `services` (short names, NULL-terminated).
 * The description is held on the heap only for the duration of the call -
 * a Sonos description is 9.6 KB, which is not a thing to keep. ESP_ERR_NO_MEM
 * when that allocation fails, ESP_ERR_INVALID_SIZE when the description is
 * larger than this library will read, ESP_ERR_NOT_FOUND when none of the
 * wanted services is in it - in which case location, base, name and udn are
 * still filled and only `found` is false, so a consumer that knows a
 * product's fixed control URLs may complete the record itself. */
esp_err_t upnp_av_describe(const char *location, const char *const *services,
                           upnp_av_device_t *out);

/* Invoke `action` on one of the device's services. `args_xml` is the inner
 * body of the action element - the per-action difference between Play,
 * Pause and SetVolume. The reply body lands in `reply` (NULL and 0 when the
 * caller wants nothing back; a fault is still detected).
 *
 * A SOAP fault is ESP_ERR_INVALID_RESPONSE, never ESP_OK, and the UPnP
 * errorCode is written to `*upnp_error` when a pointer is given (402 invalid
 * args, 401 no such action, 701 transition not available - the codes a
 * Sonos actually sends). ESP_ERR_NOT_FOUND when the device has no such
 * service; ESP_ERR_INVALID_SIZE when the reply does not fit. */
esp_err_t upnp_av_action(const upnp_av_device_t *dev, const char *service,
                         const char *action, const char *args_xml,
                         char *reply, size_t cap, int *upnp_error);

/* Text of the first <tag>...</tag> in `xml`, truncated to fit. This is the
 * whole parser: every value a control point needs sits between a known pair
 * of tags, and a DOM would cost tens of kilobytes to do the same. */
bool upnp_av_tag(const char *xml, const char *tag, char *out, size_t cap);

/* Decode &lt; &gt; &amp; &quot; &apos; and &#NN; in place. Metadata arrives
 * as XML inside XML - a DIDL-Lite document escaped into a <TrackMetaData>
 * element - so a consumer unescapes once to get the document and once more
 * for each value it takes out of it. */
void upnp_av_unescape(char *s);

/* The address of this library's single shared state.
 *
 * Purely observability, and it is here because the sharing claim is worth
 * being able to check rather than assert: two plugins in one image print this
 * and the values are identical, because the linker gave them one copy. */
const void *upnp_av_shared(void);
