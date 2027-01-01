/* The chip's cap_https.c, its connection kept from one conditional GET to the next, over a client that plays ESP-IDF 6.1's
 * and the server behind it. @req PLG-194 @req SEC-23 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_https.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "http_parser.h"
#include "fakes.h"

esp_log_level_t host_log_level;   /* silent */
static int s_fails, s_checks;
#define ok(cond, what) do { s_checks++; if (!(cond)) { s_fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

static int64_t s_now;
int64_t esp_timer_get_time(void) { return s_now += 1000; }
const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }
esp_err_t esp_crt_bundle_attach(void *conf) { (void) conf; return ESP_OK; }

struct esp_http_client {
    char url[160], host[72], match[72];
    const char *common_name;
    void *user_data;
    esp_err_t (*events)(esp_http_client_event_t *event);
    bool open;
    size_t read, received;   /* of the body: handed over, and parsed */
    char unread[16];         /* came with the header, and stays until it is read or the connection ends */
};

/* The server and what it saw. */
static struct {
    int status;
    const char *body;
    bool closes;          /* Connection: close */
    bool cut;             /* the body ends early */
    bool halts;           /* the connection ends after one header */
    bool wordless;        /* a status line without a reason phrase, which the client's parser tells nobody */
    size_t announced;     /* a Content-Length with no body behind it */
    bool deaf;            /* takes a request, answers nothing */
    int64_t deaf_us;
    int write_fails;      /* opens that find the socket reset */
    int connects, requests, clients, freed;
} s_server;

int http_parser_parse_url(const char *text, size_t length, int is_connect, struct http_parser_url *parts) { (void) is_connect; (void) parts; return memchr(text, ' ', length) != NULL; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    esp_http_client_handle_t client = calloc(1, sizeof *client);
    snprintf(client->url, sizeof client->url, "%s", config->url);
    client->common_name = config->common_name;
    client->user_data = config->user_data;
    client->events = config->event_handler;
    s_server.clients++;
    return client;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value)
{
    snprintf(!strcmp(key, "Host") ? client->host : client->match, 72, "%s", value);
    return ESP_OK;
}
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t client, const char *key) { (void) key; client->match[0] = '\0'; return ESP_OK; }
esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char *url) { snprintf(client->url, sizeof client->url, "%s", url); return ESP_OK; }
esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t client, void *data) { client->user_data = data; return ESP_OK; }

static struct esp_http_client s_last;   /* the last request, as it went out */
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_length)
{
    (void) write_length;
    if (!client->open) {
        s_server.connects++;
        client->open = true;
    } else if (s_server.write_fails) {
        s_server.write_fails--;
        return 0x7003;   /* ESP_ERR_HTTP_WRITE_DATA */
    }
    s_server.requests++;
    client->read = client->received = 0;
    s_last = *client;
    return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int length) { (void) client; (void) data; return length; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    if (s_server.deaf) {
        s_server.deaf = false;
        s_now += s_server.deaf_us;
        return ESP_FAIL;
    }
    esp_http_client_event_t event = { .event_id = HTTP_EVENT_ON_HEADER, .user_data = client->user_data, .header_key = "ETag", .header_value = "\"e\"" };
    esp_http_client_event_t status = { .event_id = HTTP_EVENT_ON_STATUS_CODE, .user_data = client->user_data };
    if (!s_server.wordless) client->events(&status);
    if (s_server.halts) {
        s_server.halts = false;
        return ESP_FAIL;
    }
    client->events(&event);
    if (s_server.announced) return (int64_t) s_server.announced;
    if (strlen(s_server.body) < 5) {   /* a short body comes in the header's packet */
        strcat(client->unread, s_server.body);
        client->received = strlen(s_server.body);
    }
    return (int64_t) strlen(s_server.body);
}
int esp_http_client_get_status_code(esp_http_client_handle_t client) { (void) client; return s_server.status; }
int esp_http_client_get_errno(esp_http_client_handle_t client) { (void) client; return 0; }
int esp_http_client_read(esp_http_client_handle_t client, char *out, int length)
{
    if (client->unread[0]) {
        int had = snprintf(out, (size_t) length, "%s", client->unread);
        client->read = client->received;
        client->unread[0] = '\0';
        return had;
    }
    size_t left = strlen(s_server.body) - client->read, room = (size_t) length;
    if (s_server.announced) s_now += 4000000;   /* waits for what does not come */
    if (s_server.cut) return 0;
    if (left > room) left = room;
    memcpy(out, s_server.body + client->read, left);
    client->read += left;
    client->received = client->read;
    return (int) left;
}
int esp_http_client_read_response(esp_http_client_handle_t client, char *out, int length) { return esp_http_client_read(client, out, length); }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t client) { (void) client; return false; }
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client) { return client->received == strlen(s_server.body) + s_server.announced; }
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t client) { (void) client; return !s_server.closes; }
esp_err_t esp_http_client_close(esp_http_client_handle_t client) { client->open = false; client->unread[0] = '\0'; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client) { s_server.freed += client != NULL; free(client); return ESP_OK; }

