/*
 * Every log line the panel writes, published to a broker - and one thing the
 * broker can say back: check for an update now.
 *
 * The log direction exists because the capability network stack has never
 * been observed completing a connection on real silicon. The one attempt
 * anybody has made - the plugin manager's store fetch - fails with
 * ESP_ERR_HTTP_CONNECT, a single code that covers DNS failure, TCP refusal
 * and a TLS handshake that ran out of time. The board has a screen and
 * ESP_LOG over a UART; the emulator has a structured record stream, a control
 * channel and a tree dump. The tier that needs the instrument least is the
 * one that has it.
 *
 * So: a wire off the board that carries what it is thinking - and, since the
 * wire is already open and already authenticated, a downlink for a person
 * testing on metal to say "now" instead of waiting up to a minute for
 * panel_ota.c's own timer. It is a trigger, not a second update path: the
 * subscriber below does nothing but call panel_ota_start(), the same
 * TLS-verified, probation-and-rollback install a button press or the watch
 * task would run. A compromised or spoofed publish to this topic can make a
 * board check for an update early - it cannot make it install anything that
 * check would not already have accepted.
 *
 * The transport is deliberately plaintext MQTT, which is a constraint this
 * tree otherwise refuses - mosquitto's own config says "no plaintext listener
 * at all", and it is right for a shipped fleet. It is wrong for this job.
 * Debugging a TLS handshake failure over a transport that is itself TLS makes
 * the instrument share a failure mode with the thing being measured, and a
 * silent instrument is worse than none. The broker still demands credentials
 * and still confines a device to its own disp/<id>/ subtree - up/ to publish,
 * dn/ to read - so what is given up is confidentiality on the wire, not
 * access control.
 *
 * None of this belongs in an image a person is asked to trust. It is off
 * unless a build turns it on, which is what the empty default below is for.
 */
#include "crash_report.h"
#include "panel.h"
#include "panel_ota_mqtt.h"
#include "panel_plug_mqtt.h"
#include "panel_plug_req.h"
#include "panel_setup_mqtt.h"
#include "panel_wdog.h"

/* ESP_PLATFORM, not PANEL_SIM.
 *
 * The host tier compiles this file even though CMakeLists puts it in the
 * hardware branch: harness.py parses PANEL_SRCS by pulling every quoted name
 * out of the set(), and it cannot see the if/else around them - which is what
 * the "nothing but quoted names" note above that set() is really telling you.
 * PANEL_SIM is no help either, because the host tier leaves it undefined, so
 * a !PANEL_SIM guard is *true* there.
 *
 * ESP_PLATFORM is the honest question: it is defined by the IDF toolchain and
 * by nothing else, and mqtt_client.h exists exactly when it is. On the host
 * the file becomes the stub at the bottom, which keeps the one call site
 * linking without asking main.c to know which tier it is on. */
#ifdef ESP_PLATFORM

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "mqttlog";

/* Supplied at build time or not at all.
 *
 * The password is not in this file and must never be: this repository is
 * public - it serves the store from GitHub Pages - so a credential committed
 * here is a credential published, and the broker's authentication would be
 * decoration. panel/main/CMakeLists.txt passes these through from the
 * environment, the same shape PANEL_STORE_ORIGIN already uses for the bench.
 *
 * With no URI compiled in, everything below is inert and says so once. That
 * is the state every image is in unless somebody deliberately built one for
 * debugging. */
#ifndef PANEL_MQTT_URI
#define PANEL_MQTT_URI ""
#endif
#ifndef PANEL_MQTT_USER
#define PANEL_MQTT_USER ""
#endif
#ifndef PANEL_MQTT_PASS
#define PANEL_MQTT_PASS ""
#endif
#ifndef PANEL_MQTT_CN
#define PANEL_MQTT_CN ""
#endif
#ifdef PANEL_MQTT_TLS
extern const char panel_mqtt_ca_start[] asm("_binary_panel_mqtt_ca_pem_start");
#endif

