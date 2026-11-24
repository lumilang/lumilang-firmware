/* @req PLG-115
 * @req CAP-6
 *
 * The Examples app: it lists what the store holds for this glass, runs one with its sample state and goes back.
 * (That a server document waits meanwhile: plugins/lumilang-remote/test_lumilang_remote_examples.c.)
 *
 *     python3 plugin/host/harness.py test example-browser [--with launcher]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_https.h"
#include "fakes.h"
#include "hostplug.h"

#define BASE "https://example.invalid/store/examples/"
#define CLASS_FILE "aaaaaaaaaaaaaaaa"
#define EXAMPLES 7

static bool s_wide;   /* a glass no example is checked for */
static bool s_grey;   /* a 400x300 e-paper: it cannot scroll, so a page holds what fits */

bool ctrl_display(char *out, size_t room);   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
bool ctrl_display(char *out, size_t room)   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
{
    if (s_grey) return snprintf(out, room, "{\"w\":400,\"h\":300,\"dpi\":100,\"shape\":\"rect\",\"touch\":true,\"color\":\"grey4\"}") < (int) room;
    const char *json = s_wide ? "{\"w\":1024,\"h\":600,\"dpi\":160,\"shape\":\"rect\",\"touch\":true,\"color\":\"rgb565\"}"
                              : "{\"w\":320,\"h\":240,\"dpi\":150,\"shape\":\"rect\",\"touch\":true,\"color\":\"rgb565\"}";
    return snprintf(out, room, "%s", json) < (int) room;
}

static const char DOC[] = "{\"lumilang\":1,\"id\":\"sample\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{n}\"}}";
static const char STATE[] = "{\"n\":\"42\"}";
static char s_class[4096], s_index[512];

static bool has(const char *needle)
{
    const char *document = hp_doc();
    return document && strstr(document, needle);
}

static void serve(unsigned bytes_claimed_extra)
{
    fake_https_reset();
    size_t used = (size_t) snprintf(s_class, sizeof s_class, "{\"class\":\"320x240-colour\",\"items\":[");
    for (int number = 0; number < EXAMPLES; number++) {
        used += (size_t) snprintf(s_class + used, sizeof s_class - used,
                                  "%s{\"id\":\"e%d\",\"title\":\"Example %d\",\"doc\":\"d%015d\",\"bytes\":%zu,"
                                  "\"state\":\"%s\",\"state_bytes\":%zu}", number ? "," : "", number, number, number, strlen(DOC),
                                  number ? "" : "s000000000000000", number ? 0 : strlen(STATE));
    }
    fake_https_reply("examples/d0", DOC);
    snprintf(s_class + used, sizeof s_class - used, "]}");
    snprintf(s_index, sizeof s_index, "{\"v\":1,\"commit\":\"c\",\"classes\":{\"320x240-colour\":{\"file\":\"" CLASS_FILE
             "\",\"bytes\":%zu,\"count\":%d}}}", strlen(s_class) + bytes_claimed_extra, EXAMPLES);
    fake_https_reply("examples/index.json", s_index);
    fake_https_reply("examples/" CLASS_FILE ".json", s_class);
    fake_https_reply("examples/s000000000000000.json", STATE);
}

static void settled(void)
{
    hp_settle(5000);
    hp_tick();
}

static void opened(void)
{
    hp_open("example-browser");
    settled();
}

static void relist(void)
{
    hp_emit("retry");
    settled();
}

static void listing(void)
{
    serve(0);
    opened();
    hp_check(has("\"text\":\"Example 0\"") && has("\"emit\":\"try.4\"") && !has("try.5"),
             "the first five examples are listed, one key each");
    hp_check(has("\"id\":\"ex_pager\"") && has("1/2"), "seven examples are two pages");
    hp_emit("page.next");
    hp_check(has("try.6") && !has("try.0") && has("2/2"), "Next shows the second page");
    hp_emit("page.next");
    hp_check(has("2/2"), "and stops at the last");
    hp_emit("page.prev");
    hp_check(has("try.0") && has("1/2"), "Prev comes back");
    hp_check(fake_https_call_count() == 2, "the index and the class file are the only reads before a tap (%d)",
             fake_https_call_count());
    bool plain = true;
    for (int call = 0; call < fake_https_call_count(); call++) {
        plain = plain && !strchr(fake_https_url_at(call), '?') && !strncmp(fake_https_url_at(call), BASE, strlen(BASE));
    }
    hp_check(plain, "every address is the store's examples path with no query");
}

static void trying(void)
{
    hp_emit("try.0");
    hp_check(has("Loading Example 0..."), "a tap says it is loading");
    settled();
    hp_check(hp_active_id() && !strcmp(hp_active_id(), "example-browser") && !strcmp(hp_doc(), DOC),
             "the example's own document is on the glass");
    hp_check(hp_state() && strstr(hp_state(), "\"n\":\"42\""), "with its sample state (%s)", hp_state() ? hp_state() : "none");
    int drawn = hp_render_count();
    hp_emit("try.1");
    hp_emit("page.next");
    hp_check(hp_render_count() == drawn, "what an example emits changes nothing");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"text\":\"Example 0\""), "back is the list again, not Home");
    hp_check(has("1/2"), "on the page it left");
}

