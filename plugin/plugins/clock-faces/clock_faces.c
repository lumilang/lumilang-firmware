/* The clock: large figures, a dial and a dim night face; a tap shows the next, and the choice outlives a restart.
 * The screens are the two documents; this file composes the one state they read. EXPECTATION.md says what a person sees. */
/* @req PLG-2 */
/* @req PLG-35 */
/* @req UI-24 */
/* @req UI-25 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_time.h"
#include "plug.h"

extern const char time_start[] asm("_binary_time_lumi_json_start");
extern const char dial_start[] asm("_binary_dial_lumi_json_start");

/* The order a tap walks. Night is the figures' document with its own look, so it costs no second copy of them. */
enum { FIGURES, DIAL, NIGHT, FACES };

#define VERB_NEXT "face.next"
#define KEEP_FACE "face"
#define KEEP_AFTER 5   /* seconds a face stays up before it is written: tapping through them writes nothing */

/* The panel's language setting and whether its glass is e-paper; an image without them speaks English on an LCD. */
__attribute__((weak)) const char *plug_language(void);
__attribute__((weak)) bool panel_display_is_epd(void);

static const char DAYS[2][7][4] = { { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" }, { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" } };
static const char MONTHS[2][12][6] = { { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
                                       { "Jan", "Feb", "März", "Apr", "Mai", "Jun", "Jul", "Aug", "Sep", "Okt", "Nov", "Dez" } };
static const char *const WAITING[2] = { "no answer from the time server", "keine Antwort vom Zeitserver" };
static const char *const UNASKED[2] = { "no network yet", "noch kein Netzwerk" };

static int s_face;
static unsigned s_settling;   /* seconds left before s_face is written; 0: it is */
static bool s_armed;
/* Static: plug_refresh() takes no ownership. */
static char s_state[224];
static char s_drawn[sizeof s_state];

static bool paper(void) { return panel_display_is_epd && panel_display_is_epd(); }

/* A dim face is no use on glass that gives no light. */
static int faces(void) { return paper() ? NIGHT : FACES; }

static const char *view(void)
{
    return s_face == DIAL ? dial_start : time_start;
}

static esp_err_t init(void)
{
    char kept[4] = "";
    cap_time_sync();   /* idempotent; what asks on a board whose link is not Wi-Fi */
    s_face = FIGURES;
    if (cap_keep_get(CAP_KEEP_ID, KEEP_FACE, kept, sizeof kept) == ESP_OK && kept[0] > '0' && kept[0] < '0' + faces() && !kept[1])
        s_face = kept[0] - '0';
    s_settling = 0;
    s_armed = false;
    s_drawn[0] = '\0';
    return ESP_OK;
}

static void keep_face(void)
{
    const char value[2] = { (char) ('0' + s_face), '\0' };
    s_settling = 0;
    cap_keep_set(CAP_KEEP_ID, KEEP_FACE, value);
}

static int two(const char *digits) { return (digits[0] - '0') * 10 + digits[1] - '0'; }

/* What both documents read. `hm`, the minutes since midnight, turns both hands. `ss` is -1 where no seconds are drawn, so the string, and with it the glass, moves once a
 * minute there. The figures, the hands and the date come of one strftime: no two of them can straddle a second.
 * @req UI-24 - the digits are the capability's answer. @req UI-25 - so is which kind of no-time this is. */
static void build(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    int german = tag && !strncmp(tag, "de", 2);
    char now[16];   /* HHMMSS, the weekday, day, month, ISO week */
    char date[64] = "\"wd\":\"\",\"day\":\"\",\"mon\":\"\",\"week\":\"\"";
    const char *note = "";
    int lost = 0, seconds = -1;

    if (cap_time_format(now, sizeof now, "%H%M%S%w%d%m%V") >= 13) {
        if (s_face != NIGHT && !paper()) seconds = two(now + 4);
        snprintf(date, sizeof date, "\"wd\":\"%s\",\"day\":\"%d%s\",\"mon\":\"%s\",\"week\":\"%s %d\"",
                 DAYS[german][now[6] - '0'], two(now + 7), german ? "." : "", MONTHS[german][two(now + 9) - 1],
                 german ? "KW" : "Week", two(now + 11));
    } else {
        memcpy(now, "000000", 7);
        bool waiting = cap_time_state() == CAP_TIME_WAITING;
        lost = waiting ? 1 : 2;
        note = (waiting ? WAITING : UNASKED)[german];
    }
    snprintf(s_state, sizeof s_state,
             "{\"digits\":[%c,%c,%c,%c],%s,\"note\":\"%s\",\"lost\":%d,\"night\":%d,\"page\":%d,\"faces\":%d,"
             "\"ss\":%d,\"hm\":%d}",
             now[0], now[1], now[2], now[3], date, note, lost, s_face == NIGHT, s_face, faces(),
             seconds, two(now) * 60 + two(now + 2));
}

static void draw(void)
{
    memcpy(s_drawn, s_state, sizeof s_drawn);
    plug_refresh(s_state);
}

static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(1000);
    }
    if (s_settling && !--s_settling) keep_face();
    build();
    if (strcmp(s_state, s_drawn) != 0) draw();
}

static void event(const char *verb)
{
    if (!verb || strcmp(verb, VERB_NEXT) != 0) return;
    s_face = (s_face + 1) % faces();
    s_settling = KEEP_AFTER;
    build();
    draw();
}

static void stop(void)
{
    if (s_settling) keep_face();
    s_armed = false;
    s_drawn[0] = '\0';
}

const plug_api_t clock_faces_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
