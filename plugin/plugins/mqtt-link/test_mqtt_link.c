/*
 * @req DEV-40
 * @req DEV-13
 * @req DEV-12
 * @req DEV-18
 * @req DEV-28
 * @req OTA-18
 *
 * mqtt-link's connect/retry/publish logic on the host, against the
 * `mqtt_client.h` double (`fake_esp_mqtt.c`):
 *
 *     python3 plugin/host/harness.py test mqtt-link
 *
 * One boot, in order: no address yet, a link up but a client that will not
 * start twice, one that does, a connection and what crosses it. harness.py
 * composes a host-only MQTT_LINK_URI/ID (HOST_ONLY_DEFS, never a real
 * build's default) so init() reaches wait_for_link();
 * `test_mqtt_link_giveup.c` is the retries running out.
 */
/* host-def: -DPANEL_UPDATE_CHANNEL=1 */
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "fakes.h"
#include "hostplug.h"
#include "plug.h"
#include "test_mqtt_link_boot.h"

#define ID   FAKE_IDENT_ID
#define DN   "disp/" ID "/dn/ctrl"
#define UP   "disp/" ID "/up/ctrl"
#define HLTH "disp/" ID "/up/health"
#define STAT "disp/" ID "/up/status"
#define ANNC "disp/" ID "/up/announce"
#define INPT "disp/" ID "/up/input"
#define DEVC "disp/" ID "/up/device"
#define ENVT "disp/" ID "/up/env"

static bool says(char *out, size_t n, const char *what)
{
    return (size_t) snprintf(out, n, "%s", what) < n;
}

/* The channel the panel follows rides on its health line and its announce (OTA-18). */
#if PANEL_UPDATE_CHANNEL
#define CHANNEL_HEALTH ",\"ch\":\"stable\""
#define CHANNEL_ANNOUNCE ",\"ch\":\"stable\""
#else
#define CHANNEL_HEALTH ""
#define CHANNEL_ANNOUNCE ""
#endif

/* The panel's own health, glass and board, which only
 * panel/main/ctrl_channel.c answers for real; cap_control.c's weak ones say
 * nothing, so these stand in and the announce carries every field here
 * rather than being asserted absent. @req DEV-12 @req DEV-18 */
bool ctrl_health(char *out, size_t n);
bool ctrl_health(char *out, size_t n)
{
    /* The real line passes 340 characters on a C3; a buffer that cannot hold
     * it loses the appended tail, `fg` last. @req DEV-18 */
    static const char head[] = "{\"version\":\"1.2.3+abcd.ef01\",\"target\":\"host\",\"up_ms\":1" CHANNEL_HEALTH;
    static const char tail[] = ",\"pad\":\"0123456789012345678901234567890123456789012345678901234567890123456789"
                               "0123456789012345678901234567890123456789012345678901234567890123456789"
                               "0123456789012345678901234567890123456789012345678901234567890123456789"
                               "0123456789012345678901234567890123456789012345678901234567890123456789\","
                               "\"fg\":\"launcher\"}";
    return says(out, n, head) && (strlen(head) + strlen(tail) < n ? says(out + strlen(head), n - strlen(head), tail)
                                                                   : says(out + strlen(head), n - strlen(head), "}"));
}

/* The panel's touch figures, likewise. @req UI-90 */
bool ctrl_input(char *out, size_t n);
bool ctrl_input(char *out, size_t n)
{
    return says(out, n, "{\"lat50\":38,\"latn\":128}");
}

/* The board's temperature and humidity, when the board has a reading. @req DEV-32 */
static bool s_has_env = true;
bool ctrl_env(char *out, size_t n);
bool ctrl_env(char *out, size_t n)
{
    return s_has_env && says(out, n, "{\"temp_c\":22.41,\"rh\":41.20}");
}

static bool s_turned;   /* the glass turned to portrait, live */

