/* The panel's console strip (NET-3) and FPS graph (UI-33) as documents in their named layers, on the records build:
 * what each shows, where, that a press passes through them, that each is loaded once from the packed screens and patched
 * after, that a screen swap keeps them, that a layer closed and loaded again draws only its new document, and that every
 * named layer holds a document at once; and the navigation bar loaded from its plain text, not the bundle.
 * @req NET-3 @req UI-33 @req UI-162 @req FMT-31 */
#include <stdio.h>
#include <string.h>

enum { GLASS_WIDTH = 480, GLASS_HEIGHT = 320, REFRESH_MS = 33 };   /* world()'s glass (lumilang_records_rig.h) */

#include "lumilang_records_rig.h"

static int s_layer_loads;

static lumilang_err_t counted_layer_load(const char *name, const char *doc_json, const char *state_json, lumilang_report_t *report)
{
    s_layer_loads++;
    return lumilang_layer_load(name, doc_json, state_json, report);
}

static char s_patched[64];

static lumilang_err_t kept_layer_patch(const char *name, const char *state_json)
{
    if (!strcmp(name, "sys_fps")) snprintf(s_patched, sizeof s_patched, "%s", state_json);
    return lumilang_layer_patch(name, state_json);
}

#define lumilang_layer_load counted_layer_load
#define lumilang_layer_patch kept_layer_patch
#define TAG builtin_doc_tag   /* each panel file names its own TAG */
#include "../main/builtin_doc.c"
#undef TAG
#include "../main/fps_overlay.c"
#undef lumilang_layer_patch
static bool s_patch_refused;

static lumilang_err_t refusable_layer_patch(const char *name, const char *state_json)
{
    return s_patch_refused ? LUMILANG_ERR_NO_MEM : lumilang_layer_patch(name, state_json);
}

#define lumilang_layer_patch refusable_layer_patch
#include "../main/net_console.c"
#undef lumilang_layer_patch
#include "lumibundle.h"

static const char *const LAYER_NAMES[] = {"sys_settings", "sys_nav", "sys_overlay", "sys_gesture", "sys_console", "sys_fps"};
static char s_heard[32];

static void heard(const lumilang_event_t *event) { snprintf(s_heard, sizeof s_heard, "%s", event->verb ? event->verb : ""); }

static const char *console_text(lumilang_dump_record_t *row)
{
    return rig_record_in(rig_overlay(), "sys_lines", row) && row->text ? row->text : "(none)";
}

static void the_console_shows_the_last_four_lines_along_the_bottom(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t row;
    rig_load("{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"app\",\"width\":\"fill\",\"height\":\"fill\",\"on\":{\"tap\":\"app\"}}}",
             NULL, &report);
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("the console strip is not up before a line is logged");
    if (strcmp(console_text(&row), "(none)")) broke("it shows \"%s\".", row.text);
    else passed();

    net_console_log("mqtt connected");
    net_console_log("control: {\"verb\":\"tap\"} \\ ok");
    net_console_log("a tab\there");
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("logged lines show oldest first, quotes and backslashes as written, a control character as a space");
    const char *want = "mqtt connected\ncontrol: {\"verb\":\"tap\"} \\ ok\na tab here";
    if (strcmp(console_text(&row), want)) broke("it shows \"%s\", not \"%s\".", row.text ? row.text : "(none)", want);
    else passed();

    int32_t width = GLASS_WIDTH, height = GLASS_HEIGHT;
    start("the strip's text lies inside the 74 px along the bottom of the glass, across its width");
    if (row.area.y1 < height - 74 || row.area.y2 >= height || row.area.x1 > 4 || row.area.x2 < width - 5)
        broke("its text box is (%d, %d)..(%d, %d) on a %dx%d glass.", (int) row.area.x1, (int) row.area.y1, (int) row.area.x2,
              (int) row.area.y2, (int) width, (int) height);
    else passed();

    lumilang_on_event(heard);
    s_heard[0] = '\0';
    rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
    lumilang_on_event(NULL);
    start("a press on the strip reaches the app under it");
    if (strcmp(s_heard, "app")) broke("the press reported \"%s\".", s_heard);
    else passed();

    int loads = s_layer_loads;
    for (int line = 4; line <= 9; line++) net_console_log("line %d", line);
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("six more lines leave the newest four, patched in, not loaded again");
    if (strcmp(console_text(&row), "line 6\nline 7\nline 8\nline 9") || s_layer_loads != loads)
        broke("it shows \"%s\" after %d loads.", row.text ? row.text : "(none)", s_layer_loads - loads);
    else passed();
}

