#pragma once
/* @req SEC-45. When the panel opens a session with the AI service, says what it is, tries again and starts anew: CONTRACT.md, "Starting,
 * starting again". Pure, and called by one task alone: the caller moves the bytes and tells the time. */
#include "grant.h"
#include "session.h"

#define LINK_ANSWER 1024   /* room for a `status` */

typedef struct {
    session_random_t random_fill;
    bool (*send)(void *context, const uint8_t *bytes, size_t length);
    /* The payload of `status` as it is now, at most LINK_ANSWER bytes. */
    void (*status)(void *context, char *payload);
    /* A request that came; the message is gone when this returns. */
    void (*asked)(void *context, const session_message_t *message);
    /* Every question of the session that was is over: nothing of it is answered or drawn. */
    void (*over)(void *context);
} link_calls_t;

/* What the panel waits for. LINK_DOWN: a connection. LINK_ASKED: a welcome. LINK_SAID: any good message in the new session.
 * LINK_OPEN: requests. LINK_REFUSED: the time to ask again. A session that stands goes on in all but the first. */
typedef enum { LINK_DOWN, LINK_ASKED, LINK_SAID, LINK_OPEN, LINK_REFUSED } link_step_t;

typedef struct {
    const link_calls_t *calls;
    void *context;
    const session_ends_t *ends;
    session_t session;
    link_step_t step;
    uint8_t tries;
    bool busy;                              /* set by the caller while a question is open: an old session is not changed then */
    bool clock_wrong;                       /* the service said so: ask for network time */
    uint32_t due, since, call_deaf;         /* seconds the panel runs */
} link_t;

/* The connection to the entry stands, and the panel hears its topic. */
void link_up(link_t *link, grant_clock_t clock);
/* It is lost, or AI is switched off, or the pairing ended: no key is left. */
void link_down(link_t *link);
void link_take(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length);
/* Once a second. */
void link_tick(link_t *link, grant_clock_t clock);
/* False: it did not leave. */
bool link_say(link_t *link, grant_clock_t clock, const char *kind, const char *payload);