static void paper(void)
{
    serve(0);
    s_grey = true;
    relist();
    hp_check(has("No example is checked for 400x300-grey yet."), "the class of an e-paper glass is its size and grey");
    char index[256];
    snprintf(index, sizeof index, "{\"v\":1,\"commit\":\"c\",\"classes\":{\"400x300-grey\":{\"file\":\"" CLASS_FILE "\",\"bytes\":%zu,\"count\":%d}}}",
             strlen(s_class), EXAMPLES);
    fake_https_reply("examples/index.json", index);
    relist();
    hp_check(has("try.2") && !has("try.3") && has("1/3"), "and a page holds only the keys that fit without scrolling (3 of 7)");
    s_grey = false;
}

static void failures(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_store_provide_defaults();
    serve(0);
    fake_https_fail_why("examples/index.json", CAP_HTTPS_ERR_NO_CONNECTION, "no tcp to host, errno 113");
    relist();
    hp_check(has("The store did not answer (no tcp to host, errno 113).") && has("\"emit\":\"retry\"") && !has("try.0"),
             "no network: the measured reason, a Retry key and no list");
    serve(0);
    hp_emit("retry");
    settled();
    hp_check(has("try.0") && !has("\"emit\":\"retry\""), "Retry reads again and lists");

    serve(0);
    hp_emit("retry");
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 100;
    hp_settle(5000);
    fake_heap_internal_free = SIZE_MAX;
    hp_tick();
    hp_check(has("No memory to read the examples.") && has("\"emit\":\"retry\""), "no room for the list above the TLS reserve is said, with Retry");

    serve(0);
    fake_https_reply("examples/index.json", "{}");
    fake_https_status(404);
    relist();
    hp_check(has("Update this panel to see current examples.") && !has("\"emit\":\"retry\""),
             "a store without the layout says to update, with no Retry");

    serve(0);
    s_wide = true;
    relist();
    hp_check(has("No example is checked for 1024x600-colour yet.") && !has("try.0") && !has("\"emit\":\"retry\""),
             "a glass with no class gets the sentence and no list");
    s_wide = false;

    serve(9);
    relist();
    hp_check(has("The store sent less than it said.") && !has("try.0"), "a class file shorter than the index says is refused");

    serve(0);
    fake_https_reply("examples/" CLASS_FILE ".json", s_class);
    fake_https_truncate_after(40);
    relist();
    hp_check(has("The store did not answer") && !has("try.0"), "a class file cut short is refused");

    serve(0);
    char broken[sizeof DOC];
    memset(broken, 'x', sizeof broken - 1);
    broken[sizeof broken - 1] = '\0';
    fake_https_reply("examples/d000000000000001.json", broken);
    relist();
    hp_emit("try.1");
    settled();
    hp_check(has("This panel cannot read that example") && has("try.0"), "a document that does not parse is said, and the list stays");
    fake_https_reply("examples/d000000000000002.json", "{}");
    hp_emit("try.2");
    settled();
    hp_check(has("The store sent less than it said.") && has("try.0"), "a document of another size than the list says is refused");
    fake_https_reply("examples/d000000000000003.json", DOC);
    hp_emit("try.3");
    hp_refuse_next_render();
    settled();
    hp_tick();
    hp_check(has("This panel cannot draw that example.") && has("try.0"), "a document the renderer refuses is said, and the list stays");

    serve(0);
    relist();
    hp_emit("try.0");
    hp_check(plug_back(false) == PLUG_BACK_APP, "back while it loads is the list");
    settled();
    hp_check(has("try.0") && !hp_state_str("n"), "and the document that arrives late is dropped");
}

static void tile(void)
{
    if (!plug_find("launcher")) {
        hp_skip("the set has no launcher: run with --with launcher");
        return;
    }
    serve(0);
    hp_home();
    hp_check(has("\"id\":\"open_example-browser\"") && has("\"text\":\"Examples\""), "Home offers an Examples tile");
    hp_emit("open.example-browser");
    settled();
    hp_check(!strcmp(hp_active_id(), "example-browser") && has("\"text\":\"Example 0\""), "the tile opens the list");
    hp_emit("try.2");
    settled();
    hp_check(!strcmp(hp_doc(), DOC), "a tap runs an example");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"text\":\"Example 0\""), "back is the list");
    hp_check(plug_back(false) != PLUG_BACK_APP && !strcmp(hp_active_id(), "launcher"), "and back again is Home");
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_store_provide_defaults();
    hp_boot();
    listing();
    trying();
    paper();
    failures();
    tile();
    return hp_done("example-browser (plugin)");
}
