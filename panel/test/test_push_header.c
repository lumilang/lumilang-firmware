/* @req DEV-14 @req PLG-46 @req PLG-47 @req PLG-103 @req PLG-133
 *
 * The begin headers of the firmware and plugin pushes, read with json_pick: each refusal by its message, in the order
 * the receivers check, a header assembled from MQTT fragments split at every byte, one cut short at every byte, one
 * past the receiver's buffer, bytes after the JSON, and a member named twice.
 *
 *     bash plugin/test/host_tests.sh cc
 */
#include <stdio.h>
#include <string.h>

#include "panel_ota_mqtt.h"
#include "push_header.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#define SHA "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
#define FIRMWARE "{\"size\":4096,\"sha256\":\"" SHA "\",\"target\":\"esp32s3\",\"version\":\"0.2.1\"}"

/* The firmware push's verdict on `text`: "ok <size>", the refusal, or "not JSON". */
static const char *firmware(const char *text)
{
    static char out[128];
    push_header_t header;
    uint32_t size = 0;
    uint8_t want[32];
    if (!push_header_read(&header, text, strlen(text))) {
        return "not JSON";
    }
    const char *why = push_header_firmware(&header, "esp32s3", &size, want);
    if (why) {
        snprintf(out, sizeof out, "%s", why);
    } else {
        snprintf(out, sizeof out, "ok %u %s", (unsigned) size, header.version ? header.version : "(unnamed)");
    }
    push_header_close(&header);
    return out;
}

static void firmware_refusals(void)
{
    static const char no_size[] = "the header names no size";
    static const char no_sha[] = "the header names no sha256, or not 64 hex characters of one";
    ok(!strcmp(firmware(FIRMWARE), "ok 4096 0.2.1"), "a whole header is taken");
    ok(!strcmp(firmware("{\"sha256\":\"" SHA "\"}"), no_size), "no size");
    ok(!strcmp(firmware("{\"size\":\"4096\",\"sha256\":\"" SHA "\"}"), no_size), "a size that is a string");
    ok(!strcmp(firmware("{\"size\":0,\"sha256\":\"" SHA "\"}"), no_size), "a size of 0");
    ok(!strcmp(firmware("{\"size\":-5,\"sha256\":\"" SHA "\"}"), no_size), "a negative size");
    ok(!strcmp(firmware("{\"size\":true,\"sha256\":\"" SHA "\"}"), no_size), "a size that is a literal");
    ok(!strcmp(firmware("{\"size\":4096}"), no_sha), "no sha256");
    ok(!strcmp(firmware("{\"size\":4096,\"sha256\":\"" SHA "0\"}"), no_sha), "a sha256 one digit long");
    ok(!strcmp(firmware("{\"size\":4096,\"sha256\":\"x" SHA "\"}"), no_sha), "a sha256 that is not hex");
    ok(!strcmp(firmware("{\"sha256\":\"x\"}"), no_size), "the size is said first");
    ok(!strcmp(firmware("{\"size\":4096,\"sha256\":\"" SHA "\",\"target\":\"esp32c3\"}"),
               "the header names another chip's target"), "another chip's target");
    ok(!strcmp(firmware("{\"size\":4096,\"sha256\":\"" SHA "\",\"target\":3}"), "ok 4096 (unnamed)"),
       "a target that is no string is no target");
    ok(!strcmp(firmware("{\"size\":1.5e3,\"sha256\":\"" SHA "\"}"), "ok 1500 (unnamed)"), "a size in exponent form");
    ok(!strcmp(firmware("{\"size\":1e12,\"sha256\":\"" SHA "\"}"), "ok 4294967295 (unnamed)"),
       "a size past 32 bits is held at the largest, which no partition fits");
    ok(!strcmp(firmware("{\"size\":4096,\"size\":0,\"sha256\":\"" SHA "\"}"), "ok 4096 (unnamed)"), "a size named twice");
    ok(!strcmp(firmware(FIRMWARE "\ntrailing"), "ok 4096 0.2.1"), "bytes after the JSON are not read");
    ok(!strcmp(firmware("[" FIRMWARE "]"), no_size), "an array is no header");
    ok(!strcmp(firmware("{\"size\":4096,}"), "not JSON"), "a trailing comma is not JSON");
    int every_prefix = 1;
    for (size_t cut = 0; cut < strlen(FIRMWARE); cut++) {
        char prefix[sizeof FIRMWARE];
        memcpy(prefix, FIRMWARE, cut);
        prefix[cut] = '\0';
        every_prefix &= !strcmp(firmware(prefix), "not JSON");
    }
    ok(every_prefix, "a header cut short at any byte is not JSON");
}

