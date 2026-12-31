/* The clock: a landscape, number drums and a plaza, a tap or a stroke apart; the choice outlives a restart.
 * The screens are the documents; this file composes the one state they read. EXPECTATION.md says what a person sees. */
/* @req PLG-2 */
/* @req PLG-35 */
/* @req UI-24 */
/* @req UI-25 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_time.h"
#include "plug.h"

/* The packed screens, the ones CMakeLists.txt gives this chip. */
#define SCREEN(name, file) \
    extern const char name##_start[] asm("_binary_" file "_lumi_json_start"); \
    extern const char name##_end[] asm("_binary_" file "_lumi_json_end")
SCREEN(landscape, "landscape");
SCREEN(drums, "drums");
#ifdef SMALL_PLAZA
SCREEN(plaza, "plaza_small");
#else
SCREEN(plaza, "plaza");
#endif
#ifdef NO_PAPER
#define PAPER 0
#define paper_start NULL
#define paper_end NULL
#else
#define PAPER 1
SCREEN(paper, "paper");
#endif

/* The order a tap walks. */
enum { LANDSCAPE, DRUMS, PLAZA, FACES };

#define VERB_NEXT "face.next"
#define VERB_LAST "face.last"
#define KEEP_FACE "face"
#define KEEP_AFTER 5   /* seconds a face stays up before it is written: tapping through them writes nothing */
#define SECOND_MS 1000
#define RISE_MS 90

/* The panel's language setting and whether its glass is e-paper; an image without them speaks English on an LCD. */
__attribute__((weak)) const char *plug_language(void);
__attribute__((weak)) bool panel_display_is_epd(void);

