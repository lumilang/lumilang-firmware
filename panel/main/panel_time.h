#pragma once
/* @req PLG-35
 *
 * The panel's clock, and whether anything set it.
 *
 * One implementation, because the panel is allowed exactly one opinion about
 * whether it knows the time. Before this file there were three screens, each
 * running `tm.tm_year < 120` on the result of localtime_r() and each deciding
 * for itself. The third one arrived with a
 * comment saying it had to stay the same test as the other two "or the panel
 * would have two opinions about whether it knows the time" - which is a rule
 * held in a comment, and a rule held in a comment is a rule until somebody
 * writes the fourth screen.
 *
 * The same comment named the better question and said it could not be asked:
 * the SNTP client "knows the difference between never asked, asked and
 * waiting, and answered", and there was no way to put that from panel/main
 * that the host tier could also answer. This file is that question, asked in
 * a form both tiers answer, because the answer is kept here rather than
 * fetched out of lwIP: what SNTP reports through its own sync callback is
 * recorded on the way past, and the callback is a field of the config struct
 * that plugin/host/shim/esp_netif_sntp.h already declares.
 *
 * `time` the capability (plugin/caps/cap_time/) is this file, published. It
 * holds no clock of its own; it forwards to what panel_time_provide_to_cap()
 * registers, so a plugin and the settings sheet cannot disagree.
 *
 * Not a monotonic clock. Uptime, intervals and timeouts are
 * esp_timer_get_time(), which does not step when SNTP answers; this is the
 * wall clock, which does.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "esp_err.h"

typedef enum {
    PANEL_TIME_UNASKED = 0,   /* nothing has asked the network */
    PANEL_TIME_WAITING,       /* asked; no answer */
    PANEL_TIME_SYNCED,        /* answered */
} panel_time_state_t;

/* A clock earlier than this is a stale or bogus one, not the time (2026-01-01): a certificate's dates are not judged by it
 * (tls_dates.c), and the identity's certificate is not made by it (CAP_IDENT_TIME_FLOOR, the same date). @req SEC-65 */
#define PANEL_TIME_FLOOR 1767225600

/* Set the zone and start the SNTP client. Idempotent: the second call is
 * ESP_OK having done nothing.
 *
 * Called from app_main once, and again from the Wi-Fi association callback -
 * see panel_time.c for why the boot call is the one that matters and the
 * association call is now only a nudge. */
esp_err_t panel_time_sync(void);

panel_time_state_t panel_time_state(void);

/* True once NTP or the server has answered in this boot; false for a time the chip held or a clock kept over a software restart. @req SEC-65 */
bool panel_time_answered(void);

/* Ask NTP again, at most once in five minutes (a refused certificate's dates may be the clock's fault). Cheap when nothing is due. True when asked. */
bool panel_time_ask_again(void);

/* Has anything asked? The `asked` half of the tri-state, for cap_time. */
bool panel_time_asked(void);

/* The wall clock, or false with `out` untouched when there is not one to
 * have. The single place the "is this real?" test lives. */
bool panel_time_now(time_t *out);

/* The board's clock whatever its state, for the one caller that wants to show
 * an unsynced reading rather than hide it: `01 Jan 1970 00:04` explains
 * itself to somebody standing at the glass in a way "not synced" does not.
 * Anything that means the *time* wants panel_time_now(). */
time_t panel_time_clock(void);

/* strftime(3) in the panel's zone, or 0 having written "" when the time is
 * not trustworthy. Every screen that draws a clock goes through this, so
 * `--:--` is drawn because this returned 0 and never because a caller did
 * arithmetic on a year. */
size_t panel_time_format(char *out, size_t n, const char *fmt);

#define PANEL_TIME_ZONE_MAX 64

/* A POSIX TZ rule newlib's tzset() reads, of the characters one may hold: nothing a format string or a path takes. */
static inline bool panel_time_zone_ok(const char *p)
{
    size_t n = p ? strlen(p) : 0;
    if (n == 0 || n >= PANEL_TIME_ZONE_MAX) return false;
    for (; *p; p++)
        if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-,./:<>", *p)) return false;
    return true;
}

/* The zone the clock converts in, a POSIX TZ rule from the server (HA-40), applied at once and kept in
 * flash for the next boot. ESP_ERR_INVALID_ARG for anything else; any task. @req HA-40 */
esp_err_t panel_time_zone(const char *posix);

/* The server's time, seconds since 1970 UTC (HA-40): the clock follows it while NTP is silent (panel_time.c).
 * ESP_ERR_INVALID_ARG before 2020 or from 2100 on; any task. @req HA-40 */
esp_err_t panel_time_server(int64_t unix_seconds);

#if PANEL_SIM
void panel_time_bench_set(int64_t unix_seconds);   /* the emulator's CLOCKSET verb only; no board image has it */
#endif

typedef enum { PANEL_TIME_FROM_NONE, PANEL_TIME_FROM_NTP, PANEL_TIME_FROM_SERVER } panel_time_source_t;

/* Which clock set the time last, for the Settings sheet. @req HA-40 */
panel_time_source_t panel_time_source(void);

#if CONFIG_PANEL_CLOCK_CHIP
/* @req DEV-43. The clock as the board's clock chip held it: a time, but not synced until the network answers. */
void panel_time_set_from_chip(time_t seconds);
/* Called on the lwIP task each time the network's answer is applied. */
void panel_time_on_answer(void (*callback)(void));
#endif

/* Hand this clock to the `time` capability, if this image was composed with
 * one. Called once from app_main; a no-op in an image without it. */
void panel_time_publish(void);
