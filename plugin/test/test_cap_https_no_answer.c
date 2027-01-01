/* The chip's cap_https.c over a client that plays a server: one that takes the request and never answers, or stops inside its
 * headers, is an error with a reason, never an answer with status -1 or an empty body. `fetch` and `status` are what
 * ESP-IDF 6.1's esp_http_client_fetch_headers() and _get_status_code() say then. @req PLG-187 */
#include <stdio.h>
#include <string.h>

#include "cap_https.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "http_parser.h"

esp_log_level_t host_log_level;   /* silent */
static int s_fails, s_checks;
#define ok(cond, what) do { s_checks++; if (!(cond)) { s_fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); } } while (0)

int64_t esp_timer_get_time(void) { static int64_t now; return now += 1000; }
const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }
esp_err_t esp_crt_bundle_attach(void *conf) { (void) conf; return ESP_OK; }

struct esp_http_client { int64_t fetch; int status; const char *body; int opened, closed, freed; };
static struct esp_http_client s_server;

int http_parser_parse_url(const char *text, size_t length, int is_connect, struct http_parser_url *parts) { (void) is_connect; (void) parts; return memchr(text, ' ', length) || memchr(text, '\xc3', length); }
static int s_clients;
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config) { (void) config; s_clients++; return &s_server; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value) { (void) client; (void) key; (void) value; return ESP_OK; }
esp_err_t esp_http_client_delete_header(esp_http_client_handle_t client, const char *key) { (void) client; (void) key; return ESP_OK; }
esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char *url) { (void) client; (void) url; return ESP_OK; }
esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t client, void *data) { (void) client; (void) data; return ESP_OK; }
bool esp_http_client_is_persistent_connection(esp_http_client_handle_t client) { (void) client; return true; }
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_length) { (void) write_length; client->opened++; return ESP_OK; }
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int length) { (void) client; (void) data; return length; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) { return client->fetch; }
int esp_http_client_get_status_code(esp_http_client_handle_t client) { return client->status; }
int esp_http_client_get_errno(esp_http_client_handle_t client) { (void) client; return 0; }
int esp_http_client_read(esp_http_client_handle_t client, char *out, int length)
{
    int got = snprintf(out, (size_t) length, "%s", client->body);
    client->body = "";
    return got;
}
int esp_http_client_read_response(esp_http_client_handle_t client, char *out, int length) { return esp_http_client_read(client, out, length); }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t client) { (void) client; return false; }
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client) { (void) client; return true; }
esp_err_t esp_http_client_close(esp_http_client_handle_t client) { client->closed++; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client) { if (client) client->freed++; return ESP_OK; }

static char s_got[32];
static bool sink(const void *bytes, size_t length, void *context)
{
    (void) context;
    snprintf(s_got, sizeof s_got, "%.*s", (int) length, (const char *) bytes);
    return true;
}
static long nothing(void *out, size_t room, void *context) { (void) out; (void) room; (void) context; return 0; }

static esp_err_t ask(bool streamed, int64_t fetch, int status, cap_https_reply_t *reply)
{
    const cap_https_request_t request = { .method = streamed ? "POST" : "GET", .url = "http://10.0.2.2/x" };
    s_server = (struct esp_http_client) { .fetch = fetch, .status = status, .body = "hello" };
    s_got[0] = '\0';
    return streamed ? cap_https_request_stream_from(&request, nothing, NULL, reply, sink, NULL)
                    : cap_https_request_stream(&request, reply, sink, NULL);
}

/* The whole-buffer path, which a plugin's plain fetch takes. */
static void a_plain_fetch(void)
{
    char buffer[32];
    size_t length = 0;
    s_server = (struct esp_http_client) { .fetch = 5, .status = 200, .body = "hello" };
    ok(cap_https_get("http://10.0.2.2/x", buffer, sizeof buffer, &length) == ESP_OK && length == 5 && !strcmp(buffer, "hello"), "a plain fetch hears a server that answers");
    s_server = (struct esp_http_client) { .fetch = -0x7007, .status = -1, .body = "" };
    ok(cap_https_get("http://10.0.2.2/x", buffer, sizeof buffer, &length) == ESP_FAIL && !strncmp(cap_https_why(), "no answer after ", 16), "and says when none comes");
}

/* A link that cannot be read is refused with its own reason, whichever way it is asked for, before a client is made. */
static void an_unreadable_link(void)
{
    static const char LINK[] = "http://10.0.2.2/x y";
    const cap_https_request_t request = { .method = "GET", .url = LINK }, sent = { .method = "POST", .url = LINK };
    char buffer[32];
    size_t length;
    cap_https_meta_t meta = { 0 };
    s_clients = 0;
    const esp_err_t answers[] = {
        cap_https_get(LINK, buffer, sizeof buffer, &length), cap_https_post(LINK, "text/plain", NULL, "", buffer, sizeof buffer, &length),
        cap_https_get_stream(LINK, sink, NULL), cap_https_get_stream_meta(LINK, &meta, sink, NULL),
        cap_https_post_stream(LINK, "text/plain", NULL, "", sink, NULL), cap_https_request_stream(&request, NULL, sink, NULL),
        cap_https_request_stream_from(&sent, nothing, NULL, NULL, sink, NULL),
    };
    for (size_t at = 0; at < sizeof answers / sizeof answers[0]; at++) ok(answers[at] == ESP_ERR_INVALID_ARG, "a link the client cannot read is refused");
    ok(!s_clients, "before the client has it");
    ok(!strcmp(cap_https_why(), "the link cannot be read"), "and the reason says so");
    meta.address = "10.0.2.2";
    s_server = (struct esp_http_client) { .fetch = 5, .status = 200, .body = "hello" };
    ok(cap_https_get_stream_meta("http://k\xc3\xbc" "che/x", &meta, sink, NULL) == ESP_OK && s_clients == 1, "a link is read with the address that stands for its name");
}

int main(void)
{
    a_plain_fetch();
    an_unreadable_link();
    for (int streamed = 0; streamed < 2; streamed++) {
        cap_https_reply_t reply;
        ok(ask(streamed, 5, 200, &reply) == ESP_OK && reply.status == 200 && !strcmp(s_got, "hello"), "a server that answers is heard");
        static const struct { int64_t fetch; int status; const char *what; } SILENT[] = {
            { -0x7007, -1, "it never answers: the read's own time ran out" }, { ESP_FAIL, -1, "it closes without a word" }, { ESP_FAIL, 200, "it stops after its status line" },
        };
        for (size_t at = 0; at < sizeof SILENT / sizeof SILENT[0]; at++) {
            ok(ask(streamed, SILENT[at].fetch, SILENT[at].status, &reply) == ESP_FAIL && !strncmp(cap_https_why(), "no answer after ", 16), SILENT[at].what);
            ok(reply.status == 0 && !s_got[0], "and no status or body is made up");
            ok(s_server.opened == 1 && s_server.closed && s_server.freed == 1, "and the connection is given back");
        }
    }
    printf("test_cap_https_no_answer: %d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