bool ctrl_display(char *out, size_t n);
bool ctrl_display(char *out, size_t n)
{
    if (s_turned) {
        return says(out, n, "{\"w\":320,\"h\":480,\"dpi\":165,\"shape\":\"rect\","
                            "\"touch\":true,\"color\":\"rgb565\",\"classes\":\"regular,portrait\"}");
    }
    /* The longest a board's can be: four-digit sizes, round, every class it can be in at once. @req DEV-25 */
    return says(out, n, "{\"w\":4096,\"h\":4096,\"dpi\":600,\"shape\":\"round\","
                        "\"touch\":false,\"color\":\"rgb565\",\"classes\":\"round,regular,wide,landscape\"}");
}

/* What the panel is made of; it follows the glass like the announce. @req DEV-28 */
bool ctrl_device(char *out, size_t n);
bool ctrl_device(char *out, size_t n)
{
    return says(out, n, s_turned ? "{\"v\":1,\"display\":{\"w\":320,\"h\":480,\"swap_xy\":true}}"
                                 : "{\"v\":1,\"display\":{\"w\":480,\"h\":320}}");
}

bool ctrl_board(char *out, size_t n);
bool ctrl_board(char *out, size_t n)
{
    return says(out, n, "dis03024h");
}

const char *ctrl_caps(void);
const char *ctrl_caps(void)
{
    return "[\"image\",\"theme\"]";
}

/* What the settings sheet would show. cap_control.c is compiled into this
 * tier unchanged (fakes.h: control is one of the two capabilities that are
 * "not models at all"), so cap_control_link_get() here is the same storage
 * panel/main/ui_settings.c reads through ctrl_link_state() on a board - not a
 * recorder standing in for it. @req NET-3 */
static void link_contains(const char *needle, const char *what)
{
    const char *n = cap_control_link_get();
    hp_check(n && strstr(n, needle), "%s (link state was: %s)",
             what, n ? n : "(none)");
}

/* And what it would paint over the app. The whole point of the change these
 * assertions came out of is that these two are different surfaces, so every
 * one of them checks both: a state that is recorded AND painted has only had
 * a line added to it. @req NET-3 */
static void nothing_painted(const char *what)
{
    hp_check(fake_control_note_count() == 0, "%s (last note was: %s)", what,
             fake_control_last_note() ? fake_control_last_note() : "(none)");
}

static void note_contains(const char *needle, const char *what)
{
    const char *n = fake_control_last_note();
    hp_check(n && strstr(n, needle), "%s (note was: %s)", what, n ? n : "(none)");
}

#include <stdlib.h>
#include "cap_mqtt.h"
static void capability(void);   /* PLG-93, after main() */

/* One tick at the cadence mqtt_link.c itself arms (MQTT_LINK_WAIT_MS,
 * 1000ms default): fast-forward the harness clock past the interval, then
 * run one UI-task pass so plug_tick() sees it due. hp_tick() alone only
 * moves 33ms at a time - a real LVGL refresh period - which is not what
 * this plugin waits on. */
static void wait_tick(void)
{
    hp_advance_ms(1000);
    hp_tick();
}

static const char *or_none(const char *s)
{
    return s ? s : "(none)";
}

/* The will rides in the CONNECT, so the broker says `offline` for a panel
 * that just vanished. @req DEV-18 */
static void will_registered(void)
{
    int qos, retain;
    hp_eq_str(fake_mqtt_will_topic(), STAT, "the will is on up/status");
    hp_eq_str(fake_mqtt_will(&qos, &retain), "offline", "and says offline");
    hp_check(qos == 1 && retain, "retained, at QoS 1 (was qos %d retain %d)", qos, retain);
}

/* What a server discovers the panel by, and that it is here: both retained
 * at QoS 1, the announce first. @req DEV-18 */
