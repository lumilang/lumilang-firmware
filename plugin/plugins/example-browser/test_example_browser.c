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
#define TOPICS_FILE "bbbbbbbbbbbbbbbb"
#define TOPICS 7
#define ALPHA_ITEMS 7

static bool s_wide;   /* a glass no example is checked for */

bool ctrl_display(char *out, size_t room);   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
bool ctrl_display(char *out, size_t room)   // namecheck: ok the ctrl_ seam names the core answer cap_control asks for
{
    const char *json = s_wide ? "{\"w\":1024,\"h\":600,\"dpi\":160,\"shape\":\"rect\",\"touch\":true,\"color\":\"rgb565\"}"
                              : "{\"w\":320,\"h\":240,\"dpi\":150,\"shape\":\"rect\",\"touch\":true,\"color\":\"rgb565\"}";
    return snprintf(out, room, "%s", json) < (int) room;
}

static const char DOC[] = "{\"lumilang\":1,\"id\":\"sample\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":\"{n}\"}}";
static const char STATE[] = "{\"n\":\"42\"}";
static const char *s_doc = DOC;   /* what every example's document is, and the bytes the topic files say it has */
static char s_topics[2048], s_topic_file[2][2048], s_index[1024];

static const char *const TOPIC_TITLES[TOPICS] = { "Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta", "Eta" };
static const char *s_first_title = "Alpha";   /* the first topic's title as the store sends it */

/* The screen is a document (the title, the line, Retry, one template key) and its rows, the state the list is built from. */
static bool has(const char *needle)
{
    const char *document = hp_doc(), *rows = hp_state();
    return (document && strstr(document, needle)) || (rows && strstr(rows, needle));
}

/* Where `needle` stands in the rows, to read an order off it; SIZE_MAX when it is not there. */
static size_t at(const char *needle)
{
    const char *rows = hp_state();
    const char *found = rows ? strstr(rows, needle) : NULL;
    return found ? (size_t) (found - rows) : SIZE_MAX;
}

static int item(char *out, size_t room, int number, const char *title, const char *doc, const char *c, int no)
{
    return snprintf(out, room, "%s{\"id\":\"i%d\",\"title\":\"%s\",\"doc\":\"%s\",\"bytes\":%zu,\"state\":\"%s\",\"state_bytes\":%zu,"
                    "\"c\":\"%s\"%s%s}", number ? "," : "", number, title, doc, no ? 0 : strlen(s_doc), number || no ? "" : "s000000000000000",
                    number || no ? 0 : strlen(STATE), c, no ? ",\"no\":" : "", no ? (no == 1 ? "1" : "3") : "");
}

/* The store: an index naming the topics (and this glass's bit, when `glass` is a class), the topics, and a file each.
 * The old class file is never replied to: nothing must read it. */
static void serve(unsigned bytes_claimed_extra, const char *glass)
{
    fake_https_reset();
    size_t used = (size_t) snprintf(s_topic_file[0], sizeof s_topic_file[0], "{\"topic\":\"Alpha\",\"items\":[");
    for (int number = 0; number < ALPHA_ITEMS; number++) {
        char title[16], doc[20];
        snprintf(title, sizeof title, "Example %d", number);
        snprintf(doc, sizeof doc, "d%015d", number);
        used += (size_t) item(s_topic_file[0] + used, sizeof s_topic_file[0] - used, number, title, doc, "8", 0);
    }
    snprintf(s_topic_file[0] + used, sizeof s_topic_file[0] - used, "]}");
    used = (size_t) snprintf(s_topic_file[1], sizeof s_topic_file[1], "{\"topic\":\"Beta\",\"items\":[");
    used += (size_t) item(s_topic_file[1] + used, sizeof s_topic_file[1] - used, 0, "Beta unchecked", "d000000000000010", "0", 0);
    used += (size_t) item(s_topic_file[1] + used, sizeof s_topic_file[1] - used, 1, "Beta skipped", "", "8", 1);
    used += (size_t) item(s_topic_file[1] + used, sizeof s_topic_file[1] - used, 2, "Beta checked", "d000000000000011", "8", 0);
    snprintf(s_topic_file[1] + used, sizeof s_topic_file[1] - used, "]}");
    static char other[256];
    snprintf(other, sizeof other, "{\"topic\":\"Other\",\"items\":[");
    item(other + strlen(other), sizeof other - strlen(other), 0, "Only one", "d000000000000020", "8", 0);
    strcat(other, "]}");
    used = (size_t) snprintf(s_topics, sizeof s_topics, "{\"topics\":[");
    for (int number = 0; number < TOPICS; number++) {
        size_t bytes = number < 2 ? strlen(s_topic_file[number]) : strlen(other);
        used += (size_t) snprintf(s_topics + used, sizeof s_topics - used, "%s{\"title\":\"%s\",\"file\":\"t%015d\",\"bytes\":%zu,\"count\":%d}",
                                  number ? "," : "", number ? TOPIC_TITLES[number] : s_first_title, number, bytes, number == 0 ? ALPHA_ITEMS : number == 1 ? 3 : 1);
    }
    snprintf(s_topics + used, sizeof s_topics - used, "]}");
    /* The harness's double holds eight rules, the latest matching one answering: the topics other than the first two share one. */
    fake_https_reply("examples/d0", s_doc);
    fake_https_reply("examples/t00000000000000", other);
    fake_https_reply("examples/t000000000000000", s_topic_file[0]);
    fake_https_reply("examples/t000000000000001", s_topic_file[1]);
    fake_https_reply("examples/" TOPICS_FILE ".json", s_topics);
    snprintf(s_index, sizeof s_index, "{\"v\":1,\"commit\":\"c\",\"classes\":{%s%s%s},\"topics\":{\"file\":\"" TOPICS_FILE "\",\"bytes\":%zu,\"count\":%d}}",
             glass ? "\"" : "", glass ? glass : "", glass ? "\":{\"file\":\"aaaaaaaaaaaaaaaa\",\"bytes\":9,\"count\":2,\"bit\":3}" : "",
             strlen(s_topics) + bytes_claimed_extra, TOPICS);
    fake_https_reply("examples/index.json", s_index);
    fake_https_reply("examples/s000000000000000.json", STATE);
}

