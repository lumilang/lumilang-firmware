/* @req DEV-41 */
#include "control_lapse.h"

#include <string.h>
#include <strings.h>

/* Verbs that act on the panel for an agent; queries (ALIVE, INFO, HEALTH, MEM, PLUGLIST) and the channel word
 * (FOLLOW STABLE, the safe direction a fleet may send to a panel nobody drives) are left out on purpose. */
static const char *const CONTROL_WORDS[] = {
    "TAP", "DOWN", "MOVE", "UP", "SWIPE", "NEXTAPP", "SCROLL", "SCROLLTO", "PLUGSTART", "PLUGSTOP",
#if !defined(LUMILANG_TREE_DUMP) || LUMILANG_TREE_DUMP   /* the build says 0 where ctrl_channel.c refuses TREE */
    "TREE",
#endif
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
        atomic_store_explicit(&lapse->taken, false, memory_order_relaxed);
    }
    if (control) {
        atomic_store_explicit(&lapse->last_ms, now_ms, memory_order_relaxed);
        atomic_store_explicit(&lapse->taken, true, memory_order_release);
    }
}

bool control_lapse_due(const control_lapse_t *lapse, uint32_t now_ms, uint32_t limit_ms)
{
    if (!atomic_load_explicit(&lapse->taken, memory_order_acquire)) {
        return false;
    }
    uint32_t since = now_ms - atomic_load_explicit(&lapse->last_ms, memory_order_relaxed);
    /* A stamp after now (another task, display-fleet#2618) wraps into the top half; a real lapse never ages that far. */
    return since < 0x80000000u && since >= limit_ms;
}