static void presence_published(void)
{
    int qos, retain;
    hp_eq_int(fake_mqtt_publish_count(), 3, "connecting publishes the announce, the device and the status");
    hp_eq_str(or_none(fake_mqtt_published(ANNC, &qos, &retain)),
              "{\"v\":1,\"id\":\"" ID "\",\"account\":\"host-test\",\"ident\":\"" ID "\",\"model\":\"host\",\"board\":\"dis03024h\","
              "\"fw\":\"1.2.3+abcd.ef01\",\"lumilang\":1,\"home\":[1,1],\"remote\":false,\"brightness\":false,"
              "\"display\":{\"w\":4096,\"h\":4096,\"dpi\":600,\"shape\":\"round\","
              "\"touch\":false,\"color\":\"rgb565\",\"classes\":\"round,regular,wide,landscape\"},"
              "\"caps\":[\"image\",\"theme\"]" CHANNEL_ANNOUNCE "}",
              "the announce: id, chip, board, version, glass, caps, the channel, no lumilang-remote in this set");
    hp_check(qos == 1 && retain, "retained at QoS 1 (was qos %d retain %d)", qos, retain);
    hp_eq_str(or_none(fake_mqtt_published(DEVC, &qos, &retain)), "{\"v\":1,\"display\":{\"w\":480,\"h\":320}}",
              "up/device: what the panel is made of (DEV-28)");
    hp_check(qos == 1 && retain, "retained at QoS 1 as well (was qos %d retain %d)", qos, retain);
    hp_eq_str(fake_mqtt_last_publish_topic(), STAT, "then the status");
    hp_eq_str(fake_mqtt_last_publish_payload(), "online", "says online");
    hp_check(fake_mqtt_last_publish_qos() == 1 && fake_mqtt_last_publish_retain(),
             "retained at QoS 1 too");
}

/* The core's verb list (control_lapse.c, held by panel/test/test_control_lapse.c) stands in as it does on a board.
 * @req NET-3 */
bool cap_control_reads_only(const char *line);
bool cap_control_reads_only(const char *line)
{
    return strstr(line, "HEALTH") || !strcmp(line, "ALIVE");
}

static void reads_not_painted(void)
{
    int notes = fake_control_note_count();
    fake_mqtt_deliver(DN, "#pc24322-1 HEALTH");
    fake_mqtt_deliver(DN, "ALIVE");
    hp_eq_int(fake_control_note_count(), notes,
              "a HEALTH or an ALIVE over the broker paints nothing: it is the panel being watched, not worked");
    fake_mqtt_deliver(DN, "#t1 TAP 10 20");
    note_contains("#t1 TAP 10 20", "a TAP over the broker still paints its line");
}

/* DEV-12's sample carries whatever ctrl_health() says - the stand-in above
 * here, ctrl_channel.c's line on a board - and UI-90's touch figures go
 * beside it, on their own retained topic. */
static void announce_follows_the_glass(void);
static void no_stray_bytes(void);

static void health_published(void)
{
    int before = fake_mqtt_publish_count(), qos, retain;
    hp_advance_ms(60000);              /* MQTT_LINK_HEALTH_S default */
    handed_off();
    hp_eq_int(fake_mqtt_publish_count(), before + 3, "one health, input and env sample a minute");
    const char *health = fake_mqtt_published(HLTH, &qos, &retain);
    hp_check(health && retain && strstr(health, "\"version\":\"1.2.3+abcd.ef01\""),
             "health retained, and the panel's own line (payload was: %s)", or_none(health));
    hp_eq_str(fake_mqtt_last_publish_topic(), ENVT, "then up/env");
    hp_check(fake_mqtt_last_publish_retain() &&
             !strcmp(fake_mqtt_last_publish_payload(), "{\"temp_c\":22.41,\"rh\":41.20}"),
             "retained, and the board's reading (payload was: %s)", fake_mqtt_last_publish_payload());
    hp_check(fake_mqtt_published(INPT, &qos, &retain) && retain, "up/input retained beside it");
    s_has_env = false;                     /* no reading: nothing on up/env, the rest unchanged */
    before = fake_mqtt_publish_count();
    hp_advance_ms(60000);
    handed_off();
    hp_eq_int(fake_mqtt_publish_count(), before + 2, "no sensor reading: health and input only");
    hp_eq_str(fake_mqtt_last_publish_topic(), INPT, "so the last is up/input");
    s_has_env = true;
    hp_check(health && strstr(health, "\"fg\":\"launcher\",\"mqtt_drop\":0}") != NULL,
             "a line past 320 characters keeps its last field, fg, and the link's own count after it (len %d)",
             health ? (int) strlen(health) : 0);
    announce_follows_the_glass();   /* the next ticks: a turned glass is announced again */
    no_stray_bytes();
}

