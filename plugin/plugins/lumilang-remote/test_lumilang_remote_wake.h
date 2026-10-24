/* @req PWR-2
 * The core's side of a woken sleeper for lumilang-remote's tests: what its record holds, what it was told. One wake a binary.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"

#define DOC_LEAF "disp/" FAKE_IDENT_ID "/dn/lumilang/doc"
#define STATE_LEAF "disp/" FAKE_IDENT_ID "/dn/lumilang/state"
#define REV_LEAF "disp/" FAKE_IDENT_ID "/dn/lumilang/rev"
#define PAGE "{\"lumilang\":1,\"id\":\"page\",\"root\":{\"type\":\"label\",\"id\":\"l\",\"text\":{\"$\":\"n\"}}}"
#define STATE "{\"n\":\"one\"}"
/* FNV-1a 64 of PAGE and STATE, computed apart from the plugin. */
#define PAGE_HASH "b1a61fcecc8f1583"
#define STATE_HASH "e5255042cc4693f9"
#define REV(counter, doc, state) "{\"r\":" #counter ",\"doc\":\"" doc "\",\"state\":\"" state "\"}"

static int s_kind = CAP_CONTROL_SLEEP_RESUMED;
static bool s_known;
static int s_skips, s_notes;
static uint32_t s_noted_revision;
static uint64_t s_noted_document, s_noted_state;
int core_sleep_kind(void);
bool core_rev_known(uint64_t *document, uint64_t *state);
void core_rev_note(uint32_t revision, uint64_t document, uint64_t state);
void core_rev_skip(void);

int core_sleep_kind(void) { return s_kind; }
bool core_rev_known(uint64_t *document, uint64_t *state)
{
    *document = 0xb1a61fcecc8f1583ULL;
    *state = 0xe5255042cc4693f9ULL;
    return s_known;
}
void core_rev_note(uint32_t revision, uint64_t document, uint64_t state)
{
    s_notes++;
    s_noted_revision = revision;
    s_noted_document = document;
    s_noted_state = state;
}
void core_rev_skip(void) { s_skips++; }

static void wake(int ms)
{
    for (int elapsed = 0; elapsed < ms; elapsed += 250) {
        hp_advance_ms(250);
        hp_tick();
        hp_settle(100);   /* the worker enqueues what the UI task handed mqtt-link (PLG-93) */
    }
}

/* The plugin is booted, the link is up, and the screen's topics are or are not subscribed. */
static void start(void)
{
    fake_reset_all();
    fake_ident_provision();   /* a panel past its first boot: mqtt-link names it by its ident id */
    fake_tcp_set_up(ESP_OK);
    hp_boot();
    wake(1000);
    fake_mqtt_connect();
    wake(250);
}

static bool screen_subscribed(void)
{
    return fake_mqtt_subscribe_qos(DOC_LEAF) >= 0 && fake_mqtt_subscribe_qos(STATE_LEAF) >= 0;
}
