/* panel_mqtt_core.c: the verb a topic names and the placing of a data chunk by its offset prefix, the two things the
 * firmware receiver (panel_ota_mqtt.c) and the plugin receiver (panel_plug_mqtt.c) share. Pure logic, no IDF. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "panel_mqtt_core.h"
#include "panel_ota_mqtt.h"

static int failures;
static char said[160];
static int said_count;

static void check(bool ok, const char *what)
{
    if (!ok) {
        failures++;
        printf("FAIL  %s\n", what);
    }
}

static void say(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(said, sizeof said, format, arguments);
    va_end(arguments);
    said_count++;
}

static const char *const VERBS[] = {"begin", "data", "end", "remove"};

int main(void)
{
    const int count = (int) (sizeof VERBS / sizeof *VERBS);
    const char base[] = "disp/dev1/dn/plug/";
    const size_t base_length = sizeof base - 1;
#define ROUTE(topic) mqtt_core_route(base, base_length, VERBS, count, topic, (int) strlen(topic))
    check(ROUTE("disp/dev1/dn/plug/begin") == 1, "begin is the first verb");
    check(ROUTE("disp/dev1/dn/plug/data") == 2, "data is the second");
    check(ROUTE("disp/dev1/dn/plug/remove") == 4, "remove is the fourth");
    check(ROUTE("disp/dev1/dn/plug/beginx") == 0, "a longer word is no verb");
    check(ROUTE("disp/dev1/dn/plug/begi") == 0, "a prefix of a verb is no verb");
    check(ROUTE("disp/dev1/dn/plug/ends") == 0, "the same length with other letters is no verb");
    check(ROUTE("disp/dev1/dn/plug/") == -1, "the base alone names nothing, and is not routed");
    check(ROUTE("disp/dev2/dn/plug/begin") == -1, "another device's topic is not ours");
    check(ROUTE("disp/dev1/dn/ota/begin") == -1, "another subtree is not ours");
    check(mqtt_core_route(base, base_length, VERBS, count, NULL, 0) == -1, "no topic is not ours");
#undef ROUTE

    mqtt_core_chunk_t chunk;
    mqtt_core_chunk_reset(&chunk);
    const char whole[] = {0, 0, 0x10, 0, 'a', 'b', 'c'};   /* offset 0x1000, then abc */
    const char *data = whole;
    int length = (int) sizeof whole;
    check(mqtt_core_chunk(&chunk, &data, &length, 0, 7, 0x1000, say) == MQTT_CORE_CHUNK_FIRST, "a whole chunk at the expected offset is placed");
    check(length == 3 && !memcmp(data, "abc", 3), "and the body is what follows the prefix");
    check(said_count == 0, "nothing is said for a good chunk");

    mqtt_core_chunk_reset(&chunk);
    data = whole;
    length = 2;
    check(mqtt_core_chunk(&chunk, &data, &length, 0, 7, 0x1000, say) == MQTT_CORE_CHUNK_WAIT, "two bytes of a prefix wait for more");
    data = whole + 2;
    length = 5;
    check(mqtt_core_chunk(&chunk, &data, &length, 2, 7, 0x1000, say) == MQTT_CORE_CHUNK_FIRST, "the rest completes the prefix across fragments");
    check(length == 3 && !memcmp(data, "abc", 3), "with the same body");
    data = "xyz";
    length = 3;
    check(mqtt_core_chunk(&chunk, &data, &length, 7, 10, 0x1000, say) == MQTT_CORE_CHUNK_NEXT, "a later fragment of a placed chunk is just body");
    check(length == 3, "untouched");

    said_count = 0;
    mqtt_core_chunk_reset(&chunk);
    data = whole;
    length = 7;
    check(mqtt_core_chunk(&chunk, &data, &length, 0, 7, 0x2000, say) == MQTT_CORE_CHUNK_REFUSED, "a chunk at another offset is refused");
    check(said_count == 1 && !strcmp(said, "refused: chunk declares offset 4096, expected 8192"), "and says both offsets");

    said_count = 0;
    data = whole;
    length = 3;
    check(mqtt_core_chunk(&chunk, &data, &length, 0, 3, 0x1000, say) == MQTT_CORE_CHUNK_REFUSED, "a message shorter than a prefix is refused");
    check(said_count == 1 && !strcmp(said, "refused: a data message of 3 bytes carries no offset"), "and says so");

    mqtt_core_chunk_reset(&chunk);
    data = whole;
    length = 7;
    mqtt_core_chunk(&chunk, &data, &length, 0, 7, 0x1000, say);
    data = whole;
    length = 7;
    check(mqtt_core_chunk(&chunk, &data, &length, 0, 7, 0x1007, say) == MQTT_CORE_CHUNK_REFUSED, "a new message (offset 0) is checked again, and a repeat is refused");

    printf(failures ? "%d FAILED\n" : "mqtt_core: all passed\n", failures);
    return failures != 0;
}
