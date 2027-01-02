/*
 * mqtt-link: the console's control channel over a broker, composed rather than configured.
 * Topics, as mosquitto's ACL freezes them:
 *
 *     disp/<id>/dn/ctrl      server -> panel, a control line; not from a person's own MQTT server (SEC-72)
 *     disp/<id>/up/ctrl      panel -> server, a `@@` reply line
 *     disp/<id>/up/status    retained `online`; the last will is `offline` (DEV-18)
 *     disp/<id>/up/{announce,device}  retained on connect: what it is, what it is made of (DEV-18, DEV-28)
 *     disp/<id>/up/{health,input,env}  retained every MQTT_LINK_HEALTH_S (DEV-12/UI-90/DEV-32)
 *     disp/<id>/up/fingerprint  retained once per connection (HW-37)
 *     disp/<ident>/up/probe  echoed back where the broker grants disp/<ident>/, which then is <id> (DEV-35)
 */
/* @req DEV-35 */
/* @req DEV-11 */
/* @req DEV-18 */
/* @req DEV-28 */
/* @req NET-3 */
/* @req PWR-2 */
/* @req PLG-13 @req DEV-40 */
/* @req OTA-20 */
/* @req OTA-24 */
#include "esp_random.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mqtt_client.h"

#include "cap_control.h"
#include "cap_keep.h"
#include "cap_tcp.h"
#include "plug.h"

#include "cap_ident.h"
#include "cap_mqtt.h"
#include "mqtt_link_guest.h"
#include "mqtt_link_join.h"
#include "json_pick.h"
#include "mqtt_link_keep.h"
#include "mqtt_link_tls.h"
#include "esp_heap_caps.h"

static const char *TAG = "mqtt-link";

/* The build's fallback when nothing is provisioned (DEV-13's CI image). A
 * provisioned `keep` wins: see load_config(). */
#ifndef MQTT_LINK_URI
#define MQTT_LINK_URI  ""
#endif
#ifndef MQTT_LINK_ID
#define MQTT_LINK_ID   "panel"
#endif
#ifndef MQTT_LINK_PASS
#define MQTT_LINK_PASS ""
#endif
#ifndef MQTT_LINK_CN
#define MQTT_LINK_CN   ""
#endif
/* The longest line this transport actually has to carry - not the bench's.
 * This used to mirror SIM_LINE_MAX (plugc's per-target agent_io_bytes figure,
 * 21,912 bytes on esp32s3), on the theory that a command that fits over the
 * console UART should fit over MQTT too. That theory does not hold here:
 * sim_control.c's LUMILANG/FSTATE verbs are the only reason SIM_LINE_MAX is
 * that large (a whole LumiLang document), and sim_control.c is PANEL_SIM-only -
 * it is not part of a hardware image, so those verbs never reach this
 * plugin. On a real board mqtt-link is the *only* inbound channel
 * (ctrl_channel.h; sim_control.c's UART reader does not link), and none of
 * the plugins mqtt-link is actually shipped with (calculator, clock-face,
 * launcher, plugin-manager - the CI-published set) call
 * cap_control_register(), so every line that reaches this buffer goes
 * through ctrl_channel.c's own fixed verb table. Its longest line is
 * SCROLL, "SCROLL " + a 63-char id + " " + a signed int - 82 bytes - behind
 * an optional `#<tag>` correlator (up to 23 chars, ctrl_channel.c's
 * CTRL_TAG_MAX) and an optional leading `!`: about 108 bytes worst case,
 * measured by reading ctrl_channel.c's handle_line(), not guessed. 512
 * keeps roughly 4x headroom over that for a verb this project adds later,
 * without paying 21,912 bytes for a payload class (whole-document dumps)
 * this transport never carries. A set that composes a capability
 * registering its own, larger cap_control verb has to raise this constant
 * to match - the refusal below is silent-failure-safe (an over-length line
 * is refused, never truncated into a shorter command) but still a refusal.
 * @req DEV-13 */
#if PANEL_DEV_PYTHON && !defined(MQTT_LINK_LINE_MAX)
/* A dev image's PYSRC/PYIN line: 600 base64 characters and its head, CAP_PYTHON_DEV_LINE_MAX (cap_python_dev.h;
 * test_cap_python_dev.py holds the two equal). @req DEV-49 */
#define MQTT_LINK_LINE_MAX 704
#endif
#ifndef MQTT_LINK_LINE_MAX
#define MQTT_LINK_LINE_MAX 512
#endif
/* The client's two buffers, sized to what this transport carries, not
 * esp-mqtt's 1,024-byte default each; both are internal-RAM mallocs in
 * esp_mqtt_client_init(), part of the collision the retry loop exists for.
 * Inbound: one whole PUBLISH, the line plus 128 for header and topic
 * (on_event() refuses a split one). Outbound: a whole CONNECT, the packet
 * esp-mqtt cannot fragment; the QoS 1 presence messages are far under it.
 * Derived from esp-mqtt v1.1.0 to consolidate its RAM.
 * @req DEV-13 */
#ifndef MQTT_LINK_IN_BUFFER
#define MQTT_LINK_IN_BUFFER  (MQTT_LINK_LINE_MAX + 128)
#endif
#ifndef MQTT_LINK_OUT_BUFFER
#define MQTT_LINK_OUT_BUFFER 512
#endif
/* The last will, and the status a connect flips it back from. The broker
 * says it for the panel when the session dies without a DISCONNECT; stop()
 * says it itself, because a DISCONNECT cancels the will. @req DEV-18 */
#define MQTT_LINK_WILL "offline"
/* What the will adds to a CONNECT: two length prefixes, the status topic
 * ("disp/" + id + "/up/status") and the message. */
#define MQTT_LINK_WILL_BYTES(idlen) (4 + 15 + (idlen) + sizeof(MQTT_LINK_WILL) - 1)
/* A CONNECT is 5 bytes of fixed header, 10 of variable header, and a
 * length-prefixed client id, username and password, plus the will; the client
 * id and the will's namespace are at most the ident id (DEV-35). It fails whole
 * if it does not fit, so load_config() refuses a config that would not
 * connect. @req DEV-13 */
#define MQTT_LINK_CONNECT_FITS(id, pass)                                     \
    (18 + (CAP_IDENT_ID_LEN + 1) + (strlen(id) + 1) + strlen(pass) + 1 +    \
     MQTT_LINK_WILL_BYTES(CAP_IDENT_ID_LEN) <= MQTT_LINK_OUT_BUFFER)
_Static_assert(18 + (CAP_IDENT_ID_LEN + 1) + sizeof(MQTT_LINK_ID) + sizeof(MQTT_LINK_PASS) +
               MQTT_LINK_WILL_BYTES(CAP_IDENT_ID_LEN)
               <= MQTT_LINK_OUT_BUFFER,
               "MQTT_LINK_OUT_BUFFER cannot hold this build's CONNECT");
#ifdef MQTT_LINK_BUILD_WINS
_Static_assert(sizeof(MQTT_LINK_URI) > 1, "MQTT_LINK_BUILD_WINS with no MQTT_LINK_URI never dials");
#endif
_Static_assert(sizeof(MQTT_LINK_URI) <= MQTT_LINK_URI_MAX &&
               sizeof(MQTT_LINK_ID) <= MQTT_LINK_ID_MAX &&
               sizeof(MQTT_LINK_PASS) <= MQTT_LINK_PASS_MAX &&
               sizeof(MQTT_LINK_CN) <= MQTT_LINK_CN_MAX,
               "this build's broker config does not fit mqtt_link_keep.h's limits");
/* How often the panel says what it has left, in seconds; 0 turns it off.
 *
 * Sixty is a justified default rather than a round number. The thing this is
 * for is a leak that takes hours or days to show, and the signal published is
 * a monotonic low-water mark, so a sample rate far below the rate of change
 * costs nothing in diagnosis: a day is 1,440 samples of about 200 bytes, which
 * is 288 KB per panel per day on a broker that shares a node with everything
 * else in this cluster. A second would be 86,400 of them and would not answer
 * a question the minute samples do not. @req DEV-12 */
#ifndef MQTT_LINK_HEALTH_S
#define MQTT_LINK_HEALTH_S 60
#endif

/* A phone's build sets a longer one: each ping wakes it (APP-11). @req DEV-24 */
#ifndef MQTT_LINK_KEEPALIVE_SECONDS
#define MQTT_LINK_KEEPALIVE_SECONDS 60
#endif

/* The broker's CA, embedded by CMakeLists.txt from the file MQTT_LINK_CA
 * names. A private CA the fleet pins rather than a public root: the broker is
 * ours, so trusting every CA on the internet to vouch for it would be strictly
 * worse than trusting the one that actually issued its certificate. */
extern const char broker_ca_pem_start[] asm("_binary_broker_ca_pem_start");

/* Where to dial and as whom: provisioned into `keep`, else the build's.
 * @req DEV-16 */
static char s_uri[MQTT_LINK_URI_MAX];
static char s_account[MQTT_LINK_ID_MAX];
static char s_pass[MQTT_LINK_PASS_MAX];
/* Who this panel is on the broker: its ident id from cap_ident_mqtt_id() and nothing else, the topic namespace and the
 * session name both; empty until the key exists. The username is an account. @req DEV-40 */
#define MQTT_LINK_NS_MAX (CAP_IDENT_ID_LEN + 1)
_Static_assert(MQTT_LINK_NS_MAX == MQTT_LINK_NAMESPACE_MAX, "the loader reads the id into the same size");
static char s_ns[MQTT_LINK_NS_MAX];
#define MQTT_LINK_OWN_ID_LEN 8   /* the id's start stands for it on a person's own server */
static char s_cn[MQTT_LINK_CN_MAX];
static bool s_own;   /* a person's own MQTT server: server_may() holds it to the screen's topics. @req SEC-72 */
/* An install link's claim (WEB-16): sent in a non-retained announce on every
 * connect until Home Assistant answers on dn/claim, then erased. Never logged. */
static char s_claim[MQTT_LINK_CLAIM_MAX];
static char s_claim_dn[96];
static bool s_claim_spent;   /* adopted, the erase still owed */
static char s_login_dn[MQTT_LINK_NS_MAX + 14];
static bool s_password_new;     /* dn/login kept another password than this session's */
static volatile bool s_redial;  /* the MQTT task asks the UI task to sign in anew */

static esp_mqtt_client_handle_t s_client;
static char s_up[96];
static char s_dn[96];
static char s_health[96];
/* "disp/" + id + "/up/status": the will's topic, which esp-mqtt reads for
 * the client's whole life. @req DEV-18 */
static char s_status[MQTT_LINK_NS_MAX + 15];
/* "disp/" + id + "/up/input" (UI-90), composed with the others. */
static char s_input[MQTT_LINK_NS_MAX + 14];
/* "disp/" + id + "/up/env" (DEV-32). */
static char s_env[MQTT_LINK_NS_MAX + 12];
/* One line at a time, on the UI task: static, not stack. 704: the health line is ~480 on its own, DEV-21's fault
 * adds up to ~150 and mqtt_drop 24 (@req DEV-21 @req DEV-27). */
static char s_line[704];
#if PANEL_UPDATE_CHANNEL
#define MQTT_LINK_CHANNEL_MAX 14   /* ,"ch":"pinned" @req OTA-18 */
#else
#define MQTT_LINK_CHANNEL_MAX 0
#endif
/* A client with a receive limit announces it (the Android app); a board's esp-mqtt hands any size over in pieces. @req APP-3 */
#ifdef MQTT_RECEIVE_MAX
#define MQTT_LINK_TEXT_OF(value) #value
#define MQTT_LINK_TEXT(value) MQTT_LINK_TEXT_OF(value)
#define MQTT_LINK_RECEIVE_FIELD ",\"receive_max\":" MQTT_LINK_TEXT(MQTT_RECEIVE_MAX)
#else
#define MQTT_LINK_RECEIVE_FIELD ""
#endif
/* The oldest and newest number of the contract home-panel this firmware speaks (lumilang-interfaces contracts/README.md): a
 * change a released server cannot survive takes the next one, and both are spoken until the old may end. @req PRO-1 */
#define MQTT_LINK_HOME_FIELD ",\"home\":[1,1]"
/* Fixed text, then the longest id, target, version, board, display, caps, account and ident id it admits. @req DEV-18 */
static char s_announce[78 + 32 + 11 + 31 + 11 + 31 + 11 + 120 + 8 + 44 + 43 + CAP_CONTROL_CAPS_MAX + 1 + MQTT_LINK_CHANNEL_MAX
                       + sizeof(MQTT_LINK_RECEIVE_FIELD) - 1 + sizeof(MQTT_LINK_HOME_FIELD) - 1];
/* up/device: the object as last published, then a scratch the UI task builds
 * the next one in; one allocation, PSRAM where there is some (asm_alloc).
 * The published half is written on the UI task and copied out on the MQTT
 * task, both under the critical section. NULL: no room (said once).
 * panel/main/device_info.h's DEVICE_INFO_MAX. @req DEV-28 */
#define MQTT_LINK_DEVICE_MAX 1344
static char *s_device;
static bool s_bound;
static FILE *s_sink;   /* the bound sink: what other tasks print into it waits for a flush (cap_control.h) */
/* Replies handed off or in esp-mqtt's outbox at once; the rest wait in s_sink, held. esp-mqtt v1.1.0 sends one queued
 * message a loop pass, waits up to a second for input between passes and deletes a message 30 s old unsaid, so a reply
 * of 30 lines lost its tail (display-fleet#3342). At QoS 1 each PUBACK ends a pass: replies leave a round trip apart,
 * and none waits in the outbox long. @req LAB-13 */
