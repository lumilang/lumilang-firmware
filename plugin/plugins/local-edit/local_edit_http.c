/*
 * Local editing's HTTP server: a page for people, a guide for programs and /api, on ESP-IDF's esp_http_server, which every
 * image already links for the Wi-Fi setup page. Plain HTTP on the LAN. The code on the glass is good for one token, the token
 * for a while; storing and removing takes a press at the panel. Refused: a request from any web origin other than the
 * panel's own page or the one allowed site, and one whose Host is a name, which a site could have pointed here. @req PLG-186 @req PLG-198
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "local_edit.h"
#include "plug.h"

#define BODY_US 30000000LL   /* for a whole body, however it trickles in */
#define REST_US 2000000LL
#define ANSWER_US 60000000LL
/* The site a browser may send from directly (Local Network Access) or through the page (postMessage). */
#define ALLOWED_ORIGIN "https://lumilang.ai"

#define VALUES_MAX 4096u
static const char CUT[] = "the body ended early", ABSENT[] = "no such call: see GET /agents.md";

/* What does not fit breaks the answer: cut without a word it would look whole. */
static void append(local_edit_call_t *call, const char *format, va_list arguments)
{
    size_t room = LOCAL_EDIT_ANSWER - call->length, length = (size_t) vsnprintf(call->out + call->length, room, format, arguments);
    if (length < room) call->length += length;
    else call->broken = true;
}

void local_edit_say(local_edit_call_t *call, int status, const char *format, ...)
{
    call->status = status;
    call->length = 0;
    va_list arguments;
    va_start(arguments, format);
    append(call, format, arguments);
    va_end(arguments);
}

void local_edit_add(local_edit_call_t *call, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    append(call, format, arguments);
    va_end(arguments);
}

void local_edit_refuse(local_edit_call_t *call, int status, const char *why) { local_edit_say(call, status, "{\"error\":\"%s\"}", why); }

void local_edit_ok(local_edit_call_t *call) { local_edit_say(call, 200, "{\"ok\":true}"); }

/* The panel's own page, or the allowed site; anything else from a browser is another site's request. */
static bool origin_ok(const local_edit_call_t *call)
{
    return !call->origin[0] || call->allowed_site || (!strncmp(call->origin, "http://", 7) && !strcmp(call->origin + 7, call->host));
}

/* An address in numbers, or localhost, and a port: any other name can be made to lead here by whoever owns it. */
static bool host_ok(const char *host)
{
    size_t name = strcspn(host, ":"), port = name + (host[name] == ':');
    if (host[port + strspn(host + port, "0123456789")]) return false;
    return (name == 9 && !strncmp(host, "localhost", name)) || (name >= 7 && strspn(host, "0123456789.") == name);
}

/* Whether a body of at most `most` bytes follows; else the answer is said. */
bool local_edit_body_fits(local_edit_call_t *call, uint32_t most)
{
    if (call->bytes && call->bytes <= most) return true;
    local_edit_say(call, call->bytes ? 413 : 400, "{\"error\":\"send JSON as the body, %u bytes at most\"}", (unsigned) most);
    return false;
}

/* The body through `reader` as it arrives; NULL: the answer is said. */
static plug_doc_t *read_body(local_edit_call_t *call, plug_doc_reader_t *reader)
{
    plug_doc_err_t error = { "", 0, 0 };
    uint32_t left = call->bytes;
    for (int got; left && (got = call->pull(call->context, call->out, left < 512 ? left : 512)) > 0; left -= (uint32_t) got)
        plug_doc_read(reader, call->out, (size_t) got);
    plug_doc_t *read = plug_doc_read_end(reader, &error);
    if (left) {
        plug_doc_free(read);
        local_edit_refuse(call, 400, CUT);
        return NULL;
    }
    if (!read) local_edit_say(call, 422, "{\"error\":\"%s\",\"line\":%u,\"col\":%u}", error.why, error.line, error.col);
    return read;
}