/* One line, and the queue that holds them.
 *
 * 160 bytes takes a log line with its tag and timestamp; the few that are
 * longer are truncated rather than split, because a truncated line is still
 * readable and a split one interleaves with whatever another task wrote next.
 *
 * 48 of them is about a second of a chatty boot. The queue is the back
 * pressure: when it is full the hook drops the line and never blocks. A log
 * call that waits on a network is a log call that changes the timing of the
 * thing it is measuring, and the whole point here is to watch a race between
 * an association callback and a fetch. Dropping is visible - the drop counter
 * goes out with the next line - and stalling would not be.
 *
 * Not LINE_MAX: <limits.h> already owns that name, and something newly
 * pulled in transitively now defines it before this file's own #define
 * gets a chance to - a redefinition error under -Werror since ESP-IDF 6.1's
 * toolchain, on a name that was never this file's to take. */
#define MQTT_LOG_LINE_MAX 160
#define QUEUE_LEN 48

typedef struct { char s[MQTT_LOG_LINE_MAX]; } line_t;

static QueueHandle_t          s_q;
static esp_mqtt_client_handle_t s_cli;
static TaskHandle_t           s_pub;
static vprintf_like_t         s_prev;
static volatile uint32_t      s_dropped;
static char                   s_topic[64];
static char                   s_alive[64];   /* @req DEV-27: a QoS 1 beat whose PUBACK is an event on an idle link */
static volatile bool          s_connected;

/* Who this client is on the broker, as the control link decides it for its own. @req DEV-35
 * The ident id names the session once the key exists ("<ident>-log", so two panels sharing a username never take
 * over each other's), and the topics once the broker hands a probe on disp/<ident>/up/probe back; a grant is kept in
 * NVS and used from the next boot. */
#define KEY_ID_LENGTH 32
__attribute__((weak)) esp_err_t cap_ident_id(char out[KEY_ID_LENGTH + 1]);   // namecheck: ok the capability's own function
#define GRANT_NAMESPACE "mqttlog"
#define GRANT_KEY "ns"
static const char            *s_username;
static char                   s_client_id[KEY_ID_LENGTH + 8];
static bool                   s_client_named_by_key;
static char                   s_key_id[KEY_ID_LENGTH + 1];
static char                   s_probe[KEY_ID_LENGTH + 16];
static char                   s_probe_said[16];
static volatile bool          s_probe_seen;
static unsigned               s_probe_round;
static int                    s_probe_misses;   /* a grant is dropped after two rounds without an echo */
static esp_timer_handle_t     s_grant_timer;    /* writes the grant on esp_timer's internal-RAM stack */
static volatile bool          s_grant_wanted;

/* The downlink. One topic, one verb: "check now". */
static char                   s_ota_topic[64];
static panel_ota_cb_t         s_ui_cb;   /* whatever the caller wants driven on the glass */

/* Where DEV-14's binary push answers. @req DEV-14
 *
 * PROD-BLOCKER — this is the channel a firmware push reports on.
 *
 * Empty on any image that did not compile the push in, which is every image
 * but a bench one: panel_ota_mqtt.c's stubs answer `available()` false and
 * hand back an empty filter, so nothing below subscribes and nothing here
 * publishes. The receiver owns the protocol; this file owns the one broker
 * session it borrows.
 *
 * Everything the receiver decides comes out here, and that includes the two
 * refusals a board can now give without a transfer ever opening: that this
 * board is not an approved deployment target, and that an approve named
 * somebody else. A refusal nobody can read is the same as a push nobody
 * answered, which is bug #54. */
static char                   s_push_up[64];

/* Where PLG-46's plugin-module receiver answers - up/plug beside up/ota,
 * the same "empty means not compiled in" shape: panel_plug_mqtt.c's stubs
 * answer available() false and hand back an empty filter when
 * PANEL_MQTT_PLUG was not defined, so nothing below subscribes and nothing
 * here publishes. @req PLG-46 */