#define MQTT_LINK_REPLY_WINDOW 4
#define MQTT_LINK_REPLY_LOST_SECONDS 65   /* esp-mqtt deleted it by now: 30 s queued at most, then 30 s since sent */
#define MQTT_LINK_LOST_SAID " reply lines lost: the broker never confirmed them"
static struct {
    uint16_t message_id;   /* 0: a free place */
    uint16_t handed_seconds;   /* wraps in 18 h; only differences under a minute are read */
    uint16_t lines;            /* 1, or the count a loss report carries */
} s_replies[MQTT_LINK_REPLY_WINDOW * 2];   /* twice: another task's flush may race the bound task's line */
static unsigned s_replies_waiting;         /* handed off, not yet in the outbox */
static unsigned s_replies_lost;            /* refused, or no PUBACK by MQTT_LINK_REPLY_LOST_SECONDS */
static uint16_t s_reply_early;             /* a PUBACK that beat its own reply_handed() on another task */
static bool s_connected;
static uint32_t s_answered_seconds;        /* when the broker last connected or dropped; the client task's, a whole 32-bit store */
static bool s_seeking;                    /* a guest session looks for the kept LAN server at a new address */

static uint32_t seconds_now(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000000);
}

/* The server counts a CONNECT it refused or never got: five in a minute shut the address for ten minutes (SEC-36).
 * A dial stays open 15 s, so a server that was stopped answers it at once; five of them never start inside a minute.
 * A refused login is asked again after 20 s, any other failure after a wait that grows, spread by 25 %. @req DEV-13 */
#define MQTT_LINK_PAIRED_RETRY_MS 20000
#define MQTT_LINK_DIAL_MS 15000   /* a dial to a paired server stays open this long */
#define MQTT_LINK_WAIT_LEAST_MS 750   /* the shortest wait: 1 s less its spread */
_Static_assert(4 * (MQTT_LINK_DIAL_MS + MQTT_LINK_WAIT_LEAST_MS) > 60000, "five dials that run out their time must not fit in the server's minute");
typedef struct { uint32_t until_ms, wait_ms; } redial_step_t;   /* since the first failure: the wait before the next dial */
static const redial_step_t MQTT_LINK_REDIAL[] = {{30000, 1000}, {120000, 3000}, {180000, 5000}, {300000, 10000}, {UINT32_MAX, MQTT_LINK_PAIRED_RETRY_MS}};
static const redial_step_t MQTT_LINK_REDIAL_SLEEPER[] = {{10000, 1000}, {60000, 10000}, {UINT32_MAX, MQTT_LINK_PAIRED_RETRY_MS}};   /* a battery panel is awake for minutes */
static bool s_redial_failed;           /* a dial failed and none has taken since; the client task's */
static uint32_t s_redial_since_ms;     /* when the first of them failed */
static bool s_redial_paced;            /* this client leaves its redials to redial_step() */
static bool s_redial_armed;            /* a wait is running; this and its end under the critical */
static uint32_t s_redial_at_ms;        /* when it ends, esp_timer ms (wraps in 49 days; read as a difference) */

static uint32_t millis_now(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

/* Why the broker last refused this client, until it accepts; survives the
 * DISCONNECTED esp-mqtt raises right after. @req WEB-16 */
static const char *s_refused;
static int s_dn_subscription;   /* the msg_id of this session's dn/ctrl subscribe */
/* Where the connection is for cap_mqtt_state(); JOINING/LOST/REACHING are one
 * recorded value refined from the network on each ask. @req WEB-16 */
static cap_mqtt_state_t s_state;
static bool s_had_net;
static const char *s_failed;

static bool s_design_heard;   /* the server's dn/lumilang/doc reached this client */
bool mqtt_link_design_heard(void)
{
    return s_design_heard;
}

/* A new client: paced or not, with no failures and no wait running, and no design heard yet. */
static void redial_reset(bool paced)
{
    s_design_heard = false;
    s_redial_paced = paced;
    s_redial_failed = false;
    s_redial_armed = false;
}

/* Client task, after a dial ended or a session was lost: when the next dial may begin. */
static void redial_arm(void)
{
    if (!s_redial_paced) {
        return;
    }
    uint32_t now = millis_now();
    if (!s_redial_failed) {
        s_redial_failed = true;
        s_redial_since_ms = now;
    }
    const redial_step_t *step = cap_control_sleep_kind() != CAP_CONTROL_SLEEP_NONE ? MQTT_LINK_REDIAL_SLEEPER : MQTT_LINK_REDIAL;
    while (step->until_ms != UINT32_MAX && now - s_redial_since_ms >= step->until_ms) {
        step++;
    }
    uint32_t wait = s_refused ? MQTT_LINK_PAIRED_RETRY_MS : step->wait_ms;
    wait += s_refused ? esp_random() % (wait / 4 + 1) : esp_random() % (wait / 2 + 1) - wait / 4;   /* a refused login: never under 20 s */
    cap_control_critical_enter();
    uint32_t at = now + wait;
    s_redial_at_ms = at;
    s_redial_armed = true;
    cap_control_critical_exit();
}

/* UI task: the wait is over, so the client may dial. */
static void redial_step(void)
{
    if (!s_redial_armed || !s_client) {
        return;
    }
    cap_control_critical_enter();
    bool due = s_redial_armed && (int32_t) (millis_now() - s_redial_at_ms) >= 0;
    s_redial_armed &= !due;
    cap_control_critical_exit();
    if (!due) {
        return;
    }
    if (esp_mqtt_client_reconnect(s_client) == ESP_OK) {
        return;
    }
    cap_control_critical_enter();   /* esp-mqtt did not take it (a dial still running): ask again in a second */
    s_redial_at_ms = millis_now() + 1000;
    s_redial_armed = true;
    cap_control_critical_exit();
}

/* ---------------------------------------------------- capability `mqtt` --
 * @req PLG-93 */
typedef struct {
    char            leaf[CAP_MQTT_LEAF_MAX];
    size_t          max;
    cap_mqtt_msg_fn fn;
    cap_mqtt_piece_fn piece;   /* instead of fn: pieces as they come (CAP-6) */
} sub_t;

/* Mutated on the UI task, read on the MQTT task: both under the critical. */
static sub_t s_sub[CAP_MQTT_SUBS_MAX];
static int   s_nsub;
#define DOWN_TOPIC "disp/%s/dn/%s"   /* a subscription's topic, from its leaf when it is used */
#define MQTT_LINK_TOPIC_MAX 96

/* The one message being reassembled. esp-mqtt hands over a PUBLISH's pieces
 * in order with nothing between them, so one slot is enough; `to` is a copy
 * so an unsubscribe mid-message cannot pull it away. */
static struct {
    sub_t  to;
    char  *buf;
    size_t total, got;
} s_asm;

/* The announce again with the claim in it, not retained, so the broker keeps
 * no copy; and dn/claim listened to for Home Assistant's answer. @req WEB-16 */
static void claim_send(void)
{
    if (s_claim_spent && cap_keep_erase(CAP_KEEP_ID, MQTT_LINK_KEEP_CLAIM) == ESP_OK) {
        s_claim_spent = false;
        memset(s_claim, 0, sizeof(s_claim));
    }
    if (!s_claim[0] || s_claim_spent || !s_announce[0]) {
        return;
    }
    char with[sizeof(s_announce) + MQTT_LINK_CLAIM_MAX + 12];
    size_t n = strlen(s_announce);
    int k = snprintf(with, sizeof(with), "%.*s,\"claim\":\"%s\"}", (int) (n - 1), s_announce, s_claim);
    esp_mqtt_client_subscribe(s_client, s_login_dn, 1);
    esp_mqtt_client_subscribe(s_client, s_claim_dn, 1);
    if (k > 0 && (size_t) k < sizeof(with)) {
        cap_mqtt_publish("announce", with, (size_t) k, 1, false);
    }
    memset(with, 0, sizeof(with));
}

static bool topic_is(const esp_mqtt_event_t *event, const char *topic)
{
    size_t length = strlen(topic);
    return event->topic && (size_t) event->topic_len == length && !memcmp(event->topic, topic, length);
}

/* Home Assistant has adopted this panel: the claim is spent. */
static bool claim_ack(const esp_mqtt_event_t *e)
{
    if (!s_claim[0] || !topic_is(e, s_claim_dn)) {
        return false;
    }
    esp_mqtt_client_unsubscribe(s_client, s_login_dn);
    esp_mqtt_client_unsubscribe(s_client, s_claim_dn);
    s_redial = s_password_new;
    if (cap_keep_erase(CAP_KEEP_ID, MQTT_LINK_KEEP_CLAIM) == ESP_OK) {
        memset(s_claim, 0, sizeof(s_claim));
        ESP_LOGI(TAG, "adopted: claim erased");
    } else {
        s_claim_spent = true;          /* not sent again; the erase is retried on the next connect */
        ESP_LOGW(TAG, "adopted, but the claim could not be erased yet");
    }
    return true;
}

/* An install link's password stood in a browser's address: Home Assistant sends one nobody else has seen before it
 * answers the claim, and the panel signs in with it once the claim is spent. @req SEC-36 */
static bool login_renewed(const esp_mqtt_event_t *event)
{
    static const char *const PATHS[] = {".password"};
    if (!s_claim[0] || !topic_is(event, s_login_dn)) {
        return false;
    }
    bool whole = !event->retain && !event->current_data_offset && event->data_len == event->total_data_len;
    json_pick_t *pick = whole ? json_pick_read(PATHS, 1, event->data, (size_t) event->data_len) : NULL;
    const char *password = pick ? json_pick_first(pick, 0, JSON_STREAM_STRING) : NULL;
    if (password && password[0] && strlen(password) < MQTT_LINK_PASS_MAX && MQTT_LINK_CONNECT_FITS(s_account, password)) {
        s_password_new = cap_keep_set_secret(CAP_KEEP_ID, MQTT_LINK_KEEP_PASS, password) == ESP_OK;
    }
    json_pick_close(pick);
    return true;
}

/* The slot emptied; its buffer freed unless a subscriber now owns it. */
static void asm_drop(bool owned)
{
    if (owned) {
        heap_caps_free(s_asm.buf);
    }
    memset(&s_asm, 0, sizeof(s_asm));
}

const char *cap_mqtt_own(void)
{
    return s_own ? s_uri : NULL;
}

/* Whether the server may send on dn/<leaf>. A person's own MQTT server has their word to show designs and nothing more: no
 * control line, update, confirmation, setting or output, nor any topic added later. Asked for a subscription and for
 * every message, since a server may send on a topic nobody subscribed. docs/mqtt.md lists them. @req SEC-72 */
static bool server_may(const char *leaf, size_t length)
{
    static const char SCREEN[] = "lumilang/";
    return !s_own || (length >= sizeof SCREEN && !memcmp(leaf, SCREEN, sizeof SCREEN - 1));
}

/* The subscriber a message is for, with the message's own leaf: one ending in `+` takes one more level of topic,
 * which its callback gets in the leaf (`out/relay1`). */
static bool sub_for(const esp_mqtt_event_t *e, sub_t *out)
{
    char prefix[MQTT_LINK_TOPIC_MAX];
    int skip = snprintf(prefix, sizeof(prefix), DOWN_TOPIC, s_ns, "");
    if (!e->topic || e->topic_len <= skip || memcmp(e->topic, prefix, (size_t) skip)) {
        return false;
    }
    const char *leaf = e->topic + skip;
    size_t length = (size_t) (e->topic_len - skip);
    if (!server_may(leaf, length)) {
        return false;
    }
    bool found = false;
    cap_control_critical_enter();
    for (int i = 0; i < s_nsub && !found; i++) {
        size_t same = strlen(s_sub[i].leaf);
        bool plus = s_sub[i].leaf[same - 1] == '+';
        same -= plus;
        found = (plus ? length > same && !memchr(leaf + same, '/', length - same) : length == same) &&
                length < CAP_MQTT_LEAF_MAX && !memcmp(leaf, s_sub[i].leaf, same);
        if (found) {
            *out = s_sub[i];
            memcpy(out->leaf, leaf, length);
            out->leaf[length] = '\0';
        }
    }
    cap_control_critical_exit();
    return found;
}

/* A reassembly buffer: PSRAM where the board has it, else internal RAM only
 * while PLUG_HEAP_RESERVE stays free. @req CAP-6 */
static void *asm_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    return p || !plug_heap_room(n) ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}

/* The first piece carries the whole length (MQTT's Remaining Length), so a
 * message is refused or allocated once, before any byte of it is copied. */
static bool asm_begin(const sub_t *s, size_t total)
{
    asm_drop(true);
    s_asm.buf = total > s->max ? NULL : asm_alloc(total + 1);
    s_asm.to = *s;
    s_asm.total = total;
    if (!s_asm.buf) s->fn(s->leaf, NULL, total);
    return s_asm.buf != NULL;
}

/* The last piece is in: the subscriber gets the buffer and owns it. */
static void asm_deliver(void)
{
    s_asm.buf[s_asm.total] = '\0';
    s_asm.to.fn(s_asm.to.leaf, s_asm.buf, s_asm.total);
    asm_drop(false);
}

