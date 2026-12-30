/* @req SEC-29. mcp_core on a panel: one MQTT client, the shared worker that runs everything that signs, checks or
 * waits, and the hand-over to the MCP app. The MQTT task and the UI only leave events; the core is touched by the worker alone. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_account.h"
#include "cap_control.h"
#include "cap_https.h"
#include "cap_mqtt.h"
#include "cap_pair.h"
#include "cap_tcp.h"
#include "cap_time.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "json_pick.h"
#include "mbedtls/ssl.h"
#include "mcp_core.h"
#include "mcp_permission.h"
#include "mcp_reply.h"
#include "mcp_values.h"
#include "mcp_wrap.h"
#include "mqtt_client.h"
#include "plug.h"

static const char *TAG = "mcp-link";

/* The pairing listener, `mqtts://host:port`; an image that names none says so on its page. @req SEC-29 */
#ifndef MCP_PAIRING_ADDRESS
#define MCP_PAIRING_ADDRESS ""
#endif

#define TICK_MS 100
#define STEP_MS 1000
#define EVENTS 24
#define EVENTS_KEPT 8   /* no message takes these: a broker that floods must not crowd out what a person decides */
#define LINK_TASK_PRIORITY 3   /* below plug.c's worker, which ends the access: else a flood keeps it from running */
#define FRAME_MAX_PSRAM 65536
#define FRAME_MAX_INTERNAL 12288

typedef enum { EVENT_UP, EVENT_DOWN, EVENT_REFUSED, EVENT_MESSAGE, EVENT_DELIVERED, EVENT_PERSON, EVENT_INPUT, EVENT_SHOWN } event_kind_t;

typedef struct {
    event_kind_t kind;
    bool retained;
    int act, permission;
    uint32_t request;
    const char *why;
    char *bytes;                  /* its own allocation */
    size_t length;
} event_t;

/* Shared with the MQTT task and the UI, under cap_control's lock. */
static event_t s_events[EVENTS];
static size_t s_event_first, s_event_count, s_event_bytes;

/* The worker's own. */
static mcp_core_t *s_core;
static esp_mqtt_client_handle_t s_client;
static uint8_t *s_certificate, s_key_der[MCP_KEY_DER];
static char s_topic[64], s_user[8], s_client_id[48], s_address[160];
static char s_board[32];

/* The MQTT task's: the message being put together. */
static char *s_part;
static size_t s_part_length, s_part_have;
static bool s_part_retained;

/* The UI's. */
static cap_mcp_view_t s_view;
static int64_t s_step_at;
static volatile bool s_glass, s_has_server;
static volatile int s_width, s_height;

/* From the worker to the UI, one at a time; the lock is cap_control's. */
static struct {
    cap_mcp_mail_t kind;
    plug_doc_t *document;
    uint32_t request;
} s_mail;
static bool s_removal;            /* waits beside a screen, so that it is never lost to a full slot */

static size_t frame_room(void)
{
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? FRAME_MAX_PSRAM : FRAME_MAX_INTERNAL;
}

/* --- events */

static bool event_put(event_t event)
{
    cap_control_critical_enter();
    bool room = event.kind == EVENT_MESSAGE ? s_event_count < EVENTS - EVENTS_KEPT && s_event_bytes + event.length <= 2 * frame_room() : s_event_count < EVENTS;
    if (room) {
        s_events[(s_event_first + s_event_count++) % EVENTS] = event;
        s_event_bytes += event.length;
    }
    cap_control_critical_exit();
    if (!room) {
        free(event.bytes);
    }
    return room;
}

static bool event_take(event_t *event)
{
    cap_control_critical_enter();
    bool any = s_event_count > 0;
    if (any) {
        *event = s_events[s_event_first];
        s_event_first = (s_event_first + 1) % EVENTS;
        s_event_count--;
        s_event_bytes -= event->length;
    }
    cap_control_critical_exit();
    return any;
}

static bool of_link(event_kind_t kind)
{
    return kind <= EVENT_DELIVERED;
}

/* What an ended connection left behind must not be taken for the next one's. The client's task has ended. */
static void events_forget_link(void)
{
    size_t count = s_event_count;
    while (count--) {
        event_t event;
        if (!event_take(&event)) {
            return;
        }
        if (of_link(event.kind)) {
            free(event.bytes);
        } else {
            event_put(event);
        }
    }
}

