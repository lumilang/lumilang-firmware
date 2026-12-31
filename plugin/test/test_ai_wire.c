/* test_ai_wire - wire.c over an MQTT client, a worker and a link that only note what they are told; the link itself is test_ai_link's. @req SEC-45 */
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
#include "wire.h"

static int s_checks, s_failures;
#define CHECK(what) (s_checks++, (what) ? (void) 0 : (void) (s_failures++, printf("line %d: %s\n", __LINE__, #what)))

esp_log_level_t host_log_level = ESP_LOG_NONE;
struct esp_mqtt_client { int none; };
static struct esp_mqtt_client s_client;
static esp_mqtt_client_config_t s_config;
static void (*s_handler)(void *, esp_event_base_t, int32_t, void *);
static void *s_context;
static int s_inits, s_starts, s_destroys, s_reconnects, s_published, s_critical, s_cuts;
static void (*s_meanwhile)(void);    /* once, while the link takes a message */
static bool s_refuse_start, s_refuse_reconnect, s_dialing;
static char s_topic[80], s_named[8];
static int64_t s_time = 1000;
static uint32_t s_expected = 77;     /* the time the link is told */
static plug_work_fn s_job;
static void *s_argument;
static char s_did[60000];              /* what the link was told, in order */

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config) { s_config = *config; s_inits++; return &s_client; }
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event, esp_event_handler_t handler, void *context)
{
    (void) client;
    (void) event;
    s_handler = handler;
    s_context = context;
    return ESP_OK;
}
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client) { (void) client; s_starts++; return s_refuse_start ? ESP_FAIL : ESP_OK; }
esp_err_t esp_mqtt_client_reconnect(esp_mqtt_client_handle_t client) { (void) client; if (s_refuse_reconnect) return ESP_FAIL; s_reconnects++; return ESP_OK; }
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client) { (void) client; s_destroys++; return ESP_OK; }
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos) { (void) client; (void) qos; strcpy(s_topic, topic); return 1; }
int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic, const char *data, int length, int qos, int retain)
{
    (void) client;
    (void) data;
    CHECK(!qos && !retain && !s_critical && !strcmp(topic, "mcp/0123456789abcdef0123456789abcdef/up"));
    s_published += length;
    return 0;
}
bool guest_dial_cut(esp_mqtt_client_handle_t client, bool secure) { (void) client; return secure && s_dialing; }
void guest_socket_cut(esp_mqtt_client_handle_t client, bool secure) { CHECK(client == &s_client && secure && !s_critical); s_cuts++; }
bool tls_server(esp_mqtt_client_config_t *config, const char *check) { (void) config; snprintf(s_named, sizeof s_named, "[%s]", check); return true; }
bool join_secure(const char *uri) { return !strncmp(uri, "wss://", 6); }
void join_wipe(void *bytes, size_t count) { memset(bytes, 0, count); }
void cap_control_critical_enter(void) { CHECK(!s_critical++); }
void cap_control_critical_exit(void) { CHECK(!--s_critical); }
int64_t esp_timer_get_time(void) { return s_time * 1000000; }
uint32_t esp_random(void) { return 0; }
bool plug_working(void) { return s_job != NULL; }
bool plug_submit(plug_work_fn work, void *argument)
{
    if (s_job) return false;
    s_job = work;
    s_argument = argument;
    return true;
}

static void did(const char *what) { CHECK(!s_critical); strcat(strcat(s_did, what), " "); }
void link_up(link_t *link, grant_clock_t clock) { (void) clock; did("up"); link->step = LINK_ASKED; }
void link_down(link_t *link)
{
    did("down");
    if (link->step != LINK_DOWN) link->calls->over(link->context);
    link->step = LINK_DOWN;
}
void link_tick(link_t *link, grant_clock_t clock) { (void) link; (void) clock; }
void link_take(link_t *link, grant_clock_t clock, const uint8_t *bytes, size_t length)
{
    char text[40];
    CHECK(clock.now == s_expected);
    snprintf(text, sizeof text, "take:%zu:%.*s", length, length < 9 ? (int) length : 9, (const char *) bytes);
    did(text);
    void (*meanwhile)(void) = s_meanwhile;
    s_meanwhile = NULL;
    if (meanwhile) meanwhile();
    if (!memcmp(bytes, "open", 4)) link->step = LINK_OPEN;
    if (!memcmp(bytes, "over", 4)) link->calls->over(link->context);
    link->calls->send(link->context, bytes, length);
}
bool link_say(link_t *link, grant_clock_t clock, const char *kind, const char *payload)
{
    (void) link;
    (void) clock;
    char text[60];
    snprintf(text, sizeof text, "say:%s:%.20s", kind, payload);
    did(text);
    return true;
}
static void over(void *context) { CHECK(context == &s_checks); did("over"); }

