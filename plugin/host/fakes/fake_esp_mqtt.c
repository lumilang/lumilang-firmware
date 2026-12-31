/*
 *
 * The double behind `mqtt_client.h` - not a `caps/` capability (mqtt-link's
 * own manifest says why: one consumer), so this follows the same shape one
 * level down, the way `plugin/host/shim/mqtt_client.h` next to this file
 * does. Four properties, same as every double in this directory: scriptable,
 * recording, fault-injecting, and faithful to what mqtt_link.c actually
 * calls (fakes.h's header explains the fourth at length; nothing here
 * repeats it).
 *
 * What this is a double *for*: the broker, not the network. cap_tcp's own
 * double already answers "is the link up" (fake_tcp_set_up); this double
 * starts from "the link is up" and answers what esp-mqtt's client object
 * would do once it exists - connect, disconnect, receive, publish, and fail
 * to start at all. Nothing here opens a socket.
 *
 * Every client is a real allocation, freed on esp_mqtt_client_destroy() -
 * mqtt_link.c's own retry loop (wait_for_link() in mqtt_link.c, DEV-13) goes
 * through init()/register_event()/start()/destroy() once per attempt, so a
 * double that reused one static handle across retries would not notice a
 * leaked or double-freed client the way this one can (fake_mqtt_leaks()).
 */
#include "mqtt_client.h"
#include "mbedtls/ssl.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "fakes.h"

/* What mqtt-link's CMakeLists embeds from MQTT_LINK_CA (the host has no
 * target_add_binary_data). PEM-shaped so an mqtts:// test gets past
 * mqtt-link's "no CA in this image" refusal; nothing here verifies it. */
const char host_broker_ca[] asm("_binary_broker_ca_pem_start") =
    "-----BEGIN CERTIFICATE-----\nhost double, not a certificate\n"
    "-----END CERTIFICATE-----\n";

struct esp_mqtt_client {
    esp_event_handler_t handler;
    void                *handler_arg;
    bool                 started;
    char                 uri[160];
    char                 username[64];
    char                 client_id[64];
    struct esp_mqtt_client *next;   /* s_clients */
};

/* What a test says before the call happens. */
static bool      s_init_fail;
static esp_err_t s_register_fail = ESP_OK;
static int       s_start_fail_times;
static esp_err_t s_start_fail_err = ESP_FAIL;

/* What actually happened, for a test to assert on. */
static int  s_init_calls, s_start_calls, s_register_calls;
static int  s_destroy_calls, s_live_clients;
static int  s_publish_count, s_subscribe_count, s_unsubscribe_count;
/* The last eight publishes, newest at (s_publish_count - 1) % 8: one
 * connect publishes several topics, and a test asks for each by name. */
typedef struct {
    char topic[128];
    char uri[160];       /* the client that sent it */
    char payload[640];   /* the longest announce, every class in its display, whole (DEV-25) */
    int  qos, retain;
} pub_t;
static pub_t s_pub[8];
static const pub_t s_no_pub;
static char s_last_subscribe_topic[128];
/* The will the last client was configured with. */
static char s_will_topic[128], s_will_msg[64];
static int  s_will_qos, s_will_retain;
static int  s_last_subscribe_qos;
static struct { char topic[128]; int qos, message_id; } s_sub_qos[12];   /* the newest subscribe on each topic */
/* A watch on whose name the client dials and speaks under: anything else is a stray, and the first is kept. */
static char s_watch[64];
static int  s_strays;
static char s_first_stray[128];
static void stray(const char *what)
{
    if (s_watch[0] && !s_strays++) {
        snprintf(s_first_stray, sizeof s_first_stray, "%s", what ? what : "(null)");
    }
}
static void watch_topic(const char *topic)
{
    char prefix[80];
    snprintf(prefix, sizeof prefix, "disp/%s/", s_watch);
    if (s_watch[0] && (!topic || strncmp(topic, prefix, strlen(prefix)))) {
        stray(topic);
    }
}
static void watch_config(const esp_mqtt_client_config_t *config)
{
    if (s_watch[0] && (!config->credentials.client_id || strcmp(config->credentials.client_id, s_watch))) {
        stray(config->credentials.client_id);
    }
    if (config->session.last_will.topic && config->session.last_will.topic[0]) {
        watch_topic(config->session.last_will.topic);
    }
}
static bool s_last_keeps_session;   /* config->session.disable_clean_session */
static int s_last_timeout_ms;       /* config->network.timeout_ms */
static int s_last_reconnect_ms;     /* config->network.reconnect_timeout_ms */
static bool s_last_auto_reconnect = true;   /* !config->network.disable_auto_reconnect */
static int s_reconnect_refuse;      /* esp_mqtt_client_reconnect() fails this many times */
static int s_reconnect_calls;       /* esp_mqtt_client_reconnect() */
static int  s_session_present;       /* the next CONNECTED event's flag */
/* What the last client was asked to size its two buffers to. Recorded
 * because on a device these are two internal-RAM allocations made inside
 * esp_mqtt_client_init(), and this is the only tier that can check what
 * mqtt_link.c asks for without a board on the other end. */
