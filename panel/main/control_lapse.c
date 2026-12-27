/* @req DEV-41 */
#include "control_lapse.h"

#include <string.h>
#include <strings.h>

#if !defined(LUMILANG_TREE_DUMP) || LUMILANG_TREE_DUMP   /* the build says 0 where ctrl_channel.c refuses TREE */
#define TREE_WORD " TREE"
#else
#define TREE_WORD ""
#endif

/* Verbs that act on the panel for an agent; queries (ALIVE, INFO, HEALTH, MEM, PLUGLIST) and the channel word
 * (FOLLOW STABLE, the safe direction a fleet may send to a panel nobody drives) are left out on purpose. OTA is not a
 * verb: panel_ota_mqtt.c says it for each dn/ota message. */
static const char CONTROL_WORDS[] = "TAP DOWN MOVE UP SWIPE NEXTAPP SCROLL SCROLLTO PLUGSTART PLUGSTOP OTA" TREE_WORD;

/* Verbs that change nothing only when bare, then with any argument; a verb that starts changing state must leave. */
#define BARE_READ_WORDS "FOLLOW ROTATE CHAIN EPDVARIANT POWER PPADEV "
static const char READ_WORDS[] = BARE_READ_WORDS "ALIVE INFO HEALTH MEM TREE PLUGLIST HEAPTASKS";
/* Verbs whose whole effect is on the glass in front of the person (the light comes on, the picture turns), with any
 * argument: a home server sends them, and a line left over the app would say nothing the glass does not. */
<<<<<<< ours
static const char SHOWN_WORDS[] = "WAKE ROTATE";
=======
static const char SHOWN_WORDS[] = "WAKE ROTATE DISPLAY";
>>>>>>> theirs

/* True when the line's first `length` bytes are one of the space-separated `words`. */
static bool word_in(const char *line, size_t length, const char *words)
{
    while (*words) {
        size_t span = strcspn(words, " ");
        if (span == length && !strncmp(line, words, length)) {
            return true;
        }
        words += span;
        words += *words == ' ';
    }
    return false;
}

void control_lapse_see(control_lapse_t *lapse, const char *line, uint32_t now_ms)
{
    size_t length = strcspn(line, " ");
    const char *argument = line + length;
    while (*argument == ' ') {
        argument++;
    }
    bool follow = word_in(line, length, "FOLLOW");
    if (follow && !strcasecmp(argument, "RELEASE")) {
        atomic_store_explicit(&lapse->taken, false, memory_order_relaxed);
    }
    if ((follow && !strcasecmp(argument, "HOLD")) || word_in(line, length, CONTROL_WORDS)) {
        atomic_store_explicit(&lapse->last_ms, now_ms, memory_order_relaxed);
        atomic_store_explicit(&lapse->taken, true, memory_order_release);
    }
}

bool cap_control_reads_only(const char *line)
{
    if (line[0] == '#') {
        line += strcspn(line, " ");
        line += line[0] == ' ';
    }
    line += line[0] == '!';
    size_t length = strcspn(line, " ");
<<<<<<< ours
=======
    const char *argument = line + length + (line[length] == ' ');
    if (word_in(line, length, "DISPLAY") && !strncasecmp(argument, "TIMEOUT", 7)) {
        return false;   /* new timers are a stored setting, not something the glass shows */
    }
>>>>>>> theirs
    return word_in(line, length, READ_WORDS + (line[length] ? sizeof BARE_READ_WORDS - 1 : 0)) ||
           word_in(line, length, SHOWN_WORDS);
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
