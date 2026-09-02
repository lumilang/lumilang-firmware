/*
 * A clock. It now tells the time.
 *
 * This plugin was written to be evidence rather than to be useful: adding it
 * changed nothing outside its own directory, which is what plugin/DESIGN.md
 * claims and this is the plugin that checked the claim. That is still true of
 * everything below except one line of plugin.json.
 *
 * Its header used to say why it did not tell the time:
 *
 *     There is no SNTP here because a time source is a capability nothing in
 *     this tree publishes yet, and inventing one to make a demo look finished
 *     is how a proof of concept turns into a product nobody asked for.
 *
 * That was right, and it stayed right for as long as the alternative was this
 * plugin calling esp_netif_sntp_init() itself - which would have been a
 * plugin owning the panel's clock, a second timezone, and a second answer to
 * "is this time real?" for the settings sheet to disagree with. What changed
 * is that the capability exists: `time` 1.0, published by the panel's own
 * clock. So there is still no SNTP in this file. There is one call that asks,
 * and the panel does the asking.
 *
 * What it draws, and why the second line is not decoration
 * -------------------------------------------------------
 * `--:--` with nothing else on the glass is a panel that looks broken. The
 * capability answers in three states rather than two precisely so that a
 * screen can say which kind of "no time" this is, and the difference is one a
 * person can act on: `no network yet` on a panel that has been up ten seconds
 * is a boot, and `no answer from the time server` on one that has been up all
 * day is a network with no route out. So the note line says which, and it
 * says it because cap_time_state() said so - not because this file did
 * arithmetic on a year, which is the thing the capability exists to stop
 * every consumer doing separately.
 *
 * It asks for `time` and nothing else. A set built from this alone still
 * carries no HTTP client, no TLS and no sockets a plugin can reach: `time`
 * addresses one compiled-in server and takes no host from a caller, which is
 * why plugc.py's REACH table classes it `fixed` beside `store` rather than
 * `any` beside `https`.
 */
/* @req PLG-2 */
/* @req PLG-35 */
#include <stdio.h>
#include <string.h>

#include "cap_time.h"
#include "plug.h"

extern const char clock_view_start[] asm("_binary_clock_lumi_json_start");

/* The two bound values, as a state document. Static because plug_refresh()
 * does not take ownership and the renderer reads it before returning - the
 * same contract lumilang_render() already has for a view. */
static char s_state[128];

/* What was last put on the glass, so a minute that has not turned costs
 * nothing. LumiLang re-renders a document rather than mutating widgets, so a
 * refresh a second would be a full screen rebuild a second for a face whose
 * digits change once a minute - and on a reflective panel that is a visible
 * refresh for no new information. */
static char s_drawn[sizeof(s_state)];

static bool s_armed;

static const char *view(void)
{
    return clock_view_start;
}

static esp_err_t init(void)
{
    /* Ask. Idempotent, and on a panel it is very nearly always a no-op
     * because the application asked at boot - but it is the honest call for a
     * plugin that wants the time to make, it is what makes this plugin work
     * in an image whose application did not, and it is the line that says out
     * loud where the request comes from now. It used to come from the Wi-Fi
     * association callback, which is why a board with any other kind of link
     * never learned the time at all. */
    cap_time_sync();
    s_armed = false;
    s_drawn[0] = '\0';
    return ESP_OK;
}

static void build(void)
{
    char hhmm[16], date[40];

    if (cap_time_format(hhmm, sizeof(hhmm), "%H:%M")) {
        cap_time_format(date, sizeof(date), "%a %d %b");
    } else {
        snprintf(hhmm, sizeof(hhmm), "--:--");
        /* Two states, two sentences, and neither of them is `no time source`
         * - which was true when nothing in this tree published one and is now
         * simply wrong. */
        snprintf(date, sizeof(date), "%s",
                 cap_time_state() == CAP_TIME_WAITING
                     ? "no answer from the time server"
                     : "no network yet");
    }

    snprintf(s_state, sizeof(s_state),
             "{\"time\":\"%s\",\"note\":\"%s\"}", hhmm, date);
}

/* Every second, not every LVGL pass.
 *
 * A minute is the resolution on the glass, so a second is already sixty times
 * finer than it needs to be - but it is what keeps the turn of the minute
 * from being up to a minute late, and what makes the note line change within
 * a second of a sync landing. The redraw itself is skipped unless the string
 * moved, so the cost of the other fifty-nine ticks is one snprintf and a
 * strcmp. */
static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(1000);
    }
    build();
    if (strcmp(s_state, s_drawn) != 0) {
        memcpy(s_drawn, s_state, sizeof(s_drawn));
        plug_refresh(s_state);
    }
}

static void stop(void)
{
    s_armed = false;
    s_drawn[0] = '\0';
}

const plug_api_t clock_face_api = {
    .init = init,
    .view = view,
    .stop = stop,
    .tick = tick,
};
