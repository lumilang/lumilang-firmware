/* @req PROV-2 @req SEC-36. The guest sessions: a panel with no server browses, shows one code and offers it to every
 * server it found, and keeps the login of the one that proves it; a panel whose LAN server stopped answering browses for
 * that server's id and takes the new address only from a server that proves the pairing key there. The clients' tasks
 * only pass messages on: the UI task owns every session, and one job on the plugin's worker checks a code at a time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mqtt_client.h"

#include "cap_control.h"
#include "cap_keep.h"
#include "cap_mqtt.h"
#include "mqtt_link_guest.h"
#include "mqtt_link_join.h"
#include "mqtt_link_keep.h"
#include "mqtt_link_lan.h"
#include "mqtt_link_tls.h"
#include "cap_tcp.h"
#include "hex_text.h"
#include "plug.h"

static const char *TAG = "mqtt-link";
static void on_guest_event(void *context, esp_event_base_t base, int32_t id, void *data);
static bool join_close(void);

#define GUEST_STACK 6144
#define GUEST_BUFFER 1024
_Static_assert(JOIN_ADOPT_MAX + 64 <= GUEST_BUFFER, "a whole dn/adopt with its topic comes in one event");
#define GUEST_TIMEOUT_MS 3000      /* a LAN: closing a client waits this out while it dials a silent address */
#define GUEST_TOPIC_MAX (5 + 32 + 13 + 1)
#define SESSIONS_MAX 4
#define SECURE_MAX 2                /* each TLS session holds TLS_STACK and its records in internal RAM */
#define DIAL_US 20000000LL         /* a server that trickles its answer counts as silent after this */
#define BROWSE_LOST_US ((JOIN_BROWSE_MS + 5000) * 1000LL)   /* a browse that published nothing by then found no heap */
#define BROWSE_SLOW_US 30000000LL  /* between browses while a server has the code, or the first ten minutes are over */
#define VERIFY_US 5000000LL        /* a seek's answer comes this soon after the guest is in, or the address is not taken */
#define ANSWER_US 10000000LL       /* a server that took the code's last try has this long to end it */
#define CONFIRM_US 8000000LL       /* the panel's last word reaches the server within this, or no login is kept: the server drops it after ten */
#define BUSY_US 120000000LL        /* a server that takes nobody now is waited for this long, past the 90 s it holds a lost session; then the screen says it does not answer */
#define CLOSING_US 5000000LL       /* the link waits this long for the guests' memory */

typedef struct {
    size_t count;
    join_server_t rows[JOIN_SERVERS_MAX];
} found_t;
_Static_assert(sizeof(found_t) != sizeof(esp_err_t), "plug_take() answers are told apart by size");

typedef enum {
    STAGE_IDLE,       /* open, nothing asked yet */
    STAGE_OPEN,       /* browsing, and in touch with the servers found; the sessions say how far */
    STAGE_JOINED,     /* the login is kept: the panel dials as itself */
    STAGE_EXPIRED,    /* the window closed unanswered */
    STAGE_FAILED,     /* the login could not be kept */
    STAGE_CHANGED,    /* seeking: the server serves another certificate than the kept one */
} stage_t;

/* REACH_BUSY: the server answered but takes nobody now, being full or still holding this panel's last session, and is
 * dialed again. REACH_REFUSED: turned away for good, not asked again. */
typedef enum { REACH_NONE, REACH_DIALING, REACH_IN, REACH_SILENT, REACH_BUSY, REACH_REFUSED } reach_t;

/* One server the code is offered to. The client's task writes `reach`, `announce_due` and `inbox`, under the critical. */
typedef struct {
    join_server_t server;
    esp_mqtt_client_handle_t client;
    unsigned number;                 /* told apart from the session this slot held before; 0 for none */
    reach_t reach;
    int acknowledged;                /* the newest message the server has */
    int64_t hold_until_us;           /* dialing, or just lost: no waiting row takes its place before */
    int64_t busy_until_us;           /* 0 until it first took nobody; the client's task alone uses it */
    bool was_in;
    size_t row;                      /* of `found` */
    bool announce_due;
    char *inbox;                     /* heap: one dn/adopt not looked at yet */
    size_t inbox_length;
    join_exchange_t exchange;
    uint8_t tries;                   /* exchanges this server began */
} session_t;

/* Heap from guest_open() or guest_seek() until it closes: a panel whose server answers holds none of it. @req PROV-2 */
typedef struct {
    bool open;
    bool left;         /* the screen was left while the panel's last word was still on its way */
    bool look_asked;
    bool browsing;     /* a browse job runs */
    bool listed;       /* a browse has ended */
    bool typing;       /* the person opened the address field */
    bool mistyped;     /* what they typed last is no address */
    bool seeking;      /* guest_seek(): no screen, no code; the server proves the pairing key */
    size_t next_row;   /* seeking: the first row not yet tried */
    int64_t browsed_us;              /* when the last browse began or ended */
    int64_t look_until_us;           /* the list keeps filling until then, a code window after the screen asked */
    stage_t stage;     /* also a seek's client task, under the critical */
    unsigned changes;  /* counts what the screen may show, under the critical */
    unsigned told;     /* `changes` when the watcher last heard */
    found_t *found;                  /* heap while the screen is up */
    unsigned offered;                /* a bit for each row of `found` that has its session, or was turned away */
    unsigned dialed;                 /* and one for each that ever had one */
    size_t turn;                     /* the row that is first in line for the next free session */
    size_t next_check;               /* the session whose message is looked at first */
    session_t sessions[SESSIONS_MAX];
    join_window_t window;
    cap_mqtt_join_phase_t said;      /* what the code's screen says: the code, a wrong one, or a new one */
    int64_t tried_us;                /* when the last exchange began */
    int64_t window_end_us;           /* 0 until the code is up; under the critical, a seek's client task sets it */
    int64_t joined_us;
    session_t *joined;               /* where the login came from, */
    int last_word;                   /* the message that told it so, */
    bool heard;                      /* and whether it has that */
    char *announce;                  /* heap: {"nonce":"<nonce>", then a join's announce */
    char topic_announce[GUEST_TOPIC_MAX];
    char topic_up[GUEST_TOPIC_MAX];  /* up/adopt, a seek's up/verify */
    char topic_down[GUEST_TOPIC_MAX];
    char sought[MQTT_LINK_ID_MAX];       /* seeking: the server's id */
    char silent_uri[MQTT_LINK_URI_MAX];  /* seeking: the address that stopped answering */
    char key[JOIN_KEY_HEX + 1];      /* seeking: the pairing key kept with the login */
    char tls[MQTT_LINK_CN_MAX];      /* seeking: how the silent server's certificate is checked */
    char verify_nonce[JOIN_VERIFY_NONCE_HEX + 1];
} guest_t;