/* One piece at its offset; a gap loses the whole message, never half of it. */
static void asm_piece(const esp_mqtt_event_t *e)
{
    size_t off = (size_t) e->current_data_offset, n = (size_t) e->data_len;
    if (off != s_asm.got || n > s_asm.total - s_asm.got) {
        asm_drop(true);
        return;
    }
    if (n) memcpy(s_asm.buf + off, e->data, n);   /* an empty message carries no data pointer */
    s_asm.got += n;
    if (s_asm.got == s_asm.total) {
        asm_deliver();
    }
}

/* The one message being handed over piece by piece. @req CAP-6 */
static struct {
    sub_t  to;
    size_t total, got;
    bool   on, retained;
} s_pc;

bool cap_mqtt_retained(void) { return s_pc.retained; }

/* The piece stream ends early: its subscriber is told, once. */
static void pc_drop(void)
{
    if (s_pc.on) s_pc.to.piece(s_pc.to.leaf, NULL, 0, s_pc.got, s_pc.total);
    memset(&s_pc, 0, sizeof(s_pc));
}

static void pc_piece(const esp_mqtt_event_t *e)
{
    size_t off = (size_t) e->current_data_offset, n = (size_t) e->data_len;
    if (off != s_pc.got || n > s_pc.total - s_pc.got) {
        pc_drop();
        return;
    }
    s_pc.got += n;
    s_pc.on = s_pc.got < s_pc.total;
    s_pc.to.piece(s_pc.to.leaf, e->data ? e->data : "", n, off, s_pc.total);   /* esp-mqtt gives NULL for an empty payload; NULL here means dropped */
}

static void pc_begin(const sub_t *s, const esp_mqtt_event_t *e)
{
    asm_drop(true);
    pc_drop();
    size_t total = (size_t) e->total_data_len;
    if (total > s->max) {
        s->piece(s->leaf, NULL, 0, 0, total);
        return;
    }
    s_pc.to = *s;
    s_pc.total = total;
    s_pc.on = true;
    s_pc.retained = e->retain;   /* the broker clears it on a live delivery */
    pc_piece(e);
}

/* True when the event was a subscription's; a control line answers false. */
static bool sub_event(const esp_mqtt_event_t *e)
{
    sub_t s;
    bool first = e->current_data_offset == 0 && sub_for(e, &s);
    s_design_heard |= first && e->total_data_len > 0 && !strcmp(s.leaf, "lumilang/doc");
    if (first && s.piece) {
        pc_begin(&s, e);
        return true;
    }
    if (!first && e->current_data_offset != 0 && s_pc.on) {
        pc_piece(e);
        return true;
    }
    if (first) pc_drop();
    bool ours = first || (e->current_data_offset != 0 && s_asm.buf);
    if (ours && (!first || asm_begin(&s, (size_t) e->total_data_len))) {
        asm_piece(e);
    }
    return ours;
}

/* -------------------------------------------------------------- hand-off --
 * esp-mqtt's task holds its API lock through each network wait (up to 10 s), so only that task calls the client at
 * once; any other task queues here, and that task or the runtime's worker sends in order (display-fleet#2618). Not
 * esp_mqtt_dispatch_custom_event(): a wake left in the one-slot event queue deadlocks the task's own next dispatch,
 * and a longer queue runs its DATA events one late, over a refilled buffer. @req PLG-93 */
typedef enum { HANDOFF_PUBLISH, HANDOFF_REPLY, HANDOFF_SUBSCRIBE, HANDOFF_UNSUBSCRIBE, HANDOFF_ONLINE } handoff_kind_t;

typedef struct handoff_message {
    struct handoff_message *next;
    size_t                  size;      /* the whole allocation, counted against MQTT_LINK_HANDOFF_MAX */
    handoff_kind_t          kind;
    int                     qos, length;
    bool                    retain;
    char                    text[];    /* the topic, NUL, the payload, NUL */
} handoff_message_t;

/* What may wait at once: cap_control's reply queue, so a TREE answered on the UI task fits here too. */
#define MQTT_LINK_HANDOFF_MAX (64 * 1024)
/* How often the UI task looks for something handed off and wakes the worker for it. */
#define MQTT_LINK_KICK_MS 20

static int s_online_id;   /* this session's `online`, until the broker acknowledged it: its message id, below 0 not taken; 0 none owed */

static struct {
    handoff_message_t *head, *tail;
    size_t             bytes;
    bool               draining;   /* one drainer at a time keeps the order */
    bool               closing;    /* stop() is destroying the client */
    unsigned           dropped;    /* up/health's mqtt_drop */
} s_handoff;
static __thread bool s_on_client_task;   /* inside on_event(), on esp-mqtt's task, which holds the lock */

static uint16_t now_seconds(void)
{
    return (uint16_t) (esp_timer_get_time() / 1000000);
}

/* The lines a reply stands for: its own, or those a loss report counts, so a lost report loses no count. */
static unsigned reply_lines(const char *line)
{
    char *end = (char *) line;
    unsigned long lost = strncmp(line, "@@ERR ", 6) ? 0 : strtoul(line + 6, &end, 10);
    return lost && !strncmp(end, MQTT_LINK_LOST_SAID, sizeof(MQTT_LINK_LOST_SAID) - 1) ? (unsigned) lost : 1;
}

/* A reply now in esp-mqtt's outbox, or refused there: its 30 s start here. */
static void reply_handed(int message_id, unsigned lines)
{
    uint16_t now = now_seconds();
    cap_control_critical_enter();
    s_replies_waiting--;
    s_replies_lost += message_id <= 0 ? lines : 0;
    bool placed = message_id <= 0 || message_id == s_reply_early;
    s_reply_early = placed && message_id > 0 ? 0 : s_reply_early;
    for (size_t slot = 0; !placed && slot < sizeof(s_replies) / sizeof(s_replies[0]); slot++) {
        if (!s_replies[slot].message_id) {
            s_replies[slot].message_id = (uint16_t) message_id;
            s_replies[slot].handed_seconds = now;
            s_replies[slot].lines = (uint16_t) lines;
            placed = true;
        }
    }
    cap_control_critical_exit();
}

/* Every publish goes through the outbox. esp-mqtt v1.1.0 leaves fragmented_msg_data_offset set after a fragmented
 * enqueue (a payload past MQTT_LINK_OUT_BUFFER: device, fingerprint), and the next esp_mqtt_client_publish() with a
 * shorter topic reads it and writes the tail of its payload a second time, past its own packet: the broker drops the
 * session as a malformed packet (2026-10 square screen faults). The enqueue path
 * never reads that offset. */
static int client_call(esp_mqtt_client_handle_t client, handoff_kind_t kind, const char *topic, const char *bytes,
                       int length, int qos, bool retain)
{
    switch (kind) {
    case HANDOFF_SUBSCRIBE:
        return esp_mqtt_client_subscribe(client, topic, qos);
    case HANDOFF_UNSUBSCRIBE:
        return esp_mqtt_client_unsubscribe(client, topic);
    case HANDOFF_REPLY: {
        int message_id = esp_mqtt_client_enqueue(client, topic, bytes, length, qos, retain, true);
        reply_handed(message_id, reply_lines(bytes));
        return message_id;
    }
    case HANDOFF_ONLINE:
        return s_online_id = esp_mqtt_client_enqueue(client, topic, bytes, length, qos, retain, true);
    default:
        return esp_mqtt_client_enqueue(client, topic, bytes, length, qos, retain, true);
    }
}

static void handoff_drop(void)
{
    cap_control_critical_enter();
    s_handoff.dropped++;
    cap_control_critical_exit();
}

/* A copy at the FIFO's tail; false, and counted, when it does not fit. */
static bool handoff_push(handoff_kind_t kind, const char *topic, const char *bytes, int length, int qos, bool retain)
{
    if (length <= 0) {
        length = bytes ? (int) strlen(bytes) : 0;   /* esp-mqtt's own reading of a zero length */
    }
    size_t topic_size = strlen(topic) + 1, size = sizeof(handoff_message_t) + topic_size + (size_t) length + 1;
    handoff_message_t *message = asm_alloc(size);
    if (message) {
        *message = (handoff_message_t) {.size = size, .kind = kind, .qos = qos, .length = length, .retain = retain};
        memcpy(message->text, topic, topic_size);
        if (length) memcpy(message->text + topic_size, bytes, (size_t) length);
        message->text[topic_size + (size_t) length] = '\0';
    }
    cap_control_critical_enter();
    bool kept = message && s_handoff.bytes + size <= MQTT_LINK_HANDOFF_MAX;
    if (kept) {
        if (s_handoff.tail) {
            s_handoff.tail->next = message;
        } else {
            s_handoff.head = message;
        }
        s_handoff.tail = message;
        s_handoff.bytes += size;
    } else {
        s_handoff.dropped++;
        s_replies_waiting -= kind == HANDOFF_REPLY;
        s_replies_lost += kind == HANDOFF_REPLY ? reply_lines(bytes) : 0;
    }
    cap_control_critical_exit();
    if (!kept) heap_caps_free(message);
    return kept;
}

/* Everything handed off, sent in order; false when another task is draining or the client is going. Off esp-mqtt's
 * own task this waits on its lock: never on the UI task. */
static bool handoff_drain(void)
{
    cap_control_critical_enter();
    esp_mqtt_client_handle_t client = s_handoff.draining || s_handoff.closing ? NULL : s_client;
    if (client) {
        s_handoff.draining = true;
    }
    cap_control_critical_exit();
    if (!client) {
        return false;
    }
    for (;;) {
        cap_control_critical_enter();
        handoff_message_t *message = s_handoff.head;
        cap_control_critical_exit();
        if (!message) {
            break;
        }
        const char *payload = message->text + strlen(message->text) + 1;
        if (client_call(client, message->kind, message->text, payload, message->length, message->qos,
                        message->retain) < 0 && (message->kind == HANDOFF_PUBLISH || message->kind == HANDOFF_ONLINE)) {
            handoff_drop();
        }
        cap_control_critical_enter();
        s_handoff.head = message->next;
        s_handoff.tail = s_handoff.head ? s_handoff.tail : NULL;
        s_handoff.bytes -= message->size;
        cap_control_critical_exit();
        heap_caps_free(message);
    }
    cap_control_critical_enter();
    s_handoff.draining = false;
    cap_control_critical_exit();
    return true;
}

static void drain_job(void *context)
{
    (void) context;
    handoff_drain();
}

/* UI task, every MQTT_LINK_KICK_MS: the worker takes what is waiting. */
static void handoff_kick(void)
{
    cap_control_critical_enter();
    bool waiting = s_handoff.head != NULL;
    cap_control_critical_exit();
    if (waiting && !plug_working()) {
        plug_submit(drain_job, NULL);
    }
}

/* On esp-mqtt's task with nothing handed off before it: at once. Anywhere else, or behind something waiting: handed
 * off, so a topic's messages keep their order. */
static bool hand_over(handoff_kind_t kind, const char *topic, const char *bytes, int length, int qos, bool retain)
{
    cap_control_critical_enter();
    bool now = s_on_client_task && !s_handoff.head && !s_handoff.draining;
    cap_control_critical_exit();
    if (now) {
        bool taken = client_call(s_client, kind, topic, bytes, length, qos, retain) >= 0;
        if (!taken && (kind == HANDOFF_PUBLISH || kind == HANDOFF_ONLINE)) handoff_drop();
        return taken;
    }
    return handoff_push(kind, topic, bytes, length, qos, retain);
}

/* Retained `online`, and owed until the broker acknowledges it. @req DEV-18 */
static void say_online(void)
{
    s_online_id = -1;
    hand_over(HANDOFF_ONLINE, s_status, "online", 6, 1, true);
}

/* stop(): no drainer is inside the client when it is destroyed, and nothing waits for the next one. */
static void handoff_close(void)
{
    cap_control_critical_enter();
    s_handoff.closing = true;
    cap_control_critical_exit();
    for (;;) {
        cap_control_critical_enter();
        bool draining = s_handoff.draining;
        cap_control_critical_exit();
        if (!draining) {
            break;
        }
        usleep(1000);   /* a worker drain waits out esp-mqtt's lock: up to its network timeout */
    }
}

static void handoff_clear(void)
{
    cap_control_critical_enter();
    handoff_message_t *message = s_handoff.head;
    s_handoff.head = s_handoff.tail = NULL;
    s_handoff.bytes = 0;
    cap_control_critical_exit();
    while (message) {
        handoff_message_t *next = message->next;
        heap_caps_free(message);
        message = next;
    }
}

/* A panel that sleeps subscribes at QoS 0: the broker keeps no backlog for it while it is away, and a retained
 * message arrives on every subscribe anyway. @req PWR-2 */
static int sub_qos(void)
{
    return cap_control_sleep_kind() == CAP_CONTROL_SLEEP_NONE ? 1 : 0;
}

/* `leaf`'s topic under the namespace the client uses; false when it does not fit or is not the server's to send. */
static __attribute__((noinline)) bool down_topic(char topic[MQTT_LINK_TOPIC_MAX], const char *leaf)
{
    return server_may(leaf, strlen(leaf)) && snprintf(topic, MQTT_LINK_TOPIC_MAX, DOWN_TOPIC, s_ns, leaf) < MQTT_LINK_TOPIC_MAX;
}

/* The last one's message id, 0 with none. */
static int subscribe_all(void)
{
    int last = 0;
    char leaves[CAP_MQTT_SUBS_MAX][CAP_MQTT_LEAF_MAX];   /* all at once: an unsubscribe meanwhile closes its gap in the table */
    cap_control_critical_enter();
    int count = s_nsub;
    for (int i = 0; i < count; i++) {
        memcpy(leaves[i], s_sub[i].leaf, sizeof(leaves[i]));
    }
    cap_control_critical_exit();
    for (int i = 0; i < count; i++) {
        char topic[MQTT_LINK_TOPIC_MAX];
        if (down_topic(topic, leaves[i])) {
            last = esp_mqtt_client_subscribe(s_client, topic, sub_qos());
        }
    }
    return last;
}

