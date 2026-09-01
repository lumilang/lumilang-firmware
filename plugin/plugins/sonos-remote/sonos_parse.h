#pragma once
/*
 * What this plugin knows about Sonos that is not about the network.
 *
 * Each of these was found the hard way in the captures - a member that reports
 * its coordinator's UUID instead of a track, a room name that is not the
 * friendlyName, a description with no service list, art that is progressive
 * JPEG - and each of them is a decision about bytes, with no socket in it.
 * Splitting them out is PLG-20's ask made literal: plugin/test/test_sonos_parse.c
 * compiles this file with cc, against the captured fixtures, in milliseconds.
 *
 * Component-private: it sits next to the source rather than in include/,
 * because none of it is anybody else's business.
 */
#include <stdbool.h>
#include <stddef.h>

/* A grouped member reports "x-rincon:<coordinator UUID>" as its TrackURI and
 * nothing else (README finding 8). True, with the UUID, when that is what
 * this is. */
bool sonos_member_uuid(const char *track_uri, char *uuid, size_t cap);

/* Find a zone in an already-unescaped GetZoneGroupState body and give back
 * where to describe it and what to call it. Non-destructive: the topology may
 * be const, which the in-place version this replaced was not. */
bool sonos_topology_member(const char *topology, const char *uuid,
                           char *location, size_t lcap,
                           char *zone, size_t zcap);

/* Where a Sonos keeps a service, on every model since the ZP100. NULL for a
 * service this plugin does not use. */
const char *sonos_control_path(const char *service);

/* The room name. `attrs` is a GetZoneAttributes reply and `friendly` is the
 * description's friendlyName, which on a Sonos is an IP address and a model:
 * the fallback exists so a speaker that will not answer DeviceProperties is
 * still named something, and it is a fallback and not a source. True when the
 * name came from the attributes. */
bool sonos_zone_name(const char *attrs, const char *friendly,
                     char *out, size_t cap);

/* Now playing, from a TrackMetaData body. `didl` is unescaped in place - one
 * round, because the DIDL arrives escaped inside the reply that was already
 * unescaped once by the transport (README finding 5). `artist` comes back as
 * "artist - album", the one line this layout has for both. */
void sonos_now_playing(char *didl, char *title, size_t tcap,
                       char *artist, size_t acap, char *art, size_t artcap);

/* What the screen says about album art. The order is the point: the size
 * budget is enforced before anything is decoded (PLG-15), and only then is
 * the kind read off the SOF marker (DEV-9). Nothing is ever drawn - this
 * panel has no image node and no JPEG decoder - so what this produces is a
 * sentence, and the sentence has to be true. */
void sonos_art_line(bool over_budget, size_t budget,
                    const unsigned char *img, size_t len,
                    char *out, size_t cap);

/* Copy that cuts on a character boundary. A room name is "Guest room" and a
 * cut through the middle of the ä is two bytes of nonsense on the screen. */
void sonos_ucpy(char *out, size_t cap, const char *s);