static void settled(void)
{
    hp_settle(5000);
    hp_tick();
}

static void opened(void)
{
    unsigned views = hp_view_reads();
    hp_open("example-browser");
    hp_check(hp_view_reads() > views, "the screen is read as a view, so the row's {.t} is an expression and not text");
    settled();
}

static void relist(void)
{
    hp_emit("retry");
    settled();
}

static void into(const char *verb)
{
    hp_emit(verb);
    settled();
}

static void listing(void)
{
    serve(0, "320x240-colour");
    opened();
    hp_check(has("\"t\":\"7 Alpha\"") && has("\"t\":\"3 Beta\"") && has("\"v\":\"topic.6\"") && !has("topic.7") && !has("try."),
             "every topic is a row of one list with its count first, and no example yet");
    hp_check(has("\"scroll\":\"y\"") && has("\"each\":{\"$\":\"rows\"") && !has("page.") && !has("ex_pager") && !has("\"id\":\"ex_note\""),
             "the list scrolls, builds its rows as the engine's each, has no pager and no line");
    hp_check(fake_https_call_count() == 2, "the index and the topics file are the only reads before a tap (%d)", fake_https_call_count());
    bool plain = true;
    for (int call = 0; call < fake_https_call_count(); call++) {
        plain = plain && !strchr(fake_https_url_at(call), '?') && !strncmp(fake_https_url_at(call), BASE, strlen(BASE));
    }
    hp_check(plain, "every address is the store's examples path with no query");
}

static void topic(void)
{
    hp_emit("topic.0");
    hp_check(has("Loading Alpha..."), "a topic's tap says it is loading");
    settled();
    hp_check(has("\"id\":\"ex_title\"") && has("\"text\":\"Alpha\"") && has("\"t\":\"Example 0\"") && has("\"v\":\"try.6\"") && !has("try.7"),
             "the topic's seven examples are rows under its name");
    hp_check(has("\"id\":\"ex_items\"") && !has("ex_topics") && !has("? Example") && !has("\"id\":\"ex_note\""), "its own list, with checked examples carrying no mark");
    hp_check(fake_https_call_count() == 3, "one more read for the topic (%d)", fake_https_call_count());
}

static void running(void)
{
    hp_emit("try.0");
    hp_check(has("Loading Example 0..."), "a tap on an example says it is loading");
    settled();
    hp_check(hp_active_id() && !strcmp(hp_active_id(), "example-browser") && !strcmp(hp_doc(), DOC),
             "the example's own document is on the glass");
    hp_check(hp_state() && strstr(hp_state(), "\"n\":\"42\""), "with its sample state (%s)", hp_state() ? hp_state() : "none");
    int drawn = hp_render_count();
    hp_emit("try.1");
    hp_emit("retry");
    hp_check(hp_render_count() == drawn, "what an example emits changes nothing");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"t\":\"Example 0\"") && has("ex_items"), "back is the topic's examples again");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"t\":\"7 Alpha\"") && has("ex_topics") && !has("\"id\":\"ex_note\""),
             "back again is the topics");
}