static bool told(const char *what)
{
    bool same = !strcmp(s_did, what);
    if (!same) printf("told: %s\n", s_did);
    s_did[0] = '\0';
    return same;
}

static void work(void)
{
    wire_step(77);
    if (!s_job) return;
    s_job(s_argument);
    s_job = NULL;
}

static void event(int32_t id, int code)
{
    esp_mqtt_error_codes_t error = {.error_type = code ? MQTT_ERROR_TYPE_CONNECTION_REFUSED : MQTT_ERROR_TYPE_TCP_TRANSPORT, .connect_return_code = (esp_mqtt_connect_return_code_t) code};
    esp_mqtt_event_t event = {.client = &s_client, .error_handle = &error};
    s_handler(s_context, NULL, id, &event);
}

static void comes(const char *text, int from, int count, int total, const char *topic, bool retain)
{
    char *data = malloc((size_t) count + !count);
    memcpy(data, text + from, (size_t) count);
    esp_mqtt_event_t event = {.client = &s_client, .data = data, .data_len = count, .total_data_len = total, .current_data_offset = from,
                              .topic = from ? NULL : (char *) topic, .topic_len = from ? 0 : (int) strlen(topic), .retain = retain};
    s_handler(s_context, NULL, MQTT_EVENT_DATA, &event);
    free(data);
}

#define DOWN "mcp/0123456789abcdef0123456789abcdef/dn"
static void whole(const char *text) { comes(text, 0, (int) strlen(text), (int) strlen(text), DOWN, false); }

static void in(void)
{
    event(MQTT_EVENT_CONNECTED, 0);
    event(MQTT_EVENT_SUBSCRIBED, 0);
}

static const wire_login_t LOGIN = {"wss://service/api/lumilang/mqtt", "0123456789abcdef0123456789abcdef", "secret"};
static const session_ends_t KNOWN;
static const link_calls_t CALLS = {.over = over};
static bool opens(const wire_login_t *login) { return wire_open(login, &KNOWN, &CALLS, &s_checks, 1000); }

static void closes(void)
{
    wire_close();
    work();
    CHECK(wire_state() == WIRE_CLOSED);
    s_did[0] = '\0';
}

static void check_dial(void)
{
    wire_login_t plain = LOGIN;
    plain.uri = "ws://service/api/lumilang/mqtt";
    CHECK(!opens(&plain) && !s_inits);
    s_refuse_start = true;
    CHECK(!opens(&LOGIN) && s_destroys == 1 && wire_state() == WIRE_CLOSED);
    s_refuse_start = false;
    CHECK(opens(&LOGIN) && !opens(&LOGIN) && wire_state() == WIRE_DIALS);
    CHECK(!strcmp(s_named, "[]"));   /* the certificate by the address's own name */
    CHECK(!strcmp(s_config.credentials.username, LOGIN.panel) && !strcmp(s_config.credentials.client_id, LOGIN.panel) &&
          !strcmp(s_config.credentials.authentication.password, "secret"));
    CHECK(s_config.network.disable_auto_reconnect && !s_config.session.last_will.topic && s_config.session.keepalive == 60);
    event(MQTT_EVENT_CONNECTED, 0);
    CHECK(!strcmp(s_topic, DOWN) && wire_state() == WIRE_DIALS);
    work();
    CHECK(told(""));   /* no hello before the panel hears its topic */
    event(MQTT_EVENT_SUBSCRIBED, 0);
    work();
    CHECK(told("down up ") && wire_state() == WIRE_UP);
}