/* A payload past the out buffer is enqueued in fragments, and esp-mqtt v1.1.0 keeps that fragment's offset: a direct
 * publish after it with a shorter topic sent its payload's tail twice, and mosquitto dropped the session as a malformed
 * packet on every boot (the device and fingerprint lines on a square screen, 2026-10). Health, replies and the stop's
 * offline must leave nothing past their own packet. */
static void no_stray_bytes(void)
{
    static char big[700];
    memset(big, 'x', sizeof(big) - 1);
    hp_check(cap_mqtt_publish("lumilang/report", big, sizeof(big) - 1, 1, true), "a payload past the out buffer queues");
    hp_advance_ms(60000);
    handed_off();
    hp_eq_int(fake_mqtt_stray_bytes(), 0, "the next health sample after it ends where its packet does");
    hp_check(cap_mqtt_publish("lumilang/report", big, sizeof(big) - 1, 1, true), "another one");
    handed_off();
    fake_mqtt_deliver(DN, "NONSENSE-AFTER-A-BIG-ONE");
    hp_eq_int(fake_mqtt_stray_bytes(), 0, "and so does a reply after it");
}

/* The glass turned live: the next health tick announces its new classes,
 * retained; an unchanged glass is not announced again. @req DEV-25 */
static void announce_follows_the_glass(void)
{
    int qos, retain, before = fake_mqtt_publish_count();
    s_turned = true;
    hp_advance_ms(60000);
    handed_off();
    hp_eq_int(fake_mqtt_publish_count(), before + 5, "health, input, env, the announce and the device again");
    hp_check(strstr(or_none(fake_mqtt_published(DEVC, &qos, &retain)), "\"swap_xy\":true") && qos == 1 && retain,
             "up/device follows the glass, retained (DEV-28)");
    const char *annc = fake_mqtt_published(ANNC, &qos, &retain);
    hp_check(annc && strstr(annc, "\"classes\":\"regular,portrait\""), "with the classes it lays out in now (was: %s)",
             or_none(annc));
    hp_check(qos == 1 && retain, "retained at QoS 1, as on a connect");
    before = fake_mqtt_publish_count();
    hp_advance_ms(60000);
    handed_off();
    hp_eq_int(fake_mqtt_publish_count(), before + 3, "nothing turned since: health, input and env only");
    s_turned = false;
    hp_advance_ms(60000);
    handed_off();
    hp_eq_int(fake_mqtt_publish_count(), before + 8, "turned back: announced back, device too");
}

/* Presence follows the session: online again on every reconnect, and
 * offline by the plugin's own hand on a deliberate stop, whose clean
 * DISCONNECT would otherwise cancel the will. @req DEV-18 */