static void marks(void)
{
    serve(0, "320x240-colour");
    relist();
    into("topic.1");
    hp_check(at("\"t\":\"Beta checked\"") < at("\"t\":\"? Beta unchecked\"") && at("\"t\":\"? Beta unchecked\"") < at("\"t\":\"! Beta skipped\""),
             "a topic lists the checked examples first, then the unchecked marked ?, then the ones that open nothing marked !");
    hp_check(has("? not checked for 320x240-colour, ! does not open"), "the line above says what the marks mean");
    int calls = fake_https_call_count();
    hp_emit("try.2");
    hp_check(has("That example is too large to send to a panel.") && fake_https_call_count() == calls && has("try.2"),
             "a tap on a ! says why, reads nothing and keeps the list");
    into("try.1");
    hp_check(!strcmp(hp_doc(), DOC), "an unchecked example opens");
    hp_check(plug_back(false) == PLUG_BACK_APP && at("\"t\":\"Beta checked\"") < at("\"t\":\"? Beta unchecked\""), "and back is the topic");
}

static void no_class(void)
{
    serve(0, NULL);
    s_wide = true;
    relist();
    hp_check(has("No example is checked for 1024x600-colour yet.") && has("\"t\":\"7 Alpha\"") && !has("\"emit\":\"retry\""),
             "a glass no example is checked for is told so above the topics, which are still listed");
    into("topic.0");
    hp_check(has("\"t\":\"? Example 0\"") && has("\"t\":\"? Example 4\"") && has("? not checked for 1024x600-colour"),
             "and every example is listed unchecked");
    into("try.0");
    hp_check(!strcmp(hp_doc(), DOC), "and opens");
    plug_back(false);
    hp_check(plug_back(false) == PLUG_BACK_APP && has("No example is checked for 1024x600-colour yet."), "back to the topics says it again");
    s_wide = false;
}

static void failures_topic(void);
static void failures_example(const char *broken);
static void failures_end(void);

static void failures(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_store_provide_defaults();
    serve(0, "320x240-colour");
    fake_https_fail_why("examples/index.json", CAP_HTTPS_ERR_NO_CONNECTION, "no tcp to host, errno 113");
    relist();
    hp_check(has("The store did not answer (no tcp to host, errno 113).") && has("\"emit\":\"retry\"") && !has("topic.0"),
             "no network: the measured reason, a Retry key and no list");
    serve(0, "320x240-colour");
    relist();
    hp_check(has("topic.0") && !has("\"emit\":\"retry\""), "Retry reads again and lists");

    serve(0, "320x240-colour");
    hp_emit("retry");
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 100;
    hp_settle(5000);
    fake_heap_internal_free = SIZE_MAX;
    hp_tick();
    hp_check(has("No memory to read the examples.") && has("\"emit\":\"retry\""), "no room for the list above the TLS reserve is said, with Retry");

    serve(0, "320x240-colour");
    fake_https_reply("examples/index.json", "{}");
    fake_https_status(404);
    relist();
    hp_check(has("Update this panel to see current examples.") && !has("\"emit\":\"retry\""),
             "a store without the layout says to update, with no Retry");

    serve(0, "320x240-colour");
    fake_https_reply("examples/index.json", "{\"v\":1,\"commit\":\"c\",\"classes\":{}}");
    relist();
    hp_check(has("The store has no list of topics yet.") && !has("topic.0") && !has("\"emit\":\"retry\""),
             "an index from before the topics is said, with no list and no Retry");

    serve(9, "320x240-colour");
    relist();
    hp_check(has("The store sent less than it said.") && !has("topic.0"), "a topics file shorter than the index says is refused");
    failures_topic();
}

static void failures_topic(void)
{
    serve(0, "320x240-colour");
    fake_https_reply("examples/" TOPICS_FILE ".json", s_topics);
    fake_https_truncate_after(40);
    relist();
    hp_check(has("The store did not answer") && !has("topic.0"), "a topics file cut short is refused");

    serve(0, "320x240-colour");
    relist();
    fake_https_fail_why("examples/t000000000000001", CAP_HTTPS_ERR_NO_CONNECTION, "no tcp to host, errno 113");
    hp_emit("topic.1");
    settled();
    hp_check(has("The store did not answer (no tcp to host, errno 113).") && has("topic.0") && has("\"emit\":\"retry\""),
             "a topic that does not arrive is said, with the topics kept and a Retry");
    serve(0, "320x240-colour");
    relist();
    hp_check(has("Beta checked") && !has("\"emit\":\"retry\""), "and Retry reads that topic again");
    plug_back(false);

    char broken[sizeof DOC];
    memset(broken, 'x', sizeof broken - 1);
    broken[sizeof broken - 1] = '\0';
    failures_example(broken);
}

