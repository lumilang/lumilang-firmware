/* @req SEC-7
 * @req CAP-6
 * @req PLG-93
 *
 * What a document's id and the lengths an emit is made of can do to the JSON lumilang-remote publishes: an id is
 * decoded text, so a quote or a control byte in it is no JSON; an id too long for its buffer is refused, not cut;
 * and the longest verb, field and id with a stamp and a drop count still fit the buffer (ASan reads the heap).
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_mqtt.h"
#include "plug.h"
#include "fakes.h"
#include "hostplug.h"

#include "test_lumilang_remote_common.h"
#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"

/* A document whose "id" member is `id`, JSON text as it is written (escapes and all). */
static void doc_with_id(const char *id)
{
    char text[256];
    snprintf(text, sizeof text, "{\"lumilang\":1,\"id\":\"%s\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}", id);
    fake_mqtt_deliver(TOPIC("doc"), text);
    pass();
}

static void quote_and_control_in_id(void)
{
    doc_with_id("a\\\"b");
    hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"a.b\"") != NULL, "a quote in the id is no JSON in the built report (was: %s)", last());
    hp_emit("tap.l");
    hp_eq_str(last(), "{\"doc\":\"a.b\",\"v\":\"tap.l\"}", "nor in an emit");
    doc_with_id("x\\u000ay\\\\z");
    hp_emit("tap.l");
    hp_eq_str(last(), "{\"doc\":\"x.y.z\",\"v\":\"tap.l\"}", "a control byte or a backslash neither");
}

static void id_too_long(void)
{
    doc_with_id("abcdefghijklmnopqrstuvwxyzabcdefghijklm");   /* 39 bytes: fits */
    hp_check(strstr(last(), "\"t\":\"built\",\"id\":\"abcdefghijklmnopqrstuvwxyzabcdefghijklm\"") != NULL,
             "an id of 39 bytes is kept whole (was: %s)", last());
    doc_with_id("abcdefghijklmnopqrstuvwxyzabcdefghijklmn");   /* 40 bytes: does not */
    hp_check(strstr(last(), "\"what\":\"doc\",\"why\":\"id_too_long\"") != NULL,
             "an id of 40 bytes is refused and said so, not cut to 39 (was: %s)", last());
    hp_check(strstr(hp_doc(), "abcdefghijklmnopqrstuvwxyzabcdefghijklm\"") != NULL &&
                 strstr(hp_doc(), "abcdefghijklmnopqrstuvwxyzabcdefghijklmn") == NULL,
             "and the document already up stays");
}

/* The longest id, verb and field, a shared key's stamp of ten digits and a drop count: the pieces together are more
 * than the buffer a short emit needs. */
static void longest_emit(void)
{
    doc_with_id("abcdefghijklmnopqrstuvwxyzabcdefghijklm");
    fake_mqtt_disconnect();
    pass();
    hp_emit("tap.l");                      /* lost offline: counted */
    fake_mqtt_connect();
    pass();
    hp_stamp_script(NULL, 4000000000u);
    char verb[80], from[80];
    memset(verb, 'v', sizeof verb - 1);
    verb[sizeof verb - 1] = '\0';
    memset(from, 'f', sizeof from - 1);
    from[sizeof from - 1] = '\0';
    const plug_entry_t *remote = plug_find("lumilang-remote");
    remote->api->event_value(verb, from, 1);
    const char *json = last();
    char want[400];
    snprintf(want, sizeof want,
             "{\"doc\":\"abcdefghijklmnopqrstuvwxyzabcdefghijklm\",\"v\":\"%.63s\",\"from\":\"%.39s\",\"value\":1,"
             "\"o\":\"p\",\"n\":4000000000,\"dropped\":1}", verb, from);
    hp_eq_str(json, want, "the longest id, verb and field with a stamp and a drop count go up whole");
    hp_stamp_script(NULL, 0);
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    pass();
    fake_mqtt_connect();
    hp_open("lumilang-remote");
    pass();
    fake_mqtt_deliver(TOPIC("doc"), PAGE);
    pass();
    hp_eq_str(hp_doc(), PAGE, "a document renders");

    quote_and_control_in_id();
    id_too_long();
    longest_emit();
    return hp_done("lumilang-remote emit (plugin)");
}