static int  s_last_buffer_size, s_last_out_buffer_size;

/* The live client fake_mqtt_connect() and friends speak to: the newest, or the one fake_mqtt_speak_as() names. Cleared
 * in destroy(), which frees it. */
static esp_mqtt_client_handle_t s_current;
static esp_mqtt_client_handle_t s_clients;   /* every live one, newest first */

/* The URI of the most recently *configured* client, live or not - a copy,
 * not a pointer into the (possibly already-freed) client struct, so
 * fake_mqtt_last_uri() can answer for an attempt that failed and was
 * destroyed, same as one still running. */
static char s_last_uri[160];
static char s_last_user[64], s_last_client[64], s_last_cn[96];
static esp_err_t (*s_last_attach)(void *conf);   /* the esp-tls hook the last client was given */
static bool s_last_ca_buf;
/* The client certificate and key the last client was given, copied: the plugin frees its own after the destroy. */
static uint8_t s_last_cert[800], s_last_key[160];
static size_t  s_last_cert_len, s_last_key_len;
static bool    s_last_pw;

/* esp-mqtt v1.1.0's fragmented_msg_data_offset, modelled: a fragmented enqueue leaves it set, and a direct publish
 * then sends `length - offset` payload bytes and the rest again; the stray bytes are counted. Matched QEMU +
 * mosquitto 2.1.2 to the byte (2026-10 square screen faults). */
static long s_frag_off;
static int  s_stray_bytes;

/* @mirrors esp-mqtt v1.1.0 mqtt_client.c esp_mqtt_task() and lib/mqtt_outbox.c, when a test turns it on: a loop pass
 * deletes every message whose tick is over OUTBOX_EXPIRED_TIMEOUT_MS old, sent or not, saying nothing; reads one
 * packet; sends the first queued message (QoS 0: deleted, QoS 1: ticked anew, kept for its PUBACK); then polls up to
 * MQTT_POLL_READ_TIMEOUT_MS for input. Off, a QoS 1 message's PUBACK is raised at the next pump instead. */
#define OUTBOX_EXPIRED_MS 30000
#define POLL_READ_MS      1000
typedef struct outbox_item {
    struct outbox_item *next;
    int     message_id, qos, size;
    bool    sent;
    int64_t tick_us, acknowledged_us;
    char   *topic, *payload;
} outbox_item_t;
static outbox_item_t *s_outbox;
static int  s_round_trip_ms = -1;
static bool s_link_drops;   /* what is sent never reaches the broker, so no PUBACK comes */
static int  s_expired;
static void (*s_wire)(const char *topic, const char *payload);
static int  s_unacknowledged[16], s_unacknowledged_count;
static bool s_acknowledge_at_once;
static esp_timer_handle_t s_acknowledge_timer;

static void item_free(outbox_item_t *item);

static void outbox_clear(void)
{
    while (s_outbox) {
        outbox_item_t *item = s_outbox;
        s_outbox = item->next;
        item_free(item);
    }
    s_unacknowledged_count = 0;
    s_acknowledge_at_once = false;
}

static void frag_build(const char *topic, int n, int qos, bool direct)
{
    int out = s_last_out_buffer_size > 0 ? s_last_out_buffer_size : 1024;
    long len = 5 + 2 + (long) strlen(topic ? topic : "") + (qos ? 2 : 0);   /* MQTT_MAX_FIXED_HEADER_SIZE 5 */
    bool frag = len + n > out;
    long total = len - 5 + n;
    if (frag) {
        s_frag_off = len;
    }
    int lb = total < 128 ? 1 : total < 16384 ? 2 : total < 2097152 ? 3 : 4;
    s_frag_off -= 4 - lb;
    long length = (frag ? out - 5 : len - 5 + n) + lb + 1;
    if (direct) {
        long sent = length - s_frag_off;
        if (n - sent > 0) {
            s_stray_bytes += (int) (n - sent);
        }
        s_frag_off = 0;
    }
}

int fake_mqtt_stray_bytes(void) { return s_stray_bytes; }

/* esp-mqtt's API lock, held by its own task through a network wait: a call from any other task waits it out on the
 * harness clock; a call inside a delivered event is that task's own, which already holds it.
 * @mirrors esp-mqtt v1.1.0 MQTT_API_LOCK: xSemaphoreTakeRecursive(api_lock, portMAX_DELAY) */
static int64_t s_lock_until_us, s_lock_waited_us;
static int     s_in_event;

void fake_mqtt_hold_lock_ms(int ms) { s_lock_until_us = esp_timer_get_time() + (int64_t) ms * 1000; }
long fake_mqtt_lock_waited_ms(void) { return (long) (s_lock_waited_us / 1000); }

static void api_lock(void)
{
    int64_t now = esp_timer_get_time();
    if (!s_in_event && now < s_lock_until_us) {
        s_lock_waited_us += s_lock_until_us - now;
        host_clock_advance_us(s_lock_until_us - now);
    }
}