/* One dn/adopt being checked on the worker, with copies of all it needs: the sessions may end meanwhile. */
typedef struct {
    unsigned number;                 /* the session's */
    join_window_t window;
    join_exchange_t exchange;
    char panel_id[MQTT_LINK_ID_MAX + 1], server_id[MQTT_LINK_ID_MAX];
    char payload[JOIN_ADOPT_MAX];
    size_t length;
    join_login_t login;
    char reply[JOIN_REPLY_MAX];
    join_verdict_t verdict;
    bool abandoned;                  /* the guest closed meanwhile: the worker wipes it. */
    bool finished;                   /* Both under the critical */
} check_t;

static guest_t *s_guest;
static check_t *s_check;   /* the worker's while plug_working() */
static void (*s_watcher)(void);

#define NONCE_LEAD "{\"nonce\":\""
#define PAIR_LEAD "\",\"pair\":2,\"tls\":"   /* then `false` or `true `, by the session it goes out on */

static void changed(void)
{
    cap_control_critical_enter();
    s_guest->changes++;
    cap_control_critical_exit();
}

static void stage_set(stage_t stage)
{
    cap_control_critical_enter();
    s_guest->stage = stage;
    s_guest->changes++;
    cap_control_critical_exit();
}

static stage_t stage_get(void)
{
    cap_control_critical_enter();
    stage_t stage = s_guest->stage;
    cap_control_critical_exit();
    return stage;
}

static void reach_set(session_t *session, reach_t reach)
{
    int64_t now = esp_timer_get_time();
    cap_control_critical_enter();
    if (reach == REACH_IN) {
        session->was_in = true;
    } else if (!session->was_in) {
        session->hold_until_us = 0;
    } else if (session->reach == REACH_IN) {
        session->hold_until_us = now + DIAL_US;
    }
    session->reach = reach;
    session->announce_due = reach == REACH_IN;
    s_guest->changes++;
    cap_control_critical_exit();
}

static reach_t reach_get(const session_t *session)
{
    cap_control_critical_enter();
    reach_t reach = session->reach;
    cap_control_critical_exit();
    return reach;
}

/* UI task: the screen hears of every change since it last did. */
static void watcher_tell(void)
{
    cap_control_critical_enter();
    bool news = s_guest->changes != s_guest->told;
    s_guest->told = s_guest->changes;
    cap_control_critical_exit();
    if (news && s_watcher) {
        s_watcher();
    }
}

/* Clients on their way out: esp-mqtt waits for their own task, so the worker does. Under the critical. */
typedef struct {
    esp_mqtt_client_handle_t client;
    bool secure;
} closing_t;

static struct {
    closing_t clients[SESSIONS_MAX];
    size_t count;
} s_closing;

static size_t closing_count(void)
{
    cap_control_critical_enter();
    size_t count = s_closing.count;
    cap_control_critical_exit();
    return count;
}

/* The worker: every dial is told to end, and the clients past theirs go, each within its poll of a second. A dial that
 * will not end holds up neither them nor the worker. */
static void closing_job(void *context)
{
    (void) context;
    for (size_t index = 0; index < closing_count();) {
        cap_control_critical_enter();
        closing_t closing = s_closing.clients[index];
        cap_control_critical_exit();
        if (guest_dial_cut(closing.client, closing.secure)) {
            index++;
            continue;
        }
        esp_mqtt_client_destroy(closing.client);
        cap_control_critical_enter();
        s_closing.count--;
        memmove(s_closing.clients + index, s_closing.clients + index + 1, (s_closing.count - index) * sizeof closing);
        cap_control_critical_exit();
    }
}

void guest_closing_step(void)
{
    if (closing_count() && !plug_working()) {
        plug_submit(closing_job, NULL);   /* refused, the next tick asks again */
    }
}

/* UI task: the session's events end here; the worker ends its client. There is room: offers_step starts none past SESSIONS_MAX. */
static void client_close(session_t *session)
{
    esp_mqtt_client_unregister_event(session->client, ESP_EVENT_ANY_ID, on_guest_event);
    cap_control_critical_enter();
    s_closing.clients[s_closing.count++] = (closing_t) {session->client, join_secure(session->server.uri)};
    cap_control_critical_exit();
    guest_closing_step();
}

static void session_end(session_t *session)
{
    if (session->client) {
        client_close(session);
    }
    free(session->inbox);
    join_wipe(session, sizeof *session);
}

static void sessions_end(void)
{
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        session_end(&s_guest->sessions[index]);
    }
    free(s_guest->announce);
    s_guest->announce = NULL;
    s_guest->offered = s_guest->dialed = 0;
    s_guest->turn = 0;
    s_guest->window_end_us = 0;
    s_guest->said = CAP_MQTT_JOIN_CODE;
    join_wipe(s_guest->window.code, sizeof s_guest->window.code);
}

static void browse_job(void *context)
{
    (void) context;
    found_t *found = calloc(1, sizeof *found);
    if (found) {
        found->count = lan_browse(found->rows);
        plug_publish(found, sizeof *found);
        free(found);
    }
}