/* --- the connection, on esp-mqtt's task */

static void part_drop(void)
{
    free(s_part);
    s_part = NULL;
}

static void part_take(const esp_mqtt_event_t *event)
{
    if (!event->current_data_offset) {
        part_drop();
        s_part_have = 0;
        s_part_length = (size_t) event->total_data_len;
        s_part_retained = event->retain;
        bool fits = event->total_data_len > 0 && s_part_length <= frame_room();
        if (fits && heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) {
            s_part = heap_caps_malloc(s_part_length, MALLOC_CAP_SPIRAM);
        } else if (fits && plug_heap_room(s_part_length)) {
            s_part = malloc(s_part_length);
        }
    }
    if (!s_part || event->current_data_offset != (int) s_part_have || s_part_have + (size_t) event->data_len > s_part_length) {
        return;
    }
    memcpy(s_part + s_part_have, event->data, (size_t) event->data_len);
    s_part_have += (size_t) event->data_len;
    if (s_part_have == s_part_length) {
        event_put((event_t) {.kind = EVENT_MESSAGE, .retained = s_part_retained, .bytes = s_part, .length = s_part_length});
        s_part = NULL;
    }
}

static void *s_watched;

static void on_mqtt(void *context, esp_event_base_t base, int32_t id, void *data)
{
    (void) context;
    (void) base;
    const esp_mqtt_event_t *event = data;
    static bool refused;
    switch ((esp_mqtt_event_id_t) id) {
    case MQTT_EVENT_BEFORE_CONNECT:
        refused = false;
        if (!s_watched) {
            s_watched = plug_stack_watch_self("mcp", TLS_STACK);
        }
        break;
    case MQTT_EVENT_CONNECTED:
        esp_mqtt_client_subscribe(event->client, s_topic, 0);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        event_put((event_t) {.kind = EVENT_UP});
        break;
    case MQTT_EVENT_DATA:
        part_take(event);
        break;
    case MQTT_EVENT_PUBLISHED:
        event_put((event_t) {.kind = EVENT_DELIVERED});
        break;
    case MQTT_EVENT_ERROR:
        /* A broker that will not have the certificate says so in the handshake or in its CONNACK. */
        refused = event->error_handle && (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED ||
                                          event->error_handle->esp_tls_stack_err == -MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE ||
                                          event->error_handle->esp_tls_stack_err == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "the connection ended%s", refused ? ": refused" : "");
        event_put((event_t) {.kind = refused ? EVENT_REFUSED : EVENT_DOWN});
        break;
    default:
        break;
    }
}

/* --- the world, on the worker */

static bool world_now(uint64_t *seconds)
{
    time_t now;
    bool known = cap_time_state() == CAP_TIME_SYNCED && cap_time_now(&now);
    *seconds = known ? (uint64_t) now : 0;
    return known;
}

static uint64_t world_uptime(void)
{
    return (uint64_t) (esp_timer_get_time() / 1000);
}

static void world_hang_up(void)
{
    if (s_client) {
        if (s_watched) {
            plug_stack_unwatch(s_watched);
            s_watched = NULL;
        }
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        part_drop();
        events_forget_link();
    }
    free(s_certificate);
    s_certificate = NULL;
    join_wipe(s_key_der, sizeof s_key_der);
}

#if MCP_BROKER_CA
extern const char s_authority[] asm("_binary_mcp_broker_ca_pem_start");
#define AUTHORITY s_authority     /* the lab's; esp-tls then asks no bundle */
#define AUTHORITIES NULL
#else
#define AUTHORITY NULL
#define AUTHORITIES authorities
/* The public authorities and the address's own host name; TLS records that fit the board. */
static esp_err_t authorities(void *settings)
{
    esp_err_t attached = esp_crt_bundle_attach(settings);
    return attached != ESP_OK || tls_records_fit(settings) ? attached : ESP_FAIL;
}
#endif

