/* @req PROV-2 @req SEC-36. The guest session: a panel with no server browses, shows a code, proves it to the server and
 * keeps the login the server signs under it; a panel whose LAN server stopped answering browses for that server's id
 * and takes the new address only from a server that proves the pairing key there. */
#include <stdarg.h>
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
#include "plug.h"

static const char *TAG = "mqtt-link";

#define GUEST_STACK 6144            /* the adopt check: 529 B of signed text on the heap and SHA-256 on this task */
#define GUEST_BUFFER 1024           /* dn/adopt is at most JOIN_ADOPT_MAX */
#define GUEST_TOPIC_MAX (5 + 32 + 13 + 1)
#define VERIFY_US 5000000LL        /* a seek's answer comes this soon after the guest is in, or the address is not taken */
#define STEP_PICK "pick."

typedef struct {
    size_t count;
    join_server_t rows[JOIN_SERVERS_MAX];
} found_t;
_Static_assert(sizeof(found_t) != sizeof(esp_err_t), "plug_take() answers are told apart by size");

typedef enum {
    PHASE_CLOSED,     /* no guest state: the panel has a server, or the screen was left after the join */
    PHASE_IDLE,       /* open, nothing asked yet */
    PHASE_LOOKING,
    PHASE_LISTED,     /* the browse ended: s_guest->found, maybe empty */
    PHASE_REACHING,   /* a server chosen: its broker not answered yet */
    PHASE_UNREACHABLE, /* its broker did not answer; the client keeps trying */
    PHASE_CODE,       /* the code is up and the server may send the login */
    PHASE_RENEWED,    /* the code was answered wrong: a new code is up */
    PHASE_JOINED,     /* the login is kept: the panel dials as itself */
    PHASE_EXPIRED,    /* the window closed unanswered */
    PHASE_REFUSED,    /* the broker refused the guest, or the login could not be kept */
} phase_t;

/* UI task, except where a field says the guest client's task writes it under the critical. Heap from guest_open() or
 * guest_seek() until it closes: a panel whose server answers holds none of it. @req PROV-2 */
typedef struct {
    bool open;
    bool look_asked;
    bool browsing;     /* a browse job runs; the screen keeps its phase while a later one refreshes the rows */
    bool typing;       /* the person opened the address field */
    bool seeking;      /* guest_seek(): no screen, no code; the server proves the pairing key */
    size_t next_row;   /* seeking: the first row not yet tried */
    int64_t browsed_us;              /* when the last browse ended */
    int64_t look_until_us;           /* the list keeps filling until then, a code window after the screen asked */
    phase_t phase;     /* also the guest task's, under the critical */
    unsigned changes;  /* counts phase changes, under the critical */
    unsigned told;     /* `changes` when the watcher last heard */
    found_t *found;                  /* heap while the screen lists rows */
    join_server_t chosen;
    join_window_t window;            /* the guest task's while the client lives: it renews it */
    int64_t window_end_us;           /* under the critical: a seek's guest task sets it */
    esp_mqtt_client_handle_t client;
    char *announce;                  /* heap: {"adopt":"<nonce>", then the announce's members; a seek's {"nonce"} */
    char topic_announce[GUEST_TOPIC_MAX];
    char topic_up[GUEST_TOPIC_MAX];  /* up/adopt, a seek's up/verify */
    char topic_down[GUEST_TOPIC_MAX];
    char silent_uri[MQTT_LINK_URI_MAX];  /* seeking: the address that stopped answering */
    char key[JOIN_KEY_HEX + 1];      /* seeking: the pairing key kept with the login */
    char verify_nonce[JOIN_VERIFY_NONCE_HEX + 1];
} guest_t;

static guest_t *s_guest;
static void (*s_watcher)(void);

static void phase_set(phase_t phase)
{
    cap_control_critical_enter();
    s_guest->phase = phase;
    s_guest->changes++;
    cap_control_critical_exit();
}

/* UI task: the screen hears of every phase change since it last did. */
static void watcher_tell(void)
{
    cap_control_critical_enter();
    bool changed = s_guest->changes != s_guest->told;
    s_guest->told = s_guest->changes;
    cap_control_critical_exit();
    if (changed && s_watcher) {
        s_watcher();
    }
}

