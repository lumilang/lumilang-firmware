/*
 * An app's script wakes the renderer only when it is due: the real python capability under the records build, its
 * timers run by a pump that sleeps until LVGL's next deadline, as a hidden phone's does. No timer: no wake; every(1000):
 * one a second, never late, and an every() a handler registers wakes the pump early; on_frame(): once a frame drawn,
 * at the display's own rate, never while it is hidden. Prints the wakes per second it counted.
 * @req PLG-182 @req PLG-130
 *
 *     python3 panel/test/test_lumilang_python_frame.py
 */
#include <stdlib.h>
#include <unistd.h>

#include "cap_python.h"
#include "lumilang_records_rig.h"

static char got[256];
static int s_ticks, s_frames_run, s_drawn_from;   /* since show(): the script's timer wakes and frame calls; frames before */

bool __real_cap_python_tick(uint32_t now_ms);   // namecheck: ok ld's --wrap names it
bool __real_cap_python_frame(uint32_t now_ms);   // namecheck: ok ld's --wrap names it
bool __wrap_cap_python_tick(uint32_t now_ms);   // namecheck: ok ld's --wrap names it
bool __wrap_cap_python_frame(uint32_t now_ms);   // namecheck: ok ld's --wrap names it

bool __wrap_cap_python_tick(uint32_t now_ms)   // namecheck: ok ld's --wrap names it
{
    s_ticks++;
    return __real_cap_python_tick(now_ms);   // namecheck: ok ld's --wrap names it
}

bool __wrap_cap_python_frame(uint32_t now_ms)   // namecheck: ok ld's --wrap names it
{
    bool ran = __real_cap_python_frame(now_ms);   // namecheck: ok ld's --wrap names it
    s_frames_run += ran;
    return ran;
}

static int frames_drawn(void) { return rig_frames() - s_drawn_from; }

static void counts_reset(void)
{
    s_ticks = s_frames_run = 0;
    s_drawn_from = rig_frames();
}

#define LABEL(key) "{\"type\":\"label\",\"id\":\"" key "\",\"text\":\"{" key "}\"}"

#define FIVE_LABELS "{\"lumilang\":1,\"id\":\"frame\",\"root\":{\"type\":\"col\",\"children\":[" \
    LABEL("count") "," LABEL("late") "," LABEL("fast") "," LABEL("frames") "," LABEL("since") "]}"
#define NOTHING_YET "{\"count\":0,\"late\":0,\"fast\":0,\"frames\":0,\"since\":0}"

/* A document of five labels, `script` (NULL: none) started beside it as an app's is; the counts from then on. */
static void show(const char *script)
{
    static bool up;
    lumilang_report_t report;
    world();
    if (!up) up = lumilang_python_up();
    if (script) rig_open_app(FIVE_LABELS "}", NOTHING_YET, script, &report);
    else rig_load(FIVE_LABELS "}", NOTHING_YET, &report);
    counts_reset();
}

static int wakes(void) { return s_ticks + s_frames_run; }

static void a_document_with_no_script_never_wakes_one(void)
{
    show(NULL);
    rig_pump(rig_now() + 10000);
    printf("  wakes over 10 s, no script: %d\n", wakes());
    snprintf(got, sizeof got, "%d wakes", wakes());
    expect("a document with no script wakes none in 10 s", wakes() == 0);
}

static void a_script_with_no_timer_never_wakes_after_its_top_level(void)
{
    show("lumilang.set(count=1)\n");
    rig_pump(rig_now() + 10000);
    printf("  wakes over 10 s, no timer: %d\n", wakes());
    snprintf(got, sizeof got, "%d wakes, count %s", wakes(), rig_text("count"));
    expect("a script with no timer runs its top level and wakes none in 10 s", wakes() == 0 && !strcmp(rig_text("count"), "1"));
}

/* `got`: the three rows' texts; rig_text() reuses one buffer, so one read at a time. */
static void rows_read(void)
{
    static const char *const ROWS[] = {"line_0", "line_1", "line_2"};
    size_t used = 0;
    for (int row = 0; row < 3; row++) used += (size_t) snprintf(got + used, sizeof got - used, "%s%s", row ? " " : "", rig_text(ROWS[row]));
}