static void check_messages(void)
{
    whole("open");
    work();
    CHECK(told("take:4:open ") && wire_state() == WIRE_OPEN && s_published == 4);
    comes("123456789", 0, 4, 9, DOWN, false);
    work();
    CHECK(told(""));
    comes("123456789", 4, 5, 9, DOWN, false);
    whole("xy");
    whole("");
    whole("x");
    work();
    CHECK(told("take:9:123456789 take:2:xy "));
    comes("retained", 0, 8, 8, DOWN, true);
    comes("other", 0, 5, 5, "mcp/0123456789abcdef0123456789abcdef/up", false);
    comes("other", 0, 5, 5, DOWN "x", false);
    comes("123456789", 0, 4, 9, DOWN, false);
    comes("123456789", 6, 3, 9, DOWN, false);   /* a piece is missing */
    comes("123456789", 0, 4, 9, DOWN, false);
    comes("123456789", 4, 5, 7, DOWN, false);   /* another size */
    int cuts = s_cuts;
    comes("long", 0, 4, 100000, DOWN, false);
    CHECK(s_cuts == cuts + 1);
    work();
    CHECK(told(""));
}

static void check_says(void)
{
    uint32_t session = wire_session();
    CHECK(wire_say(session, "answer", "{\"re\":1}") && !wire_say(session, "a-kind-far-too-long", "") && told(""));
    work();
    CHECK(told("say:answer:{\"re\":1} "));
    whole("over");
    CHECK(wire_say(session, "answer", "old"));   /* the person pressed before the worker saw the end */
    work();
    CHECK(told("take:4:over over ") && wire_session() == session + 1);
    wire_say(session + 1, "input", "new");
    work();
    CHECK(told("say:input:new "));
}

static void check_room(void)
{
    static char big[4001];
    memset(big, 'b', 4000);
    whole(big);
    CHECK(wire_say(wire_session(), "input", "fits"));
    big[3000] = '\0';
    whole(big);                                    /* 1000, a part of 4096 and 1024 are held */
    big[1050] = '\0';
    whole(big);
    work();
    CHECK(told("take:4000:bbbbbbbbb say:input:fits take:1050:bbbbbbbbb "));
    whole("again");
    work();
    CHECK(told("take:5:again "));
}

/* How long it waits for the next dial. */
static int redial(void)
{
    int before = s_reconnects, seconds = 0;
    while (s_reconnects == before && seconds < 500) {
        s_time++;
        seconds++;
        work();
    }
    return seconds;
}

static void check_lost(void)
{
    whole("open");
    work();
    whole("late");
    comes("123456789", 0, 4, 9, DOWN, false);
    event(MQTT_EVENT_DISCONNECTED, 0);
    CHECK(wire_state() == WIRE_DIALS && !wire_say(wire_session(), "input", "nobody hears"));
    s_did[0] = '\0';
    work();
    CHECK(told("down over "));
    CHECK(redial() == 2);
    static const int WAITS[] = {4, 8, 16, 32, 64, 120, 120};
    for (size_t at = 0; at < sizeof WAITS / sizeof *WAITS; at++) {
        event(MQTT_EVENT_ERROR, 0);
        event(MQTT_EVENT_DISCONNECTED, 0);
        CHECK(redial() == WAITS[at]);
    }
    in();                                          /* that alone does not shorten the next wait */
    work();
    event(MQTT_EVENT_DISCONNECTED, 0);
    CHECK(redial() == 120);
    in();
    work();
    whole("open");
    work();
    event(MQTT_EVENT_DISCONNECTED, 0);
    s_refuse_reconnect = true;
    CHECK(redial() == 500);
    s_refuse_reconnect = false;
    CHECK(redial() == 1);
    event(MQTT_EVENT_ERROR, MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE);
    event(MQTT_EVENT_DISCONNECTED, 0);
    CHECK(wire_state() == WIRE_DIALS && redial() == 4);
    event(MQTT_EVENT_ERROR, MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED);
    event(MQTT_EVENT_DISCONNECTED, 0);
    CHECK(wire_state() == WIRE_REFUSED && redial() == 120);
    in();
    CHECK(wire_state() == WIRE_UP);
    s_did[0] = '\0';
}

static void lost_and_late(void)
{
    event(MQTT_EVENT_DISCONNECTED, 0);
    s_time += 300;
    int before = s_reconnects;
    wire_step(77);
    CHECK(s_reconnects == before);
}

