/* @req PLG-18
 *
 * What the Sonos remote decides about bytes, asked on a host in milliseconds against the same code the firmware links:
 * which UUID a member reports, which name is the room, whether a reply is a fault, whether an image could be drawn.
 * Run by host_tests.sh. Expected values are read out of plugin/host/fixtures/sonos-remote (or the copy argv[1]
 * names), never written here, so no value of a household is in this file and a re-redacted copy passes too.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sonos_parse.h"
#include "upnp_av_text.h"

static int fails, checks;
static const char *fixture_directory = "../host/fixtures/sonos-remote";

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void eq(const char *got, const char *want, const char *what)
{
    checks++;
    if (strcmp(got, want) != 0) {
        fails++;
        printf("  FAIL  %s\n        expected \"%s\"\n        got      \"%s\"\n",
               what, want, got);
    }
}

/* A capture, whole, in a buffer the caller may write through - the parsers
 * unescape in place, because the firmware does too. */
static char *fixture(const char *name, size_t *len)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", fixture_directory, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("  FAIL  cannot open %s\n", path);
        fails++;
        checks++;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t) n + 1);
    size_t got = fread(buf, 1, (size_t) n, f);
    fclose(f);
    buf[got] = '\0';
    if (len) {
        *len = got;
    }
    return buf;
}

/* The text between two markers of a capture; a marker that is not there is a failure, never an empty expectation. */
static void between(const char *text, const char *open, const char *close, char *out, size_t cap)
{
    const char *from = text ? strstr(text, open) : NULL;
    const char *to = from ? strstr(from + strlen(open), close) : NULL;
    out[0] = '\0';
    if (!to || to == from + strlen(open) || (size_t) (to - from) - strlen(open) >= cap) {
        printf("  FAIL  the capture has no usable value after %s\n", open);
        fails++;
        checks++;
        return;
    }
    snprintf(out, cap, "%.*s", (int) (to - from - strlen(open)), from + strlen(open));
}

/* One value out of a capture file, read before any parser unescapes the buffer in place. */
static void recorded(const char *name, const char *open, const char *close, char *out, size_t cap)
{
    char *text = fixture(name, NULL);
    between(text, open, close, out, cap);
    free(text);
}

/* ---- finding 5: the metadata is DIDL escaped inside the reply ---------- */

static void now_playing(void)
{
    char *reply = fixture("AVTransport.GetPositionInfo.xml", NULL);
    if (!reply) {
        return;
    }
    char want_title[28], creator[48], album[48], want_art[192], line[110];
    between(reply, "&lt;dc:title&gt;", "&lt;", want_title, sizeof(want_title));
    between(reply, "&lt;dc:creator&gt;", "&lt;", creator, sizeof(creator));
    between(reply, "&lt;upnp:album&gt;", "&lt;", album, sizeof(album));
    between(reply, "&lt;upnp:albumArtURI&gt;", "&lt;", want_art, sizeof(want_art));
    snprintf(line, sizeof(line), "%s - %s", creator, album);

    char meta[1024], again[1024];
    ok(upnp_av_tag(reply, "TrackMetaData", meta, sizeof(meta)),
       "the reply carries TrackMetaData");
    ok(strstr(meta, "&lt;DIDL-Lite") != NULL,
       "and it arrives escaped, not as markup - which is why one unescape "
       "happens inside sonos_now_playing and not two");
    memcpy(again, meta, sizeof(again));

    char title[28], artist[64], art[192];
    sonos_now_playing(meta, title, sizeof(title), artist, sizeof(artist),
                      art, sizeof(art));
    eq(title, want_title, "the title comes out of the DIDL");
    eq(artist, line, "artist and album share one line");
    eq(art, want_art, "and the album art URI is kept whole");
    free(reply);

    char narrow[24], cut_line[24];
    ok(strlen(line) >= sizeof(narrow), "the recorded line is long enough to be cut");
    snprintf(cut_line, sizeof(cut_line), "%.*s", (int) sizeof(cut_line) - 1, line);
    sonos_now_playing(again, title, sizeof(title), narrow, sizeof(narrow),
                      art, sizeof(art));
    eq(narrow, cut_line, "and the line is cut to what fits");

    /* A track with no album must not show a dangling separator, and a stream
     * with neither must not show a line at all. */
    char didl[256];
    snprintf(didl, sizeof(didl),
             "<DIDL-Lite><item><dc:title>Radio Paradise</dc:title>"
             "<dc:creator>Somebody</dc:creator></item></DIDL-Lite>");
    sonos_now_playing(didl, title, sizeof(title), artist, sizeof(artist),
                      art, sizeof(art));
    eq(artist, "Somebody", "an artist with no album has no separator");
    eq(art, "", "and no art URI is not an empty-looking URI");

    snprintf(didl, sizeof(didl), "<DIDL-Lite><item></item></DIDL-Lite>");
    sonos_now_playing(didl, title, sizeof(title), artist, sizeof(artist),
                      art, sizeof(art));
    eq(title, "", "a track with no title says nothing here");
    eq(artist, "", "and nothing there");

    /* The DIDL is escaped inside the reply and its fields are escaped inside
     * the DIDL - the capture's own <res> carries "sid=9&amp;flags=0" once the
     * outer round is undone. So an ampersand in a title arrives written three
     * times over, and it takes both rounds to put it back. This is the
     * "double-escaped DIDL" the README calls finding 5, and getting it wrong
     * in either direction shows a person markup instead of a song. */
    snprintf(didl, sizeof(didl),
             "<DIDL-Lite><item><dc:title>Simon &amp;amp; Garfunkel</dc:title>"
             "</item></DIDL-Lite>");
    sonos_now_playing(didl, title, sizeof(title), artist, sizeof(artist),
                      art, sizeof(art));
    eq(title, "Simon & Garfunkel",
       "both rounds, and an ampersand ends up an ampersand");
}