void fake_mqtt_reset(void)
{
    outbox_clear();
    s_round_trip_ms = -1;
    s_link_drops = false;
    s_expired = 0;
    s_wire = NULL;
    s_lock_until_us = s_lock_waited_us = 0;
    s_in_event = 0;
    s_frag_off = 0;
    s_stray_bytes = 0;
    s_init_fail = false;
    s_register_fail = ESP_OK;
    s_start_fail_times = 0;
    s_start_fail_err = ESP_FAIL;
    s_init_calls = s_start_calls = s_register_calls = 0;
    s_last_attach = NULL;
    s_last_ca_buf = false;
    s_destroy_calls = s_live_clients = 0;
    s_publish_count = s_subscribe_count = s_unsubscribe_count = 0;
    s_watch[0] = '\0';
    s_strays = 0;
    memset(s_pub, 0, sizeof(s_pub));
    s_will_topic[0] = s_will_msg[0] = '\0';
    s_will_qos = s_will_retain = 0;
    s_last_subscribe_topic[0] = '\0';
    s_last_subscribe_qos = 0;
    s_last_keeps_session = false;
    s_last_auto_reconnect = true;
    s_reconnect_calls = 0;
    s_reconnect_refuse = 0;
    s_session_present = 0;
    memset(s_sub_qos, 0, sizeof s_sub_qos);
    s_last_buffer_size = s_last_out_buffer_size = 0;
    s_current = NULL;
    s_last_uri[0] = s_last_user[0] = s_last_client[0] = s_last_cn[0] = '\0';
    s_last_cert_len = s_last_key_len = 0;
    s_last_pw = false;
}

static size_t take(uint8_t *dst, size_t cap, const char *src, size_t n)
{
    if (!src || n > cap) {
        return 0;
    }
    memcpy(dst, src, n);
    return n;
}

static void record_authentication(const typeof(((esp_mqtt_client_config_t *) 0)->credentials.authentication) *au)
{
    s_last_pw = au->password && au->password[0];
    s_last_cert_len = take(s_last_cert, sizeof s_last_cert, au->certificate, au->certificate_len);
    s_last_key_len = take(s_last_key, sizeof s_last_key, au->key, au->key_len);
}

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config)
{
    s_init_calls++;
    if (s_init_fail || !config) {
        return NULL;
    }
    struct esp_mqtt_client *c = calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    snprintf(c->uri, sizeof(c->uri), "%s", config->broker.address.uri ?
             config->broker.address.uri : "");
    snprintf(c->username, sizeof(c->username), "%s", config->credentials.username ?
             config->credentials.username : "");
    snprintf(c->client_id, sizeof(c->client_id), "%s", config->credentials.client_id ?
             config->credentials.client_id : "");
    snprintf(s_last_uri, sizeof(s_last_uri), "%s", c->uri);
    snprintf(s_last_user, sizeof(s_last_user), "%s", c->username);
    snprintf(s_last_client, sizeof(s_last_client), "%s", c->client_id);
    snprintf(s_last_cn, sizeof(s_last_cn), "%s",
             config->broker.verification.common_name ?
             config->broker.verification.common_name : "");
    record_authentication(&config->credentials.authentication);
    s_last_attach = config->broker.verification.crt_bundle_attach;
    s_last_ca_buf = config->broker.verification.certificate != NULL;
    s_last_keeps_session = config->session.disable_clean_session;
    s_last_reconnect_ms = config->network.reconnect_timeout_ms;
    s_last_timeout_ms = config->network.timeout_ms;
    s_last_auto_reconnect = !config->network.disable_auto_reconnect;
    s_last_buffer_size = config->buffer.size;
    s_last_out_buffer_size = config->buffer.out_size;
    const char *wt = config->session.last_will.topic, *wm = config->session.last_will.msg;
    int wn = config->session.last_will.msg_len;
    snprintf(s_will_topic, sizeof(s_will_topic), "%s", wt ? wt : "");
    snprintf(s_will_msg, sizeof(s_will_msg), "%.*s",
             wm ? (wn > 0 ? wn : (int) strlen(wm)) : 0, wm ? wm : "");
    watch_config(config);
    s_will_qos = config->session.last_will.qos;
    s_will_retain = config->session.last_will.retain;
    s_live_clients++;
    c->next = s_clients;
    s_clients = s_current = c;
    return c;
}

esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client,
                                         esp_mqtt_event_id_t event,
                                         esp_event_handler_t event_handler,
                                         void *event_handler_arg)
{
    (void) event;   /* mqtt_link.c always registers ESP_EVENT_ANY_ID */
    s_register_calls++;
    if (!client) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_register_fail != ESP_OK) {
        return s_register_fail;
    }
    client->handler = event_handler;
    client->handler_arg = event_handler_arg;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_unregister_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event,
                                           esp_event_handler_t event_handler)
{
    (void) event;
    client->handler = client->handler == event_handler ? NULL : client->handler;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client)
{
    s_start_calls++;
    if (!client) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_start_fail_times > 0) {
        s_start_fail_times--;
        return s_start_fail_err;
    }
    client->started = true;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client)
{
    if (!client) {
        return ESP_ERR_INVALID_ARG;
    }
    api_lock();
    client->started = false;
    return ESP_OK;
}

