/* HREQ, HACK and HCANCEL (dev only, NET-5): HTTP request relayed, answer streamed. HACK and HCANCEL print nothing: a second writer is display-fleet#1473. */
/* @req NET-5 */
#include "plug.h"
#include "cap_control.h"
#include "cap_https.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "http_relay_frames.h"

/* No transfer outlives this many bytes: the reader that would cancel it may be gone (a lost broker session), and a stream
 * into the void should end by itself. Far above the MCP side's own limit, which is the one a person meets. */
#define HTTP_RELAY_MAX_BYTES (64u << 20)
#define PUMP_MS 50
/* A reader that stops acknowledging ends the stream: the panel cannot wait for it for ever. */
#define HTTP_RELAY_ACKNOWLEDGEMENT_WAIT_MS 10000

static relay_request_t s_request;
static relay_stream_t  s_stream;
static FILE        *s_sink;
/* The reader task writes, the UI task and the worker read; each flag has one writer at a time. */
static volatile bool s_pending;
static volatile bool s_running;
static bool          s_over_ceiling;
static volatile uint32_t s_acknowledged;
static volatile bool     s_acknowledgement_lost;

static void emit_line(char *line, size_t length, void *context)
{
    (void) context;
    line[length] = '\n';
    fwrite(line, 1, length + 1, stdout);   /* one write: a log line from another task cannot split it */
    line[length] = '\0';
}

/* esp-mqtt sends one queued message per pass of its task, so a stream with no limit fills the heap with an outbox; the reader's HACK is the clock. */
static bool wait_for_acknowledgement(uint32_t sequence, void *context)
{
    (void) context;
    cap_control_replies_flush(s_sink);   /* the frames this task queued go out before it waits on their HACK */
    for (int waited = 0; sequence - s_acknowledged >= RELAY_WINDOW_FRAMES; waited += 10) {
        if (s_stream.cancel) {
            return false;
        }
        if (waited >= HTTP_RELAY_ACKNOWLEDGEMENT_WAIT_MS) {
            s_acknowledgement_lost = true;
            return false;
        }
        usleep(10 * 1000);
    }
    return true;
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
    bool borrowed = cap_control_replies_borrow(s_sink);   /* the frames go where the HREQ came from */
    s_over_ceiling = false;
    s_acknowledgement_lost = false;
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
    relay_stream_flush(&s_stream);   /* a refusal sets s_ack_lost or the cancel flag, which the outcome below reads */
    char outcome[96];
    const char *ended = NULL;
    if (s_stream.cancel) {
        ended = "cancelled";
    } else if (s_acknowledgement_lost) {
        ended = "the reader sent no HACK for 10 s";
    } else if (s_over_ceiling) {
        ended = "stopped at the 64 MiB this plugin sends in one request";
    } else if (result != ESP_OK) {
        snprintf(outcome, sizeof(outcome), "%s: %s", esp_err_to_name(result), cap_https_why());
        ended = outcome;
    }
    relay_stream_end(&s_stream, reply.status, reply.content_type, ended);
    char host[64];
    relay_host_of(s_request.url, host, sizeof(host));
    cap_control_note("http %s <Redact>%.24s</Redact> %d %u B", s_request.method, host, reply.status, (unsigned) s_stream.bytes);
    if (borrowed) {
        cap_control_replies_give_back();
    }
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
    if (!strncmp(line, "HACK ", 5)) {
        char request_id[RELAY_REQUEST_ID_MAX + 1];
        uint32_t sequence;
        /* Only a frame already sent can be acknowledged, and never backwards. */
        if (relay_parse_acknowledgement(line + 5, request_id, &sequence) && s_running && !strcmp(request_id, s_request.request_id)
            && sequence < s_stream.sequence && sequence + 1 > s_acknowledged) {
            s_acknowledged = sequence + 1;
        }
        return true;
    }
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
    s_stream.pace = wait_for_acknowledgement;
    s_acknowledged = 0;
    printf("@@OK HREQ %s\n", s_request.request_id);
    fflush(stdout);
    s_pending = true;
    return true;
}

static esp_err_t init(void)
{
    if (!cap_control_register("HREQ", handle) || !cap_control_register("HCANCEL", handle) || !cap_control_register("HACK", handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    printf("@@AGENT {\"verbs\":3,\"frame_bytes\":%u,\"window\":%u,\"line_max\":%u}\n", (unsigned) RELAY_FRAME_BYTES, (unsigned) RELAY_WINDOW_FRAMES, (unsigned) RELAY_LINE_MAX);
    plug_every(PUMP_MS);
    return ESP_OK;
}

const plug_api_t http_relay_api = {
    .init = init,
    .tick = tick,
};