static char s_got[32];
static bool s_enough;
static bool sink(const void *bytes, size_t length, void *context)
{
    (void) context;
    snprintf(s_got, sizeof s_got, "%.*s", (int) length, (const char *) bytes);
    return !s_enough;
}

static cap_https_kept_t *s_kept;
static cap_https_meta_t s_meta;
static esp_err_t get(const char *url, const char *address, const char *match)
{
    s_got[0] = '\0';
    s_meta = (cap_https_meta_t) { .kept = &s_kept, .address = address, .if_none_match = match };
    return cap_https_get_stream_meta(url, &s_meta, sink, NULL);
}

static void serve(int status, const char *body)
{
    s_server.status = status;
    s_server.body = body;
    s_server.closes = s_server.cut = s_server.deaf = s_server.halts = s_server.wordless = s_enough = false;
    s_server.announced = 0;
}

#define ONE "https://ha.lan:8123/api/camera/one?w=8"
#define TWO "https://ha.lan:8123/api/camera/two?w=8"
#define LAN "192.168.1.20"

static void one_connection(void)
{
    serve(200, "first");
    ok(!cap_https_kept_for(NULL, ONE), "nothing is open yet");
    ok(get(ONE, LAN, NULL) == ESP_OK && !strcmp(s_got, "first"), "the first picture arrives");
    ok(cap_https_kept_for(s_kept, TWO), "its connection serves the next link of the same server");
    ok(!cap_https_kept_for(s_kept, "https://ha.lan:81233/x") && !cap_https_kept_for(s_kept, "http://ha.lan:8123/x")
       && !cap_https_kept_for(s_kept, "https://ha.lan.example:8123/x") && !cap_https_kept_for(s_kept, "https://u@ha.lan:8123/x"), "and no other's");
    serve(200, "second");
    ok(get(TWO, NULL, "\"a\"") == ESP_OK && !strcmp(s_got, "second") && !strcmp(s_meta.etag, "\"e\""), "a second link's picture arrives");
    ok(s_server.connects == 1 && s_server.clients == 1, "over the connection of the first");
    ok(!strcmp(s_last.url, "https://" LAN ":8123/api/camera/two?w=8") && !strcmp(s_last.host, "ha.lan:8123") && !strcmp(s_last.common_name, "ha.lan"),
       "to the address that was checked, under the link's name");
    ok(!strcmp(s_last.match, "\"a\""), "with its own ETag");
}

static void no_picture(void)
{
    int connects = s_server.connects;
    serve(304, "");
    ok(get(TWO, NULL, NULL) == ESP_OK && s_meta.status == 304 && !s_got[0] && !s_last.match[0], "an ETag is not sent again unasked");
    serve(200, "third");
    ok(get(TWO, NULL, NULL) == ESP_OK && !strcmp(s_got, "third") && s_server.connects == connects, "and the next picture comes over the same connection");
    serve(410, "gone");
    ok(get(TWO, NULL, NULL) == ESP_OK && s_meta.status == 410 && !s_got[0] && !s_kept, "an error's words are read by nobody: that connection ends");
    serve(200, "fourth");
    ok(get(TWO, LAN, NULL) == ESP_OK && !strcmp(s_got, "fourth"), "and they do not begin the next picture");
    serve(304, "");
    s_server.announced = 48211;
    int64_t began = s_now;
    ok(get(TWO, NULL, NULL) == ESP_OK && s_meta.status == 304 && !s_kept && s_now - began < 1000000, "the length a 304 announces is not waited for");
    serve(200, "fifth");
    ok(get(TWO, LAN, NULL) == ESP_OK && !strcmp(s_got, "fifth"), "and the next picture arrives");
}

