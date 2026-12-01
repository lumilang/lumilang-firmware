/* @req APP-21
 *
 * An installed app's lumilang.render() and lumilang.document() against the real renderer, as the Android app builds them:
 * the records build of lumilang.c over the real host LVGL, the session without PANEL_DEV_PYTHON and with
 * PANEL_PYTHON_SESSION, and the script lent the network grant as python-host lends it.
 *
 *     test_cap_python_app_render
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cap_python.h"
#include "lumilang_records_rig.h"
#include "python_dev.h"

/* Frames, with real time between them: the app's worker runs on a thread of its own. */
static void frames(int count)
{
    for (int _ = 0; _ < count; _++) {
        usleep(2000);
        rig_run(rig_now() + 40);
    }
}

/* Frames until the shown record `id` reads `text`. */
static bool reads(const char *id, const char *text)
{
    for (int spin = 0; spin < 500; spin++) {
        if (!strcmp(rig_text(id), text)) return true;
        frames(1);
    }
    return false;
}

/* A document up: a label `first` and `source` as its script. The grant is lent for `lent`'s bytes: `source` for the
 * app's own script, other bytes for a script that has none while an app's grant is out. */
static void open_app(const char *source, const char *lent)
{
    static char document[8192];
    size_t used = (size_t) snprintf(document, sizeof document, "{\"lumilang\":1,\"id\":\"app\",\"root\":{\"type\":\"label\","
                                    "\"id\":\"first\",\"text\":\"{first}\"},\"script\":\"");
    for (const char *at = source; *at && used + 8 < sizeof document; at++) {
        if (*at == '"' || *at == '\\') document[used++] = '\\';
        if (*at == '\n') {
            document[used++] = '\\';
            document[used++] = 'n';
        } else {
            document[used++] = *at;
        }
    }
    snprintf(document + used, sizeof document - used, "\"}");
    uint8_t digest[32];
    python_dev_sha256(lent, strlen(lent), digest);
    cap_python_lend_network(digest);
    lumilang_report_t report;
    rig_load(document, "{\"first\":\"the app's own\"}", &report);
}

/* The app left, as for the home screen. */
static void leave(void)
{
    lumilang_report_t report;
    rig_load("{\"lumilang\":1,\"id\":\"home\",\"root\":{\"type\":\"label\",\"id\":\"home\",\"text\":\"home\"}}", NULL, &report);
    cap_python_lend_network(NULL);
    frames(50);
}

#define SCREEN "{'lumilang': 1, 'id': 'two', 'root': {'type': 'col', 'children': [\n" \
    "  {'type': 'label', 'id': 'count', 'text': 'count {count}'}, {'type': 'label', 'id': 'note', 'text': '{note}'},\n" \
    "  {'type': 'row', 'id': 'go', 'width': '10mm', 'height': '10mm', 'on': {'tap': {'emit': 'go'}}}]}}"

/* The script opened as its own app, which is what lends it the grant. */
static void open_granted(const char *source) { open_app(source, source); }

static void renders_and_runs_on(void)
{
    open_granted("import lumilang\n"
                 "lumilang.render(" SCREEN ", state={'count': 0, 'note': 'rendered'})\n"
                 "lumilang.set(count=4, note=lumilang.document()['id'])\n"
                 "lumilang.on('go', lambda: lumilang.set(note='tapped'))\n");
    check("an app's render shows", reads("count", "count 4"), rig_text("count"));
    check("lumilang.document() reads it back, and a set() after the render shows", reads("note", "two"), rig_text("note"));
    check("the app is still running", cap_python_running(), cap_python_report());
    rig_finger_on("go", true, 5, 5, rig_now() + 10);
    rig_finger_on("go", false, 5, 5, rig_now() + 60);
    check("a tap on the rendered screen reaches its handler", reads("note", "tapped"), rig_text("note"));
    leave();
}

static void refused_and_scripted(void)
{
    open_granted("import lumilang\n"
                 "try:\n    lumilang.render({'lumilang': 1, 'root': {'type': 'no-such-node'}})\n"
                 "except ValueError:\n    lumilang.set(first='refused')\n"
                 "lumilang.on('go', lambda: None)\n");
    check("a refused render raises, the app's screen stays and the app runs on", reads("first", "refused"), rig_text("first"));
    leave();
    open_granted("import lumilang\n"
                 "lumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'other', 'text': '{other}'},\n"
                 "              'script': 'import lumilang\\nlumilang.set(other=\"its script ran\")'}, state={'other': 'quiet'})\n"
                 "lumilang.every(50, lambda: None)\n");
    check("a rendered document shows", reads("other", "quiet"), rig_text("other"));
    frames(100);
    check("and its script is not run", !strcmp(rig_text("other"), "quiet"), rig_text("other"));
    check("the app is still running", cap_python_running(), cap_python_report());
    leave();
}

static void leaving_stops_it(void)
{
    open_granted("import lumilang\n"
                 "turn = 0\n"
                 "while True:\n"
                 "    turn += 1\n"
                 "    lumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'loop', 'text': 'turn {turn}'}}, state={'turn': turn})\n");
    bool rendering = false;
    for (int spin = 0; spin < 500 && !rendering; spin++, frames(1)) rendering = !strncmp(rig_text("loop"), "turn ", 5);
    check("an app renders again and again", rendering, rig_text("loop"));
    leave();
    frames(100);
    check("left, it renders no more over the next screen", !strcmp(rig_text("home"), "home"), rig_text("home"));
    check("and is stopped", !cap_python_running(), cap_python_report());
}

/* The next app is opened and ticked at once, while the left app's worker still sleeps on its render (it polls every
 * 2 ms): twenty turns, since one may lose that race. */
static void left_for_another_app(void)
{
    bool kept = true;
    for (int turn = 0; turn < 20 && kept; turn++) {
        open_granted("import lumilang\n"
                     "while True:\n"
                     "    lumilang.render({'lumilang': 1, 'root': {'type': 'label', 'id': 'loop', 'text': 'looping'}})\n");
        kept = reads("loop", "looping");
        usleep(20000);   /* no frame: a render now waits for one */
        open_granted("import lumilang\nlumilang.every(50, lambda: None)\n");
        cap_python_tick(rig_now());
        kept = kept && !strcmp(rig_text("first"), "the app's own");
        leave();
    }
    check("a waiting render of the app left does not replace the next app's screen", kept, rig_text("loop"));
}

static void no_grant_no_render(void)
{
    open_app("import lumilang\n"
             "lumilang.set(first=str(hasattr(lumilang, 'render')) + str(hasattr(lumilang, 'document')))\n", "an app's script");
    check("a script without the grant has neither render nor document", reads("first", "FalseFalse"), rig_text("first"));
    leave();
}

int main(void)
{
    world();
    lumilang_python_up();
    renders_and_runs_on();
    refused_and_scripted();
    leaving_stops_it();
    left_for_another_app();
    no_grant_no_render();
    return tally();
}