static void presence_follows_session(void)
{
    int qos, retain, before = fake_mqtt_publish_count();
    fake_mqtt_connect();
    hp_eq_int(fake_mqtt_publish_count(), before + 4,
              "a reconnect announces, says what it is made of and online again - and, replies "
              "being bound by now, its own @@MQTT line goes out as one");
    hp_eq_str(fake_mqtt_last_publish_topic(), UP, "that line is the newest, on up/ctrl");
    hp_eq_str(or_none(fake_mqtt_published(STAT, &qos, &retain)), "online",
              "online, on the reconnect");
    hp_check(fake_mqtt_published(ANNC, NULL, NULL) != NULL, "announced again");
    hp_check(fake_mqtt_published(DEVC, NULL, NULL) != NULL, "and the device again");
    static char big[700];
    memset(big, 'x', sizeof(big) - 1);
    hp_check(cap_mqtt_publish("lumilang/report", big, sizeof(big) - 1, 1, true), "a payload past the out buffer queues");
    handed_off();
    hp_eq_int(plug_stop(plug_find("mqtt-link")), ESP_OK, "a stop is allowed");
    hp_eq_int(fake_mqtt_stray_bytes(), 0, "the stop's offline ends where its packet does, after a fragmented enqueue");
    hp_eq_str(or_none(fake_mqtt_published(STAT, &qos, &retain)), "offline",
              "and says offline before the client goes");
    hp_check(retain && qos == 0, "retained, at the QoS either task may send (was qos %d)", qos);
    hp_eq_int(fake_mqtt_live_clients(), 0, "and the client is destroyed");
    hp_eq_int(fake_control_note_count(), 3, "still nothing painted for any of it");
}

/* A panel past its first boot, watched: no client id, will, subscription or publish of the whole boot may be outside
 * disp/<id>/ (DEV-40). */
static void fresh_panel(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_mqtt_watch(ID);
}

static int finish(const char *title)
{
    hp_check(fake_mqtt_strays() == 0, "nothing this boot dialled, subscribed or published is outside disp/<id>/ (first stray: %s)",
             fake_mqtt_first_stray());
    return hp_done(title);
}