/* The link task told to (un)subscribe `leaf`, under the namespace the client uses. @req DEV-35 */
static __attribute__((noinline)) void hand_over_leaf(handoff_kind_t kind, const char *leaf, int qos)
{
    char topic[MQTT_LINK_TOPIC_MAX];
    if (down_topic(topic, leaf)) {
        hand_over(kind, topic, NULL, 0, qos, false);
    }
}

static bool subscribe(const char *leaf, size_t max, cap_mqtt_msg_fn fn, cap_mqtt_piece_fn piece)
{
    if (!leaf || !leaf[0] || !(fn || piece) || strlen(leaf) >= CAP_MQTT_LEAF_MAX) {
        return false;
    }
    sub_t s = { .max = max, .fn = fn, .piece = piece };
    strcpy(s.leaf, leaf);
    cap_control_critical_enter();
    bool room = s_nsub < CAP_MQTT_SUBS_MAX;
    if (room) s_sub[s_nsub++] = s;
    cap_control_critical_exit();
    if (room && s_connected) {
        hand_over_leaf(HANDOFF_SUBSCRIBE, leaf, sub_qos());
    }
    return room;
}

bool cap_mqtt_subscribe(const char *leaf, size_t max, cap_mqtt_msg_fn fn)
{
    return fn && subscribe(leaf, max, fn, NULL);
}

bool cap_mqtt_subscribe_pieces(const char *leaf, size_t max, cap_mqtt_piece_fn fn)
{
    return fn && subscribe(leaf, max, NULL, fn);
}

static void unsubscribe(cap_mqtt_msg_fn fn, cap_mqtt_piece_fn piece)
{
    char gone[CAP_MQTT_SUBS_MAX][CAP_MQTT_LEAF_MAX];
    int n_gone = 0;
    cap_control_critical_enter();
    int kept = 0;
    for (int i = 0; i < s_nsub; i++) {
        if (fn ? s_sub[i].fn == fn : s_sub[i].piece == piece) {
            memcpy(gone[n_gone++], s_sub[i].leaf, sizeof(gone[0]));
        } else {
            s_sub[kept++] = s_sub[i];
        }
    }
    s_nsub = kept;
    cap_control_critical_exit();
    for (int gone_index = 0; s_connected && gone_index < n_gone; gone_index++) {
        hand_over_leaf(HANDOFF_UNSUBSCRIBE, gone[gone_index], 0);
    }
}

void cap_mqtt_unsubscribe(cap_mqtt_msg_fn fn)
{
    unsubscribe(fn, NULL);
}

void cap_mqtt_unsubscribe_pieces(cap_mqtt_piece_fn fn)
{
    unsubscribe(NULL, fn);
}

bool cap_mqtt_publish(const char *leaf, const char *bytes, size_t n, int qos,
                      bool retain)
{
    char topic[96];
    if (!s_connected || !leaf || !bytes ||
        snprintf(topic, sizeof(topic), "disp/%s/up/%s", s_ns, leaf)
            >= (int) sizeof(topic)) {
        return false;
    }
    return hand_over(HANDOFF_PUBLISH, topic, bytes, (int) n, qos, retain);
}

bool cap_mqtt_connected(void)
{
    return s_connected;
}

const char *cap_mqtt_id(void)
{
    return s_ns;
}

/* The network half is asked at most once a second, and only after init()'s
 * wait_for_link() - same task, same cadence - has brought the stack up, so this
 * is a netif walk and never the first, driver-installing call. */
cap_mqtt_state_t cap_mqtt_state(const char **why)
{
    static int64_t s_asked_us;
    static bool s_asked;
    static cap_mqtt_state_t s_net, s_was;
    cap_mqtt_state_t st = s_state;
    if (st == CAP_MQTT_JOINING || st == CAP_MQTT_LOST || st == CAP_MQTT_REACHING) {
        int64_t now = esp_timer_get_time();
        if (!s_asked || st != s_was || now - s_asked_us >= 1000000) {
            s_asked = true;
            s_was = st;
            s_asked_us = now;
            bool up = cap_tcp_up() == ESP_OK;
            s_had_net |= up;
            s_net = up ? CAP_MQTT_REACHING : s_had_net ? CAP_MQTT_LOST : CAP_MQTT_JOINING;
        }
        st = s_net;
    }
    if (why) {
        *why = st == CAP_MQTT_REFUSED ? s_refused : st == CAP_MQTT_FAILED ? s_failed : NULL;
    }
    return st;
}

/* One reply handed over at QoS 1, stored even while the link is down; a full window holds s_sink. */
static void send_reply(const char *line)
{
    cap_control_critical_enter();
    int used = (int) ++s_replies_waiting;
    for (size_t slot = 0; slot < sizeof(s_replies) / sizeof(s_replies[0]); slot++) {
        used += s_replies[slot].message_id != 0;
    }
    cap_control_critical_exit();
    if (used >= MQTT_LINK_REPLY_WINDOW) {
        cap_control_replies_hold(s_sink, true);
    }
    hand_over(HANDOFF_REPLY, s_up, line, 0, 1, false);
}

/* Counts what esp-mqtt must have deleted and says so, then lets the held replies through while the window has room. */
static void pump_replies(void)
{
    if (!s_client) {
        return;
    }
    uint16_t now = now_seconds();
    cap_control_critical_enter();
    int used = (int) s_replies_waiting;
    for (size_t slot = 0; slot < sizeof(s_replies) / sizeof(s_replies[0]); slot++) {
        uint16_t waited = (uint16_t) (now - s_replies[slot].handed_seconds);
        if (s_replies[slot].message_id && waited >= MQTT_LINK_REPLY_LOST_SECONDS) {
            s_replies[slot].message_id = 0;
            s_replies_lost += s_replies[slot].lines;
        }
        used += s_replies[slot].message_id != 0;
    }
    unsigned lost = used < MQTT_LINK_REPLY_WINDOW ? (s_replies_lost < UINT16_MAX ? s_replies_lost : UINT16_MAX) : 0;
    s_replies_lost -= lost;
    cap_control_critical_exit();
    if (lost) {
        char said[72];
        snprintf(said, sizeof(said), "@@ERR %u" MQTT_LINK_LOST_SAID, lost);
        send_reply(said);
    }
    if (used + (lost != 0) < MQTT_LINK_REPLY_WINDOW) {
        cap_control_replies_hold(s_sink, false);
        cap_control_replies_flush(s_sink);
    }
}

/* One `@@` line the device said while answering, on its way back to whoever
 * asked. Inside the printf on this plugin's MQTT task, only in its event
 * handler, which holds esp-mqtt's API lock; or for a queued line (another
 * task's, or any while the window was full) from cap_control_replies_flush()
 * or give_back(), outside any stdio lock and handed off. */
static void on_reply(const char *line, void *ctx)
{
    (void) ctx;
    /* The client may already be gone. A reply is produced by a printf the
     * runtime made, and the runtime does not know this plugin exists, so it
     * cannot know that this plugin has just been stopped - which is exactly
     * what happens when the command being answered is the one that stopped it.
     * Measured before this line existed: PLUGSTOP of this plugin, over this
     * plugin, panicked the board with an instruction access fault, because the
     * verb's own answer was published on a client the same call had torn down.
     * plug.h already states the rule this restores - a plugin's stop() takes
     * back everything it lent the runtime - and a reply sink is lent.
     * @req PLG-37 */
    if (!s_client) {
        return;
    }
    /* Replies only. The panel's log shares this stream and always has - it is
     * why replies are prefixed - and a broker is a worse place for it than a
     * UART: every log line would be fleet traffic, and the parser on the other
     * end discards them anyway. The UART still carries both. */
    if (strncmp(line, "@@", 2) != 0) {
        return;
    }
    send_reply(line);
}

/* A PUBACK: that reply is the broker's, and its place is free. */
static void reply_confirmed(int message_id)
{
    bool found = false;
    cap_control_critical_enter();
    for (size_t slot = 0; message_id > 0 && slot < sizeof(s_replies) / sizeof(s_replies[0]); slot++) {
        if (s_replies[slot].message_id == message_id) {
            s_replies[slot].message_id = 0;
            found = true;
        }
    }
    s_reply_early = found || message_id <= 0 ? s_reply_early : (uint16_t) message_id;
    cap_control_critical_exit();
    pump_replies();
}

/* The board's fingerprint, retained at QoS 1 once per connection; the panel collects it a few
 * seconds after boot, so whichever of connect and tick comes after that sends it. @req HW-37 */
static bool s_lumip_sent;

static void publish_fingerprint(void)
{
    const char *fp = cap_control_fingerprint();
    if (!s_lumip_sent && s_connected && fp) {
        s_lumip_sent = cap_mqtt_publish("fingerprint", fp, strlen(fp), 1, true);
    }
}

#define POWER_CONFIG_MAX 704   /* power_config.h's POWER_CONFIG_JSON_MAX with room for the stamps a sender adds */
/* The announce, retained at QoS 1: on every connect, and again when the glass turns (DEV-25). */
static void publish_announce(void)
{
    if (s_announce[0]) {
        cap_mqtt_publish("announce", s_announce, strlen(s_announce), 1, true);
    }
}

/* up/device, retained at QoS 1, from a copy so a UI-task update cannot tear
 * it; MQTT task only (the copy is on its 12 KB stack). @req DEV-28 */
static void publish_device(void)
{
    char copy[MQTT_LINK_DEVICE_MAX];
    cap_control_critical_enter();
    bool have = s_device && s_device[0];
    if (have) {
        memcpy(copy, s_device, sizeof(copy));
    }
    cap_control_critical_exit();
    if (have) {
        cap_mqtt_publish("device", copy, strlen(copy), 1, true);
    }
}

/* UI task: the device object now; sent again, retained, when it changed
 * (a live turn moves w, h and the mirror bits). @req DEV-28 */
static void device_if_changed(void)
{
    if (!s_device) {
        return;
    }
    char *next = s_device + MQTT_LINK_DEVICE_MAX;
    if (!cap_control_device(next, MQTT_LINK_DEVICE_MAX)) {
        next[0] = '\0';
    }
    cap_control_critical_enter();
    bool changed = strcmp(next, s_device) != 0;
    if (changed) {
        memcpy(s_device, next, MQTT_LINK_DEVICE_MAX);
    }
    cap_control_critical_exit();
    if (changed && s_connected && next[0]) {
        cap_mqtt_publish("device", next, strlen(next), 1, true);
    }
}

/* Once per plugin start, on the UI task: fills it, publishes nothing yet. */
static void device_alloc(void)
{
    if (s_device) {
        return;
    }
    s_device = asm_alloc(2 * MQTT_LINK_DEVICE_MAX);
    if (!s_device) {
        ESP_LOGW(TAG, "no %u B for up/device - this panel will not say what it is made of",
                 2u * MQTT_LINK_DEVICE_MAX);
        return;
    }
    s_device[0] = '\0';
    device_if_changed();
}

/* up/out, retained at QoS 1 whenever an output moved and on connect; any task, the document on the heap for a moment. @req DEV-42 */
static void publish_outputs(void)
{
    char *document = s_connected ? heap_caps_malloc(CAP_CONTROL_OUTPUTS_MAX, MALLOC_CAP_8BIT) : NULL;
    if (document && cap_control_outputs(document, CAP_CONTROL_OUTPUTS_MAX)) {
        cap_mqtt_publish("out", document, strlen(document), 1, true);
    }
    heap_caps_free(document);
}

#define OUT_COMMAND_MAX 96
static char s_out_command[OUT_COMMAND_MAX];

/* The level last sent on up/brightness, -1 for none this connection. */
static int s_brightness_sent = -1;

/* up/brightness, retained at QoS 1: the level the panel shows, when it changed; nothing from a panel that cannot dim. @req DEV-47 */
static void publish_brightness(void)
{
    int level = cap_control_backlight();
    if (level < 0 || level == s_brightness_sent || !s_connected) {
        return;
    }
    char text[4];
    int length = snprintf(text, sizeof text, "%d", level > 100 ? 100 : level);
    if (cap_mqtt_publish("brightness", text, (size_t) length, 1, true)) {
        s_brightness_sent = level;
    }
}

/* dn/brightness: a whole number from 1 to 100, never retained; the UI task applies it and publish_brightness() answers. MQTT task only. @req DEV-47 */
#define BRIGHTNESS_COMMAND_MAX 8
static char s_brightness_command[BRIGHTNESS_COMMAND_MAX];

static void on_brightness_piece(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    (void) leaf;
    if (!piece || total >= sizeof s_brightness_command) {
        return;
    }
    memcpy(s_brightness_command + offset, piece, length);
    if (offset + length != total) {
        return;
    }
    s_brightness_command[total] = '\0';
    char *end = NULL;
    long level = strtol(s_brightness_command, &end, 10);
    if (cap_mqtt_retained()) {
        ESP_LOGW(TAG, "a retained brightness was ignored; it is sent unretained");
    } else if (end == s_brightness_command || *end || !cap_control_backlight_set((int) level)) {
        ESP_LOGW(TAG, "brightness refused");
    }
}

/* dn/confirm: the owner's word that the image works, answered on up/confirm. The broker's ACL lets only the owner's account
 * write it; dn/ctrl, which a lab or the dev MCP may write, has no such verb. MQTT task only. @req OTA-20 */