int esp_mqtt_client_get_outbox_size(esp_mqtt_client_handle_t client)
{
    (void) client;
    api_lock();
    int bytes = 0;
    for (outbox_item_t *item = s_outbox; item; item = item->next) {
        bytes += item->size;
    }
    return bytes;
}

esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client)
{
    if (!client) {
        return ESP_ERR_INVALID_ARG;
    }
    s_destroy_calls++;
    s_live_clients--;
    outbox_clear();   /* esp-mqtt deletes the outbox with the client */
    for (esp_mqtt_client_handle_t *link = &s_clients; *link; link = &(*link)->next) {
        if (*link == client) {
            *link = client->next;
            break;
        }
    }
    if (client == s_current) {
        /* s_last_uri already holds a copy of what this client was
         * configured with (taken at init()), so fake_mqtt_last_uri() can
         * still answer for the attempt that just failed - without keeping a
         * pointer into the memory this call is about to free. */
        s_current = NULL;
    }
    free(client);
    return ESP_OK;
}

static void (*s_mid_subscribe)(void);
void fake_mqtt_mid_subscribe(void (*once)(void)) { s_mid_subscribe = once; }

int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client,
                              const char *topic, int qos)
{
    if (!client || !client->started) {
        return -1;
    }
    api_lock();
    s_frag_off = -3;   /* mqtt_reset_pending_message(), then the SUBSCRIBE's own fini_message() */
    watch_topic(topic);
    s_subscribe_count++;
    snprintf(s_last_subscribe_topic, sizeof(s_last_subscribe_topic), "%s",
             topic ? topic : "");
    s_last_subscribe_qos = qos;
    int slot = 0;
    while (slot < 11 && s_sub_qos[slot].topic[0] && strcmp(s_sub_qos[slot].topic, topic ? topic : "")) slot++;
    snprintf(s_sub_qos[slot].topic, sizeof s_sub_qos[slot].topic, "%s", topic ? topic : "");
    s_sub_qos[slot].qos = qos;
    s_sub_qos[slot].message_id = s_subscribe_count;
    void (*other_task)(void) = s_mid_subscribe;
    s_mid_subscribe = NULL;
    if (other_task) other_task();
    return s_subscribe_count;
}

static int record(esp_mqtt_client_handle_t client, const char *topic,
                  const char *data, int len, int qos, int retain)
{
    if (!client || !client->started) {
        return -1;
    }
    watch_topic(topic);
    pub_t *p = &s_pub[s_publish_count++ % 8];
    snprintf(p->topic, sizeof(p->topic), "%s", topic ? topic : "");
    snprintf(p->uri, sizeof(p->uri), "%s", client->uri);
    int n = (len > 0) ? len : (data ? (int) strlen(data) : 0);
    if (n >= (int) sizeof(p->payload)) {
        n = sizeof(p->payload) - 1;
    }
    if (data && n > 0) {
        memcpy(p->payload, data, n);
    }
    p->payload[n < 0 ? 0 : n] = '\0';
    p->qos = qos;
    p->retain = retain;
    return s_publish_count;
}

static void deliver(esp_mqtt_event_id_t id, char *topic, char *data, int data_length, int total_data_length,
                    int offset);
static int s_message_id;   /* the next event's msg_id */

static void acknowledge(int message_id)
{
    s_message_id = message_id;
    deliver(MQTT_EVENT_PUBLISHED, NULL, NULL, 0, 0, 0);
    s_message_id = 0;
}

void fake_mqtt_acknowledge(int message_id)
{
    acknowledge(message_id);
}

static void acknowledge_pending(void *unused)
{
    (void) unused;
    while (s_unacknowledged_count) {
        int message_id = s_unacknowledged[0];
        memmove(s_unacknowledged, s_unacknowledged + 1, (size_t) --s_unacknowledged_count * sizeof(int));
        acknowledge(message_id);
    }
}

static void outbox_add(const char *topic, const char *data, int length, int qos, int message_id)
{
    outbox_item_t *item = calloc(1, sizeof(*item));
    item->topic = strdup(topic ? topic : "");
    item->payload = strndup(data ? data : "", (size_t) length);
    item->message_id = message_id;
    item->qos = qos;
    item->size = length + (int) strlen(item->topic) + 4;
    item->tick_us = esp_timer_get_time();
    outbox_item_t **end = &s_outbox;
    while (*end) {
        end = &(*end)->next;
    }
    *end = item;
}

static void later_acknowledge(int message_id)
{
    if (s_unacknowledged_count == (int) (sizeof(s_unacknowledged) / sizeof(s_unacknowledged[0]))) {
        fprintf(stderr, "fake_esp_mqtt: over %d unacknowledged QoS 1 messages\n", s_unacknowledged_count);
        abort();
    }
    s_unacknowledged[s_unacknowledged_count++] = message_id;
    if (!s_acknowledge_timer) {
        esp_timer_create_args_t timer = {.callback = acknowledge_pending, .name = "fake-puback"};
        esp_timer_create(&timer, &s_acknowledge_timer);
    }
    esp_timer_start_once(s_acknowledge_timer, 0);
}