static void the_console_survives_a_screen_swap(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t row;
    rig_screen_replace();
    rig_load("{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"other\",\"width\":\"fill\",\"height\":\"fill\"}}", NULL, &report);
    net_console_log("after the swap");
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("after the screen is swapped and another app loads, a logged line still shows");
    if (strcmp(console_text(&row), "line 7\nline 8\nline 9\nafter the swap")) broke("it shows \"%s\".", row.text ? row.text : "(none)");
    else passed();
}

static void the_console_goes_a_minute_after_its_last_line(void)
{
    lumilang_dump_record_t row;
    net_console_log("one more");
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 50000);
    net_console_service((uint32_t) rig_now());
    start("the strip still stands 50 s after its last line");
    if (!strcmp(console_text(&row), "(none)")) broke("it is gone.");
    else passed();
    rig_run(rig_now() + 11000);
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("and is gone by itself after a minute");
    if (strcmp(console_text(&row), "(none)")) broke("it shows \"%s\".", row.text);
    else passed();
    net_console_log("back");
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    start("the next line brings it back with the lines before it");
    if (!strstr(console_text(&row), "one more\nback")) broke("it shows \"%s\".", row.text ? row.text : "(none)");
    else passed();
}

static void the_fps_graph_is_a_trend_in_the_top_right_corner(void)
{
    lumilang_dump_record_t row;
    int32_t width = GLASS_WIDTH;
    fps_overlay_set_enabled(true);
    rig_run(rig_now() + 5);
    bool shown = rig_record_in(rig_overlay(), "sys_trend", &row);
    start("on, the graph's trend lies inside its 80x30 card 2 px in from the top right corner");
    if (!fps_overlay_enabled() || !shown || row.area.x2 > width - 3 || row.area.x1 < width - 82 || row.area.y1 < 2 || row.area.y2 > 31)
        broke("enabled %d, shown %d, at (%d, %d)..(%d, %d).", fps_overlay_enabled(), shown, (int) row.area.x1, (int) row.area.y1,
              (int) row.area.x2, (int) row.area.y2);
    else passed();

    int loads = s_layer_loads;
    rig_run(rig_now() + 3 * FPS_SAMPLE_MS);
    start("samples patch the graph's state and never load it again");
    if (!rig_record_in(rig_overlay(), "sys_trend", &row) || s_layer_loads != loads || !fps_overlay_enabled())
        broke("shown %d, %d loads in three samples.", rig_record_in(rig_overlay(), "sys_trend", &row), s_layer_loads - loads);
    else passed();

    fps_overlay_set_enabled(false);
    rig_run(rig_now() + 5);
    start("off, the graph is gone and the console stays");
    lumilang_dump_record_t lines;
    const char *said = console_text(&lines);
    if (fps_overlay_enabled() || rig_record_in(rig_overlay(), "sys_trend", &row) || !strcmp(said, "(none)"))
        broke("enabled %d, the console shows \"%s\".", fps_overlay_enabled(), said);
    else passed();
}

/* The last reading of the next `samples` samples, with `each` run at the start of each. */
static const char *reading_after(int samples, void (*each)(void))
{
    for (int sample = 0; sample < samples; sample++) {
        if (each) each();
        rig_run(rig_now() + FPS_SAMPLE_MS);
    }
    return s_patched;
}

/* A change in a layer's text: a document's own redraw, as an animation asks. */
static void touch_the_screen(void)
{
    static int beat;
    char state[24];
    snprintf(state, sizeof state, "{\"n\":%d}", ++beat);
    lumilang_layer_patch("sys_overlay", state);
}

