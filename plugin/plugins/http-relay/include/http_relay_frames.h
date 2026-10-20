#pragma once
/* @req NET-5. The wire of http-relay with no socket or runtime in it, so a host test can ask it questions: HREQ in, numbered frames out, HACK in to pace them. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The most body bytes one @@HRES carries. 2048 bytes are 2732 base64 characters, so a frame is about 2.9 KB of line: inside
 * CAP_CONTROL_LINE_MAX (6144, cap_control.c), which truncates anything longer, and one MQTT message. esp-mqtt sends one queued
 * message per pass of its task, so a larger frame is more bytes per pass. */
#define RELAY_FRAME_BYTES   2048
/* Frames the stream may have sent beyond the last HACK: the outbox of the MQTT client is the only buffer, and it stays this long. */
#define RELAY_WINDOW_FRAMES 4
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
/* Asked before each data frame with the number it would carry; false stops the stream (no HACK came, or a cancel). */
typedef bool (*relay_pace_function)(uint32_t sequence, void *context);
typedef struct {
    char             request_id[RELAY_REQUEST_ID_MAX + 1];
    uint32_t         sequence;
    uint64_t         bytes;
    relay_emit_function       emit;
    relay_pace_function       pace;   /* NULL: never waits */
    void            *context;
    volatile bool    cancel;   /* written by the task that reads HCANCEL, read once per piece by the stream */
    size_t           held;     /* bytes waiting in `hold` for a full frame */
    unsigned char    hold[RELAY_FRAME_BYTES];
    char             line[RELAY_FRAME_LINE];
} relay_stream_t;

void relay_stream_begin(relay_stream_t *stream, const char *request_id, relay_emit_function emit, void *context);
/* Collects `data` into frames of RELAY_FRAME_BYTES (a read is often smaller than a frame) and emits each full one. False once
 * the stream was cancelled or its pace refused: the caller stops reading. */
bool relay_stream_data(relay_stream_t *stream, const unsigned char *data, size_t length);
/* Emits the frame still being collected. False when it was not sent (cancelled, or the pace refused). */
bool relay_stream_flush(relay_stream_t *stream);
/* The end frame. `outcome` is NULL for a complete answer, "cancelled", or an error text. */
void relay_stream_end(relay_stream_t *stream, int status, const char *content_type, const char *outcome);

/* `HACK <rid> <seq>`: the request id and the highest frame number the reader holds. False when the line is not that. */
bool relay_parse_acknowledgement(const char *args, char *request_id, uint32_t *sequence);

/* base64, strict: standard alphabet, padded. Encode needs 4*ceil(len/3)+1 bytes; decode returns the length or -1. */
size_t relay_base64_encode(const unsigned char *in, size_t length, char *out);
int    relay_base64_decode(const char *in, size_t length, unsigned char *out, size_t cap);