/* The design read by the panel's own reader; nothing is stored. */
static void call_check(local_edit_call_t *call)
{
    if (!local_edit_body_fits(call, LOCAL_EDIT_MAX)) return;
    plug_doc_t *design = read_body(call, plug_view_read_begin());
    if (design) local_edit_ok(call);
    plug_doc_free(design);
}

/* An upload on its way to storage, watched for a member named script. */
typedef struct { local_edit_call_t *call; size_t matched; bool begun, foreign; } upload_t;

static int pull_upload(void *context, void *out, size_t room)
{
    static const char KEY[] = "\"script\"";
    upload_t *upload = context;
    int got = upload->call->pull(upload->call->context, out, room);
    if (got > 0 && !upload->begun) upload->foreign = !memchr("{ \t\r\n\x1f", *(const char *) out, 6);   /* as text or gzip; a bundle would hide a script from this look */
    if (got > 0) upload->begun = true;
    if (upload->foreign) return -1;
    for (int at = 0; at < got; at++) {
        char letter = ((const char *) out)[at];
        upload->matched = letter == KEY[upload->matched] ? upload->matched + 1 : letter == KEY[0];
        if (!KEY[upload->matched]) upload->call->program = true, upload->matched = 0;
    }
    return got;
}

/* Let in by session_try(): the upload, then session_tried(). */
static void call_try(local_edit_call_t *call)
{
    char why[96], said[2 * sizeof why];
    upload_t upload = { .call = call };
    bool put = cap_plugins_put(LOCAL_EDIT_TRIAL, "document", call->bytes, pull_upload, &upload, why, sizeof why) == ESP_OK;
    call->stored = put && (!call->program || local_edit_python());
    call->replaced = put;
    call->status = 0;
    while (!session_on_ui(session_tried, call)) usleep(50000);   /* it holds the trial's storage until then; the UI task never waits for this one */
    if (call->stored || call->status == 401) return;
    if (put) return local_edit_refuse(call, 422, "this panel runs no Python");
    if (upload.foreign) return local_edit_refuse(call, 422, "a design begins with { or is gzip");
    plug_escape(said, sizeof said, why);
    local_edit_refuse(call, 507, said);
}

static void call_state(local_edit_call_t *call)
{
    if (!local_edit_body_fits(call, VALUES_MAX)) return;
    call->values = read_body(call, plug_doc_read_begin());
    if (!call->values) return;
    if (!session_on_ui(session_state, call)) local_edit_refuse(call, 503, LOCAL_EDIT_BUSY);
    plug_doc_free(call->values);   /* NULL once the screen has them */
}

/* What the UI task does with a call, and then, when that answered nothing, the server's task. */
static const struct { char name[11]; bool get, open; session_work_t *work, *then; } CALLS[] = {
    { "connect", false, true, session_connect, NULL }, { "disconnect", false, false, session_disconnect, NULL },
    { "status", true, false, session_status, NULL }, { "file", true, false, session_file, NULL }, { "log", true, false, session_log, NULL },
#if LOCAL_EDIT_TREE
    { "tree", true, false, session_tree, NULL },
#endif
    { "check", false, false, NULL, call_check }, { "try", false, false, session_try, call_try }, { "state", false, false, NULL, call_state },
    { "publish", false, false, session_publish, NULL }, { "remove", false, false, session_remove, NULL },
    { "show", false, false, session_show, NULL }, { "stop", false, false, session_stop, NULL },
};
enum { CALLS_SIZE = sizeof CALLS / sizeof CALLS[0] };

/* UI task: the call `index` names, for whoever holds a token. */
static void admit(local_edit_call_t *call)
{
    size_t index = call->index;
    if (!CALLS[index].open && !session_known(call->token))
        return local_edit_refuse(call, 401, "not connected: POST /api/connect with the code on the panel");
    call->status = 0;
    if (CALLS[index].work) CALLS[index].work(call);
}

