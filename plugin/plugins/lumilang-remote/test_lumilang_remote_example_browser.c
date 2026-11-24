/* @req PLG-115
 *
 * While an example runs, a document the server sends waits, whatever the quiet time; once the person has left, the next one
 * takes the front. Needs a home app and the Examples app (example-browser):
 *
 *     python3 plugin/host/harness.py test lumilang-remote --with launcher --with example-browser
 */
#include <stdio.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"

#define SAMPLE "{\"lumilang\":1,\"id\":\"sample\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"hi\"}}"
#define SERVER(id) "{\"lumilang\":1,\"id\":\"" id "\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"x\"}}"
#define TOPIC_FILE "{\"topic\":\"Sample\",\"items\":[{\"id\":\"s\",\"title\":\"Sample\",\"doc\":\"d000000000000000\",\"bytes\":%zu,\"state\":\"\",\"state_bytes\":0,\"c\":\"1\"}]}"
#define TOPICS "{\"topics\":[{\"title\":\"Sample\",\"file\":\"cccccccccccccccc\",\"bytes\":%zu,\"count\":1}]}"

void fake_store_provide_defaults(void) __attribute__((weak));   /* the store is composed only with the Examples app */

bool ctrl_display(char *out, size_t room);   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
bool ctrl_display(char *out, size_t room)   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
{
    return snprintf(out, room, "{\"w\":320,\"h\":240,\"dpi\":150,\"shape\":\"rect\",\"touch\":true,\"color\":\"rgb565\"}") < (int) room;
}

static void served(void)
{
    static char topic_file[256], topics[256], index[320];
    snprintf(topic_file, sizeof topic_file, TOPIC_FILE, strlen(SAMPLE));
    snprintf(topics, sizeof topics, TOPICS, strlen(topic_file));
    snprintf(index, sizeof index, "{\"v\":1,\"commit\":\"c\",\"classes\":{\"320x240-colour\":{\"file\":\"aaaaaaaaaaaaaaaa\",\"bytes\":9,\"count\":1,\"bit\":0}},"
             "\"topics\":{\"file\":\"bbbbbbbbbbbbbbbb\",\"bytes\":%zu,\"count\":1}}", strlen(topics));
    fake_https_reply("examples/index.json", index);
    fake_https_reply("examples/bbbbbbbbbbbbbbbb.json", topics);
    fake_https_reply("examples/cccccccccccccccc.json", topic_file);
    fake_https_reply("examples/d000000000000000.json", SAMPLE);
}

static void server_sends(const char *document)
{
    fake_mqtt_deliver("disp/" FAKE_IDENT_ID "/dn/lumilang/doc", document);
    hp_advance_ms(1000);
    hp_tick();
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    if (fake_store_provide_defaults) fake_store_provide_defaults();
    hp_boot();
    if (!plug_find("launcher") || !plug_find("example-browser")) {
        hp_skip("the set has no launcher and Examples app (example-browser): run with --with launcher --with example-browser");
        return hp_done("lumilang-remote and examples (plugin)");
    }
    served();
    hp_advance_ms(1000);
    hp_tick();
    fake_mqtt_connect();
    hp_open("launcher");
    hp_open("example-browser");
    hp_settle(5000);
    hp_tick();
    hp_emit("topic.0");
    hp_settle(5000);
    hp_tick();
    hp_emit("try.0");
    hp_settle(5000);
    hp_tick();
    hp_check(hp_doc() && !strcmp(hp_doc(), SAMPLE), "the example runs");
    hp_set_quiet_ms(PLUG_FRONT_QUIET_MS + 1000);
    server_sends(SERVER("one"));
    hp_check(!strcmp(hp_active_id(), "example-browser"), "a server document waits while an example runs, whatever the quiet time");
    plug_back(true);
    hp_open("launcher");
    hp_set_quiet_ms(PLUG_FRONT_QUIET_MS + 1000);
    server_sends(SERVER("two"));
    hp_check(!strcmp(hp_active_id(), "lumilang-remote"), "and the next takes the front once the person has left");
    return hp_done("lumilang-remote and examples (plugin)");
}
