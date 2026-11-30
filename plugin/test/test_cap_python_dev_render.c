/* @req DEV-49
 *
 * lumilang.render() and lumilang.document() against the real renderer: the records build of lumilang.c (lumilang_python.inc's dev
 * renderer, the one a PANEL_DEV_PYTHON=1 image links) over the real host LVGL, the real MicroPython and the dev session.
 * The screen is read back from its record rows (each row's id and text) after every step: a document a script rendered
 * is on it, a refused one is not, and the one before it stays.
 *
 *     test_cap_python_dev_render
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python_dev.h"
#include "lumilang_records_rig.h"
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
static const cap_python_dev_host_t TRANSPORT = { publish };

static void say(const char *format, ...)
{
    char line[CAP_PYTHON_DEV_LINE_MAX];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    cap_python_dev_line(line);
}

/* One UI pass: the session's tick (lumilang.render() runs here, on this task, as on a panel) and an ack of all seen. */
static void pass(void)
{
    cap_python_dev_tick();
    if (s_last_seq > 0) say("PYACK %s %ld", s_sid, s_last_seq);
    python_dev_sleep_ms(1);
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
          strstr(s_console, "refused: set: a string is at most 1024 bytes as JSON text, escapes included\n") != NULL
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
    return tally();
}
