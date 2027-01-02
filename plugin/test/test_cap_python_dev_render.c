/* @req DEV-49
 *
 * lumilang.render() and lumilang.document() against the records build of lumilang.c over the real host LVGL and MicroPython: the
 * screen is read back from its rows after every step. Last, under the real plugin runtime and dev-python, a clock in
 * front must not draw over a rendered document.
 *
 *     test_cap_python_dev_render
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_mqtt.h"
#include "cap_python_dev.h"
#include "lumilang_records_rig.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "plug.h"
#include "python_dev.h"
#include "python_dev_event.h"

/* ------------------------------------------------------------------ the transport: acks everything -- */

static char s_sid[9];
static char s_console[16384];
static size_t s_console_length;
static char s_done[16], s_detail[200];
static long s_src_next, s_last_seq;

static bool publish(const char *json, size_t length)
{
    (void) length;
    char ev[16], b64[CAP_PYTHON_DEV_CHUNK_B64 + 8];
    event_text(json, "ev", ev, sizeof ev);
    long seq = event_number(json, "seq");
    if (seq > s_last_seq) s_last_seq = seq;
    if (!strcmp(ev, "out")) {
        uint8_t bytes[CAP_PYTHON_DEV_CHUNK_BYTES];
        long got = python_dev_base64_decode(event_text(json, "b64", b64, sizeof b64), bytes, sizeof bytes);
        if (got > 0 && s_console_length + (size_t) got < sizeof s_console) {
            memcpy(s_console + s_console_length, bytes, (size_t) got);
            s_console_length += (size_t) got;
            s_console[s_console_length] = '\0';
        }
    } else if (!strcmp(ev, "ack")) {
        s_src_next = event_number(json, "next");
    } else if (!strcmp(ev, "done")) {
        event_text(json, "result", s_done, sizeof s_done);
        event_text(json, "detail", s_detail, sizeof s_detail);
    }
    return true;
}
static const cap_python_dev_host_t TRANSPORT = { .publish = publish };

static void say(const char *format, ...)
{
    char line[CAP_PYTHON_DEV_LINE_MAX];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    cap_python_dev_line(line);
}

static void (*s_ui_tick)(void) = cap_python_dev_tick;   /* plug_tick() once the plugin runtime is up */
static unsigned s_pass_ms = 1;

/* One UI pass: the session's tick (lumilang.render() runs here, on this task, as on a panel) and an ack of all seen. */
static void pass(void)
{
    s_ui_tick();
    if (s_last_seq > 0) say("PYACK %s %ld", s_sid, s_last_seq);
    python_dev_sleep_ms(s_pass_ms);
}

static void run(const char *sid, const char *source)
{
    snprintf(s_sid, sizeof s_sid, "%s", sid);
    s_console_length = 0;
    s_console[0] = '\0';
    s_done[0] = '\0';
    s_src_next = s_last_seq = 0;
    size_t length = strlen(source);
    uint8_t digest[32];
    char hex[65];
    python_dev_sha256(source, length, digest);
    for (int index = 0; index < 32; index++) sprintf(hex + index * 2, "%02x", digest[index]);
    say("PYRUN %s %zu %s", sid, length, hex);
    for (size_t at = 0; at < length; at += CAP_PYTHON_DEV_CHUNK_BYTES) {
        size_t take = length - at < CAP_PYTHON_DEV_CHUNK_BYTES ? length - at : CAP_PYTHON_DEV_CHUNK_BYTES;
        char b64[CAP_PYTHON_DEV_CHUNK_B64 + 4];
        python_dev_base64_encode((const uint8_t *) source + at, take, b64, sizeof b64);
        say("PYSRC %s %zu %s", sid, at, b64);
        while ((size_t) s_src_next < at + take) pass();   /* one chunk in flight: well inside the window */
    }
    say("PYGO %s", sid);
    for (int spin = 0; !s_done[0] && spin < 5000; spin++) pass();
}