static bool check_keep(const char *tls)
{
    return tls[0] ? cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_CN, tls) == ESP_OK : mqtt_link_erased(MQTT_LINK_KEEP_CN);
}

/* The address last: it marks a server kept. A typed one is dialed where it was typed and never looked for, so it keeps
 * no pairing key; only when the server names an HTTPS address for a plain one does that take its place. */
static bool login_keep(join_login_t *login, const join_server_t *server)
{
    bool typed = !server->id[0];
    if (join_secure(server->uri) && !join_secure(login->uri)) {
        return false;   /* over HTTPS once, never plain by itself */
    }
    if (typed && join_secure(server->uri) == join_secure(login->uri)) {
        strcpy(login->uri, server->uri);
    }
    bool key = typed ? mqtt_link_erased(MQTT_LINK_KEEP_PAIRING)
                     : cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PAIRING, login->key) == ESP_OK;
    return key && check_keep(login->tls) && mqtt_link_erased(MQTT_LINK_KEEP_OWN) &&
           cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PASS, login->password) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_ID, login->login) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, login->server) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, login->uri) == ESP_OK;
}

/* A seek's client task: one dn/verify, the pairing key's proof for the endpoint dialed; the new address is kept only
 * then, and the link dials it with its login. A server kept over HTTPS moves nowhere under another certificate.
 * @req SEC-36 @req SEC-40 */
static void verify_take(const session_t *session, esp_mqtt_event_handle_t event)
{
    const char *uri = session->server.uri, *host = strstr(uri, "://") + 3;
    char endpoint[MQTT_LINK_URI_MAX], tls[MQTT_LINK_CN_MAX];
    snprintf(endpoint, sizeof endpoint, "%.*s", (int) strcspn(host, "/"), host);
    cap_control_critical_enter();
    bool in_time = esp_timer_get_time() <= s_guest->window_end_us;
    cap_control_critical_exit();
    if (!in_time || !join_verify_matches(s_guest->key, s_guest->verify_nonce, s_guest->sought, endpoint,
                                         event->data, (size_t) event->data_len, tls) || join_secure(uri) != !!tls[0]) {
        return;   /* a stray answer ends nothing: the real one may still come before the deadline */
    }
    if (join_secure(s_guest->silent_uri) && strcmp(tls, s_guest->tls)) {
        stage_set(STAGE_CHANGED);
        return;
    }
    bool kept = check_keep(tls) && cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, uri) == ESP_OK;
    stage_set(kept ? STAGE_JOINED : STAGE_FAILED);
    ESP_LOGI(TAG, "moved server %s", kept ? "proved" : "not kept");
}

/* A whole, live message on the session's down topic; a retained or split one is no answer. */
static bool answer_whole(esp_mqtt_event_handle_t event)
{
    size_t topic_length = strlen(s_guest->topic_down);
    return !event->retain && !event->current_data_offset && event->data_len == event->total_data_len &&
           (size_t) event->topic_len == topic_length && !memcmp(event->topic, s_guest->topic_down, topic_length);
}

/* A client's task: a dn/adopt for the UI task to have checked; one at a time, as the server sends them. */
static void inbox_put(session_t *session, const char *payload, size_t length)
{
    char *copy = length && length <= JOIN_ADOPT_MAX ? malloc(length) : NULL;
    if (!copy) {
        return;
    }
    memcpy(copy, payload, length);
    cap_control_critical_enter();
    bool taken = !session->inbox;
    if (taken) {
        session->inbox = copy;
        session->inbox_length = length;
    }
    cap_control_critical_exit();
    if (!taken) {
        free(copy);
    }
}

static void guest_in(session_t *session, esp_mqtt_client_handle_t client)
{
    esp_mqtt_client_subscribe(client, s_guest->topic_down, 1);
    if (s_guest->seeking) {
        int64_t answer_by_us = esp_timer_get_time() + VERIFY_US;
        cap_control_critical_enter();
        if (answer_by_us < s_guest->window_end_us) {
            s_guest->window_end_us = answer_by_us;   /* only ever earlier: a broker that drops and accepts again gains nothing */
        }
        cap_control_critical_exit();
        esp_mqtt_client_enqueue(client, s_guest->topic_up, s_guest->announce, 0, 1, 0, true);
    }
    session->busy_until_us = 0;
    reach_set(session, REACH_IN);
}

static void guest_refused(session_t *session, esp_mqtt_connect_return_code_t code)
{
    if (code != MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE) {
        reach_set(session, REACH_REFUSED);
        return;
    }
    int64_t now = esp_timer_get_time();
    if (!session->busy_until_us) {
        session->busy_until_us = now + BUSY_US;
    }
    reach_set(session, now < session->busy_until_us ? REACH_BUSY : REACH_SILENT);
}

static void on_guest_event(void *context, esp_event_base_t base, int32_t id, void *data)
{
    (void) base;
    session_t *session = context;
    esp_mqtt_event_handle_t event = data;
    if (id == MQTT_EVENT_CONNECTED) {
        guest_in(session, event->client);
    } else if (id == MQTT_EVENT_DISCONNECTED && reach_get(session) < REACH_BUSY) {
        reach_set(session, REACH_SILENT);
    } else if (id == MQTT_EVENT_DATA && answer_whole(event)) {
        if (s_guest->seeking) {
            verify_take(session, event);
        } else {
            inbox_put(session, event->data, (size_t) event->data_len);
        }
    } else if (id == MQTT_EVENT_PUBLISHED) {
        cap_control_critical_enter();
        session->acknowledged = event->msg_id;
        cap_control_critical_exit();
    } else if (id == MQTT_EVENT_ERROR && event->error_handle) {
        const esp_mqtt_error_codes_t *error = event->error_handle;
        if (error->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            guest_refused(session, error->connect_return_code);
        } else if (reach_get(session) == REACH_BUSY) {
            reach_set(session, REACH_SILENT);   /* gone since */
        }
    }
}

