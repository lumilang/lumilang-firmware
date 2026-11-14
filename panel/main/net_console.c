/*
 * A four-line console over every view: the document in the layer sys_console.
 *
 * Two tasks are involved and only one of them may touch LVGL: whoever answers
 * a control verb runs on the channel's reader task, and everything here that
 * draws runs on the LVGL task via sim_control_service(). So logging copies
 * into a ring and sets a flag, and the flag is what crosses the boundary -
 * not the document's state.
 */
/* @req NET-3 */
#include "net_console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"

#include "lumilang.h"

/* Four lines of label type. A strip any taller starts competing with the app
 * for the screen, which would make the console something people want removed. */
#define LINES 4
#define COLS  52

/* A strip along the bottom of the glass that takes no press, so the app under it keeps its touches. */
static const char CONSOLE[] =
    "{\"lumilang\":1,\"id\":\"sys_console\","
    "\"classes\":{\"strip\":{\"background-color\":\"bg\",\"background-opacity\":80,\"padding\":4},"
    "\"said\":{\"color\":\"ok\",\"font\":\"label\"}},"
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"end\",\"children\":["
    "{\"type\":\"col\",\"class\":\"strip\",\"width\":\"fill\",\"height\":74,\"children\":["
    "{\"type\":\"label\",\"id\":\"sys_console_lines\",\"class\":\"said\",\"width\":\"fill\",\"max-lines\":4,"
    "\"text-overflow\":\"clip\",\"text\":\"{lines}\"}]}]}}";
#define STATE_OPEN "{\"lines\":\""
#define STATE_CLOSE "\"}"

static char s_ring[LINES][COLS];
static int s_head;                       /* next slot to write */
static volatile bool s_dirty;
static bool s_up;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

void net_console_log(const char *fmt, ...)
{
    char line[COLS];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    for (char *at = line; *at; at++)
        if ((unsigned char) *at < 0x20) *at = ' ';   /* one line each, and the state's escaping never grows past twice */

    portENTER_CRITICAL(&s_lock);
    memcpy(s_ring[s_head], line, sizeof(line));
    s_head = (s_head + 1) % LINES;
    s_dirty = true;
    portEXIT_CRITICAL(&s_lock);
}

void net_console_service(void)
{
    if (!s_dirty) {
        return;
    }
    /* every line's `"` and `\` escaped twice over, and the "\n" between them */
    char state[sizeof STATE_OPEN STATE_CLOSE + LINES * (2 * (COLS - 1) + 2)] = STATE_OPEN;
    size_t at = sizeof STATE_OPEN - 1;

    portENTER_CRITICAL(&s_lock);
    s_dirty = false;
    for (int slot = 0; slot < LINES; slot++) {
        const char *line = s_ring[(s_head + slot) % LINES];
        if (!line[0]) {
            continue;
        }
        if (at > sizeof STATE_OPEN - 1) {
            memcpy(state + at, "\\n", 2);
            at += 2;
        }
        lumilang_json_escape(state + at, sizeof(state) - at - (sizeof STATE_CLOSE - 1), line);
        at += strlen(state + at);
    }
    portEXIT_CRITICAL(&s_lock);
    memcpy(state + at, STATE_CLOSE, sizeof STATE_CLOSE);

    lumilang_err_t result = s_up ? lumilang_layer_patch("sys_console", state) : LUMILANG_ERR_INVALID_STATE;
    if (result != LUMILANG_OK) {
        lumilang_report_t report;
        result = lumilang_layer_load("sys_console", CONSOLE, state, &report);   /* first, or after the display went */
    }
    s_up = result == LUMILANG_OK;
}
