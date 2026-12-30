/* @req PLG-121
 * xml_stream.c over the recorded Sonos replies (plugin/host/fixtures/sonos-remote, redacted), fed whole and split at
 * every byte; XPath's steps, attributes, namespaces, repeated elements, truncation, malformed documents and refused paths.
 * test_xml_xpath.py holds the same reader to libxml2's XPath.
 * Build: plugin/test/host_tests.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xml_stream.h"

#define E(name) "/*[local-name()='" name "']"
#define BODY E("Envelope") E("Body")
#define ITEM E("DIDL-Lite") E("item")

static int checks, fails;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

typedef struct { char values[8][160]; bool truncated[8]; int count[8]; } seen_t;

static void on_value(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    seen_t *seen = context;
    snprintf(seen->values[path_index], sizeof seen->values[path_index], "%.*s", (int) length, data);
    seen->truncated[path_index] = truncated;
    seen->count[path_index]++;
}

static char *fixture(const char *name, size_t *length)
{
    char path[256];
    snprintf(path, sizeof path, "../host/fixtures/sonos-remote/%s", name);
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    static char text[16384];
    *length = fread(text, 1, sizeof text, file);
    fclose(file);
    return text;
}

/* Parses `text` with `paths`, in pieces of `piece` bytes; false when the document is refused. */
static bool run(const char *text, size_t length, const char *const paths[], size_t count, size_t piece, char *scratch,
                size_t cap, seen_t *seen)
{
    memset(seen, 0, sizeof *seen);
    xml_stream_t *stream = xml_stream_open(paths, count, scratch, cap, on_value, seen);
    if (!stream) return false;
    bool good = true;
    for (size_t at = 0; at < length && good; at += piece) good = xml_stream_feed(stream, text + at, length - at < piece ? length - at : piece);
    good = good && xml_stream_end(stream);
    xml_stream_close(stream);
    return good;
}

static char s_scratch[160];
static seen_t s_seen;

static void replies(void)
{
    size_t length;
    static const char *const TRANSPORT[] = {BODY E("GetTransportInfoResponse") "/CurrentTransportState", "/*/*/*/CurrentTransportState"};
    char *text = fixture("AVTransport.GetTransportInfo.xml", &length);
    for (size_t piece = 1; piece <= length; piece = piece < 8 ? piece + 1 : piece * 3) {
        ok(run(text, length, TRANSPORT, 2, piece, s_scratch, sizeof s_scratch, &s_seen) && !strcmp(s_seen.values[0], "PLAYING")
               && !strcmp(s_seen.values[1], "PLAYING") && s_seen.count[0] == 1,
           "a reply split into any pieces gives its value");
    }
    static const char *const ZONE[] = {BODY E("GetZoneAttributesResponse") "/CurrentZoneName", BODY "/*/CurrentIcon"};
    text = fixture("DeviceProperties.GetZoneAttributes.xml", &length);
    ok(run(text, length, ZONE, 2, 7, s_scratch, sizeof s_scratch, &s_seen) && !strcmp(s_seen.values[0], "Z\xc3\xb6ne 1")
           && s_seen.count[1] == 1 && !strcmp(s_seen.values[1], ""), "UTF-8 passes; `*` is any element; an empty element is an empty value");
    static const char *const SERVICES[] = {E("root") E("device") E("serviceList") E("service") E("controlURL")};
    text = fixture("device_description.xml", &length);
    ok(run(text, length, SERVICES, 1, 64, s_scratch, sizeof s_scratch, &s_seen) && s_seen.count[0] >= 2, "a repeated element answers once per element");
    static const char *const FAULT[] = {BODY E("Fault") "/detail" E("UPnPError") E("errorCode")};
    text = fixture("fault.SetVolume.xml", &length);
    ok(run(text, length, FAULT, 1, 11, s_scratch, sizeof s_scratch, &s_seen) && !strcmp(s_seen.values[0], "402"), "a SOAP fault's error code");
}

/* The DIDL-Lite a Sonos escapes inside TrackMetaData: one stream unescapes it, a second reads it. */
static void metadata_inside(void)
{
    size_t length;
    static const char *const POSITION[] = {BODY E("GetPositionInfoResponse") "/TrackMetaData"};
    static char metadata[4096];
    char *text = fixture("AVTransport.GetPositionInfo.xml", &length);
    ok(run(text, length, POSITION, 1, 5, metadata, sizeof metadata, &s_seen), "the DIDL-Lite carrying reply parses");
    char *close_tag = strstr(metadata, "</DIDL-Lite>");   /* on_value kept 160 bytes; the whole value is in its scratch */
    size_t metadata_length = close_tag ? (size_t) (close_tag - metadata) + strlen("</DIDL-Lite>") : 0;
    ok(metadata_length > 0, "the escaped DIDL-Lite comes out as XML text");
    static const char *const DIDL[] = {ITEM E("title"), ITEM E("creator"), ITEM E("album"), ITEM E("res") "/@duration"};
    ok(run(metadata, metadata_length, DIDL, 4, 3, s_scratch, sizeof s_scratch, &s_seen) && !strcmp(s_seen.values[0], "A Test Track")
           && !strcmp(s_seen.values[1], "Test Artist") && !strcmp(s_seen.values[2], "Test Album (Deluxe Version)")
           && !strcmp(s_seen.values[3], "0:04:26"), "the DIDL-Lite inside parses: title, creator, album and an attribute");
}