static int publish(esp_mqtt_client_handle_t client, const char *topic, const char *data, int len, int qos, int retain,
                   bool direct)
{
    api_lock();
    int r = record(client, topic, data, len, qos, retain);
    int length = len > 0 ? len : (data ? (int) strlen(data) : 0);
    if (r >= 0) {
        frag_build(topic, length, qos, direct);
    }
    if (r >= 0 && s_round_trip_ms >= 0 && !direct && !s_acknowledge_at_once) {
        outbox_add(topic, data, length, qos, r);
    } else if (r >= 0) {
        if (s_wire) {
            s_wire(topic, data ? data : "");
        }
        if (qos > 0 && s_acknowledge_at_once) {
            acknowledge(r);
        } else if (qos > 0 && !s_link_drops) {
            later_acknowledge(r);
        }
    }
    return r;
}

static void item_free(outbox_item_t *item)
{
    free(item->topic);
    free(item->payload);
    free(item);
}

/* mqtt_delete_expired_messages(): sent or not, and without a word. */
static void outbox_expire(int64_t now)
{
    for (outbox_item_t **at = &s_outbox; *at;) {
        outbox_item_t *item = *at;
        if (now - item->tick_us > (int64_t) OUTBOX_EXPIRED_MS * 1000) {
            *at = item->next;
            s_expired++;
            item_free(item);
        } else {
            at = &item->next;
        }
    }
}

/* mqtt_process_receive(): one packet, here a PUBACK that is due. */
static void outbox_receive(int64_t now)
{
    for (outbox_item_t **at = &s_outbox; *at; at = &(*at)->next) {
        outbox_item_t *item = *at;
        if (item->sent && item->acknowledged_us <= now) {
            *at = item->next;
            int message_id = item->message_id;
            item_free(item);
            acknowledge(message_id);
            return;
        }
    }
}

/* The first queued message out: QoS 0 deleted, QoS 1 ticked anew and kept for its PUBACK. */
static void outbox_send(int64_t now)
{
    for (outbox_item_t **at = &s_outbox; *at; at = &(*at)->next) {
        outbox_item_t *item = *at;
        if (item->sent) {
            continue;
        }
        if (s_wire && !s_link_drops) {
            s_wire(item->topic, item->payload);
        }
        if (item->qos == 0) {
            *at = item->next;
            item_free(item);
        } else {
            item->sent = true;
            item->tick_us = now;
            item->acknowledged_us = s_link_drops ? INT64_MAX : now + (int64_t) s_round_trip_ms * 1000;
        }
        return;
    }
}

/* One pass of esp_mqtt_task() in the CONNECTED state, then its poll: the clock moves by the poll's wait. */
static void outbox_pass(int64_t end_us)
{
    int64_t now = esp_timer_get_time();
    outbox_expire(now);
    outbox_receive(now);
    outbox_send(now);
    int64_t wake = now + (int64_t) POLL_READ_MS * 1000;
    for (outbox_item_t *item = s_outbox; item; item = item->next) {
        if (item->sent && item->acknowledged_us < wake) {
            wake = item->acknowledged_us > now ? item->acknowledged_us : now;
        }
    }
    host_clock_advance_us((wake < end_us ? wake : end_us) - now);
}

void fake_mqtt_outbox_model(int round_trip_ms) { s_round_trip_ms = round_trip_ms; }
void fake_mqtt_link_drops(bool drops) { s_link_drops = drops; }
void fake_mqtt_acknowledge_at_once(bool at_once) { s_acknowledge_at_once = at_once; }
void fake_mqtt_on_wire(void (*wire)(const char *topic, const char *payload)) { s_wire = wire; }
int  fake_mqtt_expired(void) { return s_expired; }

void fake_mqtt_run_ms(int ms)
{
    int64_t end_us = esp_timer_get_time() + (int64_t) ms * 1000;
    while (s_current && esp_timer_get_time() < end_us) {
        outbox_pass(end_us);
    }
}

int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic,
                            const char *data, int len, int qos, int retain)
{
    return publish(client, topic, data, len, qos, retain, true);
}

static const pub_t *newest(void)
{
    return s_publish_count ? &s_pub[(s_publish_count - 1) % 8] : &s_no_pub;
}

int esp_mqtt_client_unsubscribe(esp_mqtt_client_handle_t c, const char *t)
{
    if (!c || !c->started) {
        return -1;
    }
    (void) t;
    api_lock();
    s_frag_off = -3;   /* reset like a subscribe's, then the UNSUBSCRIBE's own fini_message() */
    return ++s_unsubscribe_count;
}

/* Recorded exactly as a publish is: the outbox is esp-mqtt's, and what
 * crosses to the broker is the same message either way. */
int esp_mqtt_client_enqueue(esp_mqtt_client_handle_t c, const char *t,
                            const char *d, int n, int q, int r, bool store)
{
    (void) store;
    return publish(c, t, d, n, q, r, false);
}

/* ------------------------------------------------------- what a test says */

void fake_mqtt_init_fail(bool fail)        { s_init_fail = fail; }
void fake_mqtt_register_fail(esp_err_t err) { s_register_fail = err; }

