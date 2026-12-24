/* @req DEV-71 */
#include "presence.h"

#include "reading.h"
#include "wake_line.h"

bool presence_find(const char *wake, presence_t *presence)
{
    char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
    wake_source_config_t sources[WAKE_SOURCE_MAX];
    int count = wake_line_parse(wake ? wake : "", names, sources);
    for (int index = 0; index < count; index++) {
        const wake_source_config_t *source = &sources[index];
        if (source->wake_class == WAKE_CLASS_PRESENCE && source->pin >= 0) {
            *presence = (presence_t) { .pin = source->pin, .active_level = source->level == WAKE_LEVEL_LOW ? WAKE_LEVEL_LOW : WAKE_LEVEL_HIGH,
                                       .pull = source->pull, .action = source->action };
            return true;
        }
    }
    return false;
}

void presence_start(presence_t *presence, bool sensed, uint32_t ms)
{
    presence->reading = reading_claim(&READING_PRESENCE);
    presence->present = presence->was_sensed = sensed;
    presence->seen_ms = ms;
    reading_store(presence->reading, sensed);
}

unsigned presence_step(presence_t *presence, bool sensed, bool edge, uint32_t ms)
{
    unsigned step = (edge || (sensed && !presence->was_sensed)) ? PRESENCE_ARRIVED : 0;
    presence->was_sensed = sensed;
    if (sensed || edge) {
        step |= PRESENCE_SENSED;
        presence->seen_ms = ms;
    }
    bool present = (step & PRESENCE_SENSED) || ms - presence->seen_ms < PRESENCE_HOLD_MS;
    if (present != presence->present) {
        presence->present = present;
        reading_store(presence->reading, present);
        step |= PRESENCE_CHANGED;
    }
    return step;
}

void presence_wake(wake_t *machine, unsigned step, wake_action_t declared, uint32_t ms)
{
    if ((step & PRESENCE_ARRIVED) || ((step & PRESENCE_SENSED) && wake_state(machine) != PANEL_PRESENT_OFF)) {
        wake_source_event(machine, WAKE_CLASS_PRESENCE, declared, ms);
    }
}