static bool world_dial(const mcp_call_t *call)
{
    world_hang_up();
    if (cap_tcp_up() != ESP_OK) {
        return false;
    }
    bool pairing = call->kind == MCP_DIAL_PAIRING;
    snprintf(s_topic, sizeof s_topic, "%s/%s/dn", pairing ? "pair" : "mcp", call->client);
    snprintf(s_client_id, sizeof s_client_id, "%s", call->client);
    snprintf(s_address, sizeof s_address, "%s", call->address);
    strcpy(s_user, pairing ? "pair" : "");
    esp_mqtt_client_config_t config = {
        .broker = {.address.uri = s_address, .verification = {.crt_bundle_attach = AUTHORITIES, .certificate = AUTHORITY}},
        .credentials = {.username = pairing ? s_user : NULL, .client_id = s_client_id},
        .session.keepalive = MCP_KEEPALIVE_S,
        .network.disable_auto_reconnect = true,
        .task = {.priority = LINK_TASK_PRIORITY, .stack_size = TLS_STACK},
    };
    if (!pairing) {
        s_certificate = malloc(call->certificate_length);
        if (!s_certificate) {
            return false;
        }
        memcpy(s_certificate, call->certificate, call->certificate_length);
        mcp_key_der(call->key, s_key_der);
        config.credentials.authentication.certificate = (const char *) s_certificate;
        config.credentials.authentication.certificate_len = call->certificate_length;
        config.credentials.authentication.key = (const char *) s_key_der;
        config.credentials.authentication.key_len = sizeof s_key_der;
    }
    s_client = esp_mqtt_client_init(&config);
    if (!s_client || esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_mqtt, NULL) != ESP_OK || esp_mqtt_client_start(s_client) != ESP_OK) {
        world_hang_up();
        return false;
    }
    ESP_LOGI(TAG, "dialing the %s listener", pairing ? "pairing" : "panels");
    return true;
}

static bool world_send(const char *topic, const void *bytes, size_t length, int quality)
{
    return s_client && esp_mqtt_client_publish(s_client, topic, bytes, (int) length, quality, 0) >= 0;
}

typedef struct {
    char *text;
    size_t have, room;
} post_answer_t;

static bool post_sink(const void *data, size_t length, void *context)
{
    post_answer_t *answer = context;
    if (length >= answer->room - answer->have) {
        answer->room = 0;   /* longer than any answer of the registry */
        return false;
    }
    memcpy(answer->text + answer->have, data, length);
    answer->have += length;
    return true;
}

/* On the worker, which waits for the answer: at most cap_https's 12 s, once in 15 days. */
static int world_post(const char *address, const char *body, char *text, size_t room)
{
    static const cap_https_header_t JSON[] = {{"Content-Type", "application/json"}};
    const cap_https_request_t request = {.method = "POST", .url = address, .headers = JSON, .header_count = 1, .body = body, .body_length = strlen(body)};
    cap_https_reply_t reply = {0};
    post_answer_t answer = {.text = text, .room = room};
    esp_err_t error = cap_https_request_stream(&request, &reply, post_sink, &answer);
    bool whole = error == ESP_OK && answer.room;
    text[whole ? answer.have : 0] = '\0';
    ESP_LOGI(TAG, "the certificate's renewal: %d %s", reply.status, error == ESP_OK ? "" : cap_https_why());
    return whole ? reply.status : 0;
}

static const char *refusal_of(const plug_doc_err_t *error)
{
    return !strcmp(error->why, "too_large") || !strcmp(error->why, "no_memory") ? "too_big" : "document";
}

static const char *world_show(uint32_t request, bool state, const char *json, size_t length)
{
    if (!json) {
        cap_control_critical_enter();
        s_removal = true;
        plug_doc_t *waiting = s_mail.document;
        s_mail.kind = CAP_MCP_NOTHING;
        s_mail.document = NULL;
        cap_control_critical_exit();
        plug_doc_free(waiting);
        s_glass = false;
        cap_control_guest_screen(false);
        return NULL;
    }
    if (!state && s_has_server && !MCP_SCREEN_BESIDE_SERVER) {
        return "home_server";
    }
    plug_doc_err_t error = {0};
    plug_doc_reader_t *reader = state ? plug_doc_read_begin() : plug_view_read_begin();
    if (!reader) {
        return "too_big";
    }
    bool read = state ? plug_doc_read(reader, json, length) : mcp_wrap(json, length, plug_doc_sink, reader);
    plug_doc_t *document = plug_doc_read_end(reader, &error);
    if (!document) {
        return refusal_of(&error);
    }
    if (!read) {
        plug_doc_free(document);
        return "document";
    }
    cap_control_critical_enter();
    plug_doc_t *old = s_mail.document;
    s_mail.kind = state ? CAP_MCP_STATE : CAP_MCP_SCREEN;
    s_mail.document = document;
    s_mail.request = request;
    cap_control_critical_exit();
    plug_doc_free(old);
    return NULL;
}