void fake_mqtt_start_fail(int times, esp_err_t err)
{
    s_start_fail_times = times;
    s_start_fail_err = (err == ESP_OK) ? ESP_FAIL : err;
}

/* ------------------------------------------------- what a test reads back */

int fake_mqtt_init_calls(void)     { return s_init_calls; }
int fake_mqtt_start_calls(void)    { return s_start_calls; }
int fake_mqtt_register_calls(void) { return s_register_calls; }
int fake_mqtt_destroy_calls(void)  { return s_destroy_calls; }

/* Nonzero means a client was created and never destroyed - a leak on every
 * path that returns without tearing down what init() just handed back. */
int fake_mqtt_live_clients(void) { return s_live_clients; }

const char *fake_mqtt_last_uri(void)
{
    return s_last_uri[0] ? s_last_uri : NULL;
}

const char *fake_mqtt_last_username(void) { return s_last_user; }
const char *fake_mqtt_last_client_id(void) { return s_last_client; }
const char *fake_mqtt_last_common_name(void) { return s_last_cn; }
bool fake_mqtt_last_had_password(void) { return s_last_pw; }
size_t fake_mqtt_last_cert(const uint8_t **p) { *p = s_last_cert; return s_last_cert_len; }
size_t fake_mqtt_last_key(const uint8_t **p) { *p = s_last_key; return s_last_key_len; }

int  fake_mqtt_publish_count(void)          { return s_publish_count; }

/* The payload `back` publishes before the newest (0: the newest), and its topic; NULL past the last eight. */
const char *fake_mqtt_publish_back(int back, const char **topic)
{
    if (back < 0 || back >= 8 || back >= s_publish_count) {
        return NULL;
    }
    const pub_t *entry = &s_pub[(s_publish_count - 1 - back) % 8];
    if (topic) *topic = entry->topic;
    return entry->payload;
}
void fake_mqtt_watch(const char *id)        { snprintf(s_watch, sizeof s_watch, "%s", id ? id : ""); s_strays = 0; }
int  fake_mqtt_strays(void)                 { return s_strays; }
const char *fake_mqtt_first_stray(void)     { return s_strays ? s_first_stray : ""; }
const char *fake_mqtt_last_publish_topic(void)   { return newest()->topic; }
const char *fake_mqtt_last_publish_payload(void) { return newest()->payload; }
int  fake_mqtt_last_publish_qos(void)       { return newest()->qos; }
int  fake_mqtt_last_publish_retain(void)    { return newest()->retain; }

const char *fake_mqtt_published(const char *topic, int *qos, int *retain)
{
    for (int i = s_publish_count; i > 0 && i > s_publish_count - 8; i--) {
        const pub_t *p = &s_pub[(i - 1) % 8];
        if (!strcmp(p->topic, topic)) {
            if (qos) *qos = p->qos;
            if (retain) *retain = p->retain;
            return p->payload;
        }
    }
    return NULL;
}

const char *fake_mqtt_published_to(const char *uri, const char *topic)
{
    for (int back = s_publish_count; back > 0 && back > s_publish_count - 8; back--) {
        const pub_t *message = &s_pub[(back - 1) % 8];
        if (!strcmp(message->topic, topic) && !strcmp(message->uri, uri)) {
            return message->payload;
        }
    }
    return NULL;
}

bool fake_mqtt_speak_as(const char *uri)
{
    for (esp_mqtt_client_handle_t client = s_clients; client; client = client->next) {
        if (!strcmp(client->uri, uri)) {
            s_current = client;
            return true;
        }
    }
    return false;
}

const char *fake_mqtt_published_retained(const char *topic)
{
    for (int i = s_publish_count; i > 0 && i > s_publish_count - 8; i--) {
        const pub_t *p = &s_pub[(i - 1) % 8];
        if (!strcmp(p->topic, topic) && p->retain) {
            return p->payload;
        }
    }
    return NULL;
}

const char *fake_mqtt_will_topic(void) { return s_will_topic; }

const char *fake_mqtt_will(int *qos, int *retain)
{
    if (qos) *qos = s_will_qos;
    if (retain) *retain = s_will_retain;
    return s_will_msg;
}

int  fake_mqtt_subscribe_count(void)        { return s_subscribe_count; }
int  fake_mqtt_unsubscribe_count(void)      { return s_unsubscribe_count; }
const char *fake_mqtt_last_subscribe_topic(void) { return s_last_subscribe_topic; }

int  fake_mqtt_buffer_size(void)            { return s_last_buffer_size; }
int  fake_mqtt_out_buffer_size(void)        { return s_last_out_buffer_size; }

/* ------------------------------------------------ delivering broker events
 *
 * Synchronous, like every other double's callbacks in this tree
 * (fake_control_feed() calls a registered handler inline too): esp-mqtt
 * calls the handler from its own task on a device, and the harness has no
 * second task to call it from that a test could wait on predictably. A test
 * that wants to see mqtt_link.c mid-event does so by what it does inside
 * this call, not by scheduling.
 */

static esp_mqtt_error_codes_t *s_error;   /* the next event's error_handle */
static bool s_retained;                   /* the next data event is a retained replay */