static void the_fps_graph_says_whether_frames_were_late(void)
{
    lumilang_report_t report;
    rig_load("{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"app\",\"width\":\"fill\",\"height\":\"fill\"}}", NULL, &report);
    lumilang_layer_load("sys_overlay", "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"beat\",\"text\":\"{n}\"}}", "{\"n\":0}", &report);
    fps_overlay_set_enabled(true);
    rig_run(rig_now() + 4 * FPS_SAMPLE_MS);
    start("a settled screen reads the full rate and idle, drawn muted");
    if (strcmp(reading_after(3, NULL), "{\"fps\":30,\"idle\":1}")) broke("it reads %s.", s_patched);
    else passed();

    /* an animation at the refresh period: a change each 33 ms */
    char said[64];
    for (uint32_t at = rig_now(); rig_now() < at + FPS_SAMPLE_MS - 5;) {
        touch_the_screen();
        rig_run(rig_now() + REFRESH_MS);
    }
    rig_run(rig_now() + 10);
    snprintf(said, sizeof said, "%s", s_patched);
    start("an animation drawing every refresh period reads the full rate, not idle");
    if (strcmp(said, "{\"fps\":30,\"idle\":0}")) broke("it reads %s.", said);
    else passed();

    rig_slow_draws(90);
    for (uint32_t at = rig_now(); rig_now() < at + 2 * FPS_SAMPLE_MS;) {
        touch_the_screen();
        rig_run(rig_now() + REFRESH_MS);
    }
    snprintf(said, sizeof said, "%s", s_patched);
    start("frames that take 90 ms to draw read their real 10 to 15 FPS, not idle");
    unsigned fps = 0;
    if (sscanf(said, "{\"fps\":%u", &fps) != 1 || fps > 15 || fps < 5 || !strstr(said, "\"idle\":0")) broke("it reads %s.", said);
    else passed();
    rig_slow_draws(0);

    rig_run(rig_now() + 4 * FPS_SAMPLE_MS);
    start("once the screen settles again it reads full and idle");
    if (strcmp(reading_after(3, NULL), "{\"fps\":30,\"idle\":1}")) broke("it reads %s.", s_patched);
    else passed();
    fps_overlay_set_enabled(false);
    lumilang_layer_close("sys_overlay");
    rig_run(rig_now() + 5);
}

static void a_layer_closed_and_loaded_again_draws_only_its_new_document(void)
{
    static const char FIRST[] = "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"first\",\"text\":\"first\"}}";
    static const char SECOND[] = "{\"lumilang\":1,\"root\":{\"type\":\"label\",\"id\":\"second\",\"text\":\"second\"}}";
    lumilang_report_t report;
    lumilang_dump_record_t row;
    bool shown[2] = {false, false};
    for (int freed = 0; freed < 2; freed++) {   /* loaded again before, then after, the close's deferred free runs */
        lumilang_layer_load("sys_overlay", FIRST, NULL, &report);
        rig_run(rig_now() + 5);
        lumilang_layer_close("sys_overlay");
        if (freed) rig_run(rig_now() + 5);
        bool loaded = lumilang_layer_load("sys_overlay", SECOND, NULL, &report) == LUMILANG_OK;
        rig_run(rig_now() + 5);
        shown[freed] = loaded && rig_record_in(rig_overlay(), "second", &row) && !rig_record_in(rig_overlay(), "first", &row);
    }
    lumilang_layer_close("sys_overlay");
    rig_run(rig_now() + 5);
    start("a layer closed and loaded again draws its new document alone, loaded before and after the close's free runs");
    if (!shown[0] || !shown[1]) broke("before the free %d, after it %d.", shown[0], shown[1]);
    else passed();
}

static void every_named_layer_holds_a_document_at_once(void)
{
    enum { LAYERS = sizeof LAYER_NAMES / sizeof LAYER_NAMES[0] };
    char doc[96];
    lumilang_report_t report;
    int refused = 0, unpatched = 0;
    for (int layer = 0; layer < LAYERS; layer++) {
        snprintf(doc, sizeof doc, "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"id\":\"held_%d\",\"width\":10,\"height\":10}}", layer);
        refused += lumilang_layer_load(LAYER_NAMES[layer], doc, NULL, &report) != LUMILANG_OK;
    }
    for (int layer = 0; layer < LAYERS; layer++) unpatched += lumilang_layer_patch(LAYER_NAMES[layer], "{}") != LUMILANG_OK;
    start("every named layer holds a document at once: all six load, and all six patch after");
    if (refused || unpatched) broke("%d of %d loads refused, %d of %d patches refused.", refused, LAYERS, unpatched, LAYERS);
    else passed();
}