/* A new code for every server at once: each hears its nonce. */
static void window_renew(void)
{
    join_window_open(&s_guest->window, esp_fill_random);
    s_guest->said = CAP_MQTT_JOIN_NEW_CODE;
    cap_control_critical_enter();
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        s_guest->sessions[index].announce_due = s_guest->sessions[index].reach == REACH_IN;
    }
    cap_control_critical_exit();
}

/* UI task: the topics and what a session sends first, with a fresh nonce: a join's announce, or a seek's up/verify. */
static bool first_message_make(const char *panel_id)
{
    const char *down = s_guest->seeking ? "verify" : "adopt";
    snprintf(s_guest->topic_announce, sizeof s_guest->topic_announce, "disp/%s/up/announce", panel_id);
    snprintf(s_guest->topic_up, sizeof s_guest->topic_up, "disp/%s/up/%s", panel_id, down);
    snprintf(s_guest->topic_down, sizeof s_guest->topic_down, "disp/%s/dn/%s", panel_id, down);
    if (s_guest->seeking) {
        uint8_t nonce[JOIN_VERIFY_NONCE_HEX / 2];
        esp_fill_random(nonce, sizeof nonce);
        HEX_ENCODE(nonce, sizeof nonce, s_guest->verify_nonce);
        s_guest->announce = malloc(16 + JOIN_VERIFY_NONCE_HEX);
        if (s_guest->announce) {
            sprintf(s_guest->announce, NONCE_LEAD "%s\"}", s_guest->verify_nonce);
        }
        return s_guest->announce != NULL;
    }
    const char *announce = mqtt_link_guest_announce();
    size_t length = strlen(announce);
    s_guest->announce = length > 1 && announce[0] == '{' ? malloc(sizeof NONCE_LEAD + sizeof s_guest->window.nonce + sizeof PAIR_LEAD + 6 + length) : NULL;
    if (s_guest->announce) {
        join_window_open(&s_guest->window, esp_fill_random);
        sprintf(s_guest->announce, NONCE_LEAD "%s" PAIR_LEAD "false,%s", s_guest->window.nonce, announce + 1);
    }
    return s_guest->announce != NULL;
}

/* UI task, once the panel's id exists: a guest session for `server` in a free slot. */
static void session_start(session_t *session, const join_server_t *server, size_t row, const char *panel_id)
{
    static unsigned s_number;
    session_end(session);
    session->server = *server;
    session->number = ++s_number ? s_number : ++s_number;
    session->row = row;
    session->reach = s_guest->dialed >> row & 1 ? REACH_SILENT : REACH_DIALING;   /* a second dial leaves the screen as it is */
    session->hold_until_us = esp_timer_get_time() + DIAL_US;
    s_guest->offered |= 1u << row;
    s_guest->dialed |= 1u << row;
    s_guest->turn = row + 1;
    esp_mqtt_client_config_t config = {
        .broker.address.uri = session->server.uri,
        .credentials = {.username = JOIN_GUEST, .client_id = panel_id},
        .network.timeout_ms = GUEST_TIMEOUT_MS,
        .task.stack_size = GUEST_STACK,
        .buffer = {.size = GUEST_BUFFER, .out_size = GUEST_BUFFER},
    };
    if (join_secure(session->server.uri)) {
        config.task.stack_size = TLS_STACK;
        tls_guest(&config);
    }
    bool started = s_guest->announce || first_message_make(panel_id);
    session->client = started ? esp_mqtt_client_init(&config) : NULL;
    started = session->client && esp_mqtt_client_register_event(session->client, ESP_EVENT_ANY_ID, on_guest_event, session) == ESP_OK &&
              esp_mqtt_client_start(session->client) == ESP_OK;
    if (!started) {
        ESP_LOGW(TAG, "guest session not started");
        esp_mqtt_client_destroy(session->client);   /* no task of its own runs yet */
        session->client = NULL;
        session_end(session);
        session->reach = REACH_REFUSED;
    }
    changed();
}

static size_t found_count(void)
{
    return s_guest->found ? s_guest->found->count : 0;
}

/* The first row a code may still be offered to, or found_count(). */
static size_t row_unoffered(void)
{
    size_t row = 0;
    while (row < found_count() && (!s_guest->found->rows[row].pairs || s_guest->offered >> row & 1)) {
        row++;
    }
    return row;
}

bool guest_awaits_id(void)
{
    return s_guest && !s_guest->seeking && stage_get() == STAGE_OPEN && row_unoffered() < found_count();
}

static void check_free(void)
{
    join_wipe(s_check, sizeof *s_check);
    free(s_check);
    s_check = NULL;
}

/* UI task: a check holds the code and a login; one still running is wiped by its worker. */
static void check_abandon(void)
{
    if (!s_check) {
        return;
    }
    cap_control_critical_enter();
    bool finished = s_check->finished;
    s_check->abandoned = !finished;
    cap_control_critical_exit();
    if (finished) {
        check_free();
    }
    s_check = NULL;
}

static void guest_free(void)
{
    if (s_guest) {
        check_abandon();
        sessions_end();
        free(s_guest->found);
        join_wipe(s_guest, sizeof *s_guest);
        free(s_guest);
        s_guest = NULL;
    }
}

bool guest_open(void)
{
    guest_free();
    s_guest = calloc(1, sizeof *s_guest);
    if (!s_guest) {
        return false;
    }
    s_guest->open = true;
    s_guest->said = CAP_MQTT_JOIN_CODE;
    return true;
}

static bool look(void)
{
    if (stage_get() != STAGE_IDLE) {
        return false;
    }
    s_guest->look_asked = true;
    s_guest->listed = false;
    s_guest->look_until_us = esp_timer_get_time() + JOIN_WINDOW_SECONDS * 1000000LL;
    stage_set(STAGE_OPEN);
    return true;
}

