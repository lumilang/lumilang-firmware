/* @req FMT-34 @req CAP-6
 * A document sent as a bundle of one entry renders as its plain text does, in any pieces; a cut, a wrong digest, bytes
 * after the deflate stream, a second entry, a declared size over the limit and broken
 * JSON inside are refused and the document up
 * stays; every refusal gives back what it took; a plain document is still read.
 */
#include <stdint.h>
#include <string.h>

#include "hostplug.h"
#include "plug.h"
#include "test_lumilang_remote_common.h"

#define PLAIN "{\"lumilang\":1,\"id\":\"plain\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"plain\"}}"
#define PACKED "{\"lumilang\":1,\"id\":\"packed\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"packed\"}}"
#define BROKEN "{\"lumilang\":1,\"id\":\"broken\",,}"
enum { HEADER = 48, ENTRY = 56, DATA_OFF = HEADER + ENTRY + 4 };   /* one index entry, "doc" and its pad */
static unsigned s_entries = 1;

static void put32(uint8_t *at, uint32_t value)
{
    for (unsigned byte = 0; byte < 4; byte++) at[byte] = (uint8_t) (value >> (8 * byte));
}

/* FMT-14's codecs, spelled here as the wire carries them: the test writes the format, not the reader's header. */
enum { CODEC_STORED = 0, CODEC_DEFLATE = 1 };

/* `json` as tools/lumilangpack/lumibundle.py lays out one entry: deflated (`codec` 1) as one stored block, no
 * compressor needed here, or as it is (0); `tail` after the deflate stream, `raw` declared (0: the
 * true size). */
static size_t bundle_of(uint8_t *out, const char *json, int codec, const char *tail, uint32_t raw)
{
    bool deflated = codec != CODEC_STORED;
    uint8_t body[512];
    size_t length = strlen(json), stored = 0;
    if (deflated) {
        const uint8_t block[] = { 1, (uint8_t) length, (uint8_t) (length >> 8), (uint8_t) ~length, (uint8_t) (~length >> 8) };
        memcpy(body, block, sizeof block);
        stored = sizeof block;
    }
    memcpy(body + stored, json, length);
    stored += length;
    memcpy(body + stored, tail, strlen(tail));
    stored += strlen(tail);
    raw = raw ? raw : (uint32_t) length;
    uint32_t names = HEADER + ENTRY * s_entries, data = names + 4 * s_entries;
    memset(out, 0, data);
    memcpy(out, "FBND", 4);
    out[4] = 1;   /* the major version */
    const uint32_t header[] = { (uint32_t) (data + stored + 32), s_entries, HEADER, names, data - names, data, (uint32_t) stored, raw, raw * s_entries };
    for (unsigned field = 0; field < sizeof header / sizeof header[0]; field++) put32(out + 8 + 4 * field, header[field]);
    for (unsigned entry = 0; entry < s_entries; entry++) {   /* each names the one body: "doc", then "dod" */
        uint8_t *index = out + HEADER + ENTRY * entry;
        put32(index, 3 * entry);
        index[4] = 3;   /* the name's length */
        index[6] = 2;   /* the document role */
        index[7] = (uint8_t) codec;
        put32(index + 12, (uint32_t) stored);
        put32(index + 16, raw);
        hp_sha256(body, stored, index + 24);
        memcpy(out + names + 3 * entry, "doc", 3);
        out[names + 3 * entry + 2] = (uint8_t) ('c' + entry);
    }
    memcpy(out + data, body, stored);
    hp_sha256(out, data, out + data + stored);
    return data + stored + 32;
}

/* `length` bytes sent as `total`, `piece` bytes at a time. */
static void send(const uint8_t *bytes, size_t length, size_t total, size_t piece)
{
    for (size_t at = 0; at < length; at += piece)
        fake_mqtt_deliver_bytes(at ? NULL : TOPIC("doc"), bytes + at, (int) (length - at < piece ? length - at : piece), (int) total, (int) at);
}

