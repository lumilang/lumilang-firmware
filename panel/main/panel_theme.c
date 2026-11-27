/* @req UI-194 */
#include "panel_theme.h"

#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "panel.h"
#include "panel_time.h"
#include "plug_view.h"

static const char *TAG = "theme";
static time_t s_minute_seen = -1;   /* the wall clock's minute last handed over; -1 asks again */

void panel_theme_start(void)
{
    theme_choice_t stored = theme_choice_default();
    char line[THEME_TEXT_MAX];
    if (!panel_preference_theme_load(line, sizeof line)) return;
    if (theme_choice_read(line, &stored)) plug_view_theme_choose(&stored);
    else ESP_LOGW(TAG, "the stored theme choice is not one this image reads, so the panel keeps its own");
}

bool panel_theme_pick(const theme_choice_t *choice)
{
    if (!memcmp(choice, plug_view_theme_choice(), sizeof *choice)) return true;   /* the same choice again writes nothing */
    plug_view_theme_choose(choice);
    s_minute_seen = -1;
    char line[THEME_TEXT_MAX];
    theme_choice_write(choice, line, sizeof line);
    return panel_preference_theme_store(line) == ESP_OK;
}

void panel_theme_service(void)
{
    time_t now = time(NULL);
    if (now / 60 == s_minute_seen) return;
    s_minute_seen = now / 60;
    uint16_t minute = THEME_NO_MINUTE;
    struct tm local;
    if (panel_time_now(&now) && localtime_r(&now, &local)) minute = (uint16_t) (local.tm_hour * 60 + local.tm_min);
    plug_view_theme_minute(minute);
}
