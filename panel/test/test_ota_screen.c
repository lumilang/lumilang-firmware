/*
 * OTA-14 on the host: an accepted update clears the glass - the document, its state and its screen gone and
 * every render refused - shows one label, and a failure puts the app's view back after 3 s. On the records build; the
 * UI task's pass draws a frame after each service. And a boot that only receives an update shows it from the start and
 * ends by a restart once a failure is said or nothing moves for two minutes.
 * @req OTA-14 @req OTA-23
 *
 *     python3 panel/test/test_ota_screen.py
 */
#include "lumilang_records_rig.h"
#include "ota_screen.c"   /* the module itself; the UI task it waits on is run by the fake vTaskDelay below */

static const char *APP_DOC =
    "{\"lumilang\":1,\"id\":\"app\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"a\",\"text\":\"one\"},{\"type\":\"label\",\"id\":\"b\",\"text\":\"two\"},"
    "{\"type\":\"bar\",\"id\":\"c\",\"value\":{\"$\":\"v\"}}]}}";

static int64_t s_clock_us;
static bool s_epd, s_gestures = true, s_has_app = true;
static int s_settings_hidden, s_taken_back, s_refreshes, s_locks, s_restarts;
static const plug_entry_t s_app;
static bool s_rebuilt;

static bool s_progress_after_read;   /* the next clock read is followed at once by progress 1 ms later */

int64_t esp_timer_get_time(void)
{
    int64_t now = s_clock_us;
    if (s_progress_after_read) {
        s_progress_after_read = false;
        s_clock_us += 1000;
        ota_screen_progress(50);
        s_clock_us = now;
    }
    return now;
}
void vTaskDelay(TickType_t ticks)   // namecheck: ok FreeRTOS names it; the UI task runs a pass
{
    s_clock_us += (int64_t) ticks * 1000;
    ota_screen_service();
    rig_run(rig_now() + ticks);
}
bool panel_display_is_epd(void) { return s_epd; }
void panel_display_full_next(void) {}
void panel_gesture_enable(bool on) { s_gestures = on; }
void ui_settings_hide(void) { s_settings_hidden++; }
void ui_settings_took_back(void) { s_taken_back++; }
void ui_lock_show(void) { s_locks++; }
void panel_ota_leave_receive_only(void) { s_restarts++; }
const plug_entry_t *plug_active(void) { return s_has_app ? &s_app : NULL; }
bool plug_view_on_glass(void) { return s_has_app; }
void plug_refresh(const char *state_json)
{
    lumilang_report_t report;
    const void *before = rig_screen();
    s_refreshes++;
    rig_load(APP_DOC, state_json, &report);
    s_rebuilt = rig_screen() != before;
}

static char got[200];

static const char *shown(void)
{
    return rig_shown();
}

static void up(void)
{
    world();
    lumilang_resume();
    s_phase = IDLE;
    atomic_store(&s_updating, false);
    s_epd = false;
    s_has_app = true;
    s_settings_hidden = s_taken_back = s_refreshes = s_locks = 0;
    s_gestures = true;
    plug_refresh(NULL);
    s_refreshes = 0;
}

static void pass_ms(int ms)
{
    s_clock_us += (int64_t) ms * 1000;
    ota_screen_service();
    rig_run(rig_now() + (uint32_t) ms);
}

static void clear_lets_the_document_go(void)
{
    up();
    uint32_t before = rig_memory_used();
    uint64_t doc = lumilang_doc_id();
    bool cleared = ota_screen_begin();
    snprintf(got, sizeof got, "cleared %d, doc %llx -> %llx, memory %u -> %u, %d rows, text '%s'", cleared,
             (unsigned long long) doc, (unsigned long long) lumilang_doc_id(), (unsigned) before, (unsigned) rig_memory_used(),
             rig_rows_in(false), shown());
    expect("an accepted update clears the glass before it writes", cleared && doc && !lumilang_doc_id());
    const void *notice = rig_screen();
    expect("the ground alone is the screen up, and costs less than the document did",
           rig_rows_in(false) == 0 && rig_memory_used() < before);
    expect("it says the update started", !strcmp(shown(), "Updating firmware\n0 %"));
    snprintf(got, sizeof got, "settings hidden %d, taken back %d, gestures %d, layers refused %d", s_settings_hidden,
             s_taken_back, s_gestures, rig_layers_refused());
    expect("the settings sheet goes, a screen the person opened lets go, gestures stop, and no layer can go up",
           s_settings_hidden == 1 && s_taken_back == 1 && !s_gestures && rig_layers_refused());

    lumilang_report_t report;
    uint32_t held = rig_memory_used();
    lumilang_err_t result = lumilang_load(APP_DOC, NULL, &report);
    rig_run(rig_now() + 5);
    snprintf(got, sizeof got, "%s, memory %u -> %u, %d rows", lumilang_err_name(result), (unsigned) held,
             (unsigned) rig_memory_used(), rig_rows_in(false));
    expect("a render while the update holds the glass is refused and builds nothing",
           result == LUMILANG_ERR_INVALID_STATE && rig_memory_used() == held && rig_rows_in(false) == 0 && rig_screen() == notice);
}

static void progress_on_lcd_and_paper(void)
{
    up();
    ota_screen_begin();
    ota_screen_progress(37);
    pass_ms(10);
    snprintf(got, sizeof got, "'%s'", shown());
    expect("a backlit panel shows each percentage", !strcmp(shown(), "Updating firmware\n37 %"));

    up();
    s_epd = true;
    ota_screen_begin();
    ota_screen_progress(49);
    pass_ms(10);
    bool held = !strcmp(shown(), "Updating firmware\n0 %");
    ota_screen_progress(73);
    pass_ms(10);
    snprintf(got, sizeof got, "at 49 %%: held %d; at 73 %%: '%s'", held, shown());
    expect("e-paper changes its text only at 0, 50 and 100 %", held && !strcmp(shown(), "Updating firmware\n50 %"));
}