#ifdef __SANITIZE_ADDRESS__
size_t __sanitizer_get_current_allocated_bytes(void);
static size_t heap_now(void) { return __sanitizer_get_current_allocated_bytes(); }
#else
static size_t heap_now(void) { return 0; }
#endif

/* `bytes` refused, saying `why`, with the document up kept and nothing it took held. */
static void refused(const char *what, const uint8_t *bytes, size_t length, size_t total, const char *why)
{
    send(bytes, length, total, 7);   /* warms the fake broker's kept report */
    size_t before = heap_now();
    send(bytes, length, total, 7);
    pass();
    hp_check(strstr(last(), why) != NULL, "%s is refused, saying %s (was: %s)", what, why, last());
    hp_eq_int((int) (heap_now() - before), 0, "and gives back every byte it took");
    hp_eq_str(hp_doc(), PACKED, "and the document up stays");
}

int main(void)
{
    uint8_t bytes[600];
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    pass();
    fake_mqtt_connect();
    hp_open("lumilang-remote");
    pass();

    size_t length = bundle_of(bytes, PACKED, CODEC_STORED, "", 0);
    send(bytes, length, length, length);
    pass();
    hp_eq_str(hp_doc(), PACKED, "a bundle storing the document as it is renders it");
    size_t pieces[] = { 1, 7, 64, 1000 };
    for (unsigned at = 0; at < sizeof pieces / sizeof pieces[0]; at++) {
        fake_mqtt_deliver(TOPIC("doc"), PLAIN);
        pass();
        hp_eq_str(hp_doc(), PLAIN, "a plain document is still read");
        length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
        send(bytes, length, length, pieces[at]);
        pass();
        hp_check(!strcmp(hp_doc(), PACKED), "a deflated bundle renders whole in pieces of %zu bytes", pieces[at]);
        hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"packed\"") != NULL, "and is reported built (was: %s)", last());
    }

    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
    refused("a bundle cut short", bytes, length - 9, length - 9, "\"why\":\"bundle_corrupt\"");
    bytes[length - 1] ^= 1;
    refused("a bundle whose digest is wrong", bytes, length, length, "\"why\":\"bundle_corrupt\"");
    bytes[DATA_OFF + 20] ^= 1;
    bytes[length - 1] ^= 1;
    refused("a bundle whose entry is not its sha256", bytes, length, length, "\"why\":\"bundle_corrupt\"");
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "junk", 0);
    refused("a bundle with bytes after its deflate stream", bytes, length, length, "\"why\":\"bundle_corrupt\"");
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 600u * 1024u);
    refused("a bundle declaring more than 512 KB", bytes, length, length, "\"why\":\"too_large\"");
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
    put32(bytes + 8, 600u * 1024u);
    size_t held = heap_now();
    fake_mqtt_deliver_bytes(TOPIC("doc"), bytes, 64, 600 * 1024, 0);
    pass();
    hp_check(strstr(last(), "\"why\":\"too_large\"") != NULL, "a bundle longer than 512 KB is refused on its first piece (was: %s)", last());
    hp_check(heap_now() < held + 4096, "and holds nothing of it");
    length = bundle_of(bytes, BROKEN, CODEC_DEFLATE, "", 0);
    refused("a bundle of broken JSON", bytes, length, length, "\"why\":\"parse\",\"bytes\":");
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
    memcpy(bytes + length, "x", 1);
    refused("a bundle with a byte after it", bytes, length + 1, length + 1, "\"why\":\"bundle_corrupt\"");
    s_entries = 2;
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
    refused("a bundle of two entries", bytes, length, length, "\"why\":\"bundle_corrupt\"");
    s_entries = 1;
    length = bundle_of(bytes, PACKED, CODEC_DEFLATE, "", 0);
    send(bytes, 40, length, 40);
    fake_mqtt_deliver_bytes(NULL, bytes + 60, 10, (int) length, 60);
    pass();
    hp_check(strstr(last(), "\"why\":\"dropped\"") != NULL, "a gap between a bundle's pieces drops it");
    hp_eq_str(hp_doc(), PACKED, "and the document up stays");
    return hp_done("lumilang-remote, a document sent as a bundle (plugin)");
}