#define CONFIRM_COMMAND_MAX 16
#define CONFIRM_REPLY_MAX 48
static void on_confirm_piece(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    (void) leaf;
    if (!piece || offset + length != total) {
        return;
    }
    char reply[CONFIRM_REPLY_MAX];
    if (cap_mqtt_retained()) {
        ESP_LOGW(TAG, "a retained confirm was ignored; it is sent unretained");
    } else if (cap_control_confirm(reply, sizeof reply)) {
        cap_mqtt_publish("confirm", reply, strlen(reply), 1, false);
    }
}

/* dn/update: a server's offer of a signed update manifest url, each step answered on up/update as "<percent> <state>";
 * any other word (retained) says the server manages the panel, an empty one that it no longer does. MQTT task, the steps
 * on the OTA task. @req OTA-24 */
#define UPDATE_URL_MAX 240
static void update_progress(int percent, const char *state)
{
    char line[96];
    int length = snprintf(line, sizeof line, "%d %s", percent, state);
    cap_mqtt_publish("update", line, length < (int) sizeof line ? (size_t) length : sizeof line - 1, 1, false);
}

static void on_update_piece(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    (void) leaf;
    char url[UPDATE_URL_MAX];
    if (!piece || offset || length != total) {
        if (!offset) update_progress(0, "the offer's url is too long");
        return;
    }
    memcpy(url, piece, length);
    url[length] = '\0';
    const char *why = cap_control_update(url, update_progress);
    if (why) {
        update_progress(0, why);
    }
}

/* dn/out/<name>: the pieces of one command, handed to the core with the broker's retained flag; MQTT task only. @req DEV-42 */
static void on_output_piece(const char *leaf, const char *piece, size_t length, size_t offset, size_t total)
{
    if (!piece || total >= sizeof s_out_command) {
        return;
    }
    memcpy(s_out_command + offset, piece, length);
    if (offset + length == total) {
        s_out_command[total] = '\0';
        cap_control_output_command(leaf + sizeof "out/" - 1, s_out_command, cap_mqtt_retained());
    }
}

/* Records of at most this many bytes, both ways (RFC 6066), so a large message never takes a 16 KB RX buffer.
 * Not below the broker's largest handshake message (1,694 B today): 1024 and 512 broke the handshake in QEMU. */
static mbedtls_x509_crt *s_ca;   /* 952 B on esp32c3: held from the hook until the broker is verified */

static void ca_drop(void)
{
    if (s_ca) {
        mbedtls_x509_crt_free(s_ca);
        free(s_ca);
        s_ca = NULL;
    }
}

/* esp-tls's one hook into mbedTLS before the handshake; it replaces the CA path, so the pin is set here. esp-tls
 * ignores the result (a CA that will not parse leaves none: the handshake fails closed) and refuses the hook
 * without CONFIG_MBEDTLS_CERTIFICATE_BUNDLE. @req HW-19 */
static esp_err_t tls_conf(void *conf)
{
    ca_drop();
    s_ca = calloc(1, sizeof *s_ca);
    if (!s_ca) {
        return ESP_ERR_NO_MEM;
    }
    mbedtls_x509_crt_init(s_ca);
    if (mbedtls_x509_crt_parse(s_ca, (const unsigned char *) broker_ca_pem_start, strlen(broker_ca_pem_start) + 1)) {
        return ESP_FAIL;
    }
    mbedtls_ssl_conf_ca_chain(conf, s_ca, NULL);
    return tls_records_fit(conf) ? ESP_OK : ESP_FAIL;
}

/* The session is up: subscriptions, then presence, announce first so
 * whoever wakes on `online` finds it retained; enqueued, never published,
 * from inside the client's own event. @req DEV-18 */
static void on_connected(bool session_kept)
{
#ifdef CONFIG_MBEDTLS_DYNAMIC_FREE_CA_CERT
    ca_drop();   /* esp-tls let go of it once the broker was verified */
#endif
    s_connected = true;
    s_answered_seconds = seconds_now();
    s_refused = NULL;
    s_redial_failed = false;
    s_state = CAP_MQTT_UP;
    s_had_net = true;
    cap_control_link_event(CAP_CONTROL_LINK_UP);
    s_dn_subscription = subscribe_all();   /* an own server's link is judged by this one, the design's */
    if (!s_own) {
        s_dn_subscription = esp_mqtt_client_subscribe(s_client, s_dn, 0);   /* last: the control channel is the one a link is judged by */
    }
    /* A wake that found its session and its retained presence from the last wake says none of it again. */
    bool resumed = session_kept && cap_control_sleep_kind() == CAP_CONTROL_SLEEP_RESUMED;
    if (!resumed) {
        publish_announce();
        publish_device();
        publish_outputs();
        s_brightness_sent = -1;
        publish_brightness();
    }
    s_lumip_sent = resumed;
    publish_fingerprint();
    claim_send();
    say_online();
    /* In the settings sheet, not on the console strip: NET-3 asks who is
     * connected and what is running, and this is the panel's own identity.
     * The strip is for the MQTT_EVENT_DATA note, a line somebody sent. */
    cap_control_link_set("mqtt up as %s", s_ns);
    printf("@@MQTT {\"up\":true,\"id\":\"%s\",\"client\":\"%s\",\"dn\":\"%s\",\"up_topic\":"
           "\"%s\"}\n", s_ns, s_ns, s_dn, s_up);
    fflush(stdout);
}

static const char *refusal(esp_mqtt_connect_return_code_t code)
{
    switch (code) {
    case MQTT_CONNECTION_REFUSE_BAD_USERNAME:       /* mosquitto answers 5 for a bad password */
    case MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED:     return "wrong username or password";
    case MQTT_CONNECTION_REFUSE_ID_REJECTED:        return "panel id rejected";
    case MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE: return "broker unavailable";
    case MQTT_CONNECTION_REFUSE_PROTOCOL:           return "protocol not supported";
    default:                                        return "unknown reason";
    }
}

static void refused_by_broker(const char *why)
{
    s_refused = why;
    s_state = CAP_MQTT_REFUSED;
    cap_control_link_set("broker refused: %s", why);
}

/* No silent way on: only pairing again takes another certificate. @req SEC-40 */
#define CERTIFICATE_CHANGED "the certificate has changed"
/* A date outside the certificate's life, by the panel's answered clock (SEC-65): the screen says which, and what to do. */
#define CERTIFICATE_EXPIRED "the certificate has expired"
#define CERTIFICATE_EARLY "the certificate is not valid yet"

/* panel/main/tls_dates.c's last verdict on a date, where esp-tls gives none; absent on the host tiers. */
__attribute__((weak)) int tls_dates_last_flags(void);

static bool dials_tls(void)
{
    return join_secure(s_uri) || !strncmp(s_uri, "mqtts://", 8);
}

/* The date flag of a refusal the dates alone caused, 0 for any other: a certificate nobody vouches for is not called expired. */
static int lapsed(int flags)
{
    const int dates = MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE;
    flags |= tls_dates_last_flags ? tls_dates_last_flags() : 0;
    return flags & ~dates ? 0 : flags;
}

static bool verify_failed(const esp_mqtt_error_codes_t *err)
{
    return err && (err->esp_tls_stack_err == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
                   err->esp_tls_stack_err == -MBEDTLS_ERR_X509_FATAL_ERROR);   /* no authority */
}

/* What the glass says of a certificate that failed its check. NULL: a person's own mqtts:// broker, which names its dates only. */
static const char *certificate_fault(int flags)
{
    int dates = lapsed(flags);
    if (dates & MBEDTLS_X509_BADCERT_EXPIRED) return CERTIFICATE_EXPIRED;
    if (dates) return CERTIFICATE_EARLY;
    return s_own || join_secure(s_uri) ? "the certificate is not valid" : NULL;
}

static void on_error(const esp_mqtt_error_codes_t *err)
{
    if (err && err->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        refused_by_broker(refusal(err->connect_return_code));
        return;
    }
    if (join_secure(s_uri) && tls_changed()) {
        refused_by_broker(CERTIFICATE_CHANGED);
        return;
    }
    if (dials_tls() && verify_failed(err)) {
        const char *fault = certificate_fault(err->esp_tls_cert_verify_flags);
        if (fault) {
            refused_by_broker(fault);
            return;
        }
        s_refused = NULL;   /* an earlier reason is not this one's; the DISCONNECTED after it says "connecting" again */
    }
    ESP_LOGW(TAG, "transport error (esp-tls 0x%x)", err ? err->esp_tls_last_esp_err : 0);
}

/* esp-mqtt raises a refused SUBACK as SUBSCRIBED, not MQTT_EVENT_ERROR; a deaf panel must not claim `mqtt up`. @req WEB-16 */
static void on_subscribed(const esp_mqtt_event_t *event)
{
    if (event->error_handle && event->error_handle->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED &&
        event->msg_id == s_dn_subscription) {
        ESP_LOGE(TAG, "broker refused the subscription to %s", s_own ? "the design" : s_dn);
        refused_by_broker("control topic");
    }
    cap_control_link_event(CAP_CONTROL_LINK_SUBSCRIBED);
}

/* Only these two always come under esp-mqtt's API lock: a DISCONNECTED after a poll error comes without it. */
static void reply_from(int32_t id)
{
    if (s_bound && (id == MQTT_EVENT_CONNECTED || id == MQTT_EVENT_DATA)) {
        cap_control_replies_to(on_reply, NULL);   /* the same sink again: it cannot fail */
    }
}

/* One control line from the broker, run on esp-mqtt's task with its replies held until it returns. */
static void run_command(const char *line)
{
    if (!cap_control_reads_only(line)) {   /* a change is never covert; a read never sticks over the app. @req NET-3 */
        cap_control_note("mqtt  %.20s", line);
    }
    pump_replies();   /* replies a deferred verb queued go out before this line's */
    cap_control_replies_hold(s_sink, true);   /* nothing drains while the verb runs here, and 30 s deletes a line */
    cap_control_feed(line);
    pump_replies();
}

#ifndef MQTT_LINK_VERB_STACK
#define MQTT_LINK_VERB_STACK 12288
#endif

static void *s_watched;          /* the client task up/input reports; unwatched before the client goes */
static bool s_watch_off;         /* set from unwatch to the next client, so no event re-watches a dying task */

/* The client task's stack: the set's verbs on a plaintext broker, 12 KB for TLS. @req DEV-54 */
static uint32_t link_stack(void)
{
    return dials_tls() && MQTT_LINK_VERB_STACK < TLS_STACK ? TLS_STACK : MQTT_LINK_VERB_STACK;
}

static void unwatch_link(void)
{
    s_watch_off = true;
    if (s_watched) {
        plug_stack_unwatch(s_watched);
        s_watched = NULL;
    }
}

/* On the client task: its stack goes on up/input, once per client. */
static void watch_link(void)
{
    if (!s_watch_off && !s_watched) {
        s_watched = plug_stack_watch_self("link", link_stack());
    }
}

/* False for a claim's answer, a subscription's piece (PLG-93) and a later piece; control lines come on dn/ctrl. */
static bool starts_control_line(const esp_mqtt_event_t *event)
{
    if (login_renewed(event) || claim_ack(event) || sub_event(event) || event->current_data_offset != 0) {
        return false;
    }
    if (!s_own && topic_is(event, s_dn)) {
        return true;
    }
    ESP_LOGW(TAG, "no subscriber for %.*s", event->topic_len, event->topic ? event->topic : "");
    return false;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void) arg;
    (void) base;
    esp_mqtt_event_handle_t e = data;
    watch_link();
    s_on_client_task = true;
    reply_from(id);

    switch ((esp_mqtt_event_id_t) id) {
    case MQTT_EVENT_CONNECTED:
        on_connected(e->session_present);
        break;

    case MQTT_EVENT_SUBSCRIBED:
        on_subscribed(e);
        break;

    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) {
            s_answered_seconds = seconds_now();   /* the drop only: esp-mqtt raises one after every failed reconnect too */
        }
        s_connected = false;
        asm_drop(true);
        pc_drop();
        if (s_refused) {
            cap_control_link_set("broker refused: %s", s_refused);
        } else {
            s_state = CAP_MQTT_REACHING;
            cap_control_link_set("mqtt down");
        }
        redial_arm();
        break;

    case MQTT_EVENT_DATA: {
        cap_control_link_event(CAP_CONTROL_LINK_MESSAGE);
        /* The payload is one control line. Copied because it is not
         * terminated and the parser wants a C string, and bounded because a
         * broker is somebody else's memory: a message longer than the channel
         * can carry is refused here rather than truncated into a shorter
         * command, which for a base64 payload would be a shorter payload. */
        static char line[MQTT_LINK_LINE_MAX];
        /* One event, one whole message, or nothing. esp-mqtt delivers a
         * PUBLISH larger than MQTT_LINK_IN_BUFFER as several
         * MQTT_EVENT_DATA events, and each piece read as a command in its
         * own right is one long line silently becoming two short ones -
         * which for a base64 payload is two shorter payloads, the same
         * failure the bound below was written to avoid, arriving by a
         * route the bound cannot see. The later pieces are dropped without
         * a second complaint about one message. @req DEV-13 */
        if (!starts_control_line(e)) {
            break;
        }
        if (e->data_len != e->total_data_len ||
            (size_t) e->data_len >= sizeof(line)) {
            printf("@@ERR line over %d characters, discarded\n",
                   (int) sizeof(line) - 1);
            fflush(stdout);
            break;
        }
        memcpy(line, e->data, e->data_len);
        line[e->data_len] = '\0';

        /* Bound on this task, once. Everything the verb prints while it runs -
         * the core's replies and the plugin's alike, none of which know this
         * transport exists - lands in on_reply() and goes back over the
         * broker. This is what makes "no second protocol" true rather than
         * aspirational: nothing that produces a reply was changed. */
        if (!s_bound) {
            s_bound = cap_control_replies_to(on_reply, NULL);
            if (!s_bound) {
                ESP_LOGE(TAG, "could not bind replies; commands would be "
                              "answered onto the UART and nowhere else");
                break;
            }
            s_sink = cap_control_sink();
        }
        run_command(line);
        break;
    }

    case MQTT_EVENT_PUBLISHED:
        reply_confirmed(e->msg_id);
        if (e->msg_id == s_online_id) s_online_id = 0;
        break;

    case MQTT_EVENT_ERROR:
        on_error(e->error_handle);
        break;

    default:
        break;
    }
    cap_control_replies_release();   /* past here this task prints without the API lock, which on_reply takes */
    handoff_drain();
    s_on_client_task = false;
}

