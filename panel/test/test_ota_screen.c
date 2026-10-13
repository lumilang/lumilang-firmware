/*
 * OTA-14 on the host: an accepted update clears the glass - the document, its state and its screen gone and
 * every render refused - shows one label, and a failure puts the app's view back after 3 s.
 * @req OTA-14
 *
 *     python3 panel/test/test_ota_screen.py
 */
#include "lumilang_test_util.h"
#include "ota_screen.c"   /* the module itself; the UI task it waits on is run by the fake vTaskDelay below */

static const char *APP_DOC =
    "{\"lumilang\":1,\"id\":\"app\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"label\",\"id\":\"a\",\"text\":\"one\"},{\"type\":\"label\",\"id\":\"b\",\"text\":\"two\"},"
    "{\"type\":\"bar\",\"id\":\"c\",\"value\":{\"$\":\"v\"}}]}}";

static int64_t s_clock_us;
static bool s_epd, s_gestures = true, s_has_app = true;
static int s_settings_hidden, s_refreshes, s_locks;
static const plug_entry_t s_app;
static render_t s_last;

int64_t esp_timer_get_time(void) { return s_clock_us; }
void vTaskDelay(TickType_t ticks)   // namecheck: ok FreeRTOS names it; the UI task runs a pass
{
    s_clock_us += (int64_t) ticks * 1000;
    ota_screen_service();
}
bool panel_display_is_epd(void) { return s_epd; }
void panel_display_full_next(void) {}
void panel_gesture_enable(bool on) { s_gestures = on; }
void ui_settings_hide(void) { s_settings_hidden++; }
void ui_lock_show(void) { s_locks++; }
const plug_entry_t *plug_active(void) { return s_has_app ? &s_app : NULL; }
bool plug_view_on_glass(void) { return s_has_app; }
void plug_refresh(const char *state_json)
{
    lumilang_report_t report;
    s_refreshes++;
    s_last = render(APP_DOC, state_json, &report);
}

static char got[200];

/* Whether the object with this serial was deleted since the last trace reset. */
static bool deleted(int serial)
{
    char line[32];
    snprintf(line, sizeof line, "delete #%d", serial);
    return lvmock_find(line, 0) >= 0;
}

static const char *shown(void)
{
    return lvmock_all_text(lv_screen_active());
}

static void up(void)
{
    world();
    lumilang_resume();
    s_phase = IDLE;
    atomic_store(&s_updating, false);
    s_epd = false;
    s_has_app = true;
    s_settings_hidden = s_refreshes = s_locks = 0;
    s_gestures = true;
    plug_refresh(NULL);
    s_refreshes = 0;
}

static void pass_ms(int ms)
{
    s_clock_us += (int64_t) ms * 1000;
    ota_screen_service();
}

static void clear_lets_the_document_go(void)
{
    up();
    size_t before = lvmock_pool_used();
    uint64_t doc = lumilang_doc_id();
    bool cleared = ota_screen_begin();
    snprintf(got, sizeof got, "cleared %d, doc %llx -> %llx, pool %zu -> %zu, text '%s'", cleared,
             (unsigned long long) doc, (unsigned long long) lumilang_doc_id(), before, lvmock_pool_used(), shown());
    expect("an accepted update clears the glass before it writes", cleared && doc && !lumilang_doc_id());
    lv_obj_t *notice = lv_screen_active();
    expect("one label is the screen up, and costs less than the document did",
           lv_obj_get_child_count(notice) == 1 && lvmock_pool_used() < before);
    expect("it says the update started", !strcmp(shown(), "Updating firmware\n0 %"));
    snprintf(got, sizeof got, "settings hidden %d, gestures %d, top layer hidden %d", s_settings_hidden,
             s_gestures, lv_obj_has_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN));
    expect("the settings sheet goes, gestures stop, and the top layer is hidden",
           s_settings_hidden == 1 && !s_gestures && lv_obj_has_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN));

    lumilang_report_t report;
    lvmock_trace_reset();
    lumilang_err_t result = lumilang_load(APP_DOC, NULL, &report);
    snprintf(got, sizeof got, "%s, %d widgets built", lumilang_err_name(result), lvmock_created());
    expect("a render while the update holds the glass is refused and builds nothing",
           result == LUMILANG_ERR_INVALID_STATE && lvmock_created() == 0 && lv_screen_active() == notice);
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
    int notice = lvmock_serial(lv_screen_active());
    ota_screen_failed("the flash would not take it");
    pass_ms(10);
    snprintf(got, sizeof got, "'%s'", shown());
    expect("a failure is said on the indicator", !strcmp(shown(), "Update failed\nthe flash would not take it"));
    pass_ms(2980);
    snprintf(got, sizeof got, "refreshes %d, doc %llx", s_refreshes, (unsigned long long) lumilang_doc_id());
    expect("for 3 s, with the document still let go", s_refreshes == 0 && !lumilang_doc_id());
    pass_ms(20);
    snprintf(got, sizeof got, "refreshes %d, doc %llx, notice deleted %d, gestures %d, top hidden %d", s_refreshes,
             (unsigned long long) lumilang_doc_id(), deleted(notice), s_gestures,
             lv_obj_has_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN));
    expect("then the app renders again, the indicator is gone and input is back",
           s_refreshes == 1 && rebuilt(&s_last) && by_id(lv_screen_active(), "a") && deleted(notice) && s_gestures
               && !lv_obj_has_flag(lv_layer_top(), LV_OBJ_FLAG_HIDDEN));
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

static void a_store_retry_of_the_same_version_leaves_the_glass_alone(void)
{
    bool first = ota_screen_store_clears("2.1", false), retry = ota_screen_store_clears("2.1", false);
    bool asked = ota_screen_store_clears("2.1", true), next = ota_screen_store_clears("2.2", false);
    snprintf(got, sizeof got, "first %d, retry %d, asked %d, next version %d", first, retry, asked, next);
    expect("a store version clears once unasked, every time asked, and again for a new version",
           first && !retry && asked && next);
}

RUN_ALL(clear_lets_the_document_go, progress_on_lcd_and_paper, failure_puts_the_view_back,
        no_app_gets_the_lock_screen, end_without_begin_changes_nothing, a_stalled_update_gives_the_glass_back,
        a_store_retry_of_the_same_version_leaves_the_glass_alone)