static void api_route(local_edit_call_t *call, const char *name)
{
    size_t index = 0;
    while (index < CALLS_SIZE && strcmp(name, CALLS[index].name)) index++;
    if (index == CALLS_SIZE) return local_edit_refuse(call, 404, ABSENT);
    if (strcmp(call->method, CALLS[index].get ? "GET" : "POST")) return local_edit_refuse(call, 405, "GET reads, POST changes");
    call->index = index;
    for (int tries = 0; tries < 20; tries++) {   /* storage finishes */
        if (!session_on_ui(admit, call)) return local_edit_refuse(call, 503, LOCAL_EDIT_BUSY);
        if (call->status != 503) break;
        usleep(50000);
    }
    if (!call->status) CALLS[index].then(call);
}

bool local_edit_more(local_edit_call_t *call)
{
    if (call->broken || !call->more) return false;
    call->length = 0;
    call->out[0] = '\0';
    if (!call->on_ui) call->more(call);
    else if (!session_on_ui(call->more, call)) call->broken = true;
    return !call->broken;
}

void local_edit_route(local_edit_call_t *call)
{
    call->type = "application/json";
    call->allowed_site = !strcmp(call->origin, ALLOWED_ORIGIN);
    bool home = !strcmp(call->path, "/");
    if (!host_ok(call->host)) return local_edit_refuse(call, 403, "use the panel's address in numbers");
    if (!origin_ok(call)) return local_edit_refuse(call, 403, "another site may not use this panel");
    if (!strcmp(call->method, "OPTIONS")) return local_edit_say(call, 204, "%s", "");
    if (!strncmp(call->path, "/api/", 5)) return api_route(call, call->path + 5);
    if (!home && strcmp(call->path, "/agents.md")) return local_edit_refuse(call, 404, ABSENT);
    if (!home || strstr(call->accept, "text/html")) return local_edit_page(call, !home);   /* a browser says so; a program gets the start */
    if (!session_on_ui(session_start, call)) local_edit_refuse(call, 503, LOCAL_EDIT_BUSY);
}

bool local_edit_head_goes_on(local_edit_head_t *head, bool first, int64_t now)
{
    if (first) *head = (local_edit_head_t) { now, head->begun != 0 };
    return local_edit_on() && now - head->begun < (head->hurry ? LOCAL_EDIT_NEXT_US : LOCAL_EDIT_HEAD_US);
}

#ifdef ESP_PLATFORM
#include <errno.h>
#include <sys/socket.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"

static const char *TAG = "local.http";
static httpd_handle_t s_server;

extern const char people_start[] asm("_binary_local_edit_page_html_gz_start"), people_end[] asm("_binary_local_edit_page_html_gz_end");
extern const char guide_start[] asm("_binary_agents_md_gz_start"), guide_end[] asm("_binary_agents_md_gz_end");

void local_edit_page(local_edit_call_t *call, bool guide)
{
    call->status = 200;
    call->type = guide ? "text/markdown; charset=utf-8" : "text/html";
    call->page = guide ? guide_start : people_start;
    call->length = (size_t) (guide ? guide_end - guide_start : people_end - people_start);
    call->compressed = true;
}

/* One task serves one request after the other, so there is one head at a time. */
enum { NO_HEAD = -1, IN_HANDLER = -2 };
static int s_head_of = NO_HEAD;   /* the connection whose head is being read */
static local_edit_head_t s_head;

static int receive(httpd_handle_t server, int connection, char *out, size_t room, int flags)
{
    (void) server;
    if (s_head_of != IN_HANDLER) {   /* a body has its own time */
        bool first = s_head_of != connection;
        s_head_of = connection;
        if (!local_edit_head_goes_on(&s_head, first, esp_timer_get_time())) return HTTPD_SOCK_ERR_FAIL;
    }
    int got = (int) recv(connection, out, room, flags);
    return got >= 0 ? got : errno == EAGAIN || errno == EINTR ? HTTPD_SOCK_ERR_TIMEOUT : HTTPD_SOCK_ERR_FAIL;
}