bool guest_seek(const char *uri)
{
    if (closing_count() || (s_guest && s_guest->open) || !guest_open()) {   /* a finished join whose screen nobody closed goes */
        return false;
    }
    s_guest->seeking = true;
    if (cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, s_guest->sought, sizeof s_guest->sought) != ESP_OK ||
        cap_keep_get_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PAIRING, s_guest->key, sizeof s_guest->key) != ESP_OK ||
        !s_guest->key[0]) {
        guest_free();   /* no LAN server kept: a broker from the setup page or the build is not looked for */
        return false;
    }
    snprintf(s_guest->silent_uri, sizeof s_guest->silent_uri, "%s", uri);
    if (cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_CN, s_guest->tls, sizeof s_guest->tls) != ESP_OK) {
        s_guest->tls[0] = '\0';
    }
    ESP_LOGI(TAG, "seeking the silent server");
    return look();
}

/* Seeking: the next untried row with the server's id at another address; a fake one with that id hides no other. A
 * server kept over HTTPS is tried over HTTPS alone. @req SEC-40 */
static bool moved_row(join_server_t *server)
{
    while (s_guest->found && s_guest->next_row < s_guest->found->count) {
        *server = s_guest->found->rows[s_guest->next_row++];
        if (join_secure(s_guest->silent_uri)) {
            strcpy(server->uri, server->secure);
        }
        if (!strcmp(server->id, s_guest->sought) && server->uri[0] && strcmp(server->uri, s_guest->silent_uri)) {
            return true;
        }
    }
    return false;
}

/* A seek's next step: try the next row with the server's id, or end once every one failed to prove the key. */
static guest_result_t seek_step(void)
{
    session_t *session = &s_guest->sessions[0];
    cap_control_critical_enter();
    int64_t window_end_us = s_guest->window_end_us;
    cap_control_critical_exit();
    bool trying = session->client && reach_get(session) < REACH_BUSY && stage_get() == STAGE_OPEN && esp_timer_get_time() <= window_end_us;
    if (trying || !s_guest->listed) {
        return GUEST_OPEN;
    }
    sessions_end();
    guest_result_t ended = stage_get() == STAGE_CHANGED ? GUEST_CHANGED : GUEST_ENDED;
    join_server_t server;
    const char *panel_id = mqtt_link_panel_id();
    if (ended == GUEST_CHANGED || !panel_id || closing_count() > 1 || !moved_row(&server)) {
        guest_free();
        return ended;
    }
    stage_set(STAGE_OPEN);
    s_guest->window_end_us = esp_timer_get_time() + 2 * VERIFY_US;
    session_start(session, &server, 0, panel_id);
    return GUEST_OPEN;
}

static size_t reached(reach_t reach)
{
    size_t count = 0;
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        count += reach_get(&s_guest->sessions[index]) == reach;
    }
    return count;
}

/* While the screen is up the list keeps filling: a server that answers late still gets the code. */
static bool browse_again(void)
{
    int64_t now = esp_timer_get_time();
    bool slow = reached(REACH_IN) || now >= s_guest->look_until_us;
    return !s_guest->seeking && !s_guest->browsing && stage_get() == STAGE_OPEN && s_guest->listed &&
           now - s_guest->browsed_us >= (slow ? BROWSE_SLOW_US : JOIN_BROWSE_MS * 1000LL);
}

static void browse_ended(void)
{
    s_guest->browsing = false;
    s_guest->browsed_us = esp_timer_get_time();
    s_guest->listed = true;
    changed();
}

/* UI task: a browse's rows join the list once its job publishes them, and the next browse starts once one is due. */
static void browse_step(const void *taken, size_t taken_size)
{
    if (taken && taken_size == sizeof(found_t)) {
        const found_t *heard = taken;
        if (!s_guest->found) {
            s_guest->found = calloc(1, sizeof *s_guest->found);
        }
        for (size_t index = 0; s_guest->found && index < heard->count; index++) {
            s_guest->found->count = join_rows_add(s_guest->found->rows, s_guest->found->count, &heard->rows[index]);
        }
        browse_ended();
    } else if (s_guest->browsing && esp_timer_get_time() - s_guest->browsed_us > BROWSE_LOST_US) {
        browse_ended();
    }
    s_guest->look_asked = s_guest->look_asked || browse_again();
    if (s_guest->look_asked && !s_check && plug_submit(browse_job, NULL)) {
        s_guest->look_asked = false;
        s_guest->browsing = true;
        s_guest->browsed_us = esp_timer_get_time();
    }
}

/* One server at two addresses: two sessions under the panel's one id would push each other out. A typed address may be
 * any of the servers found, so it has the panel to itself. */
static bool same_server(const join_server_t *one, const join_server_t *other)
{
    return !one->id[0] || !other->id[0] || !strcmp(one->id, other->id);
}

static size_t clients_live(void)
{
    size_t count = 0;
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        count += s_guest->sessions[index].client != NULL;
    }
    return count;
}

static bool session_holds(const session_t *session)
{
    int64_t now = esp_timer_get_time();
    cap_control_critical_enter();
    bool holds = session->client && (session->reach == REACH_IN || now < session->hold_until_us);
    cap_control_critical_exit();
    return holds;
}

/* Its row waits for a session again: a server that was away gets its turn once more. */
static void session_evict(session_t *session)
{
    s_guest->offered &= ~(1u << session->row);
    session_end(session);
}

/* False while a session under way may be `row`'s own server; one that does not answer makes room for it. */
static bool server_free(const join_server_t *row)
{
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        if (session_holds(&s_guest->sessions[index]) && same_server(&s_guest->sessions[index].server, row)) {
            return false;
        }
    }
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        if (s_guest->sessions[index].client && same_server(&s_guest->sessions[index].server, row)) {
            session_evict(&s_guest->sessions[index]);
        }
    }
    return true;
}