static phase_t phase_get(char *code)
{
    if (!s_guest) {
        if (code) {
            code[0] = '\0';
        }
        return PHASE_CLOSED;
    }
    cap_control_critical_enter();
    phase_t phase = s_guest->phase;
    if (code) {
        bool shown = phase == PHASE_CODE || phase == PHASE_RENEWED;
        memcpy(code, shown ? s_guest->window.code : "", shown ? sizeof s_guest->window.code : 1);
    }
    cap_control_critical_exit();
    return phase;
}

/* UI task: the guest client and what it alone reads, gone. */
static void client_end(void)
{
    if (s_guest->client) {
        esp_mqtt_client_destroy(s_guest->client);
        s_guest->client = NULL;
    }
    free(s_guest->announce);
    s_guest->announce = NULL;
    memset(&s_guest->window, 0, sizeof s_guest->window);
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

/* Guest task: the announce with this window's nonce, or a seek's up/verify; never retained, so none outlives it. */
static void announce_send(esp_mqtt_client_handle_t client)
{
    if (s_guest->seeking) {
        esp_mqtt_client_enqueue(client, s_guest->topic_up, s_guest->announce, 0, 1, 0, true);
        return;
    }
    memcpy(s_guest->announce + 10, s_guest->window.nonce, JOIN_NONCE_HEX);   /* after {"adopt":" */
    esp_mqtt_client_enqueue(client, s_guest->topic_announce, s_guest->announce, 0, 1, 0, true);
}

/* The address last: it marks a server kept. */
static bool login_keep(const join_login_t *login)
{
    return cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PASS, login->password) == ESP_OK &&
           cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PAIRING, login->key) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_ID, login->login) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, login->server) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, login->uri) == ESP_OK;
}

/* Guest task, seeking: one dn/verify, the pairing key's proof for the endpoint dialed; the new address is kept only
 * then, and the link dials it with its login. @req SEC-36 */
static void verify_take(esp_mqtt_event_handle_t event)
{
    const char *uri = s_guest->chosen.uri, *host = strstr(uri, "://") + 3;
    char endpoint[MQTT_LINK_URI_MAX];
    snprintf(endpoint, sizeof endpoint, "%.*s", (int) strcspn(host, "/"), host);
    cap_control_critical_enter();
    bool in_time = esp_timer_get_time() <= s_guest->window_end_us;
    cap_control_critical_exit();
    if (!in_time || !join_verify_matches(s_guest->key, s_guest->verify_nonce, s_guest->chosen.id, endpoint,
                                         event->data, (size_t) event->data_len)) {
        return;   /* a stray answer ends nothing: the real one may still come before the deadline */
    }
    bool kept = cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, uri) == ESP_OK;
    phase_set(kept ? PHASE_JOINED : PHASE_REFUSED);
    ESP_LOGI(TAG, "moved server %s", kept ? "proved" : "not kept");
}

/* A whole, live message on the session's down topic; a retained or split one is no answer and draws no new code. */
static bool answer_whole(esp_mqtt_event_handle_t event)
{
    size_t topic_length = strlen(s_guest->topic_down);
    return !event->retain && !event->current_data_offset && event->data_len == event->total_data_len &&
           (size_t) event->topic_len == topic_length && !memcmp(event->topic, s_guest->topic_down, topic_length);
}

/* Guest task: one dn/adopt, or a seek's dn/verify. */
static void answer_take(esp_mqtt_event_handle_t event)
{
    if (!answer_whole(event)) {
        return;
    }
    if (s_guest->seeking) {
        verify_take(event);
        return;
    }
    join_window_t window = s_guest->window;
    join_login_t login;
    char reply[JOIN_REPLY_MAX];
    join_verdict_t verdict = join_adopt_take(&window, s_guest->chosen.id, event->data, (size_t) event->data_len,
                                             &login, reply, esp_random);
    bool kept = verdict == JOIN_ADOPTED && login_keep(&login);
    memset(&login, 0, sizeof login);
    if (verdict == JOIN_ADOPTED && !kept) {
        strcpy(reply, "{\"ok\":false}");
    }
    cap_control_critical_enter();
    s_guest->window = window;
    s_guest->phase = kept ? PHASE_JOINED
                   : verdict == JOIN_ADOPTED ? PHASE_REFUSED
                   : verdict == JOIN_RENEWED ? PHASE_RENEWED : s_guest->phase;
    s_guest->changes++;
    cap_control_critical_exit();
    if (reply[0]) {
        esp_mqtt_client_enqueue(event->client, s_guest->topic_up, reply, 0, 1, 0, true);
    }
    if (verdict == JOIN_RENEWED) {
        announce_send(event->client);
    }
    if (verdict == JOIN_ADOPTED && !kept) {
        ESP_LOGW(TAG, "login not kept");
    }
}