static bool world_screen_up(void)
{
    return s_glass;
}

/* The line runs here, on the worker, and is answered before anything else is taken: no verb outlives the permission it ran under. */
static const char *world_run(const char *line)
{
    mcp_answer_t answer;
    cap_control_note("mcp  %.20s", line);
    const char *why = mcp_reply_run(line, frame_room() / 3, &answer);
    if (!why) {
        mcp_replied(s_core, answer.text, answer.cut);
    }
    free(answer.text);
    return why;
}

/* `permissions`: those that ended, a bit each. */
static void world_stop_tools(unsigned permissions)
{
    cap_control_guest_end((permissions & 1u << MCP_SCREENS ? CAP_CONTROL_GUEST_INPUT : 0) | (permissions & 1u << MCP_SCRIPTS ? CAP_CONTROL_GUEST_PLUGINS : 0) |
                          (permissions & 1u << MCP_LOGS ? CAP_CONTROL_GUEST_LOG : 0));
}

static const char *world_fact(const char *name)
{
    return !strcmp(name, "pairing") ? MCP_PAIRING_ADDRESS : !strcmp(name, "board") ? s_board : esp_app_get_description()->version;
}

static void world_size(int *width, int *height)
{
    *width = s_width;
    *height = s_height;
}

static const mcp_world_t WORLD = {
    .now = world_now, .uptime_ms = world_uptime, .random_fill = esp_fill_random, .load = cap_account_read, .save = cap_account_write,
    .erase = cap_account_erase, .dial = world_dial, .hang_up = world_hang_up, .send = world_send, .post = world_post, .show = world_show, .screen_up = world_screen_up,
    .run = world_run, .stop_tools = world_stop_tools, .fact = world_fact, .size = world_size,
};

/* --- the worker's round */

typedef struct {
    cap_mcp_view_t view;
    bool busy;
} snapshot_t;

static void event_do(event_t *event)
{
    switch (event->kind) {
    case EVENT_UP:
        mcp_link_up(s_core);
        break;
    case EVENT_DOWN:
    case EVENT_REFUSED:
        mcp_link_down(s_core, event->kind == EVENT_REFUSED);
        break;
    case EVENT_MESSAGE:
        mcp_link_message(s_core, event->bytes, event->length, event->retained);
        break;
    case EVENT_DELIVERED:
        mcp_link_delivered(s_core);
        break;
    case EVENT_PERSON:
        mcp_person(s_core, (cap_mcp_act_t) event->act, event->permission);
        break;
    case EVENT_INPUT:   /* the node's id, a NUL, the value */
        mcp_input(s_core, event->bytes, event->bytes[strlen(event->bytes) + 1] ? "value" : "tap",
                  event->bytes[strlen(event->bytes) + 1] ? event->bytes + strlen(event->bytes) + 1 : NULL);
        break;
    case EVENT_SHOWN:
        mcp_shown(s_core, event->request, event->why);
        break;
    }
    free(event->bytes);
}

static void round_job(void *context)
{
    (void) context;
    event_t event;
    snapshot_t snapshot;
    if (!s_core) {
        mcp_world_t world = WORLD;
        world.frame_max = frame_room();
        s_core = mcp_core_open(&world);
        if (!s_core) {
            return;
        }
    }
    /* No more than were waiting: a broker that never stops must not keep the end of the access from its turn. */
    for (size_t left = EVENTS; left && event_take(&event); left--) {
        event_do(&event);
    }
    mcp_core_step(s_core);
    mcp_core_view(s_core, &snapshot.view);
    snapshot.view.known = true;
    snapshot.busy = mcp_core_busy(s_core);
    plug_publish(&snapshot, sizeof snapshot);
}

static bool s_busy = true;   /* until the first round has read what is kept */