static char                   s_plug_up[64];

/* Where this board asks for a plugin, as opposed to where the receiver reports
 * on one: a child topic of up/plug rather than a second line on it, so a tool
 * can subscribe to disp/+/up/plug/request alone and answer every board that is
 * waiting, without filtering it back out of the receiver's own prose. The
 * payload is one JSON object (panel/main/plug_request.c) and nothing else ever
 * goes here. @req PLG-77 */
static char                   s_plug_req_up[80];

/* Where DEV-29's setup line answers, beside up/ota; empty without the receiver. */
static char                   s_setup_up[64];

/* QoS 0, and it has to be. This runs on esp-mqtt's own task - the event
 * handler is dispatched by esp_event_loop_run() from inside mqtt_task - so a
 * QoS 1 publish here would wait for a PUBACK that the same task has to read
 * off the socket. The log sink above makes the same choice for a different
 * reason and the note there says so. Shared by both receivers' say()
 * callbacks below - each just names which topic it answers on. */
static bool publish_line(const char *topic, const char *line)
{
    return s_cli && topic[0]
           && esp_mqtt_client_publish(s_cli, topic, line, (int) strlen(line), 0, 0) >= 0;
}

static void push_say(void *ctx, const char *line) { (void) ctx; publish_line(s_push_up, line); }
static void plug_say(void *ctx, const char *line) { (void) ctx; publish_line(s_plug_up, line); }
static bool plug_ask(void *ctx, const char *line) { (void) ctx; return s_connected && publish_line(s_plug_req_up, line); }
static bool log_say(const char *line) { return publish_line(s_topic, line); }
static void setup_say(const char *line) { publish_line(s_setup_up, line); }

/* What panel_ota_start() is handed for a trigger fired over MQTT.
 *
 * Every state panel_ota.c reaches through its own install/check path already
 * calls ESP_LOGI before it calls back here, so this line usually repeats
 * one the hook just queued - accepted, because the one path that does not
 * go through report() first is panel_ota_start()'s own early exit when
 * Wi-Fi is not up, which calls a progress callback directly and nothing
 * else. That is exactly the answer this trigger most needs to be able to
 * show on the wire - proof the check ran, now, not in a minute - so relaying
 * unconditionally here is what keeps it from going out silently, without
 * this file needing to know which of panel_ota.c's paths it came from. */
static void ota_relay(int pct, const char *state)
{
    ESP_LOGI(TAG, "%s (%d%%)", state, pct);
    if (s_ui_cb) {
        s_ui_cb(pct, state);
    }
}

/* The hook. Runs on whatever task called ESP_LOGx.
 *
 * It always calls the previous writer first, so the UART keeps working
 * exactly as before - this is an addition to the console, not a replacement
 * for it. A board being debugged over a wire is often also plugged in, and
 * the bring-up page's serial console reads the same stream.
 *
 * The guard is the important part. esp-mqtt logs, and it logs from the task
 * that publishes; without this, publishing a line would produce a line, which
 * would be published. Comparing task handles rather than setting a flag is
 * what makes that safe with several tasks logging at once: only the publisher
 * is muted, and only while it is the one talking. */
static int hook(const char *fmt, va_list ap)
{
    int n = s_prev ? s_prev(fmt, ap) : 0;

    if (!s_q || xTaskGetCurrentTaskHandle() == s_pub) {
        return n;
    }
    line_t l;
    va_list cp;
    va_copy(cp, ap);
    vsnprintf(l.s, sizeof(l.s), fmt, cp);
    va_end(cp);

    if (xQueueSend(s_q, &l, 0) != pdTRUE) {
        s_dropped++;
    }
    return n;
}