/* The screen as its shown record rows read after a frame: "id:text" per row with an id or a text, in row order. */
static const char *screen(void)
{
    static char out[4096];
    out[0] = '\0';
    rig_run(rig_now() + 5);
    lumilang_dump_record_t row;
    for (int index = 0; rig_row(index, &row); index++) {
        const char *id = row.id && row.id[0] ? row.id : NULL, *text = row.text && row.text[0] ? row.text : NULL;
        size_t used = strlen(out);
        if (!row.hidden && (id || text)) snprintf(out + used, sizeof out - used, "[%s:%s]", id ? id : "", text ? text : "");
    }
    return out;
}

/* @req DEV-49 A second run renders the document the first left up: its state shows, not what was written to it. */
static void rendered_again(void)
{
    static const char RENDER[] = "import lumilang\n"
                                 "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [\n"
                                 "    {'type': 'label', 'id': 'count', 'text': 'count {count}'}, {'type': 'label', 'id': 'note', 'text': 'note {note}'},\n"
                                 "    {'type': 'row', 'id': 'go', 'width': '10mm', 'height': '10mm', 'on': {'tap': {'set': {'note': 'tapped'}}}}]}},\n"
                                 "    state={'count': 0, 'note': 'none'})\n";
    char source[sizeof RENDER + 80];
    snprintf(source, sizeof source, "%slumilang.set(count=4)\n", RENDER);
    run("a1", source);
    for (int spin = 0; spin < 20; spin++) pass();
    rig_finger_on("go", true, 5, 5, rig_now() + 10);
    rig_finger_on("go", false, 5, 5, rig_now() + 60);
    for (int spin = 0; spin < 20; spin++) pass();
    check("the first run's set and the tap's show", strstr(screen(), "[count:count 4][note:note tapped]") != NULL, screen());
    snprintf(source, sizeof source, "%sprint('read', lumilang.get('count'), lumilang.get('note'))\n", RENDER);
    run("a2", source);
    check("the same document rendered again shows and reads its state alone",
          strstr(screen(), "[count:count 0][note:note none]") != NULL && strstr(s_console, "read 0 none\n") != NULL, screen());
}

static void render_from_python(void)
{
    lumilang_report_t report;
    rig_load("{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"before\",\"text\":\"pushed\"}}", NULL, &report);
    check("a pushed document is up first", strstr(screen(), "[before:pushed]") != NULL, screen());

    run("r1", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'py', 'text': 'from python'}})\n"
              "d = lumilang.document()\n"
              "print('root', d['root']['id'], d['root']['text'])\n");
    printf("  console: %s", s_console);
    check("the session ran", !strcmp(s_done, "ok"), s_detail);
    check("the script's document is on the tree", strstr(screen(), "[py:from python]") != NULL, screen());
    check("the pushed one is gone", strstr(screen(), "[before:") == NULL, screen());
    check("lumilang.document() read it back", strstr(s_console, "root py from python\n") != NULL, s_console);

    run("r2", "import lumilang\n"
              "try:\n    lumilang.render('{\"lumilang\":1,\"root\":{\"type\":\"label\",\"text\":')\n"
              "except ValueError as e:\n    print('refused:', e)\n"
              "try:\n    lumilang.render({'lumilang': 1, 'root': {'type': 'no-such-node', 'id': 'bad'}})\n"
              "except ValueError as e:\n    print('refused:', e)\n"
              "print('kept', lumilang.document()['root']['text'])\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'py', 'text': 'x', 'bogus': 1}})\n");
    printf("  console: %s", s_console);
    check("a document that does not parse is refused with where it broke",
          strstr(s_console, "refused: render: lumilang_load refused it") != NULL && strstr(s_console, "line ") != NULL, s_console);
    check("an unknown node type is refused (lumilang_load's own refusal; its log names the type)",
          strstr(s_console, "refused: render: lumilang_load refused it (ESP_ERR_INVALID_RESPONSE)") != NULL, s_console);
    check("the previous document stays, on the tree and to lumilang.document()",
          strstr(screen(), "[py:from python]") != NULL && strstr(s_console, "kept from python\n") != NULL, screen());
    check("an unknown property, accepted by a push, is refused here; uncaught, a traceback that ends the session as error",
          !strcmp(s_done, "error") && strstr(s_console, "Traceback") != NULL && strstr(s_console, "ValueError: render:") != NULL && strstr(s_console, "unknown propert") != NULL,
          s_console);
    check("and the screen is still the one before it", strstr(screen(), "[py:from python]") != NULL, screen());
}

