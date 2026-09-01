/*
 * The Sonos decisions that are only about bytes. See sonos_parse.h for what
 * each one is and which capture it came from.
 */
/* @req PLG-18 */
#include "sonos_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "upnp_av.h"

/* Where a Sonos keeps its services. The description lists them too, and the
 * library reads it when it does; but the reference mock's description carries
 * no service list at all, and a speaker whose description could not be parsed
 * is still a speaker whose URLs are known. Fixed paths are Sonos knowledge,
 * so they live here and not in the library. */
static const struct { const char *type, *path; } k_paths[] = {
    { "AVTransport",       "/MediaRenderer/AVTransport/Control" },
    { "RenderingControl",  "/MediaRenderer/RenderingControl/Control" },
    { "ZoneGroupTopology", "/ZoneGroupTopology/Control" },
    { "DeviceProperties",  "/DeviceProperties/Control" },
};

const char *sonos_control_path(const char *service)
{
    for (size_t i = 0; i < sizeof(k_paths) / sizeof(k_paths[0]); i++) {
        if (strcmp(k_paths[i].type, service) == 0) {
            return k_paths[i].path;
        }
    }
    return NULL;
}

void sonos_ucpy(char *out, size_t cap, const char *s)
{
    if (!out || cap == 0) {
        return;
    }
    size_t n = s ? strlen(s) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char) s[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    if (n) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
}

bool sonos_member_uuid(const char *track_uri, char *uuid, size_t cap)
{
    if (!track_uri || strncmp(track_uri, "x-rincon:", 9) != 0) {
        return false;
    }
    const char *u = track_uri + 9;
    if (!*u) {
        return false;
    }
    sonos_ucpy(uuid, cap, u);
    return true;
}

/* The value of `attr` in the element starting at `p`, or false. */
static bool attr_of(const char *p, const char *attr, char *out, size_t cap)
{
    char needle[32];
    snprintf(needle, sizeof(needle), "%s=\"", attr);
    const char *a = strstr(p, needle);
    if (!a) {
        return false;
    }
    a += strlen(needle);
    const char *b = strchr(a, '"');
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

bool sonos_topology_member(const char *topology, const char *uuid,
                           char *location, size_t lcap,
                           char *zone, size_t zcap)
{
    if (location && lcap) {
        location[0] = '\0';
    }
    if (zone && zcap) {
        zone[0] = '\0';
    }
    if (!topology || !uuid || !*uuid) {
        return false;
    }
    char needle[64];
    snprintf(needle, sizeof(needle), "UUID=\"%s\"", uuid);
    const char *m = strstr(topology, needle);
    if (!m) {
        return false;
    }
    /* Location and ZoneName are attributes of the same ZoneGroupMember
     * element, and the next member's UUID is where this one ends. Bounding
     * the search at it is what stops a member with no Location from taking
     * the next member's. */
    const char *end = strstr(m + 1, "UUID=\"");
    size_t span = end ? (size_t) (end - m) : strlen(m);
    char *slice = malloc(span + 1);
    if (!slice) {
        return false;
    }
    memcpy(slice, m, span);
    slice[span] = '\0';
    bool ok = attr_of(slice, "Location", location, lcap);
    if (ok && zone && zcap) {
        attr_of(slice, "ZoneName", zone, zcap);
    }
    free(slice);
    return ok;
}

bool sonos_zone_name(const char *attrs, const char *friendly,
                     char *out, size_t cap)
{
    char v[64];
    if (attrs && upnp_av_tag(attrs, "CurrentZoneName", v, sizeof(v)) && v[0]) {
        upnp_av_unescape(v);
        sonos_ucpy(out, cap, v);
        return true;
    }
    sonos_ucpy(out, cap, friendly ? friendly : "");
    return false;
}

void sonos_now_playing(char *didl, char *title, size_t tcap,
                       char *artist, size_t acap, char *art, size_t artcap)
{
    if (title && tcap) {
        title[0] = '\0';
    }
    if (artist && acap) {
        artist[0] = '\0';
    }
    if (art && artcap) {
        art[0] = '\0';
    }
    if (!didl || !didl[0]) {
        return;
    }
    upnp_av_unescape(didl);

    char v[64], creator[48] = "", album[48] = "";
    if (upnp_av_tag(didl, "dc:title", v, sizeof(v))) {
        upnp_av_unescape(v);
        sonos_ucpy(title, tcap, v);
    }
    if (upnp_av_tag(didl, "dc:creator", creator, sizeof(creator))) {
        upnp_av_unescape(creator);
    }
    if (upnp_av_tag(didl, "upnp:album", album, sizeof(album))) {
        upnp_av_unescape(album);
    }
    char line[110];
    snprintf(line, sizeof(line), "%s%s%s", creator,
             creator[0] && album[0] ? " - " : "", album);
    sonos_ucpy(artist, acap, line);
    /* Straight into the caller's buffer, not through v[]: a Spotify art URL
     * is 64 characters and a URL cut one character short fetches nothing. */
    if (art && artcap && upnp_av_tag(didl, "upnp:albumArtURI", art, artcap)) {
        upnp_av_unescape(art);
    }
}

void sonos_art_line(bool over_budget, size_t budget,
                    const unsigned char *img, size_t len,
                    char *out, size_t cap)
{
    if (over_budget) {
        /* First, and before a byte of it is looked at: a 40 KB progressive
         * cover is refused for its size, not for its kind, and saying the
         * wrong one of those sends somebody looking for a decoder. */
        snprintf(out, cap, "art over the %u KB budget, not fetched",
                 (unsigned) (budget / 1024));
        return;
    }
    if (!img || len < 4 || img[0] != 0xFF || img[1] != 0xD8) {
        snprintf(out, cap, "art is not a JPEG");
        return;
    }
    /* Walk the marker chain to the first SOF. C0/C1 are baseline and extended
     * sequential, which TJpgDec decodes; C2 is progressive, which it does not,
     * and which is what Sonos radio and /getaa serve. Everything else is
     * exotic enough to say we do not know it. */
    const char *kind = "JPEG of unknown kind, not drawn";
    for (size_t i = 2; i + 4 <= len && img[i] == 0xFF;) {
        unsigned char m = img[i + 1];
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0xC0 || m == 0xC1) {
            kind = "baseline JPEG, not drawn";
            break;
        }
        if (m == 0xC2) {
            kind = "progressive JPEG, no decoder";
            break;
        }
        if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        i += 2 + (((size_t) img[i + 2] << 8) | img[i + 3]);
    }
    snprintf(out, cap, "%s, %u B", kind, (unsigned) len);
}
