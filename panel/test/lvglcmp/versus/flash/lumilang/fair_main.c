/* Fair-pair LumiLang arm: the value, keypad, list and dial documents read from flash, each loaded, drawn and hashed;
 * a tap on a key and a drag on the list drive the input paths. Lab measurement only. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "fair_common.h"
#if FAIR_PEAK
#include "ram_peak.h"
#endif
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_theme.h"

#define DOC(name) extern const char name##_doc[] asm("_binary_" #name "_lumi_json_start"); \
                  extern const char name##_state[] asm("_binary_" #name "_state_json_start");
DOC(value) DOC(keypad) DOC(list) DOC(dial)
#if FAIR_CLIMATE
DOC(climate)
#endif

static void frame(void)
{
    s_tick_ms += 33;
    lumilang_refresh_now();
}

static void screen(const char *name, const char *doc, const char *state)
{
    lumilang_report_t report;
    lumilang_err_t loaded = lumilang_load(doc, state, &report);
    printf("@@FAIR {\"screen\":\"%s\",\"loaded\":%d,\"nodes\":%d}\n", name, (int) loaded, (int) report.nodes);
    const char *missing = NULL;
    if (loaded != LUMILANG_OK && lumilang_records_refused(&missing) && missing) printf("@@FAIR {\"refused\":\"%s\"}\n", missing);   /* the part to build */
    for (int settle = 0; settle < 3; settle++) frame();
    shot_open(name);
    lumilang_redraw();
    frame();
    shot_close(name);
}

void app_main(void)
{
    lv_display_t *display = open_display();
    lumilang_theme_init();
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_seed(1);
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
#if FAIR_CLIMATE   /* the first screen after start, as each RAM figure of the page */
    size_t before = ram_used();
#if FAIR_PEAK
    peak_start();
#endif
    screen("climate", climate_doc, climate_state);
    printf("@@FAIR {\"screen\":\"climate\",\"ram\":%d}\n", (int) (ram_used() - before));
#if FAIR_PEAK
    printf("@@FAIR {\"screen\":\"climate\",\"peak\":%u}\n", (unsigned) peak_stop(before));
#endif
#endif
    screen("value", value_doc, value_state);
    screen("keypad", keypad_doc, keypad_state);
    lumilang_input(60, 80, true, s_tick_ms); frame();
    lumilang_input(60, 80, false, s_tick_ms); frame();
    screen("list", list_doc, list_state);
    for (int step = 0; step <= 10; step++) { lumilang_input(240, 250 - step * 15, step < 10, s_tick_ms); frame(); }
    screen("dial", dial_doc, dial_state);
    printf("@@FAIR {\"done\":1}\n");
    fflush(stdout);
    for (;;) vTaskDelay(1000);
}
