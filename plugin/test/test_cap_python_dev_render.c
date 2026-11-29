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
    python_dev_sha256_t hash;
    uint8_t digest[32];
    char hex[65];
    python_dev_sha256_begin(&hash);
    python_dev_sha256_add(&hash, source, length);
    python_dev_sha256_end(&hash, digest);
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
    return tally();
}