/* English is the capability's own. */
static const char GERMAN_DAYS[7][3] = { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" };
static const char GERMAN_MONTHS[12][10] = { "Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember" };
static const char *const WAITING[2] = { "no answer from the time server", "keine Antwort vom Zeitserver" };
static const char *const UNASKED[2] = { "no network yet", "noch kein Netzwerk" };
/* How high the plaza's new figures stand, in percent, a step each RISE_MS after the minute turned. */
static const uint8_t RISE[] = { 12, 45, 80, 100 };
#define RISEN (sizeof RISE - 1)

static int s_face;
static const char *s_shown;   /* the packed screen the glass was given last */
static unsigned s_settling;   /* seconds left before s_face is written; 0: it is */
static int s_minute;          /* the minute drawn, -1 before one was */
static size_t s_rise;
static uint32_t s_period;     /* the armed wakeup, 0: none */
/* Static: plug_refresh() takes no ownership. */
static char s_state[224];
static char s_drawn[sizeof s_state];

static bool on_paper(void) { return PAPER && panel_display_is_epd && panel_display_is_epd(); }

static const char *screen(const char **end)
{
    if (on_paper()) return *end = paper_end, paper_start;
    if (s_face == LANDSCAPE) return *end = landscape_end, landscape_start;
    if (s_face == DRUMS) return *end = drums_end, drums_start;
    return *end = plaza_end, plaza_start;
}

/* What stands in for a design while the next is read: without PSRAM there is no room for two. Never painted. */
static const char EMPTY[] = "{\"lumilang\":1,\"id\":\"clock_none\",\"root\":{\"type\":\"box\"}}";
static bool s_leaving;

static const char *view(void)
{
    if (s_leaving) return EMPTY;
    const char *end, *start = screen(&end);
    if (start == s_shown && plug_view_on_glass()) return plug_view_keep;
    plug_doc_reader_t *reader = plug_view_read_begin();
    plug_doc_read(reader, start, (size_t) (end - start));
    const char *read = plug_view_read(reader);
    s_shown = read ? start : NULL;
    return read;
}

static void reset(void)
{
    s_shown = NULL;
    s_settling = 0;
    s_minute = -1;
    s_rise = RISEN;
    s_period = 0;
    s_drawn[0] = '\0';
    s_leaving = s_face != LANDSCAPE;   /* a panel sends an app whose very first screen has no room home: open on the empty one */
}

static esp_err_t init(void)
{
    char kept[4] = "";
    cap_time_sync();   /* idempotent; what asks on a board whose link is not Wi-Fi */
    s_face = LANDSCAPE;
    if (!on_paper() && cap_keep_get(CAP_KEEP_ID, KEEP_FACE, kept, sizeof kept) == ESP_OK && kept[0] > '0' && kept[0] < '0' + FACES && !kept[1])
        s_face = kept[0] - '0';
    reset();
    return ESP_OK;
}

static void keep_face(void)
{
    const char value[2] = { (char) ('0' + s_face), '\0' };
    s_settling = 0;
    cap_keep_set(CAP_KEEP_ID, KEEP_FACE, value);
}

static int two(const char *digits) { return (digits[0] - '0') * 10 + digits[1] - '0'; }

typedef struct {
    int minutes, seconds, day;
    const char *weekday, *month, *note;
} shown_t;

static bool german(void)
{
    const char *tag = plug_language ? plug_language() : NULL;
    return tag && !strncmp(tag, "de", 2);
}

/* The time and the date of one strftime into `text`: no two of them can straddle a second. False with no time.
 * @req UI-24 - the digits are the capability's answer. */
static bool read_time(shown_t *now, char *text, size_t room)
{
    /* HHMMSS, the weekday's number, day, month's number, the weekday, the month */
    if (cap_time_format(text, room, "%H%M%S%w%d%m%a%B") <= 14) return false;
    now->minutes = two(text) * 60 + two(text + 2);
    if (!on_paper()) now->seconds = two(text + 4);
    now->day = two(text + 7);
    now->month = german() ? GERMAN_MONTHS[two(text + 9) - 1] : text + 14;
    now->weekday = german() ? GERMAN_DAYS[text[6] - '0'] : text + 11;
    return true;
}

/* What every document reads. `hm`, the minutes since midnight, is the figures and the light. `ss` is -1 where no seconds
 * are drawn, so the string, and with it the glass, moves once a minute there.
 * @req UI-25 - which kind of no-time this is, is the capability's answer too. */
static void build(void)
{
    char text[32], date[13] = "";
    shown_t now = { .seconds = -1, .weekday = "", .month = "", .note = "" };
    int lost = 0;
    if (read_time(&now, text, sizeof text)) {
        if (now.minutes != s_minute) s_rise = s_minute < 0 || s_face != PLAZA ? RISEN : 0;
        s_minute = now.minutes;
        snprintf(date, sizeof date, "%d%s", now.day, german() ? "." : "");
    } else {
        bool waiting = cap_time_state() == CAP_TIME_WAITING;
        lost = waiting ? 1 : 2;
        now.note = (waiting ? WAITING : UNASKED)[german()];
        s_minute = -1;
        s_rise = RISEN;
    }
    int shorter = !strncmp(now.month, "Mär", 4) ? 4 : 3;   /* its umlaut is two bytes */
    snprintf(s_state, sizeof s_state,
             "{\"hm\":%d,\"ss\":%d,\"rise\":%d.%02d,\"wd\":\"%.3s\",\"d\":%d,\"day\":\"%s\",\"mon\":\"%s\",\"short\":\"%.*s\","
             "\"note\":\"%s\",\"lost\":%d}",
             now.minutes, now.seconds, RISE[s_rise] / 100, RISE[s_rise] % 100, now.weekday, now.day, date, now.month,
             shorter, now.month, now.note, lost);
}

static void change(void);

/* A design without room, tapped to or remembered, gives way to the first: nothing on an empty glass takes a tap. */
static void draw(void)
{
    memcpy(s_drawn, s_state, sizeof s_drawn);
    s_leaving = false;
    plug_refresh(s_state);
    if (plug_render_result(NULL) == ESP_OK || on_paper() || s_face == LANDSCAPE) return;
    s_face = LANDSCAPE;
    change();
}

/* A wakeup a second, and a quicker one while figures rise. */
static void arm(void)
{
    uint32_t period = s_rise < RISEN ? RISE_MS : SECOND_MS;
    if (period == s_period) return;
    s_period = period;
    plug_every(period);
}

static void tick(void)
{
    if (s_rise < RISEN) s_rise++;
    else if (s_settling && !--s_settling) keep_face();
    build();
    arm();
    if (strcmp(s_state, s_drawn) != 0) draw();
}

/* From the design on the glass to s_face. */
static void change(void)
{
    s_leaving = true;
    plug_refresh("{}");
    s_shown = NULL;
    build();
    arm();
    draw();
}

static void event(const char *verb)
{
    if (!verb || on_paper()) return;
    int step = !strcmp(verb, VERB_NEXT) ? 1 : !strcmp(verb, VERB_LAST) ? FACES - 1 : 0;
    if (!step) return;
    s_face = (s_face + step) % FACES;
    s_settling = KEEP_AFTER;
    s_rise = RISEN;
    change();
}

static void stop(void)
{
    if (s_settling) keep_face();
    reset();
}

const plug_api_t clock_faces_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