static void the_navigation_bar_loads_without_the_bundle(void)
{
    lumilang_report_t report;
    lumilang_dump_record_t row;
    lumibundle_t bundle;
    int loads = s_layer_loads;
    int entry = lumibundle_open(&bundle, BUNDLE, sizeof BUNDLE, lumibundle_port_ops(), NULL) == LUMIBUNDLE_OK
                    ? lumibundle_find(&bundle, "sys_nav", strlen("sys_nav")) : -2;
    lumilang_err_t result = lumilang_layer_load("sys_nav", builtin_document("sys_nav"), "{\"bar\":1,\"pill\":0,\"hint\":0}", &report);
    rig_run(rig_now() + 5);
    bool shown = rig_record_in(rig_overlay(), "nav_back", &row);
    start("the navigation bar loads once into its layer from its plain text while the bundle holds no entry for it");
    if (result != LUMILANG_OK || s_layer_loads != loads + 1 || !shown || entry != -1)
        broke("result %d, %d loads, back key shown %d, bundle entry %d (-2: the bundle did not open).", (int) result,
              s_layer_loads - loads, shown, entry);
    else passed();
    lumilang_layer_close("sys_nav");
}

static size_t no_heap(void) { return 0; }

static void a_refused_load_leaves_no_layer_up(void)
{
    lumilang_dump_record_t row;
    lumilang_layer_close("sys_console");   /* another test's document */
    s_up = false;
    net_console_log("before");
    net_console_service((uint32_t) rig_now());
    rig_run(rig_now() + 5);
    bool before = s_up && rig_record_in(rig_overlay(), "sys_lines", &row);
    size_t (*heap_free)(void) = luminode_heap_free;
    luminode_heap_free = no_heap;   /* the decoder finds no room */
    s_patch_refused = true;
    net_console_log("after");
    net_console_service((uint32_t) rig_now());
    s_patch_refused = false;
    luminode_heap_free = heap_free;
    rig_run(rig_now() + 5);
    bool shown = rig_record_in(rig_overlay(), "sys_lines", &row);
    start("a strip whose load is refused is off the glass, as its flag says");
    if (!before || shown || s_up) broke("up before %d, shown after %d, flag %d.", before, shown, s_up);
    else passed();

    bool loaded = builtin_layer("sys_settings", "{}") == LUMILANG_OK;
    luminode_heap_free = no_heap;
    lumilang_err_t again = builtin_layer("sys_settings", NULL);
    luminode_heap_free = heap_free;
    start("a settings sheet with no memory for its state is closed");
    if (!loaded || again != LUMILANG_ERR_NO_MEM || lumilang_layer_patch("sys_settings", "{}") == LUMILANG_OK) broke("loaded %d, then %d.", loaded, (int) again);
    else passed();
}

int main(void)
{
    printf("NET-3, UI-33 and FMT-31: the console strip, the FPS graph and the navigation bar in their layers\n\n");
    rig_direct(true);   /* the panel draws marked areas, not whole frames: the fps meter listens for those */
    world();
    lumilang_layers_name(LAYER_NAMES, sizeof LAYER_NAMES / sizeof LAYER_NAMES[0]);
    the_console_shows_the_last_four_lines_along_the_bottom();
    the_console_survives_a_screen_swap();
    the_console_goes_a_minute_after_its_last_line();
    the_fps_graph_is_a_trend_in_the_top_right_corner();
    the_fps_graph_says_whether_frames_were_late();
    a_layer_closed_and_loaded_again_draws_only_its_new_document();
    every_named_layer_holds_a_document_at_once();
    the_navigation_bar_loads_without_the_bundle();
    a_refused_load_leaves_no_layer_up();
    printf("\nNET-3, UI-33 and FMT-31: %d check(s), %d failure(s)\n", checks, fails);
    return fails ? 1 : 0;
}