static void failures_example(const char *broken)
{
    serve(0, "320x240-colour");
    fake_https_reply("examples/d000000000000001.json", broken);
    relist();
    into("topic.0");
    into("try.1");
    hp_check(has("This panel cannot read that example") && has("try.0"), "a document that does not parse is said, and the list stays");
    serve(0, "320x240-colour");
    fake_https_reply("examples/d000000000000002.json", "{}");
    relist();
    into("topic.0");
    into("try.2");
    hp_check(has("The store sent less than it said.") && has("try.0"), "a document of another size than the list says is refused");
    serve(0, "320x240-colour");
    relist();
    into("topic.0");
    hp_emit("try.3");
    hp_refuse_next_render();
    settled();
    hp_tick();
    hp_check(has("This panel cannot draw that example.") && has("\"t\":\"! Example 3\"") && has("try.0"),
             "a document the renderer refuses is said, and stays listed marked !");
    hp_emit("try.3");
    hp_check(has("This panel has no memory for that example."), "and a tap on it says why without reading");
    failures_end();
}

static void failures_end(void)
{
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 10;
    hp_emit("try.4");
    hp_settle(5000);
    hp_tick();
    fake_heap_internal_free = SIZE_MAX;
    int reads = fake_https_call_count();
    hp_emit("try.4");
    hp_check(has("This panel has no memory for that example.") && has("\"t\":\"! Example 4\"") && fake_https_call_count() == reads,
             "an example the parser has no room for on a board without PSRAM is marked !, and a tap again reads nothing");

    serve(0, "320x240-colour");
    relist();
    hp_emit("topic.0");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("topic.0") && !has("try.0"), "back while a topic loads is the topics");
    settled();
    hp_check(has("topic.0") && !has("try.0"), "and the topic that arrives late is dropped");
    hp_emit("topic.0");
    settled();
    hp_emit("try.0");
    hp_check(plug_back(false) == PLUG_BACK_APP, "back while an example loads is the topic");
    settled();
    hp_check(has("try.0") && !hp_state_str("n"), "and the document that arrives late is dropped");
    plug_back(false);
}

/* An 86 box (esp32s3, 8 MB PSRAM) as its health said on 2026-11-26: 54,407 B internal free, 4,734,516 B PSRAM free,
 * tapping voxel_house, whose document is 96,500 B as the store sends it. Its tree is built in PSRAM and its text never held. */
static void psram_board(void)
{
    static char big[96500 + 1];
    size_t head = strlen(DOC) - 1;
    memcpy(big, DOC, head);
    memset(big + head, ' ', sizeof big - 2 - head);
    big[sizeof big - 2] = '}';
    s_doc = big;
    serve(0, "320x240-colour");
    relist();
    into("topic.0");
    fake_heap_spiram_free = 4734516;
    fake_heap_internal_free = 54407;
    into("try.0");
    hp_check(hp_doc() && !strcmp(hp_doc(), big) && !has("no memory"),
             "a document larger than internal RAM opens on a board with PSRAM (%s)", hp_doc() && strlen(hp_doc()) < 200 ? hp_doc() : "the example");
    fake_heap_internal_free = SIZE_MAX;
    fake_heap_spiram_free = 0;
    s_doc = DOC;
    plug_back(false);
    plug_back(false);
}

static void tile(void)
{
    if (!plug_find("launcher")) {
        hp_skip("the set has no launcher: run with --with launcher");
        return;
    }
    serve(0, "320x240-colour");
    hp_home();
    hp_check(has("\"id\":\"open_example-browser\"") && has("\"text\":\"Examples\""), "Home offers an Examples tile");
    hp_emit("open.example-browser");
    settled();
    hp_check(!strcmp(hp_active_id(), "example-browser") && has("\"t\":\"7 Alpha\""), "the tile opens the topics");
    into("topic.0");
    hp_emit("try.2");
    settled();
    hp_check(!strcmp(hp_doc(), DOC), "a tap runs an example");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"t\":\"Example 0\""), "back is the topic");
    hp_check(plug_back(false) == PLUG_BACK_APP && has("\"t\":\"7 Alpha\""), "back again is the topics");
    hp_check(plug_back(false) != PLUG_BACK_APP && !strcmp(hp_active_id(), "launcher"), "and back once more is Home");
}

/* A title is a view's text here: its braces are the store's letters and read no state. @req SEC-30 */
static void a_titles_braces_are_letters(void)
{
    s_first_title = "Set {n}";
    serve(0, "320x240-colour");
    opened();   /* a set with a launcher left that app in front */
    relist();
    into("topic.0");
    hp_check(has("\"text\":\"Set \\\\{n\\\\}\""), "the topic's title is drawn as written (%s)", hp_doc() ? hp_doc() : "(none)");
}

int main(void)
{
    fake_reset_all();
    fake_tcp_set_up(ESP_OK);
    fake_store_provide_defaults();
    hp_boot();
    listing();
    topic();
    running();
    marks();
    no_class();
    failures();
    psram_board();
    tile();
    a_titles_braces_are_letters();
    return hp_done("example-browser (plugin)");
}