/* The session `row` may take: a free one, or that of a server that does not answer; NULL while it has to wait. */
static session_t *session_for(const join_server_t *row)
{
    size_t secure = 0;
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        secure += s_guest->sessions[index].client && join_secure(s_guest->sessions[index].server.uri);
    }
    bool secure_only = join_secure(row->uri) && secure >= SECURE_MAX;
    session_t *slot = NULL;
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        session_t *session = &s_guest->sessions[index];
        bool fits = !session_holds(session) && (!secure_only || (session->client && join_secure(session->server.uri)));
        slot = fits && (!slot || !session->client) ? session : slot;
    }
    return slot;
}

/* UI task: each row found gets its session once one is free; until then it waits, first come first. */
static void offers_step(void)
{
    const char *panel_id = mqtt_link_panel_id();
    size_t first = s_guest->turn;
    for (size_t step = 0; panel_id && step < found_count(); step++) {
        size_t row = (first + step) % found_count();
        const join_server_t *server = &s_guest->found->rows[row];
        bool waits = server->pairs && !(s_guest->offered >> row & 1) && server_free(server);
        session_t *session = waits ? session_for(server) : NULL;
        if (!session) {
            continue;
        }
        if (session->client) {
            session_evict(session);
        }
        size_t closing = closing_count();
        if (closing + clients_live() >= SESSIONS_MAX || (closing && join_secure(server->uri))) {
            return;   /* what goes has not gone yet: this row stays first */
        }
        session_start(session, server, row, panel_id);
    }
}

/* The worker: the arithmetic of one exchange takes a second or so on a small chip. */
static void check_job(void *context)
{
    check_t *check = context;
    check->verdict = join_adopt_take(&check->window, &check->exchange, check->panel_id, check->server_id, check->payload, check->length,
                                     &check->login, check->reply, esp_fill_random);
    cap_control_critical_enter();
    bool abandoned = check->abandoned;
    check->finished = true;
    cap_control_critical_exit();
    if (abandoned) {
        join_wipe(check, sizeof *check);
        free(check);
    }
}

static session_t *session_numbered(unsigned number)
{
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        if (s_guest->sessions[index].number == number) {
            return &s_guest->sessions[index];
        }
    }
    return NULL;
}

/* UI task: what a finished check means for the code, and its answer to the server. One that left meanwhile gets none, for
 * esp-mqtt would hold the UI while it dials, and no login is kept that it would not hear of. */
static void check_apply(session_t *session)
{
    s_guest->window = s_check->window;
    session->exchange = s_check->exchange;
    if (reach_get(session) != REACH_IN) {
        s_check->reply[0] = '\0';
        s_check->verdict = s_check->verdict == JOIN_ADOPTED ? JOIN_IGNORED : s_check->verdict;
    }
    if (s_check->verdict == JOIN_ANSWERED) {
        s_guest->tried_us = esp_timer_get_time();
    } else if (s_check->verdict == JOIN_WRONG) {
        s_guest->said = CAP_MQTT_JOIN_WRONG_CODE;
    } else if (s_check->verdict == JOIN_ADOPTED) {
        bool kept = login_keep(&s_check->login, &session->server);
        if (!kept) {
            strcpy(s_check->reply, "{\"ok\":false}");
            ESP_LOGW(TAG, "login not kept");
        }
        s_guest->joined_us = esp_timer_get_time();
        s_guest->joined = session;
        s_guest->heard = false;
        stage_set(kept ? STAGE_JOINED : STAGE_FAILED);
    }
    if (s_check->reply[0]) {
        s_guest->last_word = esp_mqtt_client_enqueue(session->client, s_guest->topic_up, s_check->reply, 0, 1, 0, true);
    }
    if (s_check->verdict == JOIN_RENEWED) {
        window_renew();
    }
    changed();
}

/* UI task: a finished check is applied, then the next message waiting is given to the worker. */
static void check_collect(void)
{
    if (s_check && !plug_working()) {
        session_t *session = s_check->number ? session_numbered(s_check->number) : NULL;
        if (session && stage_get() == STAGE_OPEN) {
            check_apply(session);
        }
        check_free();
    }
}

/* One message of a server's on the worker; one past its tries is dropped, for it guesses or draws new codes to annoy. */
static void check_start(session_t *session, const char *panel_id, const char *message, size_t length)
{
    bool begins = length > 2 && !memcmp(message, "2.", 2);
    if (begins ? session->tries >= JOIN_SERVER_TRIES : !session->exchange.running) {
        return;
    }
    session->tries += begins;
    check_t *check = calloc(1, sizeof *check);
    if (!check) {
        return;
    }
    check->number = session->number;
    check->window = s_guest->window;
    check->exchange = session->exchange;
    snprintf(check->panel_id, sizeof check->panel_id, "%s", panel_id);
    strcpy(check->server_id, session->server.id);
    memcpy(check->payload, message, length);
    check->length = length;
    s_check = check;
    if (!plug_submit(check_job, check)) {
        check_free();
    }
}

static void check_step(void)
{
    check_collect();
    const char *panel_id = mqtt_link_panel_id();
    for (size_t step = 0; !s_check && panel_id && step < SESSIONS_MAX; step++) {
        size_t index = s_guest->next_check % SESSIONS_MAX;
        session_t *session = &s_guest->sessions[index];
        cap_control_critical_enter();
        char *inbox = session->inbox;
        size_t length = session->inbox_length;
        bool busy = inbox && plug_working();
        if (inbox && !busy) {
            session->inbox = NULL;
        }
        cap_control_critical_exit();
        if (busy) {
            lan_browse_stop();   /* a person waits for the answer */
            return;
        }
        s_guest->next_check = index + 1;   /* no server's messages keep another's waiting */
        if (inbox) {
            check_start(session, panel_id, inbox, length);
        }
        free(inbox);
    }
}