static void bounds(void)
{
    static const char *const LONG[] = {"/a"};
    char small[4];
    ok(run("<a>longer</a>", 13, LONG, 1, 2, small, sizeof small, &s_seen) && s_seen.truncated[0] && !strncmp(s_seen.values[0], "long", 4),
       "a value past the scratch is its first bytes, flagged truncated");
    static const char *const NESTED[] = {"/a", "/a/b"};
    ok(run("<a>x<b>y</b>z</a>", 17, NESTED, 2, 1, s_scratch, sizeof s_scratch, &s_seen) && !strcmp(s_seen.values[0], "xyz")
           && !strcmp(s_seen.values[1], "y") && !s_seen.truncated[0], "an element's value holds its descendants' text");
    ok(run("<a>x<b>yyyy</b>z</a>", 20, NESTED, 2, 3, small, sizeof small, &s_seen) && s_seen.truncated[0] && s_seen.truncated[1]
           && !strcmp(s_seen.values[0], "xyyy") && !strcmp(s_seen.values[1], "yyy"), "nested wanted elements share the scratch");
    static const char *const REFERENCES[] = {"/r/x", "/r/y"};
    static const char ENTITIES[] = "<r><x>&lt;&#228;&#x1F600;&amp;</x><y><![CDATA[<&>]]></y></r>";
    ok(run(ENTITIES, strlen(ENTITIES), REFERENCES, 2, 1, s_scratch, sizeof s_scratch, &s_seen)
           && !strcmp(s_seen.values[0], "<\xc3\xa4\xf0\x9f\x98\x80&") && !strcmp(s_seen.values[1], "<&>"),
       "entities, character references and CDATA resolve");
}

static void namespaces(void)
{
    static const char *const SPACED[] = {"/r/x", E("r") E("x"), "/r/x/@i"};
    static const char IN_ONE[] = "<r><x i='1' xmlns='u'>a</x><x i='2'>b</x><p:x i='3' xmlns:p='u'>c</p:x></r>";
    ok(run(IN_ONE, strlen(IN_ONE), SPACED, 3, 1, s_scratch, sizeof s_scratch, &s_seen) && s_seen.count[0] == 1 && s_seen.count[1] == 3
           && s_seen.count[2] == 1 && !strcmp(s_seen.values[0], "b") && !strcmp(s_seen.values[2], "2"),
       "a plain name is an element in no namespace, also when its xmlns comes after the attribute");
}

static void refusals(void)
{
    static const char *const REFUSED[][2] = {
        {"no-slash", "starts with /"}, {"/a//b", "'//'"}, {"/@x", "last step"}, {"/a/@x/b", "last step"}, {"/a/^/b", "XPath writes *"},
        {"/a/", "ends in a name"}, {"/a/..", "'..'"}, {"/a/b[1]", "predicates"}, {"/a/text()", "functions"}, {"/a|/b", "unions"},
        {"/child::a", "axes"}, {"/s:Envelope", "prefixed names"}, {"/a/@*", "last step"}, {"/a b", "a step is"}, {"/1a", "a step is"},
        {"/a\xc2\xa0", "non-ASCII"}, {"/\xc3\x97", "non-ASCII"}, {"/a/@\xc3\xa9", "non-ASCII"},
    };
    for (size_t index = 0; index < sizeof REFUSED / sizeof REFUSED[0]; index++) {
        const char *why = xml_stream_path_refusal(REFUSED[index][0]);
        ok(why && strstr(why, REFUSED[index][1]) && !xml_stream_open(REFUSED[index], 1, s_scratch, sizeof s_scratch, on_value, &s_seen),
           REFUSED[index][0]);
    }
    static const char *const ROOT[] = {"/r"};
    static const char *const BAD[] = {"<r><a></b></r>", "<r>&nbsp;</r>", "<r>", "<r a=1/>", "text"};
    for (size_t index = 0; index < 5; index++)
        ok(!run(BAD[index], strlen(BAD[index]), ROOT, 1, 1, s_scratch, sizeof s_scratch, &s_seen), "a malformed document is refused");
    char deep[200] = "";
    for (int level = 0; level < 17; level++) strcat(deep, "<a>");
    ok(!run(deep, strlen(deep), ROOT, 1, 5, s_scratch, sizeof s_scratch, &s_seen), "nesting past 16 is refused");
}

int main(void)
{
    size_t length;
    if (!fixture("AVTransport.GetTransportInfo.xml", &length)) {
        printf("xml stream: the fixtures are not readable from plugin/test\n");
        return 1;
    }
    replies();
    metadata_inside();
    bounds();
    namespaces();
    refusals();
    printf("xml stream: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