static esp_err_t connected(httpd_handle_t server, int connection)
{
    s_head_of = NO_HEAD;
    return httpd_sess_set_recv_override(server, connection, receive);
}

/* A body as it comes: to its end, or until its time is over or Local editing is turned off. */
typedef struct { httpd_req_t *http; size_t left; int64_t until; } body_t;

static int pull_body(void *context, void *out, size_t room)
{
    body_t *body = context;
    int got = HTTPD_SOCK_ERR_TIMEOUT;
    while (body->left && got == HTTPD_SOCK_ERR_TIMEOUT && local_edit_on() && esp_timer_get_time() < body->until) got = httpd_req_recv(body->http, out, room);
    if (got > 0) body->left -= (size_t) got;
    return body->left || got > 0 ? got : 0;
}

static int64_t s_send_until;   /* an answer's time, as a body has: a reader that trickles holds the only task */

static bool sent(httpd_req_t *http, const char *bytes, size_t length)
{
    for (int put; length > 0; bytes += put, length -= (size_t) put)
        if (!local_edit_on() || esp_timer_get_time() >= s_send_until || (put = httpd_send(http, bytes, length)) <= 0) return false;
    return true;
}

/* One piece of an answer whose length nobody knows yet; the empty one is its end, and without that the reader sees it was cut. */
static bool sent_piece(httpd_req_t *http, const char *bytes, size_t length)
{
    char size[12];
    return sent(http, size, (size_t) snprintf(size, sizeof size, "%x\r\n", (unsigned) length)) && sent(http, bytes, length) && sent(http, "\r\n", 2);
}

/* The answer's head and body; false when the connection broke first, or the answer did. */
static bool answer(httpd_req_t *http, local_edit_call_t *call)
{
    if (call->broken) return false;
    s_send_until = esp_timer_get_time() + ANSWER_US;
    bool pieces = call->more != NULL;
    char head[520], size[32] = "Transfer-Encoding: chunked";
    if (!pieces) snprintf(size, sizeof size, "Content-Length: %u", (unsigned) call->length);
    int used = snprintf(head, sizeof head, "HTTP/1.1 %d \r\nContent-Type: %s\r\n%s\r\nCache-Control: no-store\r\n%s%s%s\r\n",
                        call->status, call->type, size, call->head,
                        call->compressed ? "Content-Encoding: gzip\r\n" : "",
                        call->allowed_site ? "Access-Control-Allow-Origin: " ALLOWED_ORIGIN "\r\nAccess-Control-Allow-Headers: X-Pairing, Authorization, "
                            "Content-Type\r\nAccess-Control-Allow-Private-Network: true\r\nAccess-Control-Expose-Headers: X-Next\r\nVary: Origin\r\n" : "");
    bool whole = sent(http, head, (size_t) used);
    while (pieces && whole && local_edit_more(call)) whole = !call->length || sent_piece(http, call->out, call->length);
    if (pieces) return whole && !call->broken && sent_piece(http, "", 0);
    return whole && sent(http, call->page ? call->page : call->out, call->length);
}