int main(void)
{
    fresh_panel();
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);   /* no address yet - a real
                                                  boot's first seconds,
                                                  cap_tcp.h's own documented
                                                  case */
    /* Two failures, then esp-mqtt (or whatever ate the heap that night)
     * lets go - the transient-collision hypothesis DEV-13's own comment
     * names, and what a retry outlasting a WiFi association's buffer churn
     * looks like from this plugin's side. */
    fake_mqtt_start_fail(2, ESP_FAIL);

    hp_boot();
    link_contains("waiting for a link",
                  "init() records that it is waiting, not that it failed - "
                  "DEV-13's own acceptance clause, now read in the settings "
                  "sheet rather than painted over the app");
    nothing_painted("and nothing is painted on the console strip for it: a "
                    "board that cannot reach its broker would otherwise hold "
                    "a four-line panel over whatever app is showing, for as "
                    "long as it cannot, saying something about the panel "
                    "rather than about anybody using it (NET-3)");

    for (int i = 0; i < 3; i++) {
        wait_tick();
        hp_eq_int(fake_mqtt_init_calls(), 0,
                  "no client is created while cap_tcp_up() still says "
                  "ESP_ERR_INVALID_STATE - DEV-13's whole point is that this "
                  "case is worth waiting through rather than trying and "
                  "failing");
    }

    fake_tcp_set_up(ESP_OK);                  /* the radio just associated */

    wait_tick();
    hp_eq_int(fake_mqtt_start_calls(), 1, "first attempt, once the link is up");
    hp_eq_int(fake_mqtt_live_clients(), 0,
              "and it fails and is destroyed, not leaked - start_client() "
              "allocates a fresh client on every attempt (esp_mqtt_client_"
              "init() again), and this is the check a leaked one would fail");

    wait_tick();
    hp_eq_int(fake_mqtt_start_calls(), 2, "second attempt fails too");
    hp_eq_int(fake_mqtt_live_clients(), 0, "still no leak");

    wait_tick();
    hp_eq_int(fake_mqtt_start_calls(), 3, "third attempt is the one that starts");
    hp_eq_int(fake_mqtt_live_clients(), 1, "and this client lives");
    hp_eq_str(fake_mqtt_last_uri(), "mqtt://host-test.invalid:1883",
              "dialling the URI harness.py composed this set with "
              "(HOST_ONLY_DEFS, never a default in a real build)");
    will_registered();

    /* The two buffers esp_mqtt_client_init() mallocs from internal RAM on a
     * device, asked for by name rather than left on esp-mqtt's 1,024-byte
     * default for each. The numbers are mqtt_link.c's own derivation from
     * what this transport carries (MQTT_LINK_LINE_MAX plus a worst-case
     * header and topic inbound; a whole CONNECT outbound) - written out
     * here rather than referenced so that changing the constant without
     * revisiting the reasoning fails a test instead of passing silently.
     * @req DEV-13 */
    hp_eq_int(fake_mqtt_buffer_size(), 640,
              "the input buffer is sized to one whole control line plus its "
              "header and topic, not to esp-mqtt's generic 1024");
    hp_eq_int(fake_mqtt_out_buffer_size(), 512,
              "and the output buffer to a whole CONNECT, esp-mqtt fragmenting "
              "any publish that does not fit");

    /* Not connected yet: esp_mqtt_client_start() returning ESP_OK only means
     * the task is running, same as on a device. */
    fake_mqtt_connect();
    hp_eq_int(fake_mqtt_subscribe_count(), 5, "connecting subscribes the control channel, the power settings, the brightness, the owner's confirm and the server's update offer, once each");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), DN,
              "to this device's own down-topic, nothing wider");
    link_contains("up as " ID,
                  "and the settings sheet says the panel is reachable");
    nothing_painted("connecting is still not something to paint over the app "
                    "- the name in that line is this panel's own identity, "
                    "not an operator's, and NET-3's strip is for who is "
                    "connected and what is running");
    presence_published();

    /* cap_control_feed() is cap_control.c unchanged (control is one of the
     * two "not models at all" capabilities, fakes.h says so), and
     * cap_control.c's own cap_control_feed() is a pass-through to a WEAK
     * sim_control_feed() that answers every line with one fixed refusal
     * unless something links a real one in - which here is
     * panel/main/ctrl_channel.c, not part of this set. So what crosses the
     * wire for a line nothing in this composition can parse is that
     * refusal, not silence - and that is exactly the property worth
     * checking: on_reply()'s sink is bound and the transport carries
     * whatever the core says back, rather than staying quiet or crashing on
     * an unrecognised command. */
    int before = fake_mqtt_publish_count();
    fake_mqtt_deliver(DN, "NONSENSE-NOBODY-REGISTERED");
    /* The one note this plugin does still paint, and the one NET-3 is
     * actually about: a line arriving over the broker is somebody working
     * this panel from somewhere else, and the strip is what stops that being
     * covert. @req NET-3 */
    note_contains("NONSENSE",
                  "a control line that arrived over the broker IS painted on "
                  "the strip - remote driving is the thing NET-3 exists to "
                  "make visible, and it is what survived the move");
    hp_eq_int(fake_mqtt_publish_count(), before + 1,
              "the console's fixed refusal for an unparsed line crosses the "
              "broker like any other @@ reply, rather than being swallowed");
    hp_eq_str(fake_mqtt_last_publish_topic(), UP,
              "replies go out on this device's own up-topic");

    /* A message too big for the input buffer arrives as several
     * MQTT_EVENT_DATA events. Fed piece by piece, one long line would
     * become several short ones, each looking like a command in its own
     * right - so mqtt_link.c refuses the whole message on its first piece
     * and drops the rest. Without that guard this delivers
     * "SCROLL fragment-one" to the parser and the reply below is the
     * console's refusal for an unparsed line instead. @req DEV-13 */
    before = fake_mqtt_publish_count();
    fake_mqtt_deliver_fragment(DN, "SCROLL fragment-one", 4096, 0);
    hp_eq_int(fake_mqtt_publish_count(), before + 1,
              "the first piece of an over-long message is answered, once");
    hp_check(strstr(fake_mqtt_last_publish_payload(), "line over") != NULL,
             "and answered by refusing the whole message, not by parsing the "
             "piece (payload was: %s)", fake_mqtt_last_publish_payload());
    before = fake_mqtt_publish_count();
    fake_mqtt_deliver_fragment(DN, "-and-fragment-two", 4096, 19);
    hp_eq_int(fake_mqtt_publish_count(), before,
              "and the later pieces of that same message say nothing further");

    health_published();
    reads_not_painted();
    capability();   /* and disconnects */
    link_contains("down", "and disconnecting is recorded, replacing what the "
                          "sheet said rather than being appended to it - a "
                          "link has one state and this is the latest thing "
                          "known about it");

    /* Nothing has painted the strip since the fed line above, which is the
     * property worth stating as a count rather than as a last-note check:
     * the whole connect/retry/connect/disconnect story this test walks
     * through contributed only the notes for lines somebody sent.
     * @req NET-3 */
    hp_eq_int(fake_control_note_count(), 3,
              "one note per arriving line that changes the panel (three this boot), "
              "and nothing from the transport's own lifecycle or its reads");

    presence_follows_session();

    return finish("mqtt-link (plugin)");
}