/* A list a script sets is the array a `repeat` binds, its new texts on the glass after the next set. @req PLG-173 */
static void a_list_a_script_sets_fills_a_repeat(void)
{
    lumilang_report_t report;
    world();
    lumilang_python_up();
    rig_open_app("{\"lumilang\":1,\"id\":\"rows\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"repeat\",\"count\":3,\"binding\":{\"row\":{\"$\":\"rows\"}},"
             "\"children\":[{\"type\":\"label\",\"id\":\"line\",\"text\":\"{row}\"}]}]}}", "{\"rows\":[\"-\",\"-\",\"-\"]}",
                 "lumilang.set(rows=['one', 2, 'three'])\nlumilang.every(1000, lambda: lumilang.set(rows=['four', 5, 'six']))", &report);
    rows_read();
    expect("a list the script sets fills a repeat's rows", !strcmp(got, "one 2 three"));
    rig_pump(rig_now() + 1500);
    rows_read();
    expect("and the next list replaces them", !strcmp(got, "four 5 six"));
}

static void every_second_wakes_once_a_second_and_never_late(void)
{
    show("begun = lumilang.uptime()\n"
         "count = 0\n"
         "late = 0\n"
         "def tick():\n"
         "    global count, late\n"
         "    count += 1\n"
         "    late = max(late, lumilang.uptime() - begun - 1000 * count)\n"
         "    lumilang.set(count=count, late=late)\n"
         "lumilang.every(1000, tick)\n");
    rig_pump(rig_now() + 10000);
    printf("  wakes over 10 s, every(1000): %d\n", wakes());
    snprintf(got, sizeof got, "%d wakes, count %s, late %s ms", wakes(), rig_text("count"), rig_text("late"));
    expect("every(1000) wakes 10 times in 10 s, each at its due time", wakes() == 10 && !strcmp(rig_text("count"), "10") &&
                                                                       !strcmp(rig_text("late"), "0"));
}

static void an_every_a_handler_registers_wakes_before_the_longer_one(void)
{
    show("begun = lumilang.uptime()\n"
         "def fast():\n"
         "    if lumilang.get('fast') == 0:\n"
         "        lumilang.set(fast=lumilang.uptime() - begun)\n"
         "def slow():\n"
         "    if lumilang.get('count') == 0:\n"
         "        lumilang.set(count=1)\n"
         "        lumilang.every(40, fast)\n"
         "lumilang.every(1000, slow)\n");
    rig_pump(rig_now() + 1100);
    snprintf(got, sizeof got, "fast ran %s ms after the top level", rig_text("fast"));
    expect("an every(40) registered at 1000 ms runs at 1040 ms, not at the every(1000)'s next", !strcmp(rig_text("fast"), "1040"));
}

/* The script's animation: `last` frames that each set a key, then a frame handler that sets nothing. */
#define FRAME_SCRIPT(last)                                                                                               \
    "frames = 0\n"                                                                                                       \
    "def step(ms):\n"                                                                                                    \
    "    global frames\n"                                                                                                \
    "    frames += 1\n"                                                                                                  \
    "    if frames <= " last ":\n"                                                                                       \
    "        lumilang.set(frames=frames, since=ms)\n"                                                                       \
    "lumilang.on_frame(step)\n"

static void a_frame_handler_runs_once_a_drawn_frame_and_stops_with_them(void)
{
    show(FRAME_SCRIPT("30"));
    rig_pump(rig_now() + 3000);
    int first_run = s_frames_run, first_drawn = frames_drawn();
    char period[16], frames[16];
    snprintf(period, sizeof period, "%u", (unsigned) rig_refresh_period());
    snprintf(frames, sizeof frames, "%s", rig_text("frames"));   /* rig_text() answers in one buffer */
    snprintf(got, sizeof got, "%d runs, %d frames drawn, frames %s, since %s ms of a %s ms refresh", s_frames_run, frames_drawn(),
             frames, rig_text("since"), period);
    expect("each frame drawn runs the handler once, told the display's own period (the load's frame ran the first)",
           s_frames_run == frames_drawn() && s_frames_run == 30 && !strcmp(frames, "30") && !strcmp(rig_text("since"), period));
    rig_pump(rig_now() + 5000);
    printf("  wakes over 5 s, on_frame() at rest: %d\n", wakes() - first_run);
    snprintf(got, sizeof got, "%d more runs, %d more frames, %d timer wakes", s_frames_run - first_run, frames_drawn() - first_drawn, s_ticks);
    expect("a handler that changed nothing asks for no frame: no run, no frame, no wake in 5 s",
           s_frames_run == first_run && frames_drawn() == first_drawn && s_ticks == 0);
}