#define LABEL_DRAWN 255   /* LUMILANG_TEXT_MAX - 1 (lumilang_internal.h): what a label draws of a value */

/* @req PLG-120 */
static void long_values(void)
{
    run("r3", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [{'type': 'label', 'id': 'track', 'text': '{track}'},\n"
              "              {'type': 'label', 'id': 'long', 'text': '{long}'}, {'type': 'label', 'id': 'lines', 'text': '{lines}'}]}},\n"
              "             state={'track': 'short', 'long': 'short', 'lines': 'short'})\n"
              "lumilang.set(track='Muster ' + 'A' * 180 + ' \"quoted\" back\\\\slash', long='B' * 600, lines='one' + chr(9) + 'two' + chr(1))\n"
              "try:\n    lumilang.set(track='C' * 1100)\nexcept ValueError as e:\n    print('refused:', e)\n");
    for (int spin = 0; spin < 20; spin++) pass();
    char expected[300] = "[track:Muster ";
    memset(expected + strlen(expected), 'A', 180);
    strcat(expected, " \"quoted\" back\\slash]");
    check("a 210-byte value with quotes and a backslash reaches its label whole", strstr(screen(), expected) != NULL, screen());
    char drawn[300] = "[long:";
    memset(drawn + strlen(drawn), 'B', LABEL_DRAWN);
    strcat(drawn, "]");
    check("a 600-byte value is held, and drawn up to LumiLang's 255-byte text bound", strstr(screen(), drawn) != NULL, screen());
    check("a tab, written as JSON's short escape, and another control character reach the label as set",
          strstr(screen(), "[lines:one\ttwo\x01]") != NULL, screen());
    check("a value over 1024 bytes of JSON text is a ValueError, and the one before stays",
          strstr(s_console, "refused: set: a value is at most 1024 bytes as JSON text, escapes included\n") != NULL
              && strstr(screen(), expected) != NULL, s_console);
}

/* The Sonos room chip: a ternary over values the script sets later, none of them declared by the document. @req PLG-125 */
static void late_values(void)
{
    run("r4", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [\n"
              "    {'type': 'label', 'id': 'chip', 'text': '{sel == 1 ? r1 : (sel == 2 ? r2 : r3)}'},\n"
              "    {'type': 'label', 'id': 'artist', 'text': '{artist}'}]}})\n"
              "lumilang.set(ok=1, n=0, sel=1, artist='')\n"
              "named = {'n': 2, 'sel': 1}\n"
              "for slot in range(3):\n    named[f'r{slot + 1}'] = ['Muster', 'Testzimmer', ''][slot]\n"
              "lumilang.set(**named)\n"
              "lumilang.set(artist='Muster ist still')\n");
    for (int spin = 0; spin < 20; spin++) pass();
    check("a ternary over values set after it was first read shows the room", strstr(screen(), "[chip:Muster]") != NULL, screen());
}

/* @req UI-57 Sonos's writes in its own order: 18 keys at start, the rooms, then the player's every second; the room
 * went blank on glass (#4745). */
static void many_keys(void)
{
    run("r5", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [\n"
              "    {'type': 'label', 'id': 'chip', 'text': '{sel == 1 ? r1 : (sel == 2 ? r2 : (sel == 3 ? r3 : r4))}'}]}})\n"
              "lumilang.set(ok=1, n=0, sel=1, picker=0, vdrag=0, play=0, idle=1, switching=1, status='s', track='t',\n"
              "          artist='', album='', note='', vol=0, pos=0, cov=0, has_art=0, art='')\n"
              "lumilang.set(n=3, sel=3, r1='Fiktiv', r2='Muster', r3='Muster', r4='', r5='', r6='')\n"
              "for second in range(4):\n"
              "    lumilang.set(ok=1, switching=0, note='', idle=1, play=0, vol=62, status='Bereit', cov=second, pos=0,\n"
              "              elapsed='0:00', length='0:00', track='Nichts', artist='Muster ist still', album='a')\n");
    for (int spin = 0; spin < 20; spin++) pass();
    check("Sonos's 26 written keys in its order: the room still shows", strstr(screen(), "[chip:Muster]") != NULL, screen());
}

/* @req UI-57 A script adds 64 keys to its document at most: the next raises MemoryError, and keys it already wrote still take
 * writes. */
static void script_bound(void)
{
    run("r6", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [\n"
              "    {'type': 'label', 'id': 'last', 'text': '{k0}'}, {'type': 'label', 'id': 'top', 'text': '{k63}'}]}})\n"
              "written = 0\n"
              "try:\n"
              "    for index in range(100):\n"
              "        lumilang.set(**{'k' + str(index): index})\n"
              "        lumilang.get('k0')\n"
              "        written = index\n"
              "except MemoryError:\n"
              "    lumilang.set(k0=written)\n");
    for (int spin = 0; spin < 40; spin++) pass();
    check("a script's 65th key raises MemoryError; the 64 it wrote stay and still take writes",
          strstr(screen(), "[last:64]") != NULL && strstr(screen(), "[top:63]") != NULL, screen());
}

/* @req PLG-124 A tap's `set` and the script's answer to the same key: the answer shows on the next frame, not when the
 * tap's value would settle (Sonos's room tap sets status "Wechsle", its refresh writes the room's). */
static void tap_then_answer(void)
{
    run("r7", "import lumilang\n"
              "lumilang.render({'lumilang': 1, 'root': {'type': 'col', 'children': [\n"
              "    {'type': 'row', 'id': 'go', 'width': '10mm', 'height': '10mm',\n"
              "     'on': {'tap': {'set': {'status': 'Wechsle'}, 'emit': 'room'}}},\n"
              "    {'type': 'label', 'id': 'status', 'text': '{status}'}]}}, state={'status': 'start'})\n"
              "lumilang.set(status='Bereit')\n"
              "lumilang.on('room', lambda: lumilang.set(status='Spielt'))\n");
    for (int spin = 0; spin < 20; spin++) pass();
    check("the script's first value is up", strstr(screen(), "[status:Bereit]") != NULL, screen());
    rig_finger_on("go", true, 5, 5, rig_now() + 10);
    rig_finger_on("go", false, 5, 5, rig_now() + 60);
    uint32_t lifted = rig_now();
    for (int spin = 0; spin < 800 && !strstr(screen(), "[status:Spielt]"); spin++) pass();   /* screen() runs 5 ms of frames */
    uint32_t shown = rig_now() - lifted;
    printf("  the script's answer showed after %u ms of frames\n", (unsigned) shown);
    check("the script's answer replaces the tap's value at once, long before 3 s of settling",
          strstr(screen(), "[status:Spielt]") != NULL && shown < 1000, screen());
    say("PYSTOP %s", s_sid);
    for (int spin = 0; spin < 50 && !s_done[0]; spin++) pass();
}

/* ------------------------------------------------ the plugin runtime with a clock in front -- @req DEV-49 */

static unsigned s_clock_ticks, s_clock_taps;

static const char *clock_view(void) { return "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"clock\",\"text\":\"{now}\"}}"; }

/* As clock-faces: a new state every time, through plug_refresh(). */
static void clock_tick(void)
{
    char state[24];
    snprintf(state, sizeof state, "{\"now\":\"%u\"}", ++s_clock_ticks);
    plug_refresh(state);
}

static void clock_event(const char *verb) { s_clock_taps += !strcmp(verb, "tap"); }

static const plug_api_t CLOCK = { .view = clock_view, .event = clock_event, .tick = clock_tick };
extern const plug_api_t dev_python_api;
const plug_entry_t g_plug_set[] = {
    { "dev-python", "1", "Dev", "", "any", PLUG_LIBRARY, false, &dev_python_api, NULL },
    { "clock", "1", "Clock", "", "any", PLUG_APP, true, &CLOCK, NULL },
};
const size_t g_plug_count = sizeof g_plug_set / sizeof g_plug_set[0];
const char g_plug_set_id[] = "test", g_plug_set_canon[] = "test";
void plug_release_owner(const char *owner) { (void) owner; }

/* What plug.c and dev-python link on a panel: the transport used here, and jobs nothing here submits. */
bool cap_control_register(const char *prefix, cap_control_fn handler) { (void) prefix, (void) handler; return true; }
bool cap_mqtt_connected(void) { return true; }
bool cap_mqtt_publish(const char *leaf, const char *bytes, size_t length, int qos, bool retain)
{
    (void) leaf, (void) qos, (void) retain;
    return publish(bytes, length);
}
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size) { (void) length, (void) item_size; return NULL; }
BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t wait) { (void) queue, (void) item, (void) wait; return pdFALSE; }
BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t wait) { (void) queue, (void) item, (void) wait; return pdFALSE; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return NULL; }   /* plug.c's stack watch, idle here */
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task) { (void) task; return 0; }   // namecheck: ok FreeRTOS names it
BaseType_t xTaskCreate(TaskFunction_t body, const char *name, uint32_t stack, void *context, UBaseType_t priority, TaskHandle_t *task)
{
    (void) body, (void) name, (void) stack, (void) context, (void) priority, (void) task;
    return pdFALSE;
}

