/*
 * doc_guard - a document that keeps restarting the panel is not loaded again (doc_guard.h).
 *
 * @req SEC-22 @req PLG-140
 */
#include "doc_guard.h"

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "doc.guard";

#define GUARD_MAGIC 0x44475244u   /* "DGRD": the record survived a reset, not power-on noise */

typedef struct {
    uint32_t magic;
    uint64_t armed_id, strike_id, barred_id;   /* up now; the one with strikes and stalls; refused */
    uint8_t  armed, strikes, stalls, scripting;   /* a script ran since it went up */
} guard_rec_t;

static RTC_NOINIT_ATTR guard_rec_t s_rec;
extern uint32_t panel_lv_assert_restarted;   /* lv_assert_hook.c: the last restart was an LVGL assert's */

static bool watchdog(esp_reset_reason_t why)
{
    return why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
}

static bool reset_was_a_fault(esp_reset_reason_t why)
{
    if (why == ESP_RST_SW) return panel_lv_assert_restarted == GUARD_MAGIC;
    return why == ESP_RST_PANIC || watchdog(why);
}

__attribute__((noinline)) static void say(uint64_t id, const char *what)   /* one log call site, not three */
{
    ESP_LOGE(TAG, "document %016llx %s", (unsigned long long) id, what);
}

/* One document is under suspicion at a time: another's strike or stall starts its counts afresh. */
static void blame(uint64_t id)
{
    if (id == s_rec.strike_id) return;
    s_rec.strike_id = id;
    s_rec.strikes = s_rec.stalls = 0;
}

void doc_guard_boot(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    if (s_rec.magic != GUARD_MAGIC || why == ESP_RST_POWERON) s_rec = (guard_rec_t) { .magic = GUARD_MAGIC };
    if (s_rec.armed && reset_was_a_fault(why)) {
        /* Strikes are the document's, whatever else went up since: the home screen comes first on every boot. */
        blame(s_rec.armed_id);
        if (++s_rec.strikes >= DOC_GUARD_STRIKES) {
            s_rec.barred_id = s_rec.strike_id;
            say(s_rec.strike_id, "restarted the panel twice just after going up: not put up again");
            s_rec.strikes = 0;
        }
    }
    if (s_rec.scripting && watchdog(why)) doc_guard_script_stalled();   /* a native call that held a lock past the watchdog */
    s_rec.armed = s_rec.scripting = 0;
    panel_lv_assert_restarted = 0;
}

bool doc_guard_admit(uint64_t id)
{
    if (id && id == s_rec.barred_id) {
        say(id, "is barred");
        return false;
    }
    s_rec.armed_id = id;
    s_rec.armed = id != 0;
    s_rec.scripting = 0;   /* the last document's script went with it */
    return true;
}

bool doc_guard_script_allowed(void)
{
    if (s_rec.stalls >= DOC_GUARD_STRIKES && s_rec.armed_id == s_rec.strike_id) {
        say(s_rec.strike_id, "stalled its script twice: put up without it");
        return false;
    }
    s_rec.scripting = 1;
    return true;
}

void doc_guard_script_stalled(void)
{
    s_rec.scripting = 0;   /* off for the rest of this boot */
    if (!s_rec.armed_id) return;   /* a view with no identity: nothing to hold the strike against */
    blame(s_rec.armed_id);
    if (s_rec.stalls < DOC_GUARD_STRIKES) s_rec.stalls++;
}

static void settled(void *unused)
{
    (void) unused;
    if (s_rec.armed_id == s_rec.strike_id) s_rec.strikes = 0;   /* it stayed up: forgiven */
    s_rec.armed = 0;
}

void doc_guard_rendered(void)
{
    static esp_timer_handle_t s_timer;
    if (!s_rec.armed) return;
    if (!s_timer) {
        const esp_timer_create_args_t args = { .callback = settled, .name = "doc_guard" };
        if (esp_timer_create(&args, &s_timer) != ESP_OK) return;
    }
    esp_timer_stop(s_timer);   /* ESP_ERR_INVALID_STATE when not running: nothing to stop */
    esp_timer_start_once(s_timer, (uint64_t) DOC_GUARD_SETTLE_MS * 1000u);
}

#else  /* !ESP_PLATFORM: the host tier has no reset to survive, so nothing is ever barred. */

void doc_guard_boot(void) {}
bool doc_guard_admit(uint64_t id) { (void) id; return true; }
void doc_guard_rendered(void) {}

#endif
