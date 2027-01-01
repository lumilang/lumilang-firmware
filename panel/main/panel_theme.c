/* @req UI-194 */
#include "panel_theme.h"

#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "lumilang_theme.h"
#include "panel.h"
#include "panel_time.h"
#include "plug.h"
#include "plug_view.h"
#include "screen_confirm.h"   /* panel_nvs_text_get() */

static const char *TAG = "theme";
static uint32_t s_minute_seen;   /* the wall clock's minute last handed over; the epoch's first is never a synced one */

void panel_theme_start(void)
{
    theme_choice_t stored = THEME_CHOICE_DEFAULT;
    char line[THEME_TEXT_MAX];
    if (!panel_nvs_text_get(PREFS_NS, "theme", line, sizeof line)) return;
    if (theme_choice_read(line, &stored)) plug_view_theme_choose(&stored);
    else ESP_LOGW(TAG, "stored choice unread: %s", line);
}

bool panel_theme_pick(const theme_choice_t *choice)
{
    if (!memcmp(choice, plug_view_theme_choice(), sizeof *choice)) return true;   /* the same choice again writes nothing */
    plug_view_theme_choose(choice);
    char line[THEME_TEXT_MAX];
    theme_choice_write(choice, line, sizeof line);
    return panel_preference_theme_store(line) == ESP_OK;
}

void panel_theme_service(void)
{
    uint32_t minute_now = (uint32_t) time(NULL) / 60u;   /* unsigned 32-bit seconds: wraps in 2106 */
    if (minute_now == s_minute_seen) return;
    s_minute_seen = minute_now;
    char clock_text[6];
    uint16_t minute = THEME_NO_MINUTE;
    if (panel_time_format(clock_text, sizeof clock_text, "%H:%M")) theme_minutes_read(clock_text, &minute);
    plug_view_theme_minute(minute);
}

bool plug_inks_only(void) { return lumilang_theme_inks_only(); }
