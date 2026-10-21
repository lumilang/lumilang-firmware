/* @req HW-173 @req PWR-9 */
#include "wake_line.h"

#include <string.h>

#include "board_io_wake.h"

_Static_assert(SLEEP_MODE_ACTIVE == 0 && SLEEP_MODE_DISPLAY_OFF == 1 && SLEEP_MODE_LIGHT == 2 && SLEEP_MODE_DEEP == 3 && SLEEP_MODE_HIBERNATE == 4 &&
               SLEEP_MODE_POWER_OFF_ALARM == 5, "the mode letters are the enum's order");
_Static_assert(WAKE_LEVEL_EDGE == 2 && WAKE_PULL_EXTERNAL == 3, "the level and pull letters index the enums directly");
_Static_assert(BOARD_IO_WAKE_MAX == WAKE_SOURCE_MAX && BOARD_IO_WAKE_TEXT == WAKE_LINE_MAX && BOARD_IO_WAKE_NAME == WAKE_LINE_NAME &&
               BOARD_IO_WAKE_PIN_MAX == WAKE_PIN_MAX, "board_io_wake.h sizes what the registry holds");

int wake_line_parse(const char *text, char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME], wake_source_config_t sources[WAKE_SOURCE_MAX])
{
    static const wake_class_t CLASSES[] = { WAKE_CLASS_GPIO, WAKE_CLASS_TOUCH, WAKE_CLASS_SERIAL, WAKE_CLASS_NETWORK, WAKE_CLASS_EXPANDER, WAKE_CLASS_PMIC,
                                            WAKE_CLASS_RTC_ALARM, WAKE_CLASS_MOTION, WAKE_CLASS_PRESENCE, WAKE_CLASS_VOICE, WAKE_CLASS_ULP, WAKE_CLASS_TOUCH_PAD };
    static const wake_action_t ACTIONS[] = { WAKE_ACTION_CONSUME_PRESS, WAKE_ACTION_DISPLAY_ON, WAKE_ACTION_SERVICE_LINK, WAKE_ACTION_HOLD_AWAKE,
                                             WAKE_ACTION_POWER_OFF, WAKE_ACTION_CHECK_IN, WAKE_ACTION_IGNORE };
    board_io_wake_t rows[BOARD_IO_WAKE_MAX];
    int count = board_io_wake_parse(text, rows);
    for (int index = 0; index < count; index++) {
        memcpy(names[index], rows[index].name, WAKE_LINE_NAME);
        sources[index] = (wake_source_config_t) { names[index], CLASSES[rows[index].class_index], rows[index].mode_mask, (int16_t) rows[index].pin,
                                                  rows[index].level_index, rows[index].pull_index, ACTIONS[rows[index].action_index] };
    }
    return count;
}