static void failure_puts_the_view_back(void)
{
    up();
    ota_screen_begin();
    rig_watch_screen();
    ota_screen_failed("the flash would not take it");
    pass_ms(10);
    snprintf(got, sizeof got, "'%s'", shown());
    expect("a failure is said on the indicator", !strcmp(shown(), "Update failed\nthe flash would not take it"));
    pass_ms(2980);
    snprintf(got, sizeof got, "refreshes %d, doc %llx", s_refreshes, (unsigned long long) lumilang_doc_id());
    expect("for 3 s, with the document still let go", s_refreshes == 0 && !lumilang_doc_id());
    pass_ms(20);
    lumilang_dump_record_t row;
    snprintf(got, sizeof got, "refreshes %d, doc %llx, notice deleted %d, gestures %d, layers refused %d", s_refreshes,
             (unsigned long long) lumilang_doc_id(), rig_watched_gone(), s_gestures, rig_layers_refused());
    expect("then the app renders again, the indicator is gone and input is back",
           s_refreshes == 1 && s_rebuilt && rig_record("a", &row) && rig_watched_gone() && s_gestures
               && !rig_layers_refused());
}

static void no_app_gets_the_lock_screen(void)
{
    up();
    s_has_app = false;
    ota_screen_begin();
    ota_screen_failed("x");
    pass_ms(10);
    pass_ms(3000);
    snprintf(got, sizeof got, "locks %d, refreshes %d, unloaded %d", s_locks, s_refreshes, lumilang_unloaded());
    expect("with no app in front the lock screen comes back", s_locks == 1 && !s_refreshes && !lumilang_unloaded());
}

static void end_without_begin_changes_nothing(void)
{
    up();
    uint64_t doc = lumilang_doc_id();
    ota_screen_failed("nothing was installed");
    pass_ms(5000);
    snprintf(got, sizeof got, "doc %llx -> %llx, refreshes %d", (unsigned long long) doc,
             (unsigned long long) lumilang_doc_id(), s_refreshes);
    expect("a failure with no update cleared leaves the glass alone", doc && lumilang_doc_id() == doc && !s_refreshes);
}

static void a_stalled_update_gives_the_glass_back(void)
{
    up();
    ota_screen_begin();
    ota_screen_progress(12);
    pass_ms(119000);
    bool held = lumilang_unloaded();
    pass_ms(2000);
    pass_ms(10);
    pass_ms(3000);
    snprintf(got, sizeof got, "held at 119 s %d, refreshes %d, unloaded %d", held, s_refreshes, lumilang_unloaded());
    expect("two minutes without progress is a failure, and the view comes back", held && s_refreshes == 1
           && !lumilang_unloaded());
}

static void progress_between_two_reads_is_no_stall(void)
{
    up();
    s_restarts = 0;
    ota_screen_receive_only();
    pass_ms(10);
    ota_screen_progress(40);
    s_progress_after_read = true;   /* lands between the service's read of the clock and of the last progress */
    pass_ms(10);
    pass_ms(10);
    pass_ms(3000);
    snprintf(got, sizeof got, "'%s', restarts %d", shown(), s_restarts);
    expect("progress that lands while the service reads the clock is no stall, and the boot goes on",
           !strcmp(shown(), "Updating firmware\n50 %") && !s_restarts);
    s_receive_only = false;
}

static void a_store_retry_of_the_same_version_leaves_the_glass_alone(void)
{
    bool first = ota_screen_store_clears("2.1", false), retry = ota_screen_store_clears("2.1", false);
    bool asked = ota_screen_store_clears("2.1", true), next = ota_screen_store_clears("2.2", false);
    snprintf(got, sizeof got, "first %d, retry %d, asked %d, next version %d", first, retry, asked, next);
    expect("a store version clears once unasked, every time asked, and again for a new version",
           first && !retry && asked && next);
}

static void a_boot_that_only_receives_ends_by_a_restart(void)
{
    up();
    s_restarts = 0;
    ota_screen_receive_only();
    pass_ms(10);
    snprintf(got, sizeof got, "'%s', doc %llx", shown(), (unsigned long long) lumilang_doc_id());
    expect("a boot that only receives says an update is under way from its first pass", !strcmp(shown(), "Updating firmware\n0 %")
           && !lumilang_doc_id());
    bool cleared = ota_screen_begin();
    pass_ms(118000);
    ota_screen_progress(40);
    pass_ms(119000);
    int moving = s_restarts;
    pass_ms(2000);
    pass_ms(10);
    pass_ms(3000);
    snprintf(got, sizeof got, "begin cleared %d, restarts while it moved %d, after 120 s still %d", cleared, moving, s_restarts);
    expect("a push into it begins at once, and it restarts only once nothing moved for two minutes",
           cleared && !moving && s_restarts == 1);
    up();
    s_restarts = 0;
    ota_screen_receive_only();
    pass_ms(10);
    ota_screen_failed("download refused");
    pass_ms(10);
    pass_ms(3000);
    snprintf(got, sizeof got, "restarts %d", s_restarts);
    expect("a failure in it is said for 3 s, then the panel restarts into the boot with every app", s_restarts == 1);
    s_receive_only = false;
}

RUN_ALL(clear_lets_the_document_go, progress_on_lcd_and_paper, failure_puts_the_view_back,
        no_app_gets_the_lock_screen, end_without_begin_changes_nothing, a_stalled_update_gives_the_glass_back,
        a_store_retry_of_the_same_version_leaves_the_glass_alone, a_boot_that_only_receives_ends_by_a_restart,
        progress_between_two_reads_is_no_stall)
