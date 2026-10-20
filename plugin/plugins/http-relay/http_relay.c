/* HREQ and HCANCEL (dev only, NET-5): HTTP request relayed, answer streamed. HCANCEL prints nothing: a second writer is display-fleet#1473. */
/* @req NET-5 */
#include "plug.h"
#include "cap_control.h"
#include "cap_https.h"

#include <stdio.h>
#include <string.h>

#include "http_relay_frames.h"

/* No transfer outlives this many bytes: the reader that would cancel it may be gone (a lost broker session), and a stream
 * into the void should end by itself. Far above the MCP side's own limit, which is the one a person meets. */
#define HTTP_RELAY_MAX_BYTES (64u << 20)
#define PUMP_MS 50

static relay_request_t s_request;
static relay_stream_t  s_stream;
static FILE        *s_sink;
/* The reader task writes, the UI task and the worker read; each flag has one writer at a time. */
static volatile bool s_pending;
static volatile bool s_running;
static bool          s_over_ceiling;

static void emit_line(char *line, size_t length, void *context)
{
    (void) context;
    line[length] = '\n';
    fwrite(line, 1, length + 1, stdout);   /* one write: a log line from another task cannot split it */
    line[length] = '\0';
}

static bool on_piece(const void *data, size_t length, void *context)
{
    (void) context;
    if (s_stream.bytes + length > HTTP_RELAY_MAX_BYTES) {
        s_over_ceiling = true;
        return false;
    }
    return relay_stream_data(&s_stream, data, length);
}

static void transfer_job(void *argument)
{
    (void) argument;
    FILE *saved = stdout;
    if (s_sink) {
        stdout = s_sink;
    }
    s_over_ceiling = false;
    cap_https_header_t headers[RELAY_HEADERS_MAX];
    for (size_t row = 0; row < s_request.header_count; row++) {
        headers[row].name = s_request.header_name[row];
        headers[row].value = s_request.header_value[row];
    }
    cap_https_request_t request = {
        .method = s_request.method, .url = s_request.url,
        .headers = s_request.header_count ? headers : NULL, .header_count = s_request.header_count,
        .body = s_request.body_length ? s_request.body : NULL, .body_length = s_request.body_length,
    };
    cap_https_reply_t reply = { .status = 0, .length = -1 };
    esp_err_t result = cap_https_request_stream(&request, &reply, on_piece, NULL);
    char outcome[96];
    const char *ended = NULL;
    if (s_stream.cancel) {
        ended = "cancelled";
    } else if (s_over_ceiling) {
        ended = "stopped at the 64 MiB this plugin sends in one request";
    } else if (result != ESP_OK) {
        snprintf(outcome, sizeof(outcome), "%s: %s", esp_err_to_name(result), cap_https_why());
        ended = outcome;
    }
    relay_stream_end(&s_stream, reply.status, reply.content_type, ended);
    char host[64];
    relay_host_of(s_request.url, host, sizeof(host));
    cap_control_note("http %s %.24s %d %u B", s_request.method, host, reply.status, (unsigned) s_stream.bytes);
    stdout = saved;
    s_running = false;
}

/* The UI task: the runtime's calls belong to it, and the verb is answered on another. */
static void tick(void)
{
    size_t unused = 0;
    (void) plug_take(&unused);
    if (s_pending && !s_running) {
        s_pending = false;
        s_running = true;
        plug_submit(transfer_job, NULL);
    }
}

static bool handle(const char *line)
{
    if (!strncmp(line, "HCANCEL ", 8)) {
        if ((s_running || s_pending) && !strcmp(line + 8, s_request.request_id)) {
            s_stream.cancel = true;
        }
        return true;
    }
    if (strncmp(line, "HREQ ", 5)) {
        return false;
    }
    if (s_running || s_pending) {
        printf("@@ERR HREQ busy with %s: one request at a time\n", s_request.request_id);
        return true;
    }
    const char *why = "";
    if (!relay_parse_request(line + 5, &s_request, &why)) {
        printf("@@ERR HREQ %s\n", why);
        s_request.request_id[0] = '\0';
        return true;
    }
    s_sink = cap_control_sink();
    relay_stream_begin(&s_stream, s_request.request_id, emit_line, NULL);
    printf("@@OK HREQ %s\n", s_request.request_id);
    fflush(stdout);
    s_pending = true;
    return true;
}

static esp_err_t init(void)
{
    if (!cap_control_register("HREQ", handle) || !cap_control_register("HCANCEL", handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    printf("@@AGENT {\"verbs\":2,\"frame_bytes\":%u,\"line_max\":%u}\n", (unsigned) RELAY_FRAME_BYTES, (unsigned) RELAY_LINE_MAX);
    plug_every(PUMP_MS);
    return ESP_OK;
}

const plug_api_t http_relay_api = {
    .init = init,
    .tick = tick,
};