/* UI task: what each session owes its server. One turned away goes, or it would try again and again. */
static void sessions_step(void)
{
    for (size_t index = 0; index < SESSIONS_MAX; index++) {
        session_t *session = &s_guest->sessions[index];
        reach_t reach = reach_get(session);
        bool late = reach == REACH_DIALING && esp_timer_get_time() > session->hold_until_us;
        if (session->client && (late || reach == REACH_REFUSED)) {
            session_end(session);
            session->reach = late ? REACH_SILENT : REACH_REFUSED;
            changed();
        }
        cap_control_critical_enter();
        bool announce = session->announce_due;
        session->announce_due = false;
        cap_control_critical_exit();
        if (announce && session->client) {
            char *nonce = s_guest->announce + sizeof NONCE_LEAD - 1;
            memcpy(nonce, s_guest->window.nonce, sizeof s_guest->window.nonce - 1);
            memcpy(nonce + sizeof s_guest->window.nonce - 1 + sizeof PAIR_LEAD - 1, join_secure(session->server.uri) ? "true " : "false", 5);
            esp_mqtt_client_enqueue(session->client, s_guest->topic_announce, s_guest->announce, 0, 1, 0, true);   /* never retained */
        }
    }
}

/* UI task: the code's ten minutes, and a new code once a server took the last try and left. */
static void window_step(void)
{
    int64_t now = esp_timer_get_time();
    if (!s_guest->window_end_us && reached(REACH_IN)) {
        s_guest->window_end_us = now + JOIN_WINDOW_SECONDS * 1000000LL;
    }
    if (s_guest->window_end_us && now > s_guest->window_end_us) {
        sessions_end();
        stage_set(STAGE_EXPIRED);
    } else if (s_guest->window.tries >= JOIN_TRIES && !s_check && now - s_guest->tried_us > ANSWER_US) {
        window_renew();
        changed();
    }
}

/* The server kept goes, and all kept for it. The address first: a cut erase leaves no server kept. */
static bool login_erase(void)
{
    static const char *const keys[] = {MQTT_LINK_KEEP_URI, MQTT_LINK_KEEP_OWN, MQTT_LINK_KEEP_ID, MQTT_LINK_KEEP_PASS, MQTT_LINK_KEEP_CN,
                                       MQTT_LINK_KEEP_CLAIM, MQTT_LINK_KEEP_SERVER, MQTT_LINK_KEEP_PAIRING};
    bool erased = true;
    for (size_t index = 0; index < sizeof keys / sizeof keys[0]; index++) {
        erased = mqtt_link_erased(keys[index]) && erased;
    }
    return erased;
}

/* The server never had the panel's last word, so it has dropped the login: the panel drops it too. */
static void join_undo(void)
{
    ESP_LOGW(TAG, "the server did not take the panel's answer");
    login_erase();
    sessions_end();
    stage_set(STAGE_FAILED);
    if (s_guest->left) {
        s_guest->left = false;
        join_close();
    }
}

/* Whether the server has the panel's last word and the guest is done. */
static bool joined_step(void)
{
    int64_t since_us = esp_timer_get_time() - s_guest->joined_us;
    if (s_guest->joined && !s_guest->seeking) {
        cap_control_critical_enter();
        s_guest->heard = s_guest->last_word > 0 && s_guest->joined->acknowledged == s_guest->last_word;
        cap_control_critical_exit();
        if (!s_guest->heard) {
            if (since_us > CONFIRM_US) {
                join_undo();
            }
            return false;
        }
        s_guest->joined = NULL;
        s_guest->joined_us = esp_timer_get_time();
        since_us = 0;
        changed();
    }
    bool seeking = s_guest->seeking;
    if (clients_live()) {
        sessions_end();
    }
    if (!seeking && closing_count() && since_us < CLOSING_US) {
        return false;   /* their stacks are free before the link asks for its own */
    }
    free(s_guest->found);
    s_guest->found = NULL;
    s_guest->open = false;   /* STAGE_JOINED stays for the screen until it is left */
    if (seeking || s_guest->left) {
        guest_free();
    }
    cap_control_link_set(seeking ? "mqtt found its server again" : "mqtt joined a server");
    return true;
}

guest_result_t guest_step(const void *taken, size_t taken_size)
{
    if (!s_guest) {
        return GUEST_ENDED;
    }
    browse_step(taken, taken_size);
    if (s_guest->seeking && stage_get() != STAGE_JOINED) {
        return seek_step();
    }
    check_step();
    if (stage_get() == STAGE_OPEN) {
        offers_step();
        sessions_step();
        window_step();
    }
    watcher_tell();
    return stage_get() == STAGE_JOINED && joined_step() ? GUEST_KEPT : GUEST_OPEN;
}

void guest_close(void)
{
    guest_free();
}

bool cap_mqtt_join_open(void)
{
    return s_guest && s_guest->open && !s_guest->seeking;
}

/* What the search and the dials have come to. */
static cap_mqtt_join_phase_t search_phase(void)
{
    return reached(REACH_IN) ? s_guest->said
         : s_guest->window_end_us && clients_live() ? CAP_MQTT_JOIN_LOST
         : reached(REACH_DIALING) || reached(REACH_BUSY) || row_unoffered() < found_count() ? CAP_MQTT_JOIN_CONNECTING
         : reached(REACH_SILENT) ? CAP_MQTT_JOIN_UNREACHABLE
         : reached(REACH_REFUSED) ? CAP_MQTT_JOIN_REFUSED
         : !s_guest->listed ? CAP_MQTT_JOIN_LOOKING
         : found_count() ? CAP_MQTT_JOIN_OUTDATED : CAP_MQTT_JOIN_NOTHING;
}

static cap_mqtt_join_phase_t shown_phase(void)
{
    stage_t stage = stage_get();
    if (stage == STAGE_JOINED) {
        return s_guest->heard ? CAP_MQTT_JOIN_JOINED : CAP_MQTT_JOIN_CONNECTING;
    }
    if (s_guest->typing) {
        return s_guest->mistyped ? CAP_MQTT_JOIN_MISTYPED : CAP_MQTT_JOIN_TYPING;
    }
    if (stage == STAGE_OPEN && cap_tcp_up() != ESP_OK) {
        return CAP_MQTT_JOIN_NO_NETWORK;
    }
    return stage == STAGE_EXPIRED ? CAP_MQTT_JOIN_EXPIRED
         : stage == STAGE_FAILED ? CAP_MQTT_JOIN_REFUSED : search_phase();
}