static void a_hidden_display_runs_no_frame_handler(void)
{
    show(FRAME_SCRIPT("100000"));
    rig_pump(rig_now() + 1000);
    printf("  wakes over 1 s, on_frame() animating: %d, %d frames drawn\n", wakes(), frames_drawn());
    snprintf(got, sizeof got, "%d runs, %d frames drawn in 1 s", s_frames_run, frames_drawn());
    expect("an animating handler runs once a drawn frame, at the display's rate",
           s_frames_run == frames_drawn() && frames_drawn() >= (int) (1000 / rig_refresh_period()));
    rig_hide(true);
    counts_reset();
    uint32_t hidden = rig_now();
    rig_pump(hidden + 10000);
    printf("  wakes over 10 s hidden, on_frame() animating: %d\n", wakes());
    snprintf(got, sizeof got, "%d runs, %d frames, %d timer wakes in 10 s hidden", s_frames_run, frames_drawn(), s_ticks);
    expect("hidden, it runs no frame handler and wakes nothing in 10 s", wakes() == 0 && frames_drawn() == 0);
    rig_hide(false);
    rig_pump(rig_now() + 1);
    snprintf(got, sizeof got, "%d runs, %d frames, since %s ms", s_frames_run, frames_drawn(), rig_text("since"));
    expect("shown again, the first frame runs it once, told the time since the last frame before",
           s_frames_run == 1 && frames_drawn() == 1 && atoi(rig_text("since")) >= 10000);
}

/* A design from anywhere is a screen: what it carries as `script` starts nothing, and the log says so once. @req PLG-130 */
static void a_designs_own_script_is_not_run(void)
{
    static char logged[2048];
    lumilang_report_t report;
    show("lumilang.set(count=1)\n");   /* the interpreter is up, and an app before it ran */
    FILE *captured = tmpfile();
    int console = dup(2);
    fflush(stderr);
    dup2(fileno(captured), 2);
    static const char DESIGN[] = FIVE_LABELS ",\"script\":\"lumilang.set(count=7)\\nlumilang.every(33, lambda: None)\"}";
    rig_load(DESIGN, NOTHING_YET, &report);
    rig_load(DESIGN, "{\"count\":5}", &report);   /* the same design, a new state */
    fflush(stderr);
    dup2(console, 2);
    close(console);
    rewind(captured);
    logged[fread(logged, 1, sizeof logged - 1, captured)] = '\0';
    fclose(captured);
    counts_reset();
    rig_pump(rig_now() + 2000);
    snprintf(got, sizeof got, "count %s, %d wakes", rig_text("count"), wakes());
    expect("a design that carries a script is shown and runs none of it", !strcmp(rig_text("count"), "5") && wakes() == 0 && !cap_python_running());
    const char *said = strstr(logged, "script: a design runs none");
    snprintf(got, sizeof got, "%.250s", logged);
    expect("and the log says so once", said && !strstr(said + 1, "script: a design runs none"));
}

/* One script a document: a host gives it after every load, and the one that runs goes on. @req PLG-130 */
static void a_document_loaded_again_keeps_its_script(void)
{
    static const char SCRIPT[] = "lumilang.set(count=lumilang.get('count') + 1)\n";
    lumilang_report_t report;
    show(SCRIPT);
    bool again = rig_open_app(FIVE_LABELS "}", NULL, SCRIPT, &report);
    rig_pump(rig_now() + 100);
    snprintf(got, sizeof got, "started again %d, count %s", again, rig_text("count"));
    expect("the same document loaded again starts no second script", !again && cap_python_running() && !strcmp(rig_text("count"), "1"));
    rig_load("{\"lumilang\":1,\"id\":\"other\",\"root\":{\"type\":\"label\",\"id\":\"count\",\"text\":\"{count}\"}}", "{\"count\":3}", &report);
    snprintf(got, sizeof got, "running %d", cap_python_running());
    expect("another document ends it", !cap_python_running());
    expect("and may be given its own", lumilang_python_script(SCRIPT, sizeof SCRIPT - 1));
    rig_pump(rig_now() + 100);
    snprintf(got, sizeof got, "count %s", rig_text("count"));
    expect("which runs beside it", !strcmp(rig_text("count"), "4"));
}

RUN_ALL(a_designs_own_script_is_not_run, a_document_loaded_again_keeps_its_script, a_document_with_no_script_never_wakes_one, a_script_with_no_timer_never_wakes_after_its_top_level, a_list_a_script_sets_fills_a_repeat,
        every_second_wakes_once_a_second_and_never_late, an_every_a_handler_registers_wakes_before_the_longer_one,
        a_frame_handler_runs_once_a_drawn_frame_and_stops_with_them, a_hidden_display_runs_no_frame_handler)