static void on_guest_event(void *context, esp_event_base_t base, int32_t id, void *data)
{
    (void) context;
    (void) base;
    esp_mqtt_event_handle_t event = data;
    phase_t phase = phase_get(NULL);
    if (id == MQTT_EVENT_CONNECTED) {
        esp_mqtt_client_subscribe(event->client, s_guest->topic_down, 1);
        if (s_guest->seeking) {
            int64_t answer_by_us = esp_timer_get_time() + VERIFY_US;
            cap_control_critical_enter();
            if (answer_by_us < s_guest->window_end_us) {
                s_guest->window_end_us = answer_by_us;   /* only ever earlier: a broker that drops and accepts again gains nothing */
            }
            cap_control_critical_exit();
        }
        announce_send(event->client);
        if (phase == PHASE_REACHING || phase == PHASE_UNREACHABLE) {
            phase_set(PHASE_CODE);
        }
    } else if (id == MQTT_EVENT_DISCONNECTED && phase == PHASE_REACHING) {
        phase_set(PHASE_UNREACHABLE);
    } else if (id == MQTT_EVENT_DATA) {
        answer_take(event);
    } else if (id == MQTT_EVENT_ERROR && event->error_handle &&
               event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        phase_set(PHASE_REFUSED);
    }
}

/* UI task: what the session sends first, with a fresh nonce: the announce of a join, or a seek's up/verify. */
static bool first_message_make(const char *panel_id)
{
    const char *down = s_guest->seeking ? "verify" : "adopt";
    snprintf(s_guest->topic_announce, sizeof s_guest->topic_announce, "disp/%s/up/announce", panel_id);
    snprintf(s_guest->topic_up, sizeof s_guest->topic_up, "disp/%s/up/%s", panel_id, down);
    snprintf(s_guest->topic_down, sizeof s_guest->topic_down, "disp/%s/dn/%s", panel_id, down);
    if (s_guest->seeking) {
        snprintf(s_guest->verify_nonce, sizeof s_guest->verify_nonce, "%08x%08x%08x%08x", (unsigned) esp_random(),
                 (unsigned) esp_random(), (unsigned) esp_random(), (unsigned) esp_random());
        s_guest->announce = malloc(16 + JOIN_VERIFY_NONCE_HEX);
        if (s_guest->announce) {
            sprintf(s_guest->announce, "{\"nonce\":\"%s\"}", s_guest->verify_nonce);
        }
        return s_guest->announce != NULL;
    }
    const char *announce = mqtt_link_guest_announce();
    size_t length = strlen(announce);
    s_guest->announce = length > 1 && announce[0] == '{' ? malloc(16 + JOIN_NONCE_HEX + length) : NULL;
    if (s_guest->announce) {
        join_window_open(&s_guest->window, esp_random);
        sprintf(s_guest->announce, "{\"adopt\":\"%s\",%s", s_guest->window.nonce, announce + 1);
    }
    return s_guest->announce != NULL;
}

/* UI task, once the panel's id exists: the guest session for the chosen server, with a fresh window. */
static bool client_start(const char *panel_id)
{
    if (!first_message_make(panel_id)) {
        return false;
    }
    esp_mqtt_client_config_t config = {
        .broker.address.uri = s_guest->chosen.uri,
        .credentials = {.username = JOIN_GUEST, .client_id = panel_id},
        .task.stack_size = GUEST_STACK,
        .buffer = {.size = GUEST_BUFFER, .out_size = GUEST_BUFFER},
    };
    s_guest->client = esp_mqtt_client_init(&config);
    if (!s_guest->client || esp_mqtt_client_register_event(s_guest->client, ESP_EVENT_ANY_ID, on_guest_event, NULL) != ESP_OK ||
        esp_mqtt_client_start(s_guest->client) != ESP_OK) {
        client_end();
        return false;
    }
    cap_control_critical_enter();
    s_guest->window_end_us = esp_timer_get_time() + (s_guest->seeking ? 2 * VERIFY_US : JOIN_WINDOW_SECONDS * 1000000LL);
    cap_control_critical_exit();
    return true;
}

