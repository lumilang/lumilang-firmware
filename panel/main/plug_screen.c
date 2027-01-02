/* What an app asks about the glass it draws on; the panel and the host preview compile this one file. */
#include <string.h>

#include "lumilang.h"
#include "lumilang_theme.h"
#include "lvgl.h"
#include "panel_globals.h"
#include "plug.h"

__attribute__((weak)) uint16_t panel_globals_battery_glass(void);   /* the preview has no battery */

/* @req UI-96 */
bool plug_inks_only(void) { return lumilang_theme_inks_only(); }

void plug_screen(plug_screen_t *screen)
{
    lv_display_t *display = lv_display_get_default();
    const lumilang_screen_t at = lumilang_screen();
    *screen = (plug_screen_t) { .width = (int16_t) lv_display_get_horizontal_resolution(display), .height = (int16_t) (lv_display_get_vertical_resolution(display) - at.bar_inset),
                                .dpi = (int16_t) at.dpi, .round = at.shape[1] == 'o',
                                .covered = (int16_t) (strcmp(at.nav, "edge") ? 0 : 73 * at.dpi / 254),
                                .battery = panel_globals_battery_glass && (panel_globals_battery_glass() & 0xFF) != PANEL_BATTERY_NONE };
}