/* ---- findings 8 and 9: a member reports its coordinator --------------- */

/* The index-th ZoneGroupMember of the unescaped topology, read by hand as the oracle for the parser. */
static void member(const char *state, int index, char *uuid, char *location, char *zone, size_t cap)
{
    const char *element = strstr(state, "<ZoneGroupMember ");
    for (int skipped = 0; element && skipped < index; skipped++) {
        element = strstr(element + 1, "<ZoneGroupMember ");
    }
    between(element, " UUID=\"", "\"", uuid, cap);
    between(element, " Location=\"", "\"", location, cap);
    between(element, " ZoneName=\"", "\"", zone, cap);
}

static void grouping(void)
{
    char speaker[48], group_uri[64], connect_uri[96];
    recorded("device_description.xml", "<UDN>uuid:", "</UDN>", speaker, sizeof(speaker));
    recorded("AVTransport.GetMediaInfo.xml", "<CurrentURI>", "</CurrentURI>", connect_uri, sizeof(connect_uri));
    snprintf(group_uri, sizeof(group_uri), "x-rincon:%s", speaker);

    char uuid[48];
    ok(sonos_member_uuid(group_uri, uuid, sizeof(uuid)),
       "a member's TrackURI is recognised");
    eq(uuid, speaker, "and the coordinator's UUID read off");

    /* The capture's standalone URI is a Spotify Connect URI that also
     * contains a RINCON - the prefix is the test, not the substring. */
    ok(strstr(connect_uri, speaker) != NULL &&
       !sonos_member_uuid(connect_uri, uuid, sizeof(uuid)),
       "a Spotify Connect URI is not a group membership, though it carries a "
       "RINCON of its own");
    ok(!sonos_member_uuid("", uuid, sizeof(uuid)), "an empty URI is not one");
    ok(!sonos_member_uuid("x-rincon:", uuid, sizeof(uuid)),
       "and neither is the prefix with nothing after it");

    char *reply = fixture("ZoneGroupTopology.GetZoneGroupState.xml", NULL);
    if (!reply) {
        return;
    }
    char state[8192];
    ok(upnp_av_tag(reply, "ZoneGroupState", state, sizeof(state)),
       "the topology arrives inside ZoneGroupState");
    upnp_av_unescape(state);

    char location[192], zone[64], want_uuid[192], want_location[192], want_zone[192];
    member(state, 1, want_uuid, want_location, want_zone, sizeof(want_uuid));
    ok(sonos_topology_member(state, want_uuid, location, sizeof(location), zone,
                             sizeof(zone)),
       "a member is found in the captured topology");
    eq(location, want_location, "with the location to describe it by");
    eq(zone, want_zone, "and the name to put on screen");

    member(state, 3, want_uuid, want_location, want_zone, sizeof(want_uuid));
    ok(sonos_topology_member(state, want_uuid, location, sizeof(location), zone,
                             sizeof(zone)),
       "another member, to show the first was not the only one that parses");
    ok(strchr(want_zone, '\xc3') != NULL, "the recorded room name is not ASCII");
    eq(zone, want_zone, "and a non-ASCII room name comes through whole");

    ok(!sonos_topology_member(state, "RINCON_NOTHERE00000001400", location,
                              sizeof(location), zone, sizeof(zone)),
       "a UUID that is not in the topology is not found");
    eq(location, "", "and nothing is left in the caller's buffer to act on");
    free(reply);

    /* A member with no Location must not borrow the next member's: the walk
     * is bounded by where the next member starts. */
    const char *two =
        "<ZoneGroupMember UUID=\"RINCON_A\" ZoneName=\"Bad\"/>"
        "<ZoneGroupMember UUID=\"RINCON_B\" Location=\"http://h/d.xml\" "
        "ZoneName=\"Good\"/>";
    ok(!sonos_topology_member(two, "RINCON_A", location, sizeof(location), zone,
                              sizeof(zone)),
       "a member with no Location does not take the next member's");
    ok(sonos_topology_member(two, "RINCON_B", location, sizeof(location), zone,
                             sizeof(zone)) && !strcmp(zone, "Good"),
       "and the one that has one is still found");
}