/* A header assembled the way both receivers assemble it, from fragments of `size` bytes into a `room`-byte buffer. */
static const char *assembled(const char *text, size_t size, size_t room)
{
    static char buffer[256];
    int length = 0;
    bool over = false, done = false;
    int total = (int) strlen(text);
    for (int at = 0; at < total && !done; at += (int) size) {
        int take = total - at < (int) size ? total - at : (int) size;
        done = panel_ota_mqtt_assemble_text(buffer, room, &length, &over, text + at, take, at, total);
    }
    return !done ? "unfinished" : over ? "over" : firmware(buffer);
}

static void fragments(void)
{
    int every_split = 1;
    for (size_t size = 1; size <= strlen(FIRMWARE); size++) {
        every_split &= !strcmp(assembled(FIRMWARE, size, 256), "ok 4096 0.2.1");
    }
    ok(every_split, "a header split into fragments at every size reads the same");
    ok(!strcmp(assembled(FIRMWARE, 7, strlen(FIRMWARE)), "over"), "a header as long as the buffer is over it, never parsed");
    ok(!strcmp(assembled(FIRMWARE, 7, strlen(FIRMWARE) + 1), "ok 4096 0.2.1"), "one byte shorter fits");
}

static bool announced(const char *name, const void *context)
{
    return strstr(context, name) != NULL;
}

/* The plugin push's verdict on `text`: "ok", the refusal, or "not JSON"; `plugin` keeps what was read. */
static const char *plugin_push(const char *text, push_plugin_t *plugin, char *missing)
{
    static char out[160];
    push_header_t header;
    if (!push_header_read(&header, text, strlen(text))) {
        return "not JSON";
    }
    const char *why = push_header_plugin(&header, plugin);
    bool caps = push_header_caps(&header, announced, "wifi,python", missing, 24);
    snprintf(out, sizeof out, "%s", why ? why : caps ? "ok" : "caps");
    push_header_close(&header);
    return out;
}

#define MEMBER(id) "{\"id\":\"" id "\",\"size\":10,\"sha256\":\"" SHA "\"}"

static void plugin_refusals(void)
{
    push_plugin_t plugin;
    char missing[24];
    static const char no_id[] = "the header names no plugin id, or one too long or too strange to store (A-Z a-z 0-9 . _ - only)";
    ok(!strcmp(plugin_push("{\"id\":\"clock\",\"size\":10,\"sha256\":\"" SHA "\",\"requires\":[\"base\"],"
                           "\"set\":[" MEMBER("base") "],\"version\":\"2.0\",\"caps\":[\"wifi\"]}", &plugin, missing), "ok")
       && !strcmp(plugin.id, "clock") && plugin.size == 10 && !strcmp(plugin.version, "2.0")
       && plugin.required_count == 1 && !strcmp(plugin.required_ids[0], "base") && plugin.member_count == 1
       && !strcmp(plugin.member_ids[0], "base") && plugin.member_sizes[0] == 10 && !strcmp(plugin.member_versions[0], "1")
       && plugin.member_digests[0][31] == 0xff, "a whole plugin header is taken, with its requires, set and caps");
    ok(!strcmp(plugin_push("{\"size\":10,\"sha256\":\"" SHA "\"}", &plugin, missing), no_id), "no id");
    ok(!strcmp(plugin_push("{\"id\":\"a\\\"b\",\"size\":10,\"sha256\":\"" SHA "\"}", &plugin, missing), no_id), "an id with a quote");
    ok(!strcmp(plugin_push("{\"id\":\"0123456789abcdef\",\"size\":10,\"sha256\":\"" SHA "\"}", &plugin, missing), no_id),
       "an id as long as the store's");
    ok(!strcmp(plugin_push("{\"id\":\"a\",\"sha256\":\"" SHA "\"}", &plugin, missing), "the header names no size"), "no size");
    ok(!strcmp(plugin_push("{\"id\":\"a\",\"size\":10}", &plugin, missing),
               "the header names no sha256, or not 64 hex characters of one"), "no sha256");
    ok(!strcmp(plugin_push(MEMBER("a"), &plugin, missing), "ok") && !strcmp(plugin.version, "1"), "no version is version 1");
    ok(!strcmp(plugin_push("{\"id\":\"a\",\"size\":10,\"sha256\":\"" SHA "\",\"version\":\"0123456789abcdefXYZ\"}", &plugin,
                           missing), "ok") && !strcmp(plugin.version, "0123456789abcde"), "a long version is cut to the store's");
    ok(!strcmp(plugin_push("{\"id\":\"a\",\"id\":\"b\",\"size\":10,\"sha256\":\"" SHA "\"}", &plugin, missing), "ok")
       && !strcmp(plugin.id, "a"), "an id named twice is its first");
}