/* One retained QoS 0 line on `topic`, if connected and the core answered. */
static void publish_line(const char *topic, bool (*line)(char *, size_t),
                         char *json, size_t n)
{
    if (s_connected && line(json, n)) {
        hand_over(HANDOFF_PUBLISH, topic, json, 0, 0, /* retain */ true);
    }
}

/* Health on the UI task (plug_every() is a plugin's only wakeup, PLG-31), retained so a late subscriber reads the
 * last sample, QoS 0 so a lost one is a gap and never a backlog. @req DEV-12 */
static void publish_health(void)
{
    /* cap_control_health_published() returns false rather than truncating, so a buffer a few bytes short publishes nothing, and
     * a late subscriber reads whatever was retained before (@req DEV-14). */
    char drop[sizeof(",\"mqtt_drop\":4294967295}")];
    if (!s_connected || !cap_control_health_published(s_line, sizeof(s_line) - sizeof(drop) + 1)) {
        return;
    }
    size_t end = strlen(s_line);
    if (end && s_line[end - 1] == '}') {   /* every message the hand-off could not carry, since the link started */
        snprintf(drop, sizeof(drop), ",\"mqtt_drop\":%u}", s_handoff.dropped);
        memcpy(s_line + end - 1, drop, strlen(drop) + 1);
    }
    hand_over(HANDOFF_PUBLISH, s_health, s_line, 0, 0, /* retain */ true);
    /* A lost `online` leaves the broker's `offline` standing over a live panel. A sleeper's `sleeping` is never written over. */
    if (s_online_id && cap_control_sleep_kind() == CAP_CONTROL_SLEEP_NONE) say_online();
}

static void publish_env(void);

/* The display went active, dim or off, or a reading sent on change moved: health and env say so now, not at the next tick.
 * UI task. @req DEV-18 @req DEV-68 @req DEV-71 @req PLG-184 */
static void present_changed(void)
{
    if (s_connected) {
        publish_health();
        publish_brightness();   /* @req DEV-47: the level moved on the sheet, a touch or the server */
#if CONFIG_BOARD_IO_MOTION || CONFIG_PANEL_SENSOR_PRESENCE || PANEL_READINGS
        publish_env();   /* only motion, presence and a plugin's readings are sent on change; other images keep their size */
#endif
    }
}

/* The panel's touch figures, on their own topic beside health and on the same
 * terms: retained, QoS 0, nothing allocated. Their own topic because they are
 * windows that move both ways and health's fields only grow (UI-21), and
 * because health already fills the buffer above. Nothing on an image with no
 * panel. @req UI-90 */
/* Out of line so tools/stackbound.py can bound it by name. */
__attribute__((noinline)) static void publish_input(void)
{
    publish_line(s_input, cap_control_input, s_line, sizeof(s_line));
}

/* The board's temperature and humidity, on the same terms; nothing while the board has no reading. @req DEV-32 */
static void publish_env(void)
{
    publish_line(s_env, cap_control_env, s_line, sizeof(s_line));
}

/* The string after `key` (`"name":"`) in the panel's own health line, or "":
 * a value that does not fit is left out rather than cut. */
static void health_str(const char *health, const char *key, char *out, size_t n)
{
    const char *p = strstr(health, key);
    out[0] = '\0';
    if (!p) {
        return;
    }
    p += strlen(key);
    size_t len = strcspn(p, "\"");
    if (len < n) {
        memcpy(out, p, len);
        out[len] = '\0';
    }
}

#if PANEL_UPDATE_CHANNEL
/* @req OTA-18. The channel the panel's health line names, as the announce's last field; a field that does not fit blanks the announce. */
static void announce_channel(const char *health)
{
    char channel[8] = "";
    health_str(health, "\"ch\":\"", channel, sizeof(channel));
    size_t length = strlen(s_announce);   /* 0 when the announce was blanked: nothing to add to */
    if (!channel[0] || !length) {
        return;
    }
    size_t room = sizeof(s_announce) - length + 1;
    int wrote = snprintf(s_announce + length - 1, room, ",\"ch\":\"%s\"}", channel);
    if (wrote < 0 || (size_t) wrote >= room) {
        s_announce[0] = '\0';
    }
}
#endif

/* A login a person typed is nobody else's business on their server, and may hold a quote. @req SEC-72 */
static const char *account_told(void)
{
    return s_own ? "" : s_account;
}

/* UI task only (both read LVGL); `remote` means composed in, not running. @req DEV-18 */
static void snapshot_announce(void)
{
    /* display: 120 at four-digit sizes, the longest shape a board states and its classes (DEV-25). */
    char health[320], fw[32] = "", model[12] = "", board[32], display[121];
    bool health_ok = cap_control_health(health, sizeof(health));
    if (health_ok) {
        health_str(health, "\"version\":\"", fw, sizeof(fw));
        health_str(health, "\"target\":\"", model, sizeof(model));
    }
    /* A false return may leave a cut string behind. */
    if (!cap_control_board(board, sizeof(board))) {
        board[0] = '\0';
    }
    cap_control_json_safe(board, sizeof(board), board);
    if (!cap_control_display(display, sizeof(display))) {
        display[0] = '\0';
    }
    const char *caps = cap_control_caps();
    int n = snprintf(s_announce, sizeof(s_announce),
                     "{\"v\":1,\"id\":\"%s\",\"account\":\"%s\",\"ident\":\"%s\",\"model\":\"%s\"%s%s%s,\"fw\":\"%s\","
                     "\"lumilang\":1" MQTT_LINK_HOME_FIELD ",\"remote\":%s,\"brightness\":%s%s%s%s%s" MQTT_LINK_RECEIVE_FIELD "}",
                     s_ns, account_told(), s_ns,
                     model, board[0] ? ",\"board\":\"" : "", board,
                     board[0] ? "\"" : "", fw,
                     plug_find("lumilang-remote") ? "true" : "false",
                     cap_control_backlight() >= 0 ? "true" : "false",   /* @req DEV-47 */
                     display[0] ? ",\"display\":" : "", display,
                     caps ? ",\"caps\":" : "", caps ? caps : "");
    if (n < 0 || (size_t) n >= sizeof(s_announce)) {
        s_announce[0] = '\0';
    }
#if PANEL_UPDATE_CHANNEL
    announce_channel(health_ok ? health : "");
#endif
}

/* The panel's certificate and key, lent by cap_ident while a client lives. @req SEC-10 */
static bool s_mtls;

static void lend_identity(void *ctx, const uint8_t *cert, size_t cl, const uint8_t *key, size_t kl)
{
    esp_mqtt_client_config_t *cfg = ctx;
    cfg->credentials.authentication.certificate = (const char *) cert;
    cfg->credentials.authentication.certificate_len = cl;
    cfg->credentials.authentication.key = (const char *) key;
    cfg->credentials.authentication.key_len = kl;
}

static void drop_identity(void)
{
    if (s_mtls) {
        cap_ident_tls_release();
        s_mtls = false;
    }
}

/* The key, its id and its self-signed certificate: made once per panel life after the first link, on the worker (one
 * keygen, one sign); a later boot only checks them (no sign). @req SEC-10 */
static bool s_ident_done;
#define MQTT_LINK_IDENT_RETRY_US (5 * 1000000LL)   /* no clock or link yet: asked again this much later, not every pass */
static int64_t s_ident_next_us;
static unsigned s_ident_waits;   /* answers of "no clock or link yet", said with the identity */

/* With no time source answering by then (no internet), the identity is made without a clock. @req SEC-10 */
#define MQTT_LINK_IDENT_CLOCK_WAITS 6

static void ident_job(void *arg)
{
    esp_err_t made = arg ? cap_ident_make_without_clock() : cap_ident_make();
    plug_publish(&made, sizeof made);
}

/* The identity job's answer: made, or not yet, asked again later; a failure that is not "no clock or link yet" is said
 * once. A panel without its id dials nothing (wait_for_link()). */
static void ident_took(esp_err_t made)
{
    static bool said_failure;
    char id[CAP_IDENT_ID_LEN + 1];
    if (made == ESP_OK) {
        s_ident_done = true;
        if (cap_ident_id(id) == ESP_OK && cap_ident_state() == CAP_IDENT_ID_TAKEN) {
            ESP_LOGE(TAG, "identity %s refused at enrolment: enrolled with another key; 'ident reset' makes a new one", id);
        } else if (cap_ident_id(id) == ESP_OK) {
            ESP_LOGI(TAG, "identity %s (%s), after %u waits for the clock or link", id, cap_ident_state_name(),
                     s_ident_waits);
        }
        return;
    }
    if (made == ESP_ERR_INVALID_STATE) {
        s_ident_waits++;
    } else if (!said_failure) {
        said_failure = true;
        ESP_LOGW(TAG, "identity not made (%s); asking again", esp_err_to_name(made));
    }
    s_ident_next_us = esp_timer_get_time() + MQTT_LINK_IDENT_RETRY_US;
}

/* `taken`: what plug_take() answered this tick; the identity job's answer is an esp_err_t. */
static void ident_step(const void *taken, size_t taken_size)
{
    if (taken && taken_size == sizeof(esp_err_t)) {
        ident_took(*(const esp_err_t *) taken);
    }
    if (s_ident_done || plug_working() || cap_tcp_up() != ESP_OK || esp_timer_get_time() < s_ident_next_us) {
        return;
    }
    char id[CAP_IDENT_ID_LEN + 1];
    bool unclocked = s_ident_waits >= MQTT_LINK_IDENT_CLOCK_WAITS || cap_ident_id(id) == ESP_OK;   /* a kept key needs none */
    if (!plug_submit(ident_job, unclocked ? (void *) 1 : NULL)) {
        s_ident_next_us = esp_timer_get_time() + MQTT_LINK_IDENT_RETRY_US;   /* no room for the worker: asked again */
    }
}

/* Once per health interval, whatever else ticks this plugin: a job's result ticks it at once, and while the clock is
 * unset the identity job answers every pass (seen: 60 health samples a second at boot). 0 turns the samples off. */
static bool samples_due(void)
{
    static int64_t s_last_us;
    static bool s_sent;
    int64_t now = esp_timer_get_time();
    if (MQTT_LINK_HEALTH_S <= 0 || (s_sent && now - s_last_us < (int64_t) MQTT_LINK_HEALTH_S * 900000)) {
        return false;
    }
    s_sent = true;
    s_last_us = now;
    return true;
}

/* The pinned CA and, for a certified panel, its certificate as the credential: no username, no password.
 * ESP_ERR_NOT_FINISHED: no valid time yet, which wait_for_link() waits out. */
static esp_err_t tls_credentials(esp_mqtt_client_config_t *cfg)
{
    cfg->broker.verification.crt_bundle_attach = tls_conf;
    /* The name the certificate must carry when the URI's host is an
     * address it does not (a NodePort); verified, never skipped. */
    cfg->broker.verification.common_name = s_cn[0] ? s_cn : NULL;
    if (cap_ident_state() != CAP_IDENT_CERTIFIED) {
        return ESP_OK;
    }
    esp_err_t a = cap_ident_tls_acquire(lend_identity, cfg);
    if (a != ESP_OK) {
        return a == ESP_ERR_INVALID_STATE ? ESP_ERR_NOT_FINISHED : a;
    }
    s_mtls = true;
    if (!cfg->credentials.authentication.key) {
        drop_identity();
        return ESP_ERR_NOT_SUPPORTED;
    }
    cfg->credentials.username = NULL;
    cfg->credentials.authentication.password = NULL;
    return ESP_OK;
}

/* The client, built and started. Everything that needs an address is in here
 * rather than in init(), so the same code runs whether the link was there
 * when the plugin started or arrived later - see wait_for_link() below. */