static void deliver(esp_mqtt_event_id_t id, char *topic, char *data, int data_len,
                    int total_data_len, int offset)
{
    if (!s_current || !s_current->handler) {
        return;   /* nothing registered - the same as a device with no listener */
    }
    esp_mqtt_event_t e = {
        .event_id = id,
        .client = s_current,
        .data = data,
        .data_len = data_len,
        .total_data_len = total_data_len,
        .current_data_offset = offset,
        .topic = topic,
        .topic_len = topic ? (int) strlen(topic) : 0,
        .msg_id = s_message_id,
        .session_present = s_session_present,
        .error_handle = s_error,
        .retain = s_retained,
    };
    s_in_event++;
    s_current->handler(s_current->handler_arg, "mqtt_events", (int32_t) id, &e);
    s_in_event--;
}

void fake_mqtt_connect(void)
{
    s_frag_off = 0;   /* esp_mqtt_connect() resets it */
    deliver(MQTT_EVENT_CONNECTED, NULL, NULL, 0, 0, 0);
}

/* A CONNACK whose session-present flag is set: the broker kept this client's session. */
void fake_mqtt_connect_resumed(void)
{
    s_session_present = 1;
    fake_mqtt_connect();
    s_session_present = 0;
}

void fake_mqtt_subscribed(void)
{
    deliver(MQTT_EVENT_SUBSCRIBED, NULL, NULL, 0, 0, 0);
}

/* A SUBACK refusing `topic`'s newest subscribe as esp-mqtt v1.1.0 deliver_suback() raises it: SUBSCRIBED, error_type set. */
void fake_mqtt_subscription_refused(const char *topic)
{
    unsigned char codes[] = {0x80};
    esp_mqtt_error_codes_t error = {.error_type = MQTT_ERROR_TYPE_SUBSCRIBE_FAILED};
    for (int slot = 0; slot < 12 && s_sub_qos[slot].topic[0]; slot++)
        if (!strcmp(s_sub_qos[slot].topic, topic)) s_message_id = s_sub_qos[slot].message_id;
    s_error = &error;
    deliver(MQTT_EVENT_SUBSCRIBED, NULL, (char *) codes, 1, 1, 0);
    s_error = NULL;
    s_message_id = 0;
}

int fake_mqtt_subscribe_qos(const char *topic)
{
    for (int slot = 0; slot < 12 && s_sub_qos[slot].topic[0]; slot++)
        if (!strcmp(s_sub_qos[slot].topic, topic)) return s_sub_qos[slot].qos;
    return -1;
}
int fake_mqtt_subscribe_rank(const char *topic)
{
    for (int slot = 0; slot < 12 && s_sub_qos[slot].topic[0]; slot++)
        if (!strcmp(s_sub_qos[slot].topic, topic)) return slot;
    return -1;
}
bool fake_mqtt_keeps_session(void) { return s_last_keeps_session; }
bool fake_mqtt_running(void) { return s_current && s_current->started; }

void fake_mqtt_disconnect(void)
{
    deliver(MQTT_EVENT_DISCONNECTED, NULL, NULL, 0, 0, 0);
}

/* A CONNACK refusal as esp-mqtt raises it: MQTT_EVENT_ERROR carrying the code,
 * then MQTT_EVENT_DISCONNECTED from esp_mqtt_abort_connection(). */
void fake_mqtt_refuse(int code)
{
    esp_mqtt_error_codes_t e = {.error_type = MQTT_ERROR_TYPE_CONNECTION_REFUSED,
                                .connect_return_code = code};
    s_error = &e;
    deliver(MQTT_EVENT_ERROR, NULL, NULL, 0, 0, 0);
    s_error = NULL;
    deliver(MQTT_EVENT_DISCONNECTED, NULL, NULL, 0, 0, 0);
}

int fake_mqtt_last_timeout_ms(void)
{
    return s_last_timeout_ms;
}

int fake_mqtt_last_reconnect_ms(void)
{
    return s_last_reconnect_ms;
}

bool fake_mqtt_last_auto_reconnect(void)
{
    return s_last_auto_reconnect;
}

esp_err_t esp_mqtt_client_reconnect(esp_mqtt_client_handle_t client)
{
    if (!client || s_last_auto_reconnect) {
        return ESP_FAIL;   /* esp-mqtt: only a client that waits for the caller takes it */
    }
    if (s_reconnect_refuse > 0) {
        s_reconnect_refuse--;
        return ESP_FAIL;
    }
    s_reconnect_calls++;
    return ESP_OK;
}

void fake_mqtt_reconnect_refuse(int times)
{
    s_reconnect_refuse = times;
}

int fake_mqtt_reconnect_calls(void)
{
    return s_reconnect_calls;
}

/* The handshake ended with mbedtls error `stack_error`, as esp-tls keeps it (positive): ERROR, DISCONNECTED. */
void fake_mqtt_handshake_error(int stack_error)
{
    fake_mqtt_handshake_flags(stack_error, 0);
}