/* ---- the room name is in DeviceProperties, not the description -------- */

static void room_name(void)
{
    char *attrs = fixture("DeviceProperties.GetZoneAttributes.xml", NULL);
    char *desc = fixture("device_description.xml", NULL);
    if (!attrs || !desc) {
        free(attrs);
        free(desc);
        return;
    }
    char want_friendly[64], want_room[32], speaker[48], cut_friendly[32];
    between(desc, "<friendlyName>", "</friendlyName>", want_friendly, sizeof(want_friendly));
    between(desc, "<UDN>uuid:", "</UDN>", speaker, sizeof(speaker));
    between(attrs, "<CurrentZoneName>", "</CurrentZoneName>", want_room, sizeof(want_room));
    snprintf(cut_friendly, sizeof(cut_friendly), "%.*s", (int) sizeof(cut_friendly) - 1, want_friendly);

    char friendly[64] = "";
    ok(upnp_av_tag(desc, "friendlyName", friendly, sizeof(friendly)),
       "the description does carry a friendlyName");
    eq(friendly, want_friendly, "and it comes out whole");
    ok(strstr(friendly, speaker) != NULL && !strstr(friendly, want_room),
       "and it is an address, a model and a UUID, which is not a room");

    char zone[32];
    ok(sonos_zone_name(attrs, friendly, zone, sizeof(zone)),
       "GetZoneAttributes is where the room comes from");
    eq(zone, want_room, "and it is the name a person gave the room");

    /* Handed the description instead - which is what a caller that confused
     * the two would do - it must not find a name in it. */
    ok(!sonos_zone_name(desc, friendly, zone, sizeof(zone)),
       "a description is not a source of room names");
    eq(zone, cut_friendly,
       "the fallback is the friendlyName, cut to the buffer, and it is a "
       "fallback: false says where it came from");

    ok(!sonos_zone_name(NULL, "Speaker", zone, sizeof(zone)),
       "a speaker that would not answer still gets a name");
    eq(zone, "Speaker", "the one from the description");
    free(attrs);
    free(desc);
}

/* ---- a fault is a 500 with a well-formed envelope --------------------- */

static void faults(void)
{
    char *fault = fixture("fault.SetVolume.xml", NULL);
    char *good = fixture("RenderingControl.GetVolume.xml", NULL);
    if (!fault || !good) {
        free(fault);
        free(good);
        return;
    }
    int code = -1;
    ok(uav_fault_code(fault, &code), "the captured fault is recognised");
    ok(code == 402, "and carries UPnP 402, the code the screen names");

    code = -1;
    ok(!uav_fault_code(good, &code), "an ordinary reply is not a fault");
    ok(code == 0, "and leaves no code behind for a caller to believe");

    /* Not every fault carries an errorCode; one that does not is still a
     * fault, and the caller must not read the previous call's code. */
    code = -1;
    ok(uav_fault_code("<s:Body><s:Fault><faultstring>UPnPError"
                      "</faultstring></s:Fault></s:Body>", &code),
       "a fault with no errorCode is still a fault");
    ok(code == 0, "with no code rather than a stale one");

    char volume[16];
    ok(upnp_av_tag(good, "CurrentVolume", volume, sizeof(volume)) &&
       atoi(volume) == 23, "and the good reply still reads as 23");
    free(fault);
    free(good);
}

