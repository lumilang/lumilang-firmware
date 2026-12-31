/* @req SEC-45 */
#include "wire.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mqtt_link_guest.h"
#include "mqtt_link_join.h"
#include "mqtt_link_tls.h"
#include "plug.h"

enum { BUFFER = 1024, DIAL_MS = 10000, KEEPALIVE = 60, RECONNECT_FIRST = 2, RECONNECT_MAX = 120, TOPIC = 4 + 32 + 3 + 1 };

typedef struct item {
    struct item *next;
    uint32_t turn, session;
    size_t length;
    char kind[SESSION_KIND];   /* empty: it came; else it is to be said */
    uint8_t bytes[];
} item_t;

typedef struct {
    esp_mqtt_client_handle_t client;
    char up[TOPIC], down[TOPIC];
    link_calls_t calls, given;
    link_t link;                            /* the worker's, and */
    uint32_t seen, session;                 /* the turn it knows, and how many sessions ended */
    item_t *coming;                         /* a message that comes in pieces; the client's task's, and */
    size_t filled;
    /* Under the critical: */
    item_t *first;
    size_t held;
    uint32_t turn, redial_at, now;
    uint8_t wait;                           /* before the next dial, in seconds */
    bool in, refused, redials, busy, open, full;
} wire_t;

static wire_t *s_wire;
static bool s_closing;                      /* the job may free it now; the UI task sets this */

static uint32_t running(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000000);
}

static void item_free(item_t *item)
{
    if (item) join_wipe(item, sizeof *item + item->length);   /* it may hold what somebody typed */
    free(item);
}

static item_t *item_make(size_t length)
{
    item_t *item = malloc(sizeof *item + length);
    if (item) *item = (item_t) {.length = length};
    return item;
}

static bool item_put(wire_t *wire, item_t *item)
{
    cap_control_critical_enter();
    bool in = wire->in, room = in && wire->held + item->length <= wire->link.session.max + SESSION_PART_DOWN, told = wire->full;
    if (room) {
        item_t **last = &wire->first;
        while (*last) last = &(*last)->next;
        *last = item;
        item->turn = wire->turn;
        wire->held += item->length;
    }
    wire->full = in && !room;
    cap_control_critical_exit();
    if (!room) item_free(item);
    if (in && !room && !told) ESP_LOGW("ai-panel", "the worker is behind: a message was dropped");
    return room;
}

static item_t *item_next(wire_t *wire)
{
    cap_control_critical_enter();
    item_t *item = wire->first;
    if (item) {
        wire->first = item->next;
        wire->held -= item->length;
    }
    cap_control_critical_exit();
    return item;
}

/* The client's task. */
static void take(wire_t *wire, esp_mqtt_event_handle_t event)
{
    size_t total = (size_t) event->total_data_len, count = (size_t) event->data_len, topic = strlen(wire->down);
    if (!event->current_data_offset) {
        item_free(wire->coming);
        bool mine = !event->retain && total <= SESSION_PART_DOWN + SESSION_HELLO && (size_t) event->topic_len == topic && !memcmp(event->topic, wire->down, topic);
        wire->coming = mine ? item_make(total) : NULL;
        wire->filled = 0;
    }
    if (!wire->coming || (size_t) event->current_data_offset != wire->filled || total != wire->coming->length || count > total - wire->filled) return;
    memcpy(wire->coming->bytes + wire->filled, event->data, count);
    wire->filled += count;
    if (wire->filled < total) return;
    item_put(wire, wire->coming);
    wire->coming = NULL;
}

/* The client's task: the connection stands, or does not. */
static void turned(wire_t *wire, bool in)
{
    uint32_t now = running(), some = esp_random();
    item_free(wire->coming);
    wire->coming = NULL;
    cap_control_critical_enter();
    wire->turn++;
    wire->in = in;
    wire->open = false;
    if (in) {
        wire->refused = false;
    } else {
        if (wire->refused) wire->wait = RECONNECT_MAX;
        wire->redial_at = now + wire->wait + some % (wire->wait / 4u + 1);
        wire->redials = true;
        wire->wait = wire->wait * 2 < RECONNECT_MAX ? (uint8_t) (wire->wait * 2) : RECONNECT_MAX;
    }
    cap_control_critical_exit();
}

static void on_event(void *context, esp_event_base_t base, int32_t id, void *data)
{
    (void) base;
    wire_t *wire = context;
    esp_mqtt_event_handle_t event = data;
    if (id == MQTT_EVENT_CONNECTED) {
        esp_mqtt_client_subscribe(event->client, wire->down, 0);
    } else if (id == MQTT_EVENT_SUBSCRIBED) {
        turned(wire, true);
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        turned(wire, false);
    } else if (id == MQTT_EVENT_DATA) {
        take(wire, event);
    } else if (id == MQTT_EVENT_ERROR && event->error_handle) {
        cap_control_critical_enter();
        wire->refused = event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED &&
                        event->error_handle->connect_return_code >= MQTT_CONNECTION_REFUSE_BAD_USERNAME;   /* 3 means busy */
        cap_control_critical_exit();
    }
}

static bool sends(void *context, const uint8_t *bytes, size_t length)
{
    (void) context;
    return esp_mqtt_client_publish(s_wire->client, s_wire->up, (const char *) bytes, (int) length, 0, 0) >= 0;
}

static void over(void *context)
{
    cap_control_critical_enter();
    s_wire->session++;
    s_wire->busy = false;
    cap_control_critical_exit();
    s_wire->given.over(context);
}