/* @req SEC-36: the code reaches the glass and nowhere else. */
_Static_assert(JOIN_WINDOW_SECONDS == CAP_MQTT_JOIN_CODE_S, "the screen counts the window the join keeps");

bool cap_mqtt_join_read(cap_mqtt_join_t *join)
{
    if (!s_guest || s_guest->seeking) {
        return false;
    }
    join->phase = shown_phase();
    join->design = join->phase == CAP_MQTT_JOIN_JOINED && mqtt_link_design_heard();
    bool code = join->phase == CAP_MQTT_JOIN_CODE || join->phase == CAP_MQTT_JOIN_WRONG_CODE || join->phase == CAP_MQTT_JOIN_NEW_CODE;
    snprintf(join->code, sizeof join->code, "%s", code ? s_guest->window.code : "");
    cap_control_critical_enter();
    int64_t end_us = s_guest->window_end_us;
    cap_control_critical_exit();
    int64_t left_us = code && end_us ? end_us - esp_timer_get_time() : 0;
    join->seconds_left = left_us > 0 ? (uint16_t) ((left_us + 999999) / 1000000) : 0;
    snprintf(join->server, sizeof join->server, "%s", found_count() == 1 ? s_guest->found->rows[0].name : "");
    return true;
}

void cap_mqtt_join_watch(void (*changed)(void))
{
    s_watcher = changed;
}

static bool s_join_asked;   /* a consumer's screen asked for the setup screen; the core has not taken it yet */
static bool s_own_asked;    /* likewise for the screen that types an MQTT server */

void cap_mqtt_own_ask(void)
{
    s_own_asked = true;
}

bool cap_mqtt_own_asked(void)
{
    bool asked = s_own_asked;
    s_own_asked = false;
    return asked;
}

bool cap_mqtt_join_ask(void)
{
    s_join_asked = cap_mqtt_join_open();
    return s_join_asked;
}

bool cap_mqtt_join_asked(void)
{
    bool asked = s_join_asked && cap_mqtt_join_open();
    s_join_asked = false;
    return asked;
}

/* The screen closed: the servers and the code go; after the join the rest too, once the server has the panel's last word. */
static bool join_close(void)
{
    if (!s_guest->open) {
        guest_free();
    } else if (stage_get() == STAGE_JOINED) {
        s_guest->left = true;
    } else {
        sessions_end();
        free(s_guest->found);
        s_guest->found = NULL;
        s_guest->typing = false;
        s_guest->look_until_us = 0;
        stage_set(STAGE_IDLE);
    }
    return true;
}

/* A new code for the servers there are, and another look for more. */
static bool again(void)
{
    stage_t stage = stage_get();
    if (stage == STAGE_IDLE || stage == STAGE_JOINED) {
        return false;
    }
    sessions_end();
    s_guest->look_asked = !s_guest->browsing;
    s_guest->look_until_us = esp_timer_get_time() + JOIN_WINDOW_SECONDS * 1000000LL;
    stage_set(STAGE_OPEN);
    return true;
}

/* The address field opens or closes; the servers in touch stay so meanwhile. */
static bool typing_set(bool typing)
{
    s_guest->typing = typing && stage_get() != STAGE_JOINED;
    s_guest->mistyped = false;
    changed();
    return s_guest->typing == typing;
}

/* A typed server comes first and alone; the ones found follow once it does not answer. */
static bool typed(const char *text)
{
    join_server_t row;
    if (!s_guest->typing) {
        return false;
    }
    if (!s_guest->found) {
        s_guest->found = calloc(1, sizeof *s_guest->found);
    }
    if (!text || !s_guest->found || !join_typed_take(text, &row)) {
        s_guest->mistyped = true;
        changed();
        return false;
    }
    found_t *found = s_guest->found;
    size_t at = 0;   /* an address typed before it goes */
    while (at < found->count && found->rows[at].id[0] && strcmp(found->rows[at].uri, row.uri)) {
        at++;
    }
    at = at < JOIN_SERVERS_MAX ? at : JOIN_SERVERS_MAX - 1;
    found->count = at < found->count ? found->count : at + 1;
    memmove(found->rows + 1, found->rows, at * sizeof row);
    found->rows[0] = row;
    again();
    return typing_set(false);
}

bool cap_mqtt_join_step(const char *step, const char *text)
{
    if (!s_guest || s_guest->seeking) {
        return false;
    }
    if (!s_guest->open) {
        return !strcmp(step, "skip") && join_close();
    }
    return !strcmp(step, "look") ? look()
         : !strcmp(step, "hand") ? typing_set(true)
         : !strcmp(step, "type") ? typed(text)
         : !strcmp(step, "again") ? again()
         : !strcmp(step, "back") ? typing_set(false)
         : !strcmp(step, "skip") && join_close();
}

/* A LAN join's server, an install link's or a typed WebSocket (a certificate that expires or changes must leave a way
 * out at the glass, SEC-65) and a person's own MQTT server (PROV-5): each is the panel's only way back to a code. The
 * build's own broker comes back from no keep, so it is not offered. */
bool cap_mqtt_forgettable(void)
{
    char kept[MQTT_LINK_URI_MAX];
    if (cap_mqtt_join_open()) {
        return false;
    }
    return (cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, kept, MQTT_LINK_ID_MAX) == ESP_OK && kept[0]) ||
           (cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, kept, sizeof kept) == ESP_OK && (!strncmp(kept, "mqtt", 4) || !strncmp(kept, "ws", 2)));
}

bool cap_mqtt_forget(void)
{
    if (!cap_mqtt_forgettable()) {
        return false;
    }
    bool erased = login_erase();
    if (erased) {
        mqtt_link_leave();
    }
    ESP_LOGI(TAG, "server forgotten: %d", erased);
    return erased;
}