/* ---- the art nobody draws --------------------------------------------- */

static void art(void)
{
    size_t len = 0;
    char *base = fixture("art_baseline.jpg", &len);
    char line[64], want[64];
    if (base) {
        sonos_art_line(false, 4096, (const unsigned char *) base, len,
                       line, sizeof(line));
        snprintf(want, sizeof(want), "baseline JPEG, not drawn, %zu B", len);
        eq(line, want,
           "a baseline cover is named, with its size, and not drawn");
        free(base);
    }

    char *prog = fixture("art_progressive.head.jpg", &len);
    if (prog) {
        sonos_art_line(false, 4096, (const unsigned char *) prog, len,
                       line, sizeof(line));
        snprintf(want, sizeof(want), "progressive JPEG, no decoder, %zu B", len);
        eq(line, want,
           "a progressive cover says why it is not drawn (DEV-9): the panel "
           "has no decoder for it, and that is a fact about the panel");

        /* The order matters. A whole progressive cover is some 40 KB, so cap_https
         * refuses it before a marker is ever read; saying "progressive" there
         * would send somebody looking for a decoder that would not have
         * helped. */
        sonos_art_line(true, 4096, (const unsigned char *) prog, len,
                       line, sizeof(line));
        eq(line, "art over the 4 KB budget, not fetched",
           "the budget is enforced first, and named first (PLG-15)");
        free(prog);
    }

    const unsigned char png[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    sonos_art_line(false, 4096, png, sizeof(png), line, sizeof(line));
    eq(line, "art is not a JPEG", "anything else is said plainly");

    const unsigned char stub[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x02 };
    sonos_art_line(false, 4096, stub, sizeof(stub), line, sizeof(line));
    eq(line, "JPEG of unknown kind, not drawn, 6 B",
       "a JPEG whose SOF never arrives is not guessed at");
}

/* ---- the small things that cost a screen ------------------------------ */

static void plumbing(void)
{
    eq(sonos_control_path("AVTransport"), "/MediaRenderer/AVTransport/Control",
       "the fixed Sonos control path is what a description-less speaker gets");
    ok(sonos_control_path("ZoneGroupTopology") != NULL,
       "the topology has one too");
    ok(sonos_control_path("AlarmClock") == NULL,
       "and a service this plugin does not use has none, rather than a guess");

    /* The ä is bytes 6 and 7, so a cut at 6 would land inside it. */
    char cut[7];
    sonos_ucpy(cut, sizeof(cut), "abcdeäfg");
    eq(cut, "abcde", "a name is cut on a character, not in the middle of one");
    ok(strlen(cut) == 5, "which can mean one byte fewer than there was room for");

    char exact[6];
    sonos_ucpy(exact, sizeof(exact), "abcde");
    eq(exact, "abcde", "a name that just fits is not cut");

    /* An empty element is "present, empty" - a Sonos writes both forms. */
    char v[16];
    ok(upnp_av_tag("<a><Empty/></a>", "Empty", v, sizeof(v)) && v[0] == '\0',
       "<Tag/> is present and empty");
    ok(upnp_av_tag("<a><Empty></Empty></a>", "Empty", v, sizeof(v)) &&
       v[0] == '\0', "and so is <Tag></Tag>");
    ok(!upnp_av_tag("<a><Other>x</Other></a>", "Empty", v, sizeof(v)),
       "an absent tag is absent");

    char ent[64];
    snprintf(ent, sizeof(ent), "a &amp; b &lt;c&gt; &#65; &#x42; &quot;d&quot;");
    upnp_av_unescape(ent);
    eq(ent, "a & b <c> A B \"d\"", "the entities a Sonos actually sends");

    char high[32];
    snprintf(high, sizeof(high), "x &#9731; y");
    upnp_av_unescape(high);
    eq(high, "x ? y",
       "a code point above ASCII becomes one visible ? rather than half a "
       "UTF-8 sequence");
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        fixture_directory = argv[1];
    }
    now_playing();
    grouping();
    room_name();
    faults();
    art();
    plumbing();
    printf("sonos parse: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