static esp_err_t answer_request(httpd_req_t *http)
{
    char query[72] = "", id[CAP_PLUGINS_ID_LEN + 1] = "", since[24] = "", number[12] = "", path[24] = "";
    struct { char code[8], origin[64], host[40], bearer[48], accept[160]; } from = { 0 };   /* a longer one is cut, and then matches nothing */
    httpd_req_get_hdr_value_str(http, "X-Pairing", from.code, sizeof from.code);
    httpd_req_get_hdr_value_str(http, "Origin", from.origin, sizeof from.origin);
    httpd_req_get_hdr_value_str(http, "Host", from.host, sizeof from.host);
    httpd_req_get_hdr_value_str(http, "Authorization", from.bearer, sizeof from.bearer);
    httpd_req_get_hdr_value_str(http, "Accept", from.accept, sizeof from.accept);
    snprintf(path, sizeof path, "%.*s", (int) strcspn(http->uri, "?"), http->uri);
    httpd_req_get_url_query_str(http, query, sizeof query);
    httpd_query_key_value(query, "id", id, sizeof id);
    httpd_query_key_value(query, "since", since, sizeof since);
    body_t body = { http, http->content_len, esp_timer_get_time() + BODY_US };
    local_edit_call_t call = { .method = http->method == HTTP_GET ? "GET" : http->method == HTTP_POST ? "POST" : "OPTIONS", .path = path, .id = id,
                               .token = strncmp(from.bearer, "Bearer ", 7) ? "" : from.bearer + 7, .code = from.code, .origin = from.origin,
                               .host = from.host, .accept = from.accept, .since = since, .seconds = -1, .bytes = (uint32_t) http->content_len,
                               .pull = pull_body, .context = &body, .out = malloc(LOCAL_EDIT_ANSWER) };
    if (!call.out) return ESP_FAIL;   /* no memory for a word: the connection closes */
    if (httpd_query_key_value(query, "seconds", number, sizeof number) == ESP_OK) call.seconds = atol(number);
    call.out[0] = '\0';
    local_edit_route(&call);
    bool whole = answer(http, &call);
    body.until = esp_timer_get_time() + REST_US;   /* a body nobody wanted: read on for a moment, so that the answer is not lost with the connection */
    while (whole && pull_body(&body, call.out, LOCAL_EDIT_ANSWER) > 0) { }
    free(call.out);
    free(call.held);
    return whole && !body.left ? ESP_OK : ESP_FAIL;   /* which closes the connection: the reader sees it was cut */
}

static esp_err_t handle(httpd_req_t *http)
{
    s_head_of = IN_HANDLER;
    s_head.begun = 0;
    esp_err_t result = answer_request(http);
    s_head_of = NO_HEAD;
    return result;
}

void local_edit_serve_end(void)
{
    httpd_stop(s_server);
    s_server = NULL;
}

bool local_edit_serve(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 7168;            /* a request's headers, the log copy of a line and the reader of a design */
    config.ctrl_port = 32769;            /* apart from the Wi-Fi setup page's server */
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 2;
    config.recv_wait_timeout = 2;        /* how long one silence holds the only task */
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.open_fn = connected;
    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGW(TAG, "the local page could not start");
        s_server = NULL;
        return false;
    }
    static const httpd_method_t SERVED[] = { HTTP_GET, HTTP_POST, HTTP_OPTIONS };
    for (size_t index = 0; index < sizeof SERVED / sizeof SERVED[0]; index++) {
        httpd_uri_t route = { .uri = "/*", .method = SERVED[index], .handler = handle };
        httpd_register_uri_handler(s_server, &route);
    }
    ESP_LOGI(TAG, "the local page answers on port 80");
    return true;
}

void local_edit_address(char *out, size_t room)
{
    out[0] = '\0';
    esp_netif_ip_info_t info;
    esp_netif_t *interface = esp_netif_get_default_netif();
    if (interface && esp_netif_get_ip_info(interface, &info) == ESP_OK && info.ip.addr)
        snprintf(out, room, IPSTR, IP2STR(&info.ip));
}
#else   /* the host test drives local_edit_route() with no socket and no page */
void local_edit_page(local_edit_call_t *call, bool guide)
{
    call->status = 200;
    call->length = (size_t) snprintf(call->out, LOCAL_EDIT_ANSWER, guide ? "the guide" : "<!doctype html>");
}
bool local_edit_host_starts = true;                  /* false: no memory for the server */
const char *local_edit_host_address = "10.0.2.15";   /* "": no network */
bool local_edit_serve(void) { return local_edit_host_starts; }
int local_edit_host_ends;                            /* how often it was ended */
void local_edit_serve_end(void) { local_edit_host_ends++; }
void local_edit_address(char *out, size_t room) { snprintf(out, room, "%s", local_edit_host_address); }
#endif
