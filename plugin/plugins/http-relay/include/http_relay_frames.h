#pragma once
/* @req NET-5
 * The wire of http-relay, with no socket and no runtime in it so a host test can ask it questions: the HREQ line in, the
 * numbered frames out. The plugin (http_relay.c) is the thin half that owns the request and the reply sink.
 *
 * Out: @@HRES {"rid","seq","n","b64"} carries up to RELAY_FRAME_BYTES body bytes; @@HEND {"rid","seq","status","type","bytes"}
 * closes the stream with the next seq and says "cancelled" or "err" when that is how it ended. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The most body bytes one @@HRES carries. 1024 bytes are 1368 base64 characters, so a frame is about 1.45 KB of line:
 * inside CAP_CONTROL_LINE_MAX (6144, cap_control.c), which truncates anything longer, and one MQTT message. */
#define RELAY_FRAME_BYTES   1024
#define RELAY_FRAME_LINE    (RELAY_FRAME_BYTES / 3 * 4 + 4 + 120 + 2)
/* The longest HREQ line this build takes: MQTT_LINK_LINE_MAX is 512 and a `#tag ` correlator uses up to 25 of it. */
#define RELAY_LINE_MAX      480
#define RELAY_REQUEST_ID_MAX       16
#define RELAY_METHOD_MAX    8
#define RELAY_URL_MAX       200
#define RELAY_HEADERS_MAX   8
#define RELAY_HEADER_NAME   32
#define RELAY_HEADER_VALUE  128
#define RELAY_HEADER_POOL   256
/* A request body is what is left of the line after the url and headers: 480 bytes of line is 360 of base64 decoded at best. */
#define RELAY_BODY_MAX      360

typedef struct {
    char          request_id[RELAY_REQUEST_ID_MAX + 1];
    char          method[RELAY_METHOD_MAX];
    char          url[RELAY_URL_MAX + 1];
    const char   *header_name[RELAY_HEADERS_MAX];
    const char   *header_value[RELAY_HEADERS_MAX];
    size_t        header_count;
    char          header_pool[RELAY_HEADER_POOL];
    unsigned char body[RELAY_BODY_MAX];
    size_t        body_length;
} relay_request_t;

/* Parses what follows the verb: `<rid> <METHOD> <url> <headers|-> <body|->`. On refusal returns false and `*why` is a
 * sentence naming the limit, never NULL. */
bool relay_parse_request(const char *args, relay_request_t *out, const char **why);

/* The host of an http(s) URL, for the console strip: no scheme, userinfo, port or path. */
void relay_host_of(const char *url, char *out, size_t cap);

/* One stream: numbers the frames and counts the bytes. `emit` gets one finished line of `length` bytes, NUL-terminated, with
 * one more writable byte after the NUL: a writer adds its newline in place and sends the line in a single write, so a log line
 * from another task cannot land in the middle of it. */
typedef void (*relay_emit_function)(char *line, size_t length, void *context);
typedef struct {
    char             request_id[RELAY_REQUEST_ID_MAX + 1];
    uint32_t         sequence;
    uint64_t         bytes;
    relay_emit_function       emit;
    void            *context;
    volatile bool    cancel;   /* written by the task that reads HCANCEL, read once per piece by the stream */
    char             line[RELAY_FRAME_LINE];
} relay_stream_t;

void relay_stream_begin(relay_stream_t *stream, const char *request_id, relay_emit_function emit, void *context);
/* Splits `data` into frames of at most RELAY_FRAME_BYTES and emits each. False once the stream was cancelled: the piece is
 * not sent and the caller stops reading. */
bool relay_stream_data(relay_stream_t *stream, const unsigned char *data, size_t length);
/* The end frame. `outcome` is NULL for a complete answer, "cancelled", or an error text. */
void relay_stream_end(relay_stream_t *stream, int status, const char *content_type, const char *outcome);

/* base64, strict: standard alphabet, padded. Encode needs 4*ceil(len/3)+1 bytes; decode returns the length or -1. */
size_t relay_base64_encode(const unsigned char *in, size_t length, char *out);
int    relay_base64_decode(const char *in, size_t length, unsigned char *out, size_t cap);