/* What capability `mqtt` handed the second consumer. @req PLG-93 */
#define DOC "disp/" ID "/dn/lumilang/doc"
static char  *s_got;
static size_t s_got_len;
static int    s_got_calls;

static void on_msg(const char *leaf, char *data, size_t len)
{
    hp_eq_str(leaf, "lumilang/doc", "a message names the leaf it came in on");
    free(s_got);
    s_got = data;
    s_got_len = len;
    s_got_calls++;
}

/* Capability `mqtt` 1.1: the pieces themselves, nothing reassembled.
 * @req CAP-6 */
static char   s_pieces[64];
static size_t s_pieces_len;
static int    s_piece_calls, s_piece_drops;

static void on_piece(const char *leaf, const char *piece, size_t n, size_t off, size_t total)
{
    (void) leaf;
    (void) total;
    s_piece_calls++;
    if (!piece) { s_piece_drops++; return; }
    if (off == 0) s_pieces_len = 0;
    if (off == s_pieces_len && off + n < sizeof s_pieces) {
        memcpy(s_pieces + off, piece, n);
        s_pieces_len += n;
    }
}

static void pieces(void)
{
    hp_check(cap_mqtt_subscribe_pieces("lumilang/doc", 64, on_piece), "a leaf subscribes for pieces");
    handed_off();
    fake_mqtt_deliver_fragment(DOC, "{\"a\":", 10, 0);
    hp_check(s_piece_calls == 1 && s_pieces_len == 5, "each piece is handed over as it arrives");
    fake_mqtt_deliver_fragment(NULL, "1234}", 10, 5);
    hp_check(s_piece_calls == 2 && s_pieces_len == 10 && !memcmp(s_pieces, "{\"a\":1234}", 10),
             "in order, at its offset");
    fake_mqtt_deliver(DOC, "");
    hp_check(s_piece_calls == 3 && !s_piece_drops, "an empty message is one call with no bytes");
    fake_mqtt_deliver_fragment(DOC, "{", 100, 0);
    hp_check(s_piece_drops == 1, "over max: dropped on the first piece");
    fake_mqtt_deliver_fragment(NULL, "rest", 100, 1);
    hp_eq_int(s_piece_drops, 1, "and its later pieces say nothing");
    fake_mqtt_deliver_fragment(DOC, "{\"a\":", 10, 0);
    fake_mqtt_deliver_fragment(NULL, "34}", 10, 7);
    hp_eq_int(s_piece_drops, 2, "a gap drops the message");
    fake_mqtt_deliver_fragment(DOC, "{\"a\":", 10, 0);
    fake_mqtt_disconnect();
    hp_eq_int(s_piece_drops, 3, "and so does a session lost mid-message");
    fake_mqtt_connect();
    cap_mqtt_unsubscribe_pieces(on_piece);
    handed_off();
    hp_eq_int(fake_mqtt_unsubscribe_count(), 2, "unsubscribing pieces drops it at the broker");
}

