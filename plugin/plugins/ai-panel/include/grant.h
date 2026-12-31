#pragma once
/* @req SEC-43 @req SEC-71. A right with an end: the account's access, and an approval to show designs without a question.
 * CONTRACT.md, sections 4 and 5: it ends at a time on the clock or after that many powered hours, whichever comes first, and nothing
 * but a new press lengthens it. Pure: the caller stores it, tells the time and asks before each use. */
#include <stdbool.h>
#include <stdint.h>

#define GRANT_TEXT 32

typedef struct {
    uint32_t until;        /* seconds since 1970; 0: there is none */
    uint32_t latest;       /* the latest time seen since it was given */
    uint16_t hours;        /* powered hours not begun yet */
    bool begun, unsaved;   /* this start's hour is paid; its end is not in storage yet */
    uint32_t hour_s;       /* the panel's running time when that hour began */
} grant_t;

typedef struct {
    uint32_t now;          /* network time, 0 without it */
    uint32_t running_s;    /* since the panel started */
} grant_clock_t;

/* Stores it before what it says is used; false: it could not. */
typedef bool (*grant_store_t)(void *context, const grant_t *grant);

typedef enum { GRANT_ENDED, GRANT_WAITS, GRANT_LIVE } grant_state_t;   /* waits: for network time, a clock that is right, or storage */

/* From now for `seconds`; an approval ends with the access `within` at the latest, and is not given when that has ended. NULL: this is the access.
 * The caller asks grant_step() about the access first and gives only when it is GRANT_LIVE; when the access ends, it ends the approval too.
 * False, and nothing changed, without network time or storage. */
bool grant_give(grant_t *grant, grant_clock_t clock, uint32_t seconds, const grant_t *within, grant_store_t store, void *context);
/* What it is worth now; takes the hour that begins out of storage first. */
grant_state_t grant_step(grant_t *grant, grant_clock_t clock, grant_store_t store, void *context);
/* A message of the service came whose expiry agrees with the clock. */
void grant_seen(grant_t *grant, uint32_t now);
/* It ends here at once. False: storage does not have the end yet, and a restart could bring it back; grant_step() tries again each time, and
 * nobody is told that it ended while `unsaved` stands. */
bool grant_end(grant_t *grant, grant_store_t store, void *context);
/* `<until>.<latest>.<hours>`, as it is stored; a text that is none reads as no grant. */
void grant_write(const grant_t *grant, char text[GRANT_TEXT]);
void grant_read(grant_t *grant, const char *text);