/* The worker: the client's task is waited for, so a dial is cut first. */
static void ends(wire_t *wire)
{
    if (guest_dial_cut(wire->client, true)) return;   /* the next tick asks again */
    esp_mqtt_client_destroy(wire->client);
    link_down(&wire->link);
    for (item_t *item; (item = item_next(wire));) item_free(item);
    item_free(wire->coming);
    cap_control_critical_enter();
    s_wire = NULL;
    cap_control_critical_exit();
    free(wire);
}

static void job(void *context)
{
    wire_t *wire = context;
    if (s_closing) {
        ends(wire);
        return;
    }
    cap_control_critical_enter();
    grant_clock_t clock = {.now = wire->now};
    uint32_t turn = wire->turn;
    bool in = wire->in;
    wire->link.busy = wire->busy;
    cap_control_critical_exit();
    clock.running_s = running();
    if (turn != wire->seen) {
        wire->seen = turn;
        link_down(&wire->link);
        if (in) link_up(&wire->link, clock);
    }
    for (item_t *item; (item = item_next(wire)); item_free(item)) {
        if (item->turn != turn) continue;   /* of a connection that is gone */
        if (!item->kind[0]) link_take(&wire->link, clock, item->bytes, item->length);
        else if (item->session == wire->session) link_say(&wire->link, clock, item->kind, (const char *) item->bytes);
    }
    link_tick(&wire->link, clock);
    cap_control_critical_enter();
    wire->open = wire->turn == turn && wire->link.step == LINK_OPEN;
    if (wire->open) wire->wait = RECONNECT_FIRST;
    cap_control_critical_exit();
}

bool wire_open(const wire_login_t *login, const session_ends_t *known, const link_calls_t *calls, void *context, size_t max)
{
    esp_mqtt_client_config_t config = {
        .broker.address.uri = login->uri,
        .credentials = {.username = login->panel, .client_id = login->panel, .authentication.password = login->password},
        .session.keepalive = KEEPALIVE,
        .network = {.timeout_ms = DIAL_MS, .disable_auto_reconnect = true},
        .task.stack_size = TLS_STACK,
        .buffer = {.size = BUFFER, .out_size = BUFFER},
    };
    if (s_wire || !join_secure(login->uri) || !tls_server(&config, "")) return false;
    wire_t *wire = calloc(1, sizeof *wire);
    if (!wire) return false;
    wire->given = wire->calls = *calls;
    wire->calls.send = sends;
    wire->calls.over = over;
    wire->link = (link_t) {.calls = &wire->calls, .context = context, .known = known, .session.max = max};
    wire->wait = RECONNECT_FIRST;
    snprintf(wire->up, TOPIC, "mcp/%.32s/up", login->panel);
    snprintf(wire->down, TOPIC, "mcp/%.32s/dn", login->panel);
    wire->client = esp_mqtt_client_init(&config);
    s_closing = false;
    s_wire = wire;
    if (wire->client && esp_mqtt_client_register_event(wire->client, ESP_EVENT_ANY_ID, on_event, wire) == ESP_OK && esp_mqtt_client_start(wire->client) == ESP_OK) {
        return true;
    }
    if (wire->client) esp_mqtt_client_destroy(wire->client);   /* no task of its own runs yet */
    s_wire = NULL;
    free(wire);
    return false;
}

void wire_step(uint32_t now)
{
    static uint32_t s_second;
    if (plug_working() || !s_wire) return;   /* its memory goes in a job alone, and none runs now */
    wire_t *wire = s_wire;
    uint32_t second = running();
    cap_control_critical_enter();
    bool due = !s_closing && wire->redials && (int32_t) (second - wire->redial_at) >= 0;
    bool work = s_closing || wire->first || wire->turn != wire->seen || second != s_second;
    wire->now = now;
    if (due) wire->redials = false;
    cap_control_critical_exit();
    if (due && esp_mqtt_client_reconnect(wire->client) != ESP_OK) {   /* its task is not waiting yet */
        cap_control_critical_enter();
        wire->redials = true;
        cap_control_critical_exit();
    }
    if (work && plug_submit(job, wire)) s_second = second;
}

wire_state_t wire_state(void)
{
    cap_control_critical_enter();
    wire_state_t state = !s_wire ? WIRE_CLOSED : s_wire->open ? WIRE_OPEN : s_wire->in ? WIRE_UP : s_wire->refused ? WIRE_REFUSED : WIRE_DIALS;
    cap_control_critical_exit();
    return state;
}

uint32_t wire_session(void)
{
    return s_wire->session;
}

bool wire_say(uint32_t session, const char *kind, const char *payload)
{
    size_t length = strlen(payload) + 1;
    item_t *item = s_wire && !s_closing && strlen(kind) < SESSION_KIND && length <= SESSION_MESSAGE_UP ? item_make(length) : NULL;
    if (!item) return false;
    strcpy(item->kind, kind);
    memcpy(item->bytes, payload, length);
    item->session = session;
    return item_put(s_wire, item);
}

void wire_busy(bool busy)
{
    if (s_wire && !s_closing) s_wire->busy = busy;
}

void wire_close(void)
{
    if (!s_wire || s_closing) return;
    esp_mqtt_client_unregister_event(s_wire->client, ESP_EVENT_ANY_ID, on_event);   /* waits for one that runs */
    s_closing = true;
}
