/*
 * Local editing's HTTP server: one page and /api, on ESP-IDF's esp_http_server, which every image already links for
 * the Wi-Fi setup page. Plain HTTP on the LAN: the code on the glass guards every /api call, and a request from any
 * web origin other than the panel's own page or the one allowed site is refused. @req PLG-186
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "local_edit.h"

/* The site a browser may send from directly (Local Network Access) or through the page (postMessage). */
static const char ALLOWED_ORIGIN[] = "https://lumilang.ai";

#define FILE_MAX 65536u

static void say(local_edit_reply_t *reply, int status, const char *text)
{
    reply->status = status;
    reply->type = "application/json";
    size_t used = (size_t) snprintf(reply->body, reply->room, "{\"error\":\"");
    used += local_edit_json_text(reply->body + used, reply->room - used, text, strlen(text));
    reply->length = used + (size_t) snprintf(reply->body + used, reply->room - used, "\"}");
}

static void done(local_edit_reply_t *reply)
{
    reply->status = 200;
    reply->type = "application/json";
    reply->length = (size_t) snprintf(reply->body, reply->room, "{\"ok\":true}");
}

/* The panel's own page, or the allowed site; anything else from a browser is another site's request. */
static bool origin_ok(const local_edit_request_t *request)
{
    if (!request->origin[0] || !strcmp(request->origin, ALLOWED_ORIGIN)) return true;
    return !strncmp(request->origin, "http://", 7) && !strcmp(request->origin + 7, request->host);
}

static void serve_file(const local_edit_request_t *request, local_edit_reply_t *reply)
{
    cap_plugins_entry_t entries[CAP_PLUGINS_MAX];
    size_t count = cap_plugins_installed(entries, CAP_PLUGINS_MAX);
    for (size_t index = 0; index < count && index < CAP_PLUGINS_MAX; index++) {
        if (strcmp(entries[index].id, request->id) || entries[index].length > FILE_MAX) continue;
        char *bytes = malloc(entries[index].length + 1);
        long length = bytes ? cap_plugins_read(request->id, bytes, entries[index].length) : -1;
        if (length < 0) {
            free(bytes);
            return say(reply, 503, "storage is busy or short of memory");
        }
        reply->status = 200;
        reply->type = "application/json";
        reply->body = bytes;
        reply->length = (size_t) length;
        reply->owned = true;
        return;
    }
    say(reply, 404, "no such file");
}

static void call_status(const local_edit_request_t *request, local_edit_reply_t *reply)
{
    (void) request;
    reply->status = 200;
    reply->type = "application/json";
    reply->length = local_edit_status(reply->body, reply->room);
}

static void call_put(const local_edit_request_t *request, local_edit_reply_t *reply)
{
    char why[160];
    esp_err_t stored = cap_plugins_put(request->id, request->kind, request->bytes, request->pull, request->context, why,
                                       sizeof why);
    if (stored != ESP_OK) return say(reply, 400, why);
    done(reply);
}

static void call_remove(const local_edit_request_t *request, local_edit_reply_t *reply)
{
    char why[160];
    if (cap_plugins_remove(request->id, why, sizeof why) != ESP_OK) return say(reply, 400, why);
    done(reply);
}

static void ask(local_edit_verb_t verb, const local_edit_request_t *request, local_edit_reply_t *reply)
{
    if (!local_edit_ask(verb, request->id)) return say(reply, 503, "the panel is still busy with the last request");
    done(reply);
}

static void call_show(const local_edit_request_t *request, local_edit_reply_t *reply) { ask(LOCAL_EDIT_SHOW, request, reply); }
static void call_stop(const local_edit_request_t *request, local_edit_reply_t *reply) { ask(LOCAL_EDIT_STOP, request, reply); }

static const struct {
    const char *name;
    const char *method;
    void (*run)(const local_edit_request_t *request, local_edit_reply_t *reply);
} CALLS[] = {
    {"status", "GET", call_status}, {"file", "GET", serve_file}, {"put", "POST", call_put},
    {"remove", "POST", call_remove}, {"show", "POST", call_show}, {"stop", "POST", call_stop},
};

void local_edit_route(const local_edit_request_t *request, local_edit_reply_t *reply)
{
    reply->allow_origin = !strcmp(request->origin, ALLOWED_ORIGIN) ? ALLOWED_ORIGIN : NULL;
    if (!origin_ok(request)) return say(reply, 403, "another site may not use this panel");
    if (!strcmp(request->method, "OPTIONS")) {
        reply->status = 204;
        reply->length = 0;
        return;
    }
    if (!strcmp(request->method, "GET") && (!strcmp(request->path, "/") || !strcmp(request->path, "/index.html")))
        return local_edit_page(reply);
    if (strncmp(request->path, "/api/", 5)) return say(reply, 404, "no such page");
    if (local_edit_resting()) return say(reply, 429, "too many wrong codes: wait a minute");
    if (!local_edit_code_ok(request->code)) return say(reply, 401, "the code on the panel is needed");
    for (size_t index = 0; index < sizeof CALLS / sizeof CALLS[0]; index++)
        if (!strcmp(request->path + 5, CALLS[index].name) && !strcmp(request->method, CALLS[index].method))
            return CALLS[index].run(request, reply);
    say(reply, 404, "no such call");
}