static esp_err_t start_client(void)
{
    snprintf(s_dn, sizeof(s_dn), "disp/%s/dn/ctrl", s_ns);
    snprintf(s_claim_dn, sizeof(s_claim_dn), "disp/%s/dn/claim", s_ns);
    snprintf(s_login_dn, sizeof(s_login_dn), "disp/%s/dn/login", s_ns);
    snprintf(s_up, sizeof(s_up), "disp/%s/up/ctrl", s_ns);
    /* Under up/, so mosquitto's `pattern write disp/%u/up/#` already covers it
     * and no ACL changes - a deployed fleet cannot be renamed, which is what
     * that rule exists to make true. */
    snprintf(s_health, sizeof(s_health), "disp/%s/up/health", s_ns);
    snprintf(s_status, sizeof(s_status), "disp/%s/up/status", s_ns);
    snprintf(s_input, sizeof(s_input), "disp/%s/up/input", s_ns);
    snprintf(s_env, sizeof(s_env), "disp/%s/up/env", s_ns);
    snapshot_announce();
    device_alloc();

    esp_mqtt_client_config_t cfg = {
        .network.reconnect_timeout_ms = !strncmp(s_uri, "ws", 2) ? MQTT_LINK_PAIRED_RETRY_MS : 0,
        .network.timeout_ms = !strncmp(s_uri, "ws", 2) ? MQTT_LINK_DIAL_MS : 0,
        .network.disable_auto_reconnect = !strncmp(s_uri, "ws", 2),   /* redial_step() starts each dial */
        .broker = {
            .address.uri = s_uri,
            /* No CA for mqtt://: esp-mqtt would build an unused esp-tls transport (ESP_ERR_NO_MEM on a tight heap),
             * and a plaintext build embeds only a stub CA (DEV-13). tls_credentials() sets it for mqtts://. */
        },
        .credentials = {
            .username = s_account[0] ? s_account : NULL,   /* an own server may take a panel with no login */
            .client_id = s_ns,
            .authentication.password = s_account[0] ? s_pass : NULL,
        },
        .session = {
            .last_will = {
                .topic = s_status,
                .msg = MQTT_LINK_WILL,
                .msg_len = sizeof(MQTT_LINK_WILL) - 1,
                .qos = 1,
                .retain = 1,
            },
            /* A dead panel shows as `offline` within 1.5 keepalives (90 s,
             * not 7.5 min), for one ping pair a minute at most: health is
             * published every minute anyway. A verb that holds this client's
             * task longer (net-scan DISCOVER of a filtered 64x8 scope, up to
             * 205 s) costs a reconnect. @req DEV-24 */
            .keepalive = MQTT_LINK_KEEPALIVE_SECONDS,
            .disable_clean_session = cap_control_sleep_kind() != CAP_CONTROL_SLEEP_NONE,   /* @req PWR-2 */
        },
        .task = {
            /* The verbs run here: 6 KB overflowed on net-agent's first TCPOPEN, so a set declaring such verbs gets
             * more, and a TLS handshake (unmeasured on this task) keeps 12 KB. @req DEV-54 */
            .stack_size = link_stack(),
        },
        .buffer = {
            /* Both derived above, not esp-mqtt's 1,024-byte default. */
            .size     = MQTT_LINK_IN_BUFFER,
            .out_size = MQTT_LINK_OUT_BUFFER,
        },
    };

    bool mqtts = !strncmp(s_uri, "mqtts://", 8);
    esp_err_t tls = mqtts && !s_own ? tls_credentials(&cfg) : ESP_OK;
    if ((join_secure(s_uri) || (mqtts && s_own)) && !tls_server(&cfg, s_cn)) {   /* an own one: the public authorities and its name */
        tls = ESP_ERR_INVALID_STATE;
    }
    if (tls != ESP_OK) {
        return tls;
    }

    s_watch_off = false;
    redial_reset(cfg.network.disable_auto_reconnect);
    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) {
        drop_identity();
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID,
                                                   on_event, NULL);
    if (err != ESP_OK) {
        /* Known-bad, not started: destroyed rather than left in s_client,
         * which would otherwise hold a half-registered client no caller can
         * reach (stop() is the only thing that destroys one, and a client
         * that never started is not what a person retries). */
        unwatch_link();
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        drop_identity();
        return err;
    }
    esp_err_t started = esp_mqtt_client_start(s_client);
    if (started == ESP_OK) {
        /* From here on the wakeup is the hand-off's; link_due() paces the rest. This also retires the link poll when
         * the client was started from tick(). */
        plug_every(MQTT_LINK_KICK_MS);
    } else {
        unwatch_link();
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        drop_identity();
    }
    return started;
}

/* The link the boot did not have. @req DEV-13
 *
 * On a board, plug_start_all() runs before the radio has associated - the
 * order in main.c, and the order cap_tcp_up()'s own comment names - so the
 * first thing this plugin ever learned was ESP_ERR_INVALID_STATE, "nothing
 * holds an address yet". It used to return that from init(), and PLG-37 then
 * did what it says: dropped the plugin from the running set for the rest of
 * the boot. The log sink survived the same boot only because esp-mqtt retries
 * on its own; the one plugin that exists to reach a board on a wall was the
 * one thing on the board that gave up on the network for being a few seconds
 * late. Seen on dlc35010r, 2026-09-03: `@@PLUG {"id":"mqtt-link",
 * "started":false,"err":"ESP_ERR_INVALID_STATE"}` and, a moment later,
 * `wifi: joined`.
 *
 * cap_tcp.h is explicit that this one code is "worth waiting through rather
 * than reporting as a fault", so that is what happens: init() reports started,
 * arms a wakeup, and tick() asks again until an address exists. The ask is
 * cheap - on silicon cap_tcp_up() is a walk over the netif list; on the bench
 * the openeth driver is installed on the first call and cached, and later
 * calls are the same walk - so a second is a reasonable cadence: the connect
 * follows the lease within a second and the UI task spends microseconds a
 * second finding out. Any other error from cap_tcp_up() is the stack itself
 * refusing to start, which waiting does not fix, and is still refused. */
#ifndef MQTT_LINK_WAIT_MS
#define MQTT_LINK_WAIT_MS 1000
#endif
/* How many times start_client() may fail before this plugin stops trying and
 * waits for a person. @req DEV-13
 *
 * Seen on dlc35010r, 2026-09-03, on the first boot of the v6.1 image:
 * `E mqtt_client: Error create mqtt task` / `mqtt-link: link is up but the
 * client would not start (ESP_FAIL)`, landing in the same second the boot
 * log shows WiFi's own post-association buffer churn (`<ba-add>` events,
 * DHCP) - not a broker or credential problem, a timing collision over
 * internal RAM that a plugin retrying at the same 1 s cadence it already
 * waits at should simply out-wait. Before this, one collision cost the
 * panel MQTT for the rest of the boot - the exact failure DEV-13's
 * "waits for the link" fix exists to avoid, just one step later. This is a
 * hypothesis about the collision, not yet a measurement of free heap at the
 * moment of failure; a fix that needs one is a separate report,
 * not this comment. */
#ifndef MQTT_LINK_START_RETRY_MAX
#define MQTT_LINK_START_RETRY_MAX 5
#endif
static bool s_waiting;
static int s_start_retries;

/* The loader dials before any plugin runs and has no key code: it reads the id from here. */
static void keep_namespace(void)
{
    char kept[MQTT_LINK_NS_MAX];
    if (cap_keep_get(CAP_KEEP_ID, MQTT_LINK_KEEP_NAMESPACE, kept, sizeof kept) == ESP_OK && strcmp(kept, s_ns) == 0) {
        return;
    }
    if (cap_keep_set(CAP_KEEP_ID, MQTT_LINK_KEEP_NAMESPACE, s_ns) != ESP_OK) {
        ESP_LOGW(TAG, "keep would not record the panel's id; the loader cannot report");
    }
}

static bool wait_for_link(void)
{
    esp_err_t link = cap_tcp_up();
    if (link == ESP_ERR_INVALID_STATE) {
        return true;                 /* still waiting for an address */
    }
    if (link != ESP_OK) {
        /* Not the "no address yet" case - the stack itself refused to start,
         * which another second will not fix. Said once, and the wakeup
         * dropped rather than spun forever on an answer that will not
         * change. */
        s_waiting = false;
        ESP_LOGE(TAG, "network stack would not start (%s)", esp_err_to_name(link));
        s_state = CAP_MQTT_FAILED;
        s_failed = esp_err_to_name(link);
        cap_control_link_set("mqtt failed: %s", s_failed);
        plug_every(0);
        return false;
    }
    esp_err_t named = cap_ident_mqtt_id(s_account, s_ns);
    if (named != ESP_OK) {
        cap_control_link_set("mqtt waiting for the identity");   /* 32 digits cannot equal a name of 31: no guard here */
        return true;
    }
    if (s_own) s_ns[MQTT_LINK_OWN_ID_LEN] = '\0';   /* a person types this topic; 32 bits tell a home's panels apart */
    keep_namespace();
    esp_err_t err = start_client();
    if (err == ESP_OK) {
        s_waiting = false;
        s_state = CAP_MQTT_REACHING;
        return false;
    }
    if (err == ESP_ERR_NOT_FINISHED) {
        cap_control_link_set("mqtt waiting for the time");
        return true;
    }
    s_start_retries++;
    if (s_start_retries < MQTT_LINK_START_RETRY_MAX) {
        /* Still waiting: tick() calls back at the same MQTT_LINK_WAIT_MS
         * cadence init() already armed, no re-arm needed here. The recorded
         * state still said "waiting for a link" from init() - true when it
         * was written, wrong from here on: the link is up and it is the
         * client that would not start. The retry therefore overwrites it
         * rather than leaving the stale one, which is why this is a
         * last-writer-wins line and not a ring: a person opening settings
         * wants where the link is now, and the sequence that got it there
         * is on `up/log` above. */
        ESP_LOGW(TAG, "client would not start (%s), retrying (%d/%d)",
                 esp_err_to_name(err), s_start_retries, MQTT_LINK_START_RETRY_MAX);
        cap_control_link_set("mqtt retrying (%d/%d): %s",
                             s_start_retries, MQTT_LINK_START_RETRY_MAX,
                             esp_err_to_name(err));
        return true;
    }
    /* Retries spent: whatever this is, a second is not fixing it. Recorded
     * for the settings sheet and said on the console, and the wakeup
     * dropped. A person can PLUGSTART this plugin again once whatever ate
     * the heap is gone. */
    s_waiting = false;
    ESP_LOGE(TAG, "client would not start after %d tries (%s)",
             MQTT_LINK_START_RETRY_MAX, esp_err_to_name(err));
    /* With the count, unlike the other `failed` above: this is the end of a
     * story that took MQTT_LINK_START_RETRY_MAX wakeups, and the retry line
     * carrying the count has just been overwritten by this one. "gave up
     * after five tries" and "refused once" want different reactions from
     * whoever is standing there, and the settings sheet is one line. */
    s_state = CAP_MQTT_FAILED;
    s_failed = esp_err_to_name(err);
    cap_control_link_set("mqtt failed (%d tries): %s",
                         MQTT_LINK_START_RETRY_MAX, esp_err_to_name(err));
    plug_every(0);
    return false;
}

/* The glass can turn without a restart (panel_orient_apply()), and its
 * size classes with it: an announce that no longer says what the panel lays
 * documents out in is sent again, retained, within one health interval.
 * UI task, as snapshot_announce() must be. @req DEV-25 */
static uint32_t announce_hash(void)
{
    uint32_t hash = 2166136261u;   /* FNV-1a 32: a digest, not a second 838 B copy of the announce */
    for (const char *cursor = s_announce; *cursor; cursor++) {
        hash = (hash ^ (uint8_t) *cursor) * 16777619u;
    }
    return hash;
}

static void announce_if_turned(void)
{
    uint32_t was = announce_hash();
    snapshot_announce();
    if (s_connected && announce_hash() != was) {
        publish_announce();
    }
}

/* The link's own work once per health interval; tick() itself comes every MQTT_LINK_KICK_MS for the hand-off. */
static bool link_due(void)
{
    static int64_t s_due_us;
    int64_t now = esp_timer_get_time();
    if (MQTT_LINK_HEALTH_S <= 0 || now < s_due_us) {
        return false;
    }
    s_due_us = now + (int64_t) MQTT_LINK_HEALTH_S * 1000000;
    return true;
}

static void link_step(void)
{
    size_t taken_size = 0;
    const void *taken = s_seeking ? NULL : plug_take(&taken_size);   /* a seek's browse is the seek's */
    ident_step(taken, taken_size);
    if (s_waiting) {
        wait_for_link();
        return;
    }
    if (s_connected && samples_due()) {
        publish_health();
        publish_input();
        publish_env();
    }
    publish_fingerprint();
    publish_brightness();
    announce_if_turned();
    device_if_changed();
}

static bool s_joining;   /* init() found no server: the guest join runs instead of the link. @req PROV-2 */
static void link_begin(void);
static esp_err_t load_config(void);

/* UI task: the panel's id once its key exists; the guest session's client id. */
const char *mqtt_link_panel_id(void)
{
    return s_ns[0] || cap_ident_mqtt_id(JOIN_GUEST, s_ns) == ESP_OK ? s_ns : NULL;
}

const char *mqtt_link_guest_announce(void)
{
    strcpy(s_account, JOIN_GUEST);
    snapshot_announce();
    return s_announce;
}

/* The join's tick: the identity first (the guest's client id), then the browse and the guest session. @req SEC-36 */
static void join_tick(void)
{
    size_t taken_size = 0;
    const void *taken = plug_take(&taken_size);
    if (guest_awaits_id() && s_ident_waits < MQTT_LINK_IDENT_CLOCK_WAITS) {
        s_ident_waits = MQTT_LINK_IDENT_CLOCK_WAITS;   /* a network without a time server: the person waits for the code */
        s_ident_next_us = 0;
    }
    ident_step(taken, taken_size);
    if (guest_step(taken, taken_size) != GUEST_KEPT) {
        return;
    }
    s_joining = false;
    s_ns[0] = '\0';
    esp_err_t kept = load_config();
    if (kept != ESP_OK) {
        s_state = CAP_MQTT_FAILED;
        s_failed = esp_err_to_name(kept);
        plug_every(0);
        return;
    }
    link_begin();
}