/* The same, with the verify flags esp-tls kept (MBEDTLS_X509_BADCERT_*). */
void fake_mqtt_handshake_flags(int stack_error, int flags)
{
    esp_mqtt_error_codes_t error = {.error_type = MQTT_ERROR_TYPE_TCP_TRANSPORT, .esp_tls_stack_err = stack_error,
                                    .esp_tls_cert_verify_flags = flags};
    s_error = &error;
    deliver(MQTT_EVENT_ERROR, NULL, NULL, 0, 0, 0);
    s_error = NULL;
    deliver(MQTT_EVENT_DISCONNECTED, NULL, NULL, 0, 0, 0);
}

void fake_mqtt_transport_error(void)
{
    esp_mqtt_error_codes_t error = {.error_type = MQTT_ERROR_TYPE_TCP_TRANSPORT};
    s_error = &error;
    deliver(MQTT_EVENT_ERROR, NULL, NULL, 0, 0, 0);
    s_error = NULL;
    deliver(MQTT_EVENT_DISCONNECTED, NULL, NULL, 0, 0, 0);
}

/* A whole message: total_data_len equals data_len and the offset is zero,
 * which is what real esp-mqtt reports for a PUBLISH that fitted its input
 * buffer (deliver_publish() in mqtt_client.c computes total_data_len as
 * data_len plus whatever is still unread, and for a complete read that is
 * nothing). Before this double said so, both fields were left zero, and a
 * caller that distinguished a whole message from a piece of one - which
 * mqtt_link.c now does - could not have been tested here at all. */
void fake_mqtt_deliver(const char *topic, const char *payload)
{
    int len = payload ? (int) strlen(payload) : 0;
    deliver(MQTT_EVENT_DATA, (char *) topic, len ? (char *) payload : NULL, len, len, 0);   /* esp-mqtt: NULL data when empty */
}

/* The broker replaying a retained message after a subscribe or reconnect. */
void fake_mqtt_deliver_retained(const char *topic, const char *payload)
{
    s_retained = true;
    fake_mqtt_deliver(topic, payload);
    s_retained = false;
}

/* One piece of a message too big for the client's input buffer. Real
 * esp-mqtt splits such a PUBLISH into several MQTT_EVENT_DATA events, the
 * first carrying the topic and offset 0, the rest carrying data only and a
 * rising offset, every one of them naming the same total_data_len. */
void fake_mqtt_deliver_bytes(const char *topic, const void *piece, int length, int total_len, int offset)
{
    deliver(MQTT_EVENT_DATA, (char *) topic, (char *) piece, length, total_len, offset);
}

void fake_mqtt_deliver_fragment(const char *topic, const char *piece, int total_len, int offset)
{
    fake_mqtt_deliver_bytes(topic, piece, piece ? (int) strlen(piece) : 0, total_len, offset);
}

/* mbedTLS, as far as mqtt-link's esp-tls hooks reach it.
 * @mirrors mbedTLS 4.1 x509_crt.c and ssl_tls.c: a PEM parse counts the terminating NUL; crt_free leaves the head
 * struct reusable; max_frag_len refuses a length past MBEDTLS_TLS_EXT_ADV_CONTENT_LEN (4096 with the panel's
 * OUT_CONTENT_LEN). */
void mbedtls_x509_crt_init(mbedtls_x509_crt *crt)
{
    crt->raw = (mbedtls_x509_buf) {0};
}

void mbedtls_x509_crt_free(mbedtls_x509_crt *crt)
{
    free(crt->raw.p);
    mbedtls_x509_crt_init(crt);
}

int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen)
{
    if (!buflen || buf[buflen - 1] != '\0' || !strstr((const char *) buf, "-----BEGIN CERTIFICATE-----")) {
        return -0x2180;   /* MBEDTLS_ERR_X509_INVALID_FORMAT */
    }
    free(chain->raw.p);
    chain->raw.p = malloc(buflen);
    memcpy(chain->raw.p, buf, buflen);
    chain->raw.len = buflen;
    return 0;
}

void mbedtls_ssl_conf_ca_chain(mbedtls_ssl_config *conf, mbedtls_x509_crt *ca_chain, mbedtls_x509_crl *ca_crl)
{
    (void) ca_crl;
    conf->ca_chain = ca_chain;
}

void mbedtls_ssl_conf_verify(mbedtls_ssl_config *conf, int (*verify)(void *, mbedtls_x509_crt *, int, uint32_t *), void *context)
{
    (void) context;
    conf->verify = verify;
}

int mbedtls_ssl_conf_max_frag_len(mbedtls_ssl_config *conf, unsigned char mfl_code)
{
    if (mfl_code > MBEDTLS_SSL_MAX_FRAG_LEN_4096) {
        return -0x7100;   /* MBEDTLS_ERR_SSL_BAD_INPUT_DATA */
    }
    conf->mfl_code = mfl_code;
    return 0;
}

esp_err_t fake_mqtt_tls_conf(struct mbedtls_ssl_config *conf)
{
    memset(conf, 0, sizeof *conf);
    return s_last_attach ? s_last_attach(conf) : ESP_ERR_NOT_FOUND;
}

bool fake_mqtt_last_ca_buf(void) { return s_last_ca_buf; }