static bool grant_kept(void)
{
    char kept[KEY_ID_LENGTH + 1] = "";
    size_t size = sizeof kept;
    nvs_handle_t handle;
    if (nvs_open(GRANT_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_str(handle, GRANT_KEY, kept, &size) == ESP_OK;
    nvs_close(handle);
    return ok && s_key_id[0] && strcmp(kept, s_key_id) == 0;
}

static void grant_write(void *unused)
{
    (void) unused;
    nvs_handle_t handle;
    if (nvs_open(GRANT_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    esp_err_t written = s_grant_wanted ? nvs_set_str(handle, GRANT_KEY, s_key_id) : nvs_erase_key(handle, GRANT_KEY);
    if (written == ESP_OK) {
        nvs_commit(handle);
    }
    nvs_close(handle);
}

/* A flash write asserts on a PSRAM stack, the publisher's: esp_timer's task writes. Busy or absent: the next round asks again. @req DEV-35 */
static void grant_keep(bool granted)
{
    s_grant_wanted = granted;
    if (s_grant_timer) {
        esp_timer_start_once(s_grant_timer, 0);
    }
}

static void client_config(esp_mqtt_client_config_t *config)
{
    *config = (esp_mqtt_client_config_t) {
        .broker.address.uri = PANEL_MQTT_URI,
        .credentials = {
            .username = PANEL_MQTT_USER,
            .authentication.password = PANEL_MQTT_PASS,
            .client_id = s_client_id,
        },
    };
#ifdef PANEL_MQTT_TLS
    /* @req PLAB-30. A NodePort address is not in the cert; the CN is what is verified. */
    config->broker.verification.certificate = panel_mqtt_ca_start;
    config->broker.verification.common_name = PANEL_MQTT_CN[0] ? PANEL_MQTT_CN : NULL;
#endif
}

/* The session's name: "<ident>-log" once the key exists. The first key of a panel's life renames a running client;
 * esp-mqtt reads the config again on start. Publisher task. @req DEV-35 */
static void name_session(void)
{
    if (s_client_named_by_key || !cap_ident_id || cap_ident_id(s_key_id) != ESP_OK) {
        if (!s_client_named_by_key && !s_client_id[0]) {
            snprintf(s_client_id, sizeof(s_client_id), "%s-log", s_username);
        }
        return;
    }
    snprintf(s_client_id, sizeof(s_client_id), "%s-log", s_key_id);
    snprintf(s_probe, sizeof(s_probe), "disp/%s/up/probe", s_key_id);
    s_client_named_by_key = true;
    if (s_cli) {
        esp_mqtt_client_config_t renamed;
        client_config(&renamed);   /* whole: esp_mqtt_set_config() also resets what it is not given */
        ESP_LOGI(TAG, "the key exists: dialling again as %s", s_client_id);
        esp_mqtt_client_stop(s_cli);
        esp_mqtt_set_config(s_cli, &renamed);
        esp_mqtt_client_start(s_cli);
    }
}

/* One probe round per beat: the last round's verdict kept for the next boot, then a fresh nonce. @req DEV-35 */
static void probe_step(void)
{
    if (!s_client_named_by_key) {
        return;
    }
    s_probe_misses = s_probe_said[0] && !s_probe_seen ? s_probe_misses + 1 : 0;
    if (s_probe_said[0] && (s_probe_seen || s_probe_misses >= 2)) {
        bool was = grant_kept();
        if (s_probe_seen != was) {
            grant_keep(s_probe_seen);
            ESP_LOGI(TAG, "the broker %s disp/%s/: from the next boot this log answers under %s", s_probe_seen ? "grants" : "no longer grants",
                     s_key_id, s_probe_seen ? "it" : "the username");
        }
    }
    s_probe_seen = false;
    snprintf(s_probe_said, sizeof(s_probe_said), "log-%u", ++s_probe_round);
    esp_mqtt_client_subscribe(s_cli, s_probe, 0);   /* again each round: one refused before a grant stays refused */
    esp_mqtt_client_enqueue(s_cli, s_probe, s_probe_said, 0, 0, 0, true);
}

static void pub_task(void *arg)
{
    (void) arg;
    line_t l;
    int64_t beat_us = 0, named_us = 0;
    for (;;) {
        bool got = xQueueReceive(s_q, &l, pdMS_TO_TICKS(s_client_named_by_key ? 60000 : 5000)) == pdTRUE;
        int64_t now = esp_timer_get_time();
        if (!s_client_named_by_key && now - named_us >= 5000000LL) {
            named_us = now;   /* connected or not: two sessions under one name keep each other down */
            name_session();
        }
        if (s_connected && now - beat_us >= 60000000LL) {
            beat_us = now;
            esp_mqtt_client_enqueue(s_cli, s_alive, "1", 1, 1, 0, true);
            probe_step();
        }
        if (!got || !s_connected) {
            continue;           /* nothing to do with it; the UART still had it */
        }
        /* Report what was lost, beside a line that survived, so a gap in the
         * stream is stated rather than inferred from a jump in timestamps. */
        uint32_t d = s_dropped;
        if (d) {
            s_dropped -= d;
            char note[64];
            int m = snprintf(note, sizeof(note), "[mqttlog dropped %u lines]\n",
                             (unsigned) d);
            esp_mqtt_client_publish(s_cli, s_topic, note, m, 0, 0);
        }
        esp_mqtt_client_publish(s_cli, s_topic, l.s, (int) strlen(l.s), 0, 0);
    }
}

/* One message: the dn/ota trigger, else a push receiver's, fragments and all. */
static void on_data(esp_mqtt_event_handle_t ev)
{
    size_t probe_length = strlen(s_probe);
    if (probe_length && ev->topic && (size_t) ev->topic_len == probe_length && !memcmp(ev->topic, s_probe, probe_length)) {
        size_t said = strlen(s_probe_said);   /* @req DEV-35: our own nonce back is the grant; the link's is not ours */
        if (said && (size_t) ev->data_len == said && !memcmp(ev->data, s_probe_said, said)) {
            s_probe_seen = true;
        }
        return;
    }
    /* ev->topic is not NUL-terminated - it points into esp-mqtt's own
     * receive buffer, sized to this one message - so the comparison is
     * length-bounded rather than a strcmp. Payload is not inspected:
     * arriving on this topic, authenticated as this device's downlink,
     * is the whole message. There is only one verb. */
    if (ev->topic && ev->topic_len == (int) strlen(s_ota_topic)
        && !memcmp(ev->topic, s_ota_topic, ev->topic_len)) {
        ESP_LOGI(TAG, "ota check requested over mqtt");
        panel_ota_start(ota_relay);
        return;
    }
    /* The rest is a receiver's, continuation pieces (no topic) included: each
     * claims only its own subtree, tried in order. @req DEV-14 @req PLG-46 @req DEV-29 */
    if (!panel_ota_mqtt_data(ev->topic, ev->topic_len, ev->data, ev->data_len,
                             ev->current_data_offset, ev->total_data_len) &&
        !panel_setup_mqtt_data(ev->topic, ev->topic_len, ev->data, ev->data_len,
                               ev->current_data_offset, ev->total_data_len, ev->retain)) {
        panel_plug_mqtt_data(ev->topic, ev->topic_len, ev->data, ev->data_len,
                             ev->current_data_offset, ev->total_data_len);
    }
}

static void on_mqtt(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void) arg; (void) base;
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t) data;
    switch ((esp_mqtt_event_id_t) id) {
    /* Only events the broker caused feed the watchdog; a failing reconnect's ERROR and DISCONNECTED do not. @req DEV-27 */
    case MQTT_EVENT_PUBLISHED:
    case MQTT_EVENT_SUBSCRIBED:
        panel_wdog_mqtt_event();
        break;
    case MQTT_EVENT_CONNECTED:
        panel_wdog_mqtt_event();
        s_connected = true;
        s_probe_said[0] = '\0';   /* a round open across a reconnect proves nothing */
        /* QoS 0: a dropped trigger costs nothing the watch task's own
         * timer does not already cover within the next minute, and this
         * exists so a person does not have to wait that minute - not so a
         * publish is guaranteed delivery. */
        esp_mqtt_client_subscribe(s_cli, s_ota_topic, 0);
        crash_report_publish(log_say);   /* @req DEV-21 */
        /* One more filter, and only on an image that asked for it:
         * disp/<id>/dn/ota/+ , which is begin, data and end in one
         * subscription and stays inside the `pattern read disp/%u/dn/#` the
         * broker's ACL already grants. QoS 1 here, unlike the trigger above:
         * a dropped trigger costs a minute, a dropped chunk costs the whole
         * image - and the receiver refuses a chunk that does not start where
         * the last one ended rather than papering over the hole. @req DEV-14 */
        if (panel_ota_mqtt_available()) {
            esp_mqtt_client_subscribe(s_cli, panel_ota_mqtt_filter(), 1);
        }
        /* Same shape, one topic subtree over: disp/<id>/dn/plug/+ for a
         * plugin module instead of a whole image. QoS 1 for the same reason
         * - a dropped chunk costs the whole module. @req PLG-46 */
        if (panel_plug_mqtt_available()) {
            esp_mqtt_client_subscribe(s_cli, panel_plug_mqtt_filter(), 1);
        }
        /* disp/<id>/dn/setup/+ on the same terms; the broker answering at
         * all is what ends a configuration's trial. @req DEV-29 */
        if (panel_setup_mqtt_filter()[0]) {
            esp_mqtt_client_subscribe(s_cli, panel_setup_mqtt_filter(), 1);
            panel_setup_mqtt_connected();
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        /* A transfer in flight cannot survive the session it arrived on: the
         * publisher's next chunk would land after a gap nothing can fill, and
         * an esp_ota handle left open holds the update partition and
         * panel_ota.c's in-progress flag until the next reboot. @req DEV-14 */
        panel_ota_mqtt_reset("the broker session dropped");
        /* Same reason, PluginFS's write session in place of the OTA update
         * partition. @req PLG-46 */
        panel_plug_mqtt_reset("the broker session dropped");
        break;
    case MQTT_EVENT_DATA:
        panel_wdog_mqtt_event();
        if (ev) {
            on_data(ev);
        }
        break;
    default: break;
    }
}

static void name_topics(const char *id)
{
    snprintf(s_topic, sizeof(s_topic), "disp/%s/up/log", id);
    snprintf(s_alive, sizeof(s_alive), "disp/%s/up/alive", id);
    snprintf(s_ota_topic, sizeof(s_ota_topic), "disp/%s/dn/ota", id);
    snprintf(s_push_up, sizeof(s_push_up), "disp/%s/up/ota", id);
    snprintf(s_plug_up, sizeof(s_plug_up), "disp/%s/up/plug", id);
    snprintf(s_plug_req_up, sizeof(s_plug_req_up), "disp/%s/up/plug/request", id);
    if (panel_setup_mqtt_available()) {
        snprintf(s_setup_up, sizeof(s_setup_up), "disp/%s/up/setup", id);   /* @req DEV-29 */
    }
}

void panel_mqtt_log_start(const char *device_id, panel_ota_cb_t progress)
{
    if (s_cli) {
        return;
    }
    if (PANEL_MQTT_URI[0] == '\0') {
        ESP_LOGI(TAG, "no broker compiled in; logs stay on the console");
        return;
    }
    /* The ACL grants disp/%u/ and, once bound, disp/<ident>/; any other namespace is refused, so the topics are
     * the username's unless a probe proved the ident id's (DEV-35). */
    s_username = (device_id && device_id[0]) ? device_id : PANEL_MQTT_USER;
    name_session();
    const char *id = grant_kept() ? s_key_id : s_username;   /* @req DEV-35 */
    name_topics(id);
    s_ui_cb = progress;

    /* @req DEV-14 — PROD-BLOCKER. Inert, and silent, unless the image was
     * built with PANEL_MQTT_OTA; when it was, the receiver logs one line
     * naming itself, what it costs, and whether this board has been approved
     * as a deployment target. Bound before the client starts so the first
     * CONNECTED already has a filter to subscribe - which is one filter for
     * begin/data/end and for approve/revoke alike, because the verb is the
     * last topic segment and the ACL grant is the same. */
    panel_ota_mqtt_bind(id, push_say, NULL);
    /* @req PLG-46. Inert unless PANEL_MQTT_PLUG was defined; when it was,
     * mounts PluginFS against the real backend (or says why it could not)
     * and reuses the approval panel_ota_mqtt_bind() above already reads. */
    panel_plug_mqtt_bind(id, plug_say, NULL);
    panel_setup_mqtt_bind(id, setup_say);   /* @req DEV-29: inert unless PANEL_MQTT_OTA */
    /* @req PLG-77. The other direction on the same subtree: the receiver above
     * takes a push, this takes the board's own ask for one out to whoever is
     * watching. The sink only - which capability this application fills, and
     * when relative to plug_start_all(), is main.c's to say
     * (panel_plug_req_publish). */
    panel_plug_req_bind(plug_ask, NULL);

    /* 7.7 KB of lines and the publisher's stack go to PSRAM where there is
     * some: neither is touched with the flash cache off - the hook runs only
     * from a log call, and the publisher writes no flash (grant_keep). */
    const esp_timer_create_args_t grant_args = { .callback = grant_write, .name = "mqttlog_grant" };
    esp_timer_create(&grant_args, &s_grant_timer);
    s_q = xQueueCreateWithCaps(QUEUE_LEN, sizeof(line_t), MALLOC_CAP_SPIRAM);
    if (!s_q) {
        s_q = xQueueCreate(QUEUE_LEN, sizeof(line_t));
    }
    if (!s_q) {
        ESP_LOGW(TAG, "no room for the queue; logs stay on the console");
        return;
    }
    /* Two clients, one credential: a broker drops a session when another CONNECTs under its client id
     * [MQTT-3.1.4-2], so the control link's is the bare id and this one takes "-log" (name_session()).
     * @req DEV-13 */
    esp_mqtt_client_config_t config;
    client_config(&config);
    s_cli = esp_mqtt_client_init(&config);
    if (!s_cli) {
        ESP_LOGW(TAG, "client would not init; logs stay on the console");
        return;
    }
    esp_mqtt_client_register_event(s_cli, ESP_EVENT_ANY_ID, on_mqtt, NULL);
    esp_mqtt_client_start(s_cli);

    /* 4 KB, and started before the hook is installed so there is a consumer
     * for the first line the hook produces. */
    BaseType_t up = pdFAIL;
#if CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    up = xTaskCreateWithCaps(pub_task, "mqttlog", 4096, NULL, 3, &s_pub, MALLOC_CAP_SPIRAM);
#endif
    if (up != pdPASS && xTaskCreate(pub_task, "mqttlog", 4096, NULL, 3, &s_pub) != pdPASS) {
        ESP_LOGW(TAG, "no room for the task; logs stay on the console");
        return;
    }
    s_prev = esp_log_set_vprintf(hook);
    ESP_LOGI(TAG, "publishing this panel's log to %s", s_topic);
}

#else  /* !ESP_PLATFORM */

/* The host tier has no broker and no need of one: it is a process on a
 * workstation with a console already attached. The stub exists so the single
 * call in main.c links on every tier. */
void panel_mqtt_log_start(const char *device_id, panel_ota_cb_t progress)
{
    (void) device_id;
    (void) progress;
}

#endif /* ESP_PLATFORM */