/* A dial holds the client's lock, for which the job that runs would wait. */
static void check_dial_waits(void)
{
    work();
    s_meanwhile = lost_and_late;
    whole("x1");
    s_expected = 77;
    work();
    int before = s_reconnects;
    work();
    CHECK(s_reconnects == before + 1);
    in();
    work();
    s_did[0] = '\0';
}

/* The connection comes back before the worker ran at all: the old session is over all the same. */
static void check_quick(void)
{
    work();
    s_did[0] = '\0';
    whole("old");
    event(MQTT_EVENT_DISCONNECTED, 0);
    in();
    whole("new");
    work();
    CHECK(told("down over up take:3:new "));
}

static void more(void) { whole("more"); }
static void closing(void)
{
    s_dialing = false;
    wire_close();
    CHECK(!wire_say(wire_session(), "input", "x"));
}

/* What comes while the worker is at it waits for the next job, so that each job ends; and closing stops the one that runs. */
static void check_meanwhile(void)
{
    s_meanwhile = more;
    whole("first");
    work();
    CHECK(told("take:5:first "));
    work();
    CHECK(told("take:4:more "));
    for (int count = 0; count < 5000; count++) whole("xy");
    work();
    CHECK(strlen(s_did) > 100 && strlen(s_did) < 1300);   /* its own bytes count too */
    s_did[0] = '\0';
    uint32_t session = wire_session();
    s_meanwhile = closing;
    int published = s_published;
    whole("first");
    whole("second");
    work();
    CHECK(told("take:5:first ") && s_published == published);
    work();
    CHECK(wire_state() == WIRE_CLOSED && wire_session() == session + 1);
    s_did[0] = '\0';
    CHECK(opens(&LOGIN));
    in();
    work();
    s_did[0] = '\0';
    CHECK(wire_say(session, "answer", "kept from before"));
    work();
    CHECK(told(""));
}

/* A message that takes for ever, a topic that is refused, a worker that is late. */
static void check_slow(void)
{
    int cuts = s_cuts;
    comes("123456789", 0, 4, 9, DOWN, false);
    s_time += 10;
    comes("123456789", 4, 1, 9, DOWN, false);
    CHECK(s_cuts == cuts);
    s_time++;
    comes("123456789", 5, 1, 9, DOWN, false);
    CHECK(s_cuts == cuts + 1);
    s_did[0] = '\0';
    esp_mqtt_error_codes_t error = {.error_type = MQTT_ERROR_TYPE_SUBSCRIBE_FAILED};
    esp_mqtt_event_t event = {.client = &s_client, .error_handle = &error};
    s_handler(s_context, NULL, MQTT_EVENT_SUBSCRIBED, &event);
    CHECK(s_cuts == cuts + 2);
    work();
    CHECK(told(""));
    whole("late");
    wire_step(77);
    s_time += 300;
    s_expected = 377;
    s_job(s_argument);
    s_job = NULL;
    CHECK(told("take:4:late "));
    s_expected = 77;
}

static void check_close(void)
{
    whole("never read");
    comes("123456789", 0, 4, 9, DOWN, false);
    s_dialing = true;
    int destroys = s_destroys;
    wire_close();
    wire_close();
    CHECK(!wire_say(0, "input", "x"));
    work();
    CHECK(s_destroys == destroys && wire_state() != WIRE_CLOSED && !opens(&LOGIN));
    s_dialing = false;
    int cuts = s_cuts;
    s_topic[0] = '\0';
    in();                                          /* the dial ends well after all: nothing is subscribed, and nothing holds the client */
    CHECK(s_cuts == cuts + 1 && !s_topic[0]);
    comes("123456789", 4, 1, 9, DOWN, false);
    CHECK(s_cuts == cuts + 2);
    event(MQTT_EVENT_DISCONNECTED, 0);
    work();
    CHECK(s_destroys == destroys + 1 && wire_state() == WIRE_CLOSED && told("down over "));
    wire_step(77);
    wire_busy(wire_session(), true);
    CHECK(!s_job && !wire_say(0, "input", "x"));
    CHECK(opens(&LOGIN));
    closes();
}

int main(void)
{
    check_dial();
    check_messages();
    check_says();
    check_room();
    check_lost();
    check_dial_waits();
    check_quick();
    check_meanwhile();
    check_slow();
    check_close();
    printf("test_ai_wire: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures != 0;
}