static void glass_size(void)
{
    static const char *const SIDES[] = {"/w", "/h"};
    char text[160];
    if (s_width || !cap_control_display(text, sizeof text)) {
        return;
    }
    json_pick_t *pick = json_pick_read(SIDES, 2, text, strlen(text));
    if (pick) {
        const char *width = json_pick_first(pick, 0, JSON_STREAM_NUMBER), *height = json_pick_first(pick, 1, JSON_STREAM_NUMBER);
        s_height = height ? atoi(height) : 0;
        s_width = width ? atoi(width) : 0;
        json_pick_close(pick);
    }
}

static void tick(void)
{
    size_t size;
    const snapshot_t *snapshot = plug_take(&size);
    if (snapshot && size == sizeof *snapshot) {
        s_view = snapshot->view;
        s_busy = snapshot->busy;
    }
    int64_t now = esp_timer_get_time();
    if (plug_working() || (!s_event_count && (!s_busy || now - s_step_at < STEP_MS * 1000LL))) {
        return;
    }
    s_has_server = cap_mqtt_state(NULL) != CAP_MQTT_UNSET;
    glass_size();
    s_step_at = now;
    plug_submit(round_job, NULL);
}

static esp_err_t init(void)
{
    if (!cap_control_board(s_board, sizeof s_board) || !s_board[0]) {
        strcpy(s_board, "unknown");   /* a panel no probe has named; an empty name binds nothing */
    }
    cap_time_sync();
    plug_every(TICK_MS);
    return ESP_OK;
}

/* --- cap_mcp.h */

void cap_mcp_read(cap_mcp_view_t *view)
{
    *view = s_view;
}

const char *cap_mcp_permission(int permission)
{
    return mcp_permission_name((mcp_permission_t) permission);
}

/* What the glass says until the worker has done it: a second press finds no question left. */
static void view_expect(cap_mcp_act_t act)
{
    bool asking = s_view.page == CAP_MCP_ASKING;
    if (act == CAP_MCP_PAIR && (s_view.page == CAP_MCP_PAGE_CLOSED || s_view.page >= CAP_MCP_PAIRED)) {
        s_view.page = CAP_MCP_REACHING;
    } else if (act == CAP_MCP_ALLOW && asking) {
        s_view.page = CAP_MCP_FINISHING;
    } else if (act == CAP_MCP_REFUSE && asking) {
        s_view.page = CAP_MCP_REFUSED;
    } else if (act == CAP_MCP_RENEW || act == CAP_MCP_DECLINE) {
        s_view.renew = false;
    } else if (act == CAP_MCP_UNPAIR) {
        s_view.live = false;
    }
}

bool cap_mcp_act(cap_mcp_act_t act, int permission)
{
    view_expect(act);
    return event_put((event_t) {.kind = EVENT_PERSON, .act = act, .permission = permission});
}

cap_mcp_mail_t cap_mcp_mail(plug_doc_t **document, uint32_t *request)
{
    cap_control_critical_enter();
    cap_mcp_mail_t kind = s_removal ? CAP_MCP_REMOVAL : s_mail.kind;
    *document = NULL;
    *request = 0;
    if (s_removal) {
        s_removal = false;
    } else if (kind != CAP_MCP_NOTHING) {
        *document = s_mail.document;
        *request = s_mail.request;
        s_mail.kind = CAP_MCP_NOTHING;
        s_mail.document = NULL;
    }
    cap_control_critical_exit();
    return kind;
}

void cap_mcp_shown(uint32_t request, const char *why)
{
    event_put((event_t) {.kind = EVENT_SHOWN, .request = request, .why = why});
}

void cap_mcp_on_glass(bool shown)
{
    cap_control_guest_screen(shown);
    s_glass = shown;
}

void cap_mcp_input(const char *id, const char *value)
{
    size_t id_length = strlen(id), value_length = value ? strlen(value) : 0;
    char *bytes = malloc(id_length + value_length + 2);
    if (bytes) {
        memcpy(bytes, id, id_length + 1);
        memcpy(bytes + id_length + 1, value ? value : "", value_length + 1);
        event_put((event_t) {.kind = EVENT_INPUT, .bytes = bytes});
    }
}

const plug_api_t mcp_link_api = {.init = init, .tick = tick};