#define HEAD "{\"id\":\"a\",\"size\":10,\"sha256\":\"" SHA "\","

static void plugin_lists(void)
{
    push_plugin_t plugin;
    char missing[24];
    ok(!strcmp(plugin_push(HEAD "\"requires\":\"b\"}", &plugin, missing), "\"requires\" is not an array"), "requires a string");
    ok(!strcmp(plugin_push(HEAD "\"requires\":{}}", &plugin, missing), "\"requires\" is not an array"), "requires an object");
    ok(!strcmp(plugin_push(HEAD "\"requires\":[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\",\"8\"]}", &plugin, missing),
               "\"requires\" names more plugins than a single push can declare"), "eight requires");
    ok(!strcmp(plugin_push(HEAD "\"requires\":[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\"]}", &plugin, missing), "ok"), "seven");
    ok(!strcmp(plugin_push(HEAD "\"requires\":[\"b\",2]}", &plugin, missing),
               "\"requires\" names something that is not a plugin id"), "a require that is a number");
    ok(!strcmp(plugin_push(HEAD "\"requires\":[{}]}", &plugin, missing),
               "\"requires\" names something that is not a plugin id"), "a require that is an object");
    ok(!strcmp(plugin_push(HEAD "\"requires\":[\"\"]}", &plugin, missing),
               "\"requires\" names something that is not a plugin id"), "an empty require");
    ok(!strcmp(plugin_push(HEAD "\"set\":{}}", &plugin, missing), "\"set\" is not an array"), "a set object");
    ok(!strcmp(plugin_push(HEAD "\"set\":[" MEMBER("1") "," MEMBER("2") "," MEMBER("3") "," MEMBER("4") "," MEMBER("5") ","
                           MEMBER("6") "," MEMBER("7") "," MEMBER("8") "]}", &plugin, missing),
               "\"set\" names more sibling members than a single push can admit at once"), "eight members");
    ok(!strcmp(plugin_push(HEAD "\"set\":[\"b\"]}", &plugin, missing),
               "the header names no plugin id, or one too long or too strange to store (A-Z a-z 0-9 . _ - only)"),
       "a member that is no object");
    ok(!strcmp(plugin_push(HEAD "\"set\":[{\"id\":\"b\",\"sha256\":\"" SHA "\"}]}", &plugin, missing),
               "the header names no size"), "a member with no size");
    ok(!strcmp(plugin_push(HEAD "\"set\":[{\"id\":\"b\",\"sha256\":\"" SHA "\"}," MEMBER("c") "]}", &plugin, missing),
               "the header names no size"), "nor one whose next member has one");
    ok(!strcmp(plugin_push(HEAD "\"requires\":3,\"set\":3}", &plugin, missing), "\"requires\" is not an array"),
       "requires is said before set");
    ok(!strcmp(plugin_push("{\"id\":\"\",\"requires\":3}", &plugin, missing), "the header names no plugin id, or one too "
               "long or too strange to store (A-Z a-z 0-9 . _ - only)"), "the id is said before requires");
}

static void plugin_caps(void)
{
    push_plugin_t plugin;
    char missing[24];
    ok(!strcmp(plugin_push(HEAD "\"caps\":[\"wifi\",\"python\"]}", &plugin, missing), "ok"), "announced caps");
    ok(!strcmp(plugin_push(HEAD "\"caps\":[\"wifi\",\"camera\",\"x\"]}", &plugin, missing), "caps")
       && !strcmp(missing, "camera"), "the first cap not announced is named");
    ok(!strcmp(plugin_push(HEAD "\"caps\":\"wifi\"}", &plugin, missing), "caps") && !strcmp(missing, "(caps is not an array)"),
       "caps that is no array");
    ok(!strcmp(plugin_push(HEAD "\"caps\":[7]}", &plugin, missing), "caps") && !strcmp(missing, "(not a name)"),
       "a cap that is no name");
    push_header_t header;
    ok(push_header_read(&header, HEAD "\"kind\":\"python\"}", 200) && header.kind && !strcmp(header.kind, "python"),
       "a python app says so");
    push_header_close(&header);
}

int main(void)
{
    firmware_refusals();
    fragments();
    plugin_refusals();
    plugin_lists();
    plugin_caps();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
