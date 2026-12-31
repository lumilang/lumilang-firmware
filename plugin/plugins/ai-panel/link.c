/* @req SEC-45 */
#include "link.h"

#include <stdio.h>
#include <string.h>

enum { WELCOME = 2, CALL = 4 };   /* values.json: types */
enum { WELCOMES = 8 };            /* read for one hello: a false one costs as much as a true one */
enum { EXPIRY = 60, ANSWER_WAIT = 20, CALL_EVERY = 10, RECONNECT_MAX = 120, SESSION_MAX = 82800, SESSION_END_AFTER = 3600, TOLERANCE = 30 };
static const uint8_t RETRY[] = {5, 10, 20, 40, 60};   /* hello_retry_s */

static void wait(link_t *link, grant_clock_t clock, link_step_t step, uint32_t seconds)
{
    link->step = step;
    link->due = clock.running_s + seconds;
}

/* The one way out: nothing leaves once link_down() was called. */
static bool sends(void *context, const uint8_t *bytes, size_t length)
{
    link_t *link = context;
    return !link->ends && link->calls->send(link->context, bytes, length);
}

static void hello(link_t *link, grant_clock_t clock)
{
    char payload[48];
    uint8_t message[SESSION_HELLO];
    link->welcomes = 0;
    wait(link, clock, LINK_ASKED, clock.now ? RETRY[link->tries] : 1);
    if (!clock.now) return;   /* no network time yet */
    link->started = clock.now - clock.running_s;
    if (link->tries + 1u < sizeof RETRY) link->tries++;
    snprintf(payload, sizeof payload, "{\"at\":%lu,\"max\":%u}", (unsigned long) clock.now, (unsigned) link->session.max);
    size_t length = session_hello(&link->session, link->known, link->calls->random_fill, payload, message);
    if (length) sends(link, message, length);
}

static void anew(link_t *link, grant_clock_t clock)
{
    link->tries = 0;
    hello(link, clock);
}

/* Asked for from outside, by a `call` or a clock that was set: once in CALL_EVERY. */
static void wakes(link_t *link, grant_clock_t clock)
{
    if (clock.running_s < link->call_deaf) return;
    link->call_deaf = clock.running_s + CALL_EVERY;
    anew(link, clock);
}

static bool say(link_t *link, grant_clock_t clock, const char *kind, const char *payload)
{
    bool said = session_send(&link->session, clock.now + EXPIRY, kind, payload, sends, link);
    if (!said && link->session.spent_up && link->step != LINK_ASKED) anew(link, clock);
    return said;
}

static void status(link_t *link, grant_clock_t clock)
{
    char payload[LINK_STATUS] = "";
    link->calls->status(link->context, payload, sizeof payload);
    wait(link, clock, LINK_SAID, ANSWER_WAIT);
    say(link, clock, "status", payload);
}

static void over(link_t *link)
{
    link->busy = false;
    link->calls->over(link->context);
}

static void end(link_t *link)
{
    bool live = link->session.live;
    session_end(&link->session);
    link->step = LINK_DOWN;
    if (live) over(link);
}

/* Every call from outside stands between these two. */
static bool enter(link_t *link)
{
    bool first = !link->inside;
    link->inside = true;
    return first;
}

static void leave(link_t *link)
{
    if (link->ends) end(link);
    link->ends = link->inside = false;
}

static void up(link_t *link, grant_clock_t clock)
{
    end(link);
    anew(link, clock);
}

void link_up(link_t *link, grant_clock_t clock)
{
    if (!enter(link)) return;
    up(link, clock);
    leave(link);
}

void link_down(link_t *link)
{
    link->ends = true;
    if (enter(link)) leave(link);
}

bool link_say(link_t *link, grant_clock_t clock, const char *kind, const char *payload)
{
    if (!enter(link)) return false;
    bool said = say(link, clock, kind, payload);
    leave(link);
    return said;
}

static void welcome(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length)
{
    char payload[SESSION_HANDSHAKE];
    bool live = link->session.live;
    if (link->welcomes == WELCOMES) return;
    link->welcomes++;
    session_welcome_t said = session_welcome(&link->session, link->known, bytes, length, payload);
    if (said == SESSION_REFUSED) {
        link->clock_wrong = strstr(payload, "\"clock\"");
        wait(link, clock, LINK_REFUSED, RECONNECT_MAX);
    } else if (said == SESSION_LIVE) {
        if (live) over(link);
        link->clock_wrong = false;
        link->since = clock.running_s;
        link->tries = 0;
        status(link, clock);
    }
}

void link_take(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length)
{
    session_message_t message;
    if (link->step == LINK_DOWN || !clock.now || length < 2 || bytes[0] != 3 || !enter(link)) return;
    if (bytes[1] == WELCOME) {
        welcome(link, clock, bytes, length);
    } else if (bytes[1] == CALL && length == 2) {
        wakes(link, clock);
    } else if (session_take(&link->session, bytes, length, clock.now, &message)) {
        if (link->step == LINK_SAID) wait(link, clock, LINK_OPEN, link->since + SESSION_MAX - clock.running_s);
        link->calls->proved(link->context, clock.now);
        if (!link->ends && strcmp(message.kind, "heard")) link->calls->asked(link->context, &message);
        session_done(&link->session);
    }
    leave(link);
}

/* The time was set by more than the service lets pass: it may drop what the panel says now, and only a `hello` tells which one is wrong. */
static bool clock_set(const link_t *link, grant_clock_t clock)
{
    return link->step != LINK_DOWN && clock.now && clock.now - clock.running_s - link->started + TOLERANCE > 2 * TOLERANCE;
}

void link_tick(link_t *link, grant_clock_t clock)
{
    if (!enter(link)) return;
    session_tick(&link->session, clock.now);
    if (link->session.live && clock.running_s - link->since > SESSION_MAX + SESSION_END_AFTER) {
        up(link, clock);
    } else if (link->step == LINK_OPEN && link->busy) {   /* a new session would end the question */
    } else if (clock_set(link, clock)) {
        wakes(link, clock);
    } else if (link->step != LINK_DOWN && clock.running_s >= link->due) {
        if (link->step == LINK_SAID && !link->tries++) status(link, clock);
        else if (link->step == LINK_ASKED) hello(link, clock);
        else anew(link, clock);
    }
    leave(link);
}
