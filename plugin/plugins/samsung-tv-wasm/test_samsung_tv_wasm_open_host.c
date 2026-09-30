/* @req PLG-52
 * @req PLG-72
 *
 * TVW OPEN's argument is packed into tv_begin's '|'-separated cfg and into
 * URLs, so an argument that is not one IPv4 address or hostname starts no
 * job at all (#560). See test_samsung_tv_wasm.c's header for why this is its
 * own file/process.
 *
 *     python3 plugin/host/harness.py test samsung-tv-wasm
 */
#include "test_common.h"

#include "cap_control.h"

/* Leading-zero octets (010.0.0.1) stay accepted: declined, the module reads them
 * as decimal, so refusing them would only break a padded address. */
static const char *const BAD[] = {
    "TVW OPEN 10.0.0.1|1", "TVW OPEN 10.0.0.1/x", "TVW OPEN 10.0.0.1:8002",
    "TVW OPEN user@tv", "TVW OPEN 1.2.3.256", "TVW OPEN 1.2.3",
    "TVW OPEN 1.2.3.4.5", "TVW OPEN 10..0.1", "TVW OPEN -tv", "TVW OPEN tv-",
    "TVW OPEN tv.", "TVW OPEN 10.0.0.1 junk",
    "TVW OPEN ::1", "TVW OPEN 10.0.0.1\tjunk", "TVW OPEN 10.0\t.0.1",
    "TVW OPEN ", "TVW OPEN    ",
    "TVW OPEN 0123456789012345678901234567890123456789012345678|1",
};

/* tick() runs every 100 ms and hp_tick() is one 33 ms refresh. */
static void run_100ms(void)
{
    for (int i = 0; i < 4; i++) {
        hp_tick();
    }
}

static char s_reply[128];

static void on_reply(const char *line, void *ctx)
{
    strncpy(s_reply, line, sizeof s_reply - 1);
    (void) ctx;
}

/* Feed one line and return the reply it produced ("" when it printed none). */
static const char *feed(const char *line)
{
    s_reply[0] = 0;
    fake_control_feed(line);
    return s_reply;
}

static void accepted(const char *line)
{
    const char *r = feed(line);
    hp_check(!strncmp(r, "@@OK", 4), "'%s' was answered '%s'", line, r);
}

static void start(void)
{
    boot_ready();
    hp_check(cap_control_replies_to(on_reply, NULL), "reply sink taken");
    fake_wasm_answer("tv_channel", 0);
}

static const char GOOD_IP[] = "TVW OPEN 10.0.0.1";

int main(void)
{
    char before[64];
    start();
    run_100ms();
    snprintf(before, sizeof before, "%s", fake_wasm_last_text() ?: "");
    for (size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        const char *reply = feed(BAD[i]);
        hp_check(!strncmp(reply, "@@ERR", 5), "'%s' was answered '%s'",
                 BAD[i], reply);
        run_100ms();
        const char *cfg = fake_wasm_last_text() ?: "";
        hp_check(!strcmp(cfg, before), "'%s' reached the module as '%s'",
                 BAD[i], cfg);
        doc_lacks("Paired", "a refused host starts no channel job");
    }
    accepted(GOOD_IP);
    for (int i = 0; i < 20; i++) {
        run_100ms();
    }
    accepted("TVW OPEN tv-1.local");
    run_100ms();
    doc_has("Paired", "a hostname is still accepted");
    return hp_done(PLUGIN);
}