bool guest_open(void)
{
    s_guest = calloc(1, sizeof *s_guest);
    if (!s_guest) {
        return false;
    }
    s_guest->open = true;
    s_guest->phase = PHASE_IDLE;
    return true;
}

/* UI task: the client first, so its task no longer reads what goes. */
static void guest_free(void)
{
    if (s_guest) {
        client_end();
        free(s_guest->found);
        memset(s_guest->key, 0, sizeof s_guest->key);
        free(s_guest);
        s_guest = NULL;
    }
}

static bool choose(const join_server_t *row)
{
    if (!s_guest || !s_guest->open) {
        return false;
    }
    client_end();
    s_guest->chosen = *row;
    phase_set(PHASE_REACHING);   /* guest_step() starts the client once the panel's id exists */
    return true;
}

static bool look(void)
{
    if (!s_guest || !s_guest->open || phase_get(NULL) == PHASE_LOOKING) {
        return false;
    }
    client_end();
    s_guest->look_asked = true;
    s_guest->look_until_us = esp_timer_get_time() + JOIN_WINDOW_SECONDS * 1000000LL;
    phase_set(PHASE_LOOKING);
    return true;
}

bool guest_seek(const char *uri)
{
    if (s_guest || !guest_open()) {
        return false;
    }
    s_guest->seeking = true;
    if (cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, s_guest->chosen.id, sizeof s_guest->chosen.id) != ESP_OK ||
        cap_keep_get_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PAIRING, s_guest->key, sizeof s_guest->key) != ESP_OK ||
        !s_guest->key[0]) {
        guest_free();   /* no LAN server kept: a broker from the setup page or the build is not looked for */
        return false;
    }
    snprintf(s_guest->silent_uri, sizeof s_guest->silent_uri, "%s", uri);
    ESP_LOGI(TAG, "seeking the silent server");
    return look();
}

/* Seeking: the next untried row with the server's id at another address; a fake one with that id hides no other. */
static const join_server_t *moved_row(void)
{
    while (s_guest->found && s_guest->next_row < s_guest->found->count) {
        const join_server_t *row = &s_guest->found->rows[s_guest->next_row++];
        if (!strcmp(row->id, s_guest->chosen.id) && strcmp(row->uri, s_guest->silent_uri)) {
            return row;
        }
    }
    return NULL;
}

/* A seek's next step: try the next row with the server's id, or end once every one failed to prove the key. */
static guest_result_t seek_step(phase_t phase)
{
    bool next = phase == PHASE_LISTED || phase == PHASE_REFUSED || phase == PHASE_EXPIRED;
    const join_server_t *row = next ? moved_row() : NULL;
    if (row) {
        join_server_t chosen = *row;
        choose(&chosen);
    } else if (next) {
        guest_free();
        return GUEST_ENDED;
    }
    return GUEST_OPEN;
}

/* While the person chooses, the list keeps filling: a server that answers late still appears. */
static bool browse_again(phase_t phase)
{
    int64_t now = esp_timer_get_time();
    return !s_guest->seeking && !s_guest->browsing && now < s_guest->look_until_us &&
           now - s_guest->browsed_us >= JOIN_BROWSE_MS * 1000LL &&
           (phase == PHASE_LISTED || phase == PHASE_UNREACHABLE || phase == PHASE_REFUSED);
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
        s_guest->browsing = false;
        s_guest->browsed_us = esp_timer_get_time();
        phase_t phase = phase_get(NULL);
        phase_set(phase == PHASE_LOOKING ? PHASE_LISTED : phase);   /* the screen hears of new rows either way */
    }
    s_guest->look_asked = s_guest->look_asked || browse_again(phase_get(NULL));
    if (s_guest->look_asked && plug_submit(browse_job, NULL)) {
        s_guest->look_asked = false;
        s_guest->browsing = true;
    }
}