static esp_err_t init(void);
static void stop(void);

/* A LAN server unanswered for this long is looked for by its id. @req PROV-2 */
#define MQTT_LINK_SEEK_AFTER_SECONDS 120

/* UI task: the seek for a LAN server that stopped answering; once it kept a new address, the link starts over there. */
static void seek_step(void)
{
    if (!s_seeking) {
        if (!s_connected && s_client && seconds_now() - s_answered_seconds >= MQTT_LINK_SEEK_AFTER_SECONDS) {
            s_answered_seconds = seconds_now();   /* the next seek waits as long again */
            s_seeking = guest_seek(s_uri);
        }
        return;
    }
    size_t taken_size = 0;
    const void *taken = plug_take(&taken_size);
    guest_result_t result = guest_step(taken, taken_size);
    s_seeking = result == GUEST_OPEN;
    if (result == GUEST_CHANGED) {
        refused_by_broker(CERTIFICATE_CHANGED);
    }
    s_redial |= result == GUEST_KEPT;
}

static void tick_run(void)
{
    if (s_joining) {
        join_tick();
        return;
    }
    pump_replies();
    redial_step();
    seek_step();
    if (s_redial) {
        stop();
        init();
        return;
    }
    if (s_waiting || link_due()) {
        link_step();
    }
    handoff_kick();
}

static void tick(void)
{
    tick_run();
    guest_closing_step();   /* last: a check or a browse goes before it on the worker */
}

/* Whether the address kept in s_uri is the one a person typed. A link written over it by cable is another address, and its
 * address comes last (WEB-16), so a cut before that leaves the typed server with its few rights. @req SEC-72 */
static bool own_kept(void)
{
    char own[MQTT_LINK_URI_MAX];
    esp_err_t got = cap_keep_get(CAP_KEEP_ID, MQTT_LINK_KEEP_OWN, own, sizeof own);
    return got == ESP_OK ? !strcmp(own, s_uri) : got != ESP_ERR_NOT_FOUND;   /* unreadable: the fewer rights */
}

/* The provisioned broker; ESP_ERR_NOT_FOUND when there is none. */
static esp_err_t load_kept(void)
{
    esp_err_t u = cap_keep_get(CAP_KEEP_ID, MQTT_LINK_KEEP_URI, s_uri, sizeof(s_uri));
    if (u == ESP_ERR_NOT_FOUND) {
        return u;
    }
    if (u != ESP_OK ||
        cap_keep_get(CAP_KEEP_ID, MQTT_LINK_KEEP_ID, s_account, sizeof(s_account)) != ESP_OK) {
        ESP_LOGE(TAG, "provisioned broker has no usable uri and id");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t p = cap_keep_get_secret(CAP_KEEP_ID, MQTT_LINK_KEEP_PASS, s_pass, sizeof(s_pass));
    esp_err_t c = cap_keep_get(CAP_KEEP_ID, MQTT_LINK_KEEP_CN, s_cn, sizeof(s_cn));
    if ((p != ESP_OK && p != ESP_ERR_NOT_FOUND) ||
        (c != ESP_OK && c != ESP_ERR_NOT_FOUND)) {
        ESP_LOGE(TAG, "provisioned secret or cn unreadable");
        return ESP_ERR_INVALID_STATE;
    }
    if (cap_keep_get_secret(CAP_KEEP_ID, MQTT_LINK_KEEP_CLAIM, s_claim, sizeof(s_claim)) != ESP_OK) {
        memset(s_claim, 0, sizeof(s_claim));   /* no install link: nothing to prove */
    }
    s_claim_spent = s_password_new = s_redial = false;
    s_own = own_kept();
    if (s_own) memset(s_claim, 0, sizeof s_claim);   /* an install link half written by cable: its proof is not this server's */
    return ESP_OK;
}

/* Provisioned `keep` (uri, id, secret pass, optional cn) wins over the
 * build's defines, so an image need carry no device credential. Anything
 * but "not provisioned" refuses; it never falls back to the build's.
 * @req DEV-16 */
static esp_err_t load_config(void)
{
    s_cn[0] = s_pass[0] = '\0';
    s_own = false;
    memset(s_claim, 0, sizeof(s_claim));
#ifdef MQTT_LINK_BUILD_WINS
    const bool lab_image = true;          /* answers as its lab over keep. */
#else
    const bool lab_image = false;
#endif
    esp_err_t k = lab_image ? ESP_ERR_NOT_FOUND : load_kept();
    bool kept = k != ESP_ERR_NOT_FOUND;
    if (kept && k != ESP_OK) {
        return k;
    }
    if (!kept) {                          /* sizes checked at compile time */
        strcpy(s_uri, MQTT_LINK_URI);
        strcpy(s_account, MQTT_LINK_ID);
        strcpy(s_pass, MQTT_LINK_PASS);
        strcpy(s_cn, MQTT_LINK_CN);
    }
    if (s_uri[0] == '\0') {
        return ESP_ERR_NOT_FOUND;   /* no server: init() waits for the setup screen to join one */
    }
    if (!strncmp(s_uri, "mqtts://", 8) && !s_own &&
        !strstr(broker_ca_pem_start, "BEGIN CERTIFICATE")) {
        ESP_LOGE(TAG, "mqtts broker, but this image carries no MQTT_LINK_CA");
        return ESP_ERR_INVALID_STATE;
    }
    if (!MQTT_LINK_CONNECT_FITS(s_account, s_pass)) {
        ESP_LOGE(TAG, "id and secret do not fit MQTT_LINK_OUT_BUFFER");
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_LOGI(TAG, "broker from %s, account <Redact>%s</Redact>", kept ? "keep" : "build", s_account);
    return ESP_OK;
}

/* @req PWR-3: the retained power settings are the core's to admit and store; this link only carries them. */
static void on_power_config(const char *leaf, char *message, size_t length)
{
    (void) leaf;
    if (message) cap_control_power_config(message, length);
    heap_caps_free(message);
}

#ifndef MQTT_LINK_GOODBYE_MS
#define MQTT_LINK_GOODBYE_MS 1500
#endif
/* @req PWR-2. Before the core sleeps: the report and `sleeping`, retained, then a stop, whose DISCONNECT keeps the
 * will unsaid. Runs on the core's task, never the MQTT task (a client cannot be stopped from its own). */
static void goodbye(const char *json, size_t length)
{
    if (!s_connected) return;
    if (!cap_mqtt_publish("power", json, length, 1, true) || !cap_mqtt_publish("status", "sleeping", 8, 1, true)) return;
    int waited = 0;
    for (; waited < MQTT_LINK_GOODBYE_MS && !handoff_drain(); waited += 20) usleep(20000);   /* a worker's drain first */
    for (; waited < MQTT_LINK_GOODBYE_MS && esp_mqtt_client_get_outbox_size(s_client) > 0; waited += 20) usleep(20000);
    s_connected = false;
    esp_mqtt_client_stop(s_client);
}

/* @req PWR-8. A panel that stays awake: its report, retained, while connected; the core offers it again when refused. */
static bool power_report(const char *json, size_t length)
{
    return s_connected && cap_mqtt_publish("power", json, length, 1, true);
}

/* The link's own subscriptions and the wait for an address; from init(), or once a join kept a login. */
static void link_begin(void)
{
    s_answered_seconds = seconds_now();   /* a seek waits MQTT_LINK_SEEK_AFTER_SECONDS from here */
    cap_mqtt_subscribe("config/power", POWER_CONFIG_MAX, on_power_config);
    cap_mqtt_subscribe_pieces("brightness", BRIGHTNESS_COMMAND_MAX - 1, on_brightness_piece);   /* @req DEV-47 */
    cap_mqtt_subscribe_pieces("confirm", CONFIRM_COMMAND_MAX, on_confirm_piece);   /* @req OTA-20 */
    cap_mqtt_subscribe_pieces("update", UPDATE_URL_MAX - 1, on_update_piece);   /* @req OTA-24 */
    char *declared = heap_caps_malloc(CAP_CONTROL_OUTPUTS_MAX, MALLOC_CAP_8BIT);   /* a panel with no output subscribes to nothing */
    if (declared && cap_control_outputs(declared, CAP_CONTROL_OUTPUTS_MAX)) {
        cap_mqtt_subscribe_pieces("out/+", OUT_COMMAND_MAX - 1, on_output_piece);
        cap_control_watch_outputs(publish_outputs);
    }
    heap_caps_free(declared);
    cap_control_goodbye_set(goodbye);
    cap_control_power_report_set(power_report);
    cap_control_watch_present(present_changed);

    /* Always defer to wait_for_link(), even when cap_tcp_up() would already
     * answer ESP_OK: that path used to call start_client() here directly and
     * propagate a failure to plug_start_all(), which PLG-37 then drops the
     * plugin for - the same loss DEV-13 exists to avoid, just from the other
     * starting condition. One shared retry path costs at most
     * MQTT_LINK_WAIT_MS of extra latency on the already-up case, which
     * DEV-13's own reasoning already called a reasonable cadence. */
    s_handoff.closing = false;
    s_handoff.dropped = 0;
    s_waiting = true;
    s_ident_done = false;
    s_ident_next_us = 0;
    s_ident_waits = 0;
    s_start_retries = 0;
    s_state = CAP_MQTT_JOINING;
    s_had_net = false;
    ESP_LOGI(TAG, "connecting when the link is up");
    cap_control_link_set("mqtt waiting for a link");
    plug_every(MQTT_LINK_WAIT_MS);
}

static esp_err_t init(void)
{
    s_state = CAP_MQTT_UNSET;
    esp_err_t cfg = load_config();
    if (cfg == ESP_ERR_NOT_FOUND) {
        /* No server and no build broker: only the setup screen's join may give it one. @req SEC-36 */
        if (!guest_open()) {
            cap_control_link_set("mqtt has no server and no heap to join one");
            return ESP_ERR_NO_MEM;
        }
        s_joining = true;
        s_ident_done = false;
        s_ident_next_us = 0;
        s_ident_waits = 0;
        cap_control_link_set("mqtt has no server");
        plug_every(GUEST_TICK_MS);
        return ESP_OK;
    }
    if (cfg != ESP_OK) {
        cap_control_link_set("mqtt not provisioned: %s", esp_err_to_name(cfg));
        return cfg;
    }
    link_begin();
    return ESP_OK;
}

static void stop(void)
{
    s_joining = s_seeking = false;
    guest_close();
    /* Cleared before the teardown rather than after, because on_reply() above
     * reads it and the two can be the same call stack. Destroyed rather than
     * stopped: a stopped client that is never started again is a task, an
     * outbox and a TLS context held for nothing, and this plugin can now be
     * started again - which builds a fresh client, and would leak the old one.
     * s_bound goes with it so the next start rebinds the sink. @req PLG-37 */
    handoff_close();
    esp_mqtt_client_handle_t c = s_client;
    bool up = s_connected;
    s_client = NULL;
    s_connected = false;
    s_refused = NULL;
    s_state = CAP_MQTT_UNSET;
    s_bound = false;
    s_waiting = false;
    /* And the settings sheet stops claiming a link this plugin no longer has.
     * Without this, PLUGSTOP on a connected transport leaves `mqtt up as
     * <id>` in the sheet for the rest of the boot - a panel saying something
     * true of a state it is no longer in. That is PLG-37's own clause, "say
     * ... what the runtime is doing about each of it", and not DEV-9: DEV-9
     * is about a panel that goes blank or illegible, and a stale row is
     * neither.
     * Stopped and not blank: somebody stopped this deliberately, most likely
     * from the plugin manager two screens away, and that is worth reading
     * back. @req PLG-37 */
    cap_control_link_set("mqtt stopped");
    if (c) {
        /* The destroy's DISCONNECT cancels the will, so it is said here; QoS
         * 0 because this may be the MQTT task's own call stack. @req DEV-18 */
        if (up) {
            esp_mqtt_client_subscribe(c, s_dn, 0);   /* clears the stale fragment offset client_call()'s enqueue leaves */
            esp_mqtt_client_publish(c, s_status, MQTT_LINK_WILL, 0, 0, 1);
        }
        unwatch_link();
        esp_mqtt_client_destroy(c);
    }
    ca_drop();
    drop_identity();
    cap_mqtt_unsubscribe(on_power_config);
    cap_mqtt_unsubscribe_pieces(on_brightness_piece);
    cap_mqtt_unsubscribe_pieces(on_confirm_piece);
    cap_mqtt_unsubscribe_pieces(on_update_piece);
    cap_mqtt_unsubscribe_pieces(on_output_piece);
    cap_control_watch_outputs(NULL);
    cap_control_goodbye_set(NULL);
    cap_control_power_report_set(NULL);
    cap_control_watch_present(NULL);
    asm_drop(true);   /* after the destroy: the MQTT task may be mid-message */
    pc_drop();
    handoff_clear();
    cap_control_critical_enter();
    memset(s_replies, 0, sizeof(s_replies));   /* the destroy above deleted whatever they were */
    s_replies_waiting = s_replies_lost = s_reply_early = 0;
    cap_control_critical_exit();
    cap_control_replies_hold(s_sink, false);
    heap_caps_free(s_device);
    s_device = NULL;
}

void mqtt_link_leave(void)
{
    if (s_connected) {
        stop();   /* not while it dials: that could hold the screen for seconds */
    }
}

const plug_api_t mqtt_link_api = {
    .init  = init,
    .view  = NULL,
    .event = NULL,
    .stop  = stop,
    .tick  = tick,
};