/* main.c's render(), as far as these two plugins reach it. */
static void draw(const plug_entry_t *app, const char *state_json)
{
    lumilang_report_t report;
    lumilang_load(app->api->view(), state_json, &report);
}

/* The fault on glass: lumilang.render() succeeded and the clock in front drew over it on its next refresh. */
static void rendered_document_keeps_the_screen(void)
{
    plug_set_render(draw);
    plug_start_all();   /* dev-python's init() lends the session its own transport, as on a panel */
    plug_home();
    s_ui_tick = plug_tick;
    s_pass_ms = 21;   /* dev-python's 20 ms wakeup is due on every pass */
    pass();
    plug_dispatch("tap");
    check("the clock is in front: drawn, and a tap reaches it", strstr(screen(), "[clock:") && s_clock_taps == 1, screen());
    run("f1", "import lumilang\n"
              "try:\n    lumilang.render({'lumilang': 1, 'root': {'type': 'no-such-node', 'id': 'bad'}})\n"
              "except ValueError:\n    pass\n");
    check("a refused render leaves the clock in front", plug_active() && strstr(screen(), "[clock:"), screen());
    static const char APP[] = "import lumilang\nlumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'own', 'text': 'x'}})\n";
    python_app_start(APP, sizeof APP - 1);
    for (int spin = 0; python_app_running() && spin < 5000; spin++) pass();
    check("an app's own render() closes no app", plug_active() != NULL, screen());
    run("f2", "import lumilang\nlumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'py', 'text': 'held'}})\n");
    for (int spin = 0; spin < 20; spin++) pass();
    check("a dev run's document stays up after the run: the clock does not draw over it",
          !strcmp(s_done, "ok") && strstr(screen(), "[py:held]"), screen());
    plug_dispatch("tap");
    check("and its taps do not reach the clock", s_clock_taps == 1, screen());
    plug_back_t back = plug_back(false);
    pass();
    check("BACK returns to the clock, which draws again", back == PLUG_BACK_POPPED && strstr(screen(), "[clock:"), screen());
}

int main(void)
{
    world();
    lumilang_python_up();
    if (!cap_python_dev_up(&TRANSPORT) || !cap_python_dev_arm(5)) {
        printf("the dev session would not start\n");
        return 1;
    }
    rendered_again();
    render_from_python();
    long_values();
    late_values();
    many_keys();
    script_bound();
    tap_then_answer();
    rendered_document_keeps_the_screen();
    return tally();
}
