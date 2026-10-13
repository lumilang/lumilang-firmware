/*
 * doc_guard - a document that keeps restarting the panel is not loaded again (doc_guard.h).
 *
 * @req SEC-22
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
    uint64_t armed_id, strike_id, barred_id;   /* up now; the one with strikes; refused */
    uint8_t  armed, strikes;
} guard_rec_t;

static RTC_NOINIT_ATTR guard_rec_t s_rec;
extern uint32_t panel_lv_assert_restarted;   /* lv_assert_hook.c: the last restart was an LVGL assert's */
static unsigned s_refused;

static bool reset_was_a_fault(esp_reset_reason_t why)
{
    if (why == ESP_RST_SW) return panel_lv_assert_restarted == GUARD_MAGIC;
    return why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
}

void doc_guard_boot(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    if (s_rec.magic != GUARD_MAGIC || why == ESP_RST_POWERON) s_rec = (guard_rec_t) { .magic = GUARD_MAGIC };
    if (s_rec.armed && reset_was_a_fault(why)) {
        /* Strikes are the document's, whatever else went up since: the home screen comes first on every boot. */
        s_rec.strikes = s_rec.armed_id == s_rec.strike_id ? (uint8_t) (s_rec.strikes + 1u) : 1u;
        s_rec.strike_id = s_rec.armed_id;
        if (s_rec.strikes >= 2) {
            s_rec.barred_id = s_rec.strike_id;
            ESP_LOGE(TAG, "document %016llx restarted the panel %u times within %d ms of going up (reset %d): it is "
                     "not put up again until another replaces it", (unsigned long long) s_rec.strike_id,
                     (unsigned) s_rec.strikes, DOC_GUARD_SETTLE_MS, (int) why);
            s_rec.strikes = 0;
        }
    }
    s_rec.armed = 0;
    panel_lv_assert_restarted = 0;
}

bool doc_guard_admit(uint64_t id)
{
    if (id && id == s_rec.barred_id) {
        s_refused++;
        ESP_LOGE(TAG, "document %016llx is barred: it restarted the panel twice (%u refused)", (unsigned long long) id,
                 s_refused);
        return false;
    }
    s_rec.armed_id = id;
    s_rec.armed = id != 0;
    return true;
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

unsigned doc_guard_refused(void)
{
    return s_refused;
}

#else  /* !ESP_PLATFORM: the host tier has no reset to survive, so nothing is ever barred. */

void doc_guard_boot(void) {}
bool doc_guard_admit(uint64_t id) { (void) id; return true; }
void doc_guard_rendered(void) {}
unsigned doc_guard_refused(void) { return 0; }

#endif