static void on_other(const char *leaf, char *bytes, size_t n) { (void) leaf; (void) bytes; (void) n; }
static void let_go(void) { cap_mqtt_unsubscribe(on_other); }

/* The UI task lets a leaf go while the link subscribes them all: the one behind it in the table is subscribed all the same. */
static void unsubscribed_meanwhile(void)
{
    cap_mqtt_subscribe("lumilang/state", 64, on_other);
    cap_mqtt_subscribe("lumilang/doc", 64, on_msg);
    handed_off();
    fake_mqtt_disconnect();
    int subs = fake_mqtt_subscribe_count();
    fake_mqtt_mid_subscribe(let_go);
    fake_mqtt_connect();
    hp_eq_int(fake_mqtt_subscribe_count(), subs + 7, "a reconnect subscribes every leaf it had when it began");
    cap_mqtt_unsubscribe(on_msg);
    handed_off();
}

static void capability(void)
{
    int subs = fake_mqtt_subscribe_count();
    hp_check(cap_mqtt_subscribe("lumilang/doc", 64, on_msg), "a leaf subscribes");
    handed_off();
    hp_eq_int(fake_mqtt_subscribe_count(), subs + 1,
              "on the next pass, because the session is already up");
    hp_eq_str(fake_mqtt_last_subscribe_topic(), DOC, "under this device's dn/");
    hp_check(!cap_mqtt_subscribe("a-leaf-much-longer-than-the-table-holds", 64, on_msg),
             "a leaf past CAP_MQTT_LEAF_MAX is refused, not truncated");

    int pubs = fake_mqtt_publish_count();
    fake_mqtt_deliver_fragment(DOC, "{\"a\":", 10, 0);
    hp_check(!s_got_calls, "nothing is handed over mid-message");
    fake_mqtt_deliver_fragment(NULL, "1234}", 10, 5);
    hp_check(s_got_calls == 1, "the last piece hands over the whole message");
    hp_eq_str(s_got ? s_got : "", "{\"a\":1234}", "reassembled in order, terminated");
    hp_eq_int((int) s_got_len, 10, "with its length");
    hp_eq_int(fake_mqtt_publish_count(), pubs,
              "and a subscription's message is never read as a control line");

    fake_mqtt_deliver_fragment(DOC, "{", 100, 0);
    hp_check(s_got_calls == 2 && !s_got && s_got_len == 100,
             "over the subscription's max: refused on the first piece, "
             "with the size it announced");
    fake_mqtt_deliver_fragment(NULL, "rest", 100, 1);
    hp_eq_int(s_got_calls, 2, "and its later pieces are dropped");

    fake_mqtt_deliver(DOC, "");
    hp_check(s_got_calls == 3 && s_got && s_got_len == 0,
             "an empty message (a cleared retain) arrives as an empty string");

    hp_check(cap_mqtt_publish("lumilang/emit", "{}", 2, 0, false), "a publish queues");
    handed_off();
    hp_eq_str(fake_mqtt_last_publish_topic(), "disp/" ID "/up/lumilang/emit",
              "under this device's up/");
    hp_check(cap_mqtt_connected(), "and the session says it is up");
    hp_eq_str(cap_mqtt_id(), ID, "under the id topics are named by");

    cap_mqtt_unsubscribe(on_msg);
    handed_off();
    hp_eq_int(fake_mqtt_unsubscribe_count(), 1, "unsubscribing drops it at the broker");
    on_msg("lumilang/doc", NULL, 0);   /* frees the last one */
    pieces();
    unsubscribed_meanwhile();

    fake_mqtt_disconnect();
    hp_check(!cap_mqtt_publish("lumilang/emit", "{}", 2, 0, false),
             "offline, a publish is refused rather than kept for later");
}