#ifdef ESP_PLATFORM
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"

static const char *TAG = "local.http";
static httpd_handle_t s_server;

extern const char page_start[] asm("_binary_local_edit_page_html_gz_start");
extern const char page_end[] asm("_binary_local_edit_page_html_gz_end");

void local_edit_page(local_edit_reply_t *reply)
{
    reply->status = 200;
    reply->type = "text/html";
    reply->body = (char *) page_start;
    reply->length = (size_t) (page_end - page_start);
    reply->compressed = true;
}

static int pull_body(void *context, void *out, size_t room)
{
    httpd_req_t *http = context;
    int got = httpd_req_recv(http, out, room);
    return got == HTTPD_SOCK_ERR_TIMEOUT ? httpd_req_recv(http, out, room) : got;
}

static const char *status_line(int status)
{
    switch (status) {
    case 200: return HTTPD_200;
    case 204: return HTTPD_204;
    case 400: return HTTPD_400;
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return HTTPD_404;
    case 429: return "429 Too Many Requests";
    default:  return "503 Service Unavailable";
    }
}

static void header(httpd_req_t *http, const char *name, char *out, size_t room)
{
    if (httpd_req_get_hdr_value_str(http, name, out, room) != ESP_OK) out[0] = '\0';
}

static esp_err_t handle(httpd_req_t *http)
{
    char query[64] = "", id[CAP_PLUGINS_ID_LEN] = "", kind[12] = "", code[8] = "", origin[64] = "", host[40] = "";
    char path[24];
    const char *mark = strchr(http->uri, '?');
    snprintf(path, sizeof path, "%.*s", (int) (mark ? mark - http->uri : (long) strlen(http->uri)), http->uri);
    if (httpd_req_get_url_query_str(http, query, sizeof query) == ESP_OK) {
        httpd_query_key_value(query, "id", id, sizeof id);
        httpd_query_key_value(query, "kind", kind, sizeof kind);
    }
    header(http, "X-Pairing", code, sizeof code);
    header(http, "Origin", origin, sizeof origin);
    header(http, "Host", host, sizeof host);
    const char *method = http->method == HTTP_GET ? "GET" : http->method == HTTP_POST ? "POST" : "OPTIONS";
    local_edit_request_t request = { .method = method, .path = path,
                                     .id = id, .kind = kind, .code = code, .origin = origin, .host = host,
                                     .bytes = (uint32_t) http->content_len, .pull = pull_body, .context = http };
    char text[1600];
    local_edit_reply_t reply = { .body = text, .room = sizeof text };
    local_edit_route(&request, &reply);
    httpd_resp_set_status(http, status_line(reply.status));
    if (reply.type) httpd_resp_set_type(http, reply.type);
    if (reply.compressed) httpd_resp_set_hdr(http, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(http, "Cache-Control", "no-store");
    if (reply.allow_origin) {
        httpd_resp_set_hdr(http, "Access-Control-Allow-Origin", reply.allow_origin);
        httpd_resp_set_hdr(http, "Access-Control-Allow-Headers", "X-Pairing, Content-Type");
        httpd_resp_set_hdr(http, "Access-Control-Allow-Methods", "GET, POST");
        httpd_resp_set_hdr(http, "Access-Control-Allow-Private-Network", "true");
        httpd_resp_set_hdr(http, "Vary", "Origin");
    }
    esp_err_t sent = httpd_resp_send(http, reply.body, (ssize_t) reply.length);
    if (reply.owned) free(reply.body);
    return sent;
}

bool local_edit_serve(bool on)
{
    if (!on) {
        if (s_server) httpd_stop(s_server);
        s_server = NULL;
        return true;
    }
    if (s_server) return true;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;            /* the status text, a log copy and a 512-byte upload piece */
    config.ctrl_port = 32769;            /* apart from the Wi-Fi setup page's server */
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.uri_match_fn = httpd_uri_match_wildcard;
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
void local_edit_page(local_edit_reply_t *reply)
{
    reply->status = 200;
    reply->type = "text/html";
    reply->length = (size_t) snprintf(reply->body, reply->room, "<!doctype html>");
}
bool local_edit_host_starts = true;                  /* false: no memory for the server */
const char *local_edit_host_address = "10.0.2.15";   /* "": no network */
bool local_edit_serve(bool on) { return !on || local_edit_host_starts; }
void local_edit_address(char *out, size_t room) { snprintf(out, room, "%s", local_edit_host_address); }
#endif