static void it_ended(void)
{
    int connects = s_server.connects;
    serve(200, "again");
    s_server.write_fails = 1;
    ok(get(ONE, NULL, NULL) == ESP_OK && !strcmp(s_got, "again") && s_server.connects == connects + 1, "one the server ended is opened once more");
    ok(!strcmp(s_last.url, "https://" LAN ":8123/api/camera/one?w=8"), "to the checked address");
    s_server.deaf = true;
    s_server.deaf_us = 500000;
    ok(get(ONE, NULL, NULL) == ESP_OK && !strcmp(s_got, "again") && s_server.connects == connects + 2, "also when it ends while the answer is waited for");
    s_server.deaf = true;
    s_server.deaf_us = 4000000;
    int requests = s_server.requests;
    ok(get(ONE, NULL, NULL) != ESP_OK && !s_kept && s_server.requests == requests + 1, "a server that is silent for its whole time is not asked twice");
    ok(s_meta.status == 0 && !strncmp(cap_https_why(), "no answer after ", 16), "and the reason is said");
    ok(s_server.freed == s_server.clients, "and nothing is left open");
    ok(get(ONE, LAN, NULL) == ESP_OK && s_kept, "the next is asked over a new one");
    s_server.halts = true;
    requests = s_server.requests;
    ok(get(ONE, NULL, NULL) != ESP_OK && !s_kept && s_server.requests == requests + 1, "a request whose answer began is not sent twice");
    ok(get(ONE, LAN, NULL) == ESP_OK && s_kept, "another one");
    s_server.wordless = s_server.cut = true;
    requests = s_server.requests;
    ok(get(ONE, NULL, NULL) != ESP_OK && !s_kept && s_server.requests == requests + 1, "nor one whose status line has no words");
}

static void not_kept(void)
{
    serve(200, "bye");
    s_server.closes = true;
    ok(get(ONE, LAN, NULL) == ESP_OK && !strcmp(s_got, "bye") && !s_kept, "a server that says close is not held");
    serve(200, "cut short");
    s_server.cut = true;
    ok(get(ONE, LAN, NULL) == ESP_FAIL && !s_kept, "nor a connection that broke");
    serve(200, "enough");
    s_enough = true;
    ok(get(ONE, LAN, NULL) == ESP_OK && !s_kept, "nor one whose answer was not read to its end");
    serve(200, "user");
    ok(get("https://user:word@ha.lan/x", LAN, NULL) == ESP_OK && !s_kept, "nor one that signed in");
    serve(200, "ok");
    ok(get(ONE, LAN, NULL) == ESP_OK && s_kept, "a good one is");
    int freed = s_server.freed;
    ok(get("https://other.lan/x", "192.168.1.21", NULL) == ESP_OK && s_server.freed == freed + 1 && cap_https_kept_for(s_kept, "https://other.lan/y"),
       "until another server is asked");
    fake_tcp_set_up(ESP_ERR_INVALID_STATE);
    ok(get("https://other.lan/x", NULL, NULL) == ESP_ERR_INVALID_STATE && !s_kept, "or the network goes");
    fake_tcp_set_up(ESP_OK);
    ok(get(ONE, LAN, NULL) == ESP_OK && s_kept, "it comes back");
    cap_https_kept_close(&s_kept);
    cap_https_kept_close(&s_kept);
    ok(!s_kept && s_server.freed == s_server.clients, "and is closed when its caller is done, twice is harmless");
    int connects = s_server.connects;
    for (int round = 0; round < 2; round++) {
        cap_https_meta_t meta = { .address = LAN };
        ok(cap_https_get_stream_meta(ONE, &meta, sink, NULL) == ESP_OK, "a caller that keeps none is answered");
    }
    ok(s_server.connects == connects + 2 && s_server.freed == s_server.clients, "each over its own connection");
}

/* A kept connection takes no link that cannot be read, and is closed by one as by any failure. */
static void an_unreadable_link(void)
{
    cap_https_kept_close(&s_kept);
    serve(200, "first");
    ok(get(ONE, LAN, NULL) == ESP_OK && s_kept, "a connection is kept");
    const int clients = s_server.clients, connects = s_server.connects;
    ok(get("https://ha.lan:8123/api/camera/o ne", LAN, NULL) == ESP_ERR_INVALID_ARG && !strcmp(cap_https_why(), "the link cannot be read"), "a link that cannot be read is refused with its reason");
    ok(s_server.clients == clients && s_server.connects == connects && !s_kept, "nothing is asked, and the connection is closed");
}

int main(void)
{
    fake_tcp_set_up(ESP_OK);
    one_connection();
    no_picture();
    it_ended();
    not_kept();
    an_unreadable_link();
    printf("test_cap_https_kept: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
