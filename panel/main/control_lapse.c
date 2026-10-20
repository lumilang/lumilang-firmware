/* @req DEV-41 */
#include "control_lapse.h"

#include <string.h>
#include <strings.h>

/* Verbs that act on the panel for an agent; queries (ALIVE, INFO, HEALTH, MEM, PLUGLIST) are left out on purpose. */
static const char *const CONTROL_WORDS[] = {
    "TAP", "DOWN", "MOVE", "UP", "SWIPE", "NEXTAPP", "RECYCLER", "TREE", "SCROLL", "SCROLLTO", "PLUGSTART", "PLUGSTOP",
    "OTA",   /* not a verb: panel_ota_mqtt.c says it for each dn/ota message */
};

static bool word_is(const char *line, size_t length, const char *word)
{
    return strlen(word) == length && !strncmp(line, word, length);
}

void control_lapse_see(control_lapse_t *lapse, const char *line, uint32_t now_ms)
{
    size_t length = strcspn(line, " ");
    const char *argument = line + length;
    while (*argument == ' ') {
        argument++;
    }
    bool control = word_is(line, length, "FOLLOW") && !strcasecmp(argument, "HOLD");
    for (size_t index = 0; index < sizeof CONTROL_WORDS / sizeof CONTROL_WORDS[0]; index++) {
        control = control || word_is(line, length, CONTROL_WORDS[index]);
    }
    if (word_is(line, length, "FOLLOW") && !strcasecmp(argument, "RELEASE")) {
        lapse->taken = false;
    }
    if (control) {
        lapse->last_ms = now_ms;
        lapse->taken = true;
    }
}

bool control_lapse_due(const control_lapse_t *lapse, uint32_t now_ms, uint32_t limit_ms)
{
    return lapse->taken && (uint32_t) (now_ms - lapse->last_ms) >= limit_ms;
}
