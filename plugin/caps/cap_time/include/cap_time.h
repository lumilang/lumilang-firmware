#pragma once
/*
 * Capability `time` - what time it is, and whether that answer can be
 * trusted.
 *
 * Why the second half is the whole point
 * --------------------------------------
 * A capability that answered only `time_t` would push the interesting
 * question onto every caller. There is no value of `time_t` that means "I do
 * not know": a board that has never reached a time server counts up from the
 * epoch and reports 1970 with the same confidence it would report today. So
 * each consumer invents the same test - `tm_year < 120`, "before 2020, which
 * is a year no board reaches by counting up from its own boot" - and each one
 * gets it slightly differently. This tree had three of them, in ui_lock.c,
 * ui_clock.c and ui_settings.c, and the third arrived with a comment saying
 * it had to stay the same test as the other two "or the panel would have two
 * opinions about whether it knows the time".
 *
 * That is the arithmetic this capability exists to delete. Trust is a
 * first-class result here: cap_time_now() answers false rather than 1970,
 * cap_time_format() writes an empty string rather than `00:04`, and a
 * consumer draws `--:--` because it was told to and not because it did sums
 * on a year.
 *
 * Three states, not a boolean
 * ---------------------------
 * "Not synced" is two different panels and they want opposite reactions from
 * whoever is standing in front of the glass:
 *
 *   CAP_TIME_UNASKED   nothing has asked the network the time. On a panel
 *                      this is the first instants of a boot, or an image
 *                      whose application registered no clock at all.
 *   CAP_TIME_WAITING   the request went out and no answer has come back. A
 *                      panel that has been here for eight seconds is still
 *                      booting; one that has been here for three days is on
 *                      a network with no route out, and is never going to
 *                      get one.
 *   CAP_TIME_SYNCED    an answer landed. The clock is the wall clock.
 *
 * A boolean would fold the first two together and lose exactly the
 * distinction a person needs.
 *
 * There is no second clock behind this
 * ------------------------------------
 * The panel owns one clock and one SNTP client, in panel/main/panel_time.c,
 * and registers it here at boot with cap_time_provide() - the same shape, and
 * for the same link-order reason, as cap_store. A plugin therefore gets the
 * *panel's* answer rather than a parallel one, so the settings sheet and the
 * clock face cannot disagree, and this component holds no state a second
 * implementation could drift from.
 *
 * What it does not do: it does not read a timezone from the network, it does
 * not do calendars, and it has no monotonic clock in it. Elapsed time is
 * esp_timer_get_time() and always was - it does not step when SNTP answers,
 * which is the property anything measuring a duration actually needs. This is
 * the wall clock and nothing else.
 */
/* @req PLG-35 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"

typedef enum {
    CAP_TIME_UNASKED = 0,   /* nobody has asked the network */
    CAP_TIME_WAITING,       /* asked; no answer yet */
    CAP_TIME_SYNCED,        /* answered; the clock is the wall clock */
} cap_time_state_t;

/* Which of the three this panel is in, right now. Cheap: no allocation, no
 * lock, no network. Call it on every tick if that is what a screen wants. */
cap_time_state_t cap_time_state(void);

/* The wall clock, if there is one to have. False - and `out` untouched - in
 * any state but CAP_TIME_SYNCED, so a caller that ignores the return value
 * gets its own uninitialised variable rather than a plausible-looking 1970.
 *
 * For a timestamp, an interval across a boot, or anything a caller means to
 * do arithmetic on. For something to put on a screen, use the next one. */
bool cap_time_now(time_t *out);

/* strftime(3) in the panel's zone, for a caller that wants digits rather than
 * a number. Returns the length written, or 0 - having written "" - when the
 * time is not trustworthy, which is the same answer as cap_time_now()'s false
 * and is meant to be used the same way:
 *
 *     if (!cap_time_format(hhmm, sizeof hhmm, "%H:%M")) { draw "--:--"; }
 *
 * It is here rather than left to the caller because the zone is the panel's,
 * set by whoever started the sync, and a plugin calling localtime_r() itself
 * would be reading whatever TZ happened to be in the environment at that
 * moment. The conversion belongs on the same side of the boundary as the
 * thing that set the rule. */
size_t cap_time_format(char *out, size_t n, const char *fmt);

/* Ask the network what time it is. Idempotent: the client is started once and
 * a later call is ESP_OK having done nothing, so a plugin that calls this
 * from init() costs nothing on a panel that has already asked.
 *
 * This is the honest place for the ask, and it is here because of where it
 * used to be. The SNTP client was started from the Wi-Fi association callback
 * - so a board whose link is not Wi-Fi got an address and never asked, and
 * the emulator, which always has a route and never has Wi-Fi, never asked at
 * all. A capability that reports sync state has to be able to say why the
 * answer is `waiting`, and "nothing ever sent the request" is not an answer
 * it should ever have to give on a panel with a network. */
esp_err_t cap_time_sync(void);

/* Set the panel's zone, a POSIX TZ rule (1.1, HA-40): applied at once and kept for the next boot.
 * ESP_ERR_INVALID_ARG for anything else, ESP_ERR_INVALID_STATE with no clock registered. */
esp_err_t cap_time_zone(const char *posix);

/* The server's time, seconds since 1970 UTC (1.2, HA-40): the clock follows it while NTP is silent.
 * ESP_ERR_INVALID_ARG before 2020 or from 2100 on, ESP_ERR_INVALID_STATE with no clock registered. */
esp_err_t cap_time_server(int64_t unix_seconds);

/* --- what the application calls, once, at boot -------------------------- */

/* Hand this capability the panel's clock.
 *
 * Four function pointers and no type from this header, deliberately: the
 * application declares this prototype `weak` and skips the call in an image
 * composed without the capability, which it cannot do if it must name
 * cap_time_state_t to write the declaration. The tri-state is composed here
 * from two answers that need no type - whether there is a trustworthy time,
 * and whether anything has asked - which is why `state` is not one of the
 * four.
 *
 * With nothing registered every accessor answers CAP_TIME_UNASKED, false and
 * "", and cap_time_sync() refuses with ESP_ERR_INVALID_STATE. An image
 * composed with this capability whose application forgot to register is a
 * composition mistake, and it should read as a panel that does not know the
 * time rather than as a crash on the first tick. */
void cap_time_provide(bool (*now)(time_t *),
                      bool (*asked)(void),
                      size_t (*format)(char *, size_t, const char *),
                      esp_err_t (*sync)(void));

/* The zone setter behind cap_time_zone() (1.1). */
void cap_time_provide_zone(esp_err_t (*zone)(const char *posix));

/* The setter behind cap_time_server() (1.2). */
void cap_time_provide_server(esp_err_t (*server)(int64_t unix_seconds));