/* UI task: the guest client starts once the panel's id exists and ends when its window closes. */
static void client_step(phase_t phase)
{
    const char *panel_id = mqtt_link_panel_id();
    if (phase == PHASE_REACHING && !s_guest->client && panel_id && !client_start(panel_id)) {
        phase_set(PHASE_REFUSED);
    }
    cap_control_critical_enter();
    int64_t window_end_us = s_guest->window_end_us;
    cap_control_critical_exit();
    if (s_guest->client && phase != PHASE_JOINED && esp_timer_get_time() > window_end_us) {
        client_end();
        phase_set(PHASE_EXPIRED);
    }
}

guest_result_t guest_step(const void *taken, size_t taken_size)
{
    if (!s_guest) {
        return GUEST_ENDED;
    }
    browse_step(taken, taken_size);
    phase_t phase = phase_get(NULL);
    client_step(phase);
    if (phase != PHASE_JOINED) {
        if (s_guest->seeking) {
            return seek_step(phase_get(NULL));
        }
        watcher_tell();
        return GUEST_OPEN;
    }
    watcher_tell();
    bool seeking = s_guest->seeking;
    client_end();
    free(s_guest->found);
    s_guest->found = NULL;
    s_guest->open = false;   /* JOINED stays for the screen until it is left */
    if (seeking) {
        guest_free();
    }
    cap_control_link_set(seeking ? "mqtt found its server again" : "mqtt joined a server");
    return GUEST_KEPT;
}

void guest_close(void)
{
    guest_free();
}

/* What the screen says in each phase; a format takes the server's name, then the code. */
static const char *const SCREENS[] = {
    [PHASE_IDLE] = "Looking for your server on this network.",
    [PHASE_LOOKING] = "Looking for your server on this network.",
    [PHASE_LISTED] = "No server found yet. The panel keeps looking.",
    [PHASE_REACHING] = "Connecting to %s.",
    [PHASE_UNREACHABLE] = "This panel cannot reach %s. Pick another server or type its address.",
    [PHASE_CODE] = "Enter this code in %s: %s",
    [PHASE_RENEWED] = "That code did not match. Enter this new code in %s: %s",
    [PHASE_JOINED] = "This panel now belongs to %s.",
    [PHASE_EXPIRED] = "The code has expired. Tap New code to get another.",
    [PHASE_REFUSED] = "%s did not let this panel in. Pick another server or type its address.",
};

/* `format` appended to `state` at `*used`; false once it no longer fits. */
__attribute__((format(printf, 4, 5))) static bool append(char *state, size_t room, size_t *used, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int written = *used < room ? vsnprintf(state + *used, room - *used, format, arguments) : -1;
    va_end(arguments);
    *used += written > 0 ? (size_t) written : 0;
    return written >= 0 && *used < room;
}

static bool rows_append(char *state, size_t room, size_t *used, const found_t *found, const char *row_verb)
{
    bool fits = true;
    for (size_t index = 0; fits && found && index < found->count; index++) {
        fits = append(state, room, used, "%s{\"label\":\"%s\",\"verb\":\"%s%u\"}", index ? "," : "",
                      found->rows[index].name, row_verb, (unsigned) index);
    }
    return fits;
}

static bool windowed(phase_t phase)
{
    return phase == PHASE_CODE || phase == PHASE_RENEWED || phase == PHASE_EXPIRED;
}

/* The person may pick a row or type an address: nothing is under way with a server. */
static bool choosing(phase_t phase)
{
    return phase <= PHASE_LISTED || phase == PHASE_UNREACHABLE || phase == PHASE_REFUSED;
}

bool cap_mqtt_join_open(void)
{
    return s_guest && s_guest->open && !s_guest->seeking;
}

/* The status line: a found server's rows ask for a tap, otherwise the phase speaks. */
static const char *status_of(phase_t phase, const found_t *found)
{
    return found && found->count && phase <= PHASE_LISTED ? "Tap your server." : SCREENS[phase];
}

/* The first button: a new code once a window is up, the address field while choosing, else none. */
static const char *go_of(phase_t phase, bool typing)
{
    return windowed(phase) ? "New code" : choosing(phase) && !typing ? "Type the address" : NULL;
}

/* @req SEC-36: the code reaches the glass and nowhere else. Names are JSON-safe from copy_cut(). */
bool cap_mqtt_join_state(char *state, size_t room, const char *row_verb, const char *members)
{
    char code[JOIN_CODE_DIGITS + 1], spaced[8];
    phase_t phase = phase_get(code);
    if (phase == PHASE_CLOSED || s_guest->seeking) {
        return false;
    }
    snprintf(spaced, sizeof spaced, "%.3s %.3s", code, code[0] ? code + 3 : "");
    const found_t *found = choosing(phase) ? s_guest->found : NULL;
    bool typing = s_guest->typing && choosing(phase);
    const char *go = go_of(phase, typing);
    size_t used = 0;
    return append(state, room, &used, "{%s\"status\":\"", members) &&
           append(state, room, &used, status_of(phase, found), s_guest->chosen.name, spaced) &&
           (!go || append(state, room, &used, "\",\"go\":\"%s", go)) &&
           append(state, room, &used, "\",\"skip\":\"%s\",\"typing\":%d,\"rows\":[",
                  phase == PHASE_JOINED ? "Done" : "Not now", typing) &&
           rows_append(state, room, &used, found, row_verb) && append(state, room, &used, "]}");
}

void cap_mqtt_join_watch(void (*changed)(void))
{
    s_watcher = changed;
}

/* The screen closed: rows and guest session go; after the join, the rest too. */
static bool join_close(void)
{
    if (s_guest && !s_guest->open) {
        guest_free();
    } else if (s_guest) {
        client_end();
        free(s_guest->found);
        s_guest->found = NULL;
        s_guest->typing = false;
        s_guest->look_until_us = 0;
        phase_set(PHASE_IDLE);
    }
    return true;
}

/* New code once a window is up; otherwise the address field opens. */
static bool again(void)
{
    phase_t phase = phase_get(NULL);
    if (windowed(phase) && s_guest->chosen.uri[0]) {
        join_server_t chosen = s_guest->chosen;
        return choose(&chosen);
    }
    s_guest->typing = choosing(phase);
    phase_set(phase);
    return s_guest->typing;
}

bool cap_mqtt_join_step(const char *step, const char *text)
{
    if (!s_guest || s_guest->seeking) {
        return false;
    }
    if (!strncmp(step, STEP_PICK, sizeof STEP_PICK - 1)) {
        size_t index = strtoul(step + sizeof STEP_PICK - 1, NULL, 10);
        return s_guest->found && index < s_guest->found->count && choose(&s_guest->found->rows[index]);
    }
    join_server_t row;
    return !strcmp(step, "look") ? phase_get(NULL) == PHASE_IDLE && look()
         : !strcmp(step, "type") ? text && join_typed_take(text, &row) && choose(&row)
         : !strcmp(step, "again") ? again()
         : !strcmp(step, "skip") && join_close();
}

/* Only a LAN join is forgotten here: a setup page's or the build's broker, and a cloud claim, come back only from there. */
bool cap_mqtt_forgettable(void)
{
    char server[MQTT_LINK_ID_MAX];
    return !cap_mqtt_join_open() &&
           cap_keep_get(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_SERVER, server, sizeof server) == ESP_OK && server[0];
}

bool cap_mqtt_forget(void)
{
    if (!cap_mqtt_forgettable()) {
        return false;
    }
    static const char *const keys[] = {MQTT_LINK_KEEP_URI, MQTT_LINK_KEEP_ID, MQTT_LINK_KEEP_PASS, MQTT_LINK_KEEP_CN,
                                       MQTT_LINK_KEEP_CLAIM, MQTT_LINK_KEEP_SERVER, MQTT_LINK_KEEP_PAIRING};   /* uri first: a cut erase leaves no server kept */
    bool erased = true;
    for (size_t index = 0; index < sizeof keys / sizeof keys[0]; index++) {
        esp_err_t done = cap_keep_erase(MQTT_LINK_KEEP_NS, keys[index]);
        erased = erased && (done == ESP_OK || done == ESP_ERR_NOT_FOUND);
    }
    ESP_LOGI(TAG, "server forgotten: %d", erased);
    return erased;
}
