/* @req NET-5
 * http-relay's wire, with no socket: the plugin's frame encoder and HREQ parser against plugin/plugins/http-relay/test/frame_vectors.json
 * (written by make_vectors.py from the format's definition and parsed by the MCP server's tests from a copy), plus the limits the
 * frames must fit. Built by plugin/test/host_tests.sh with cJSON. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "http_relay_frames.h"

static int checks, fails;

static void ok(int cond, const char *what, const char *detail)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s%s%s\n", what, detail && *detail ? ": " : "", detail ? detail : "");
    }
}

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long count = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *text = malloc((size_t) count + 1);
    size_t got = fread(text, 1, (size_t) count, file);
    text[got] = '\0';
    fclose(file);
    return text;
}

static size_t unhex(const char *hex, unsigned char *out, size_t cap)
{
    size_t count = strlen(hex) / 2;
    for (size_t index = 0; index < count && index < cap; index++) {
        unsigned value;
        sscanf(hex + 2 * index, "%2x", &value);
        out[index] = (unsigned char) value;
    }
    return count;
}

typedef struct { char lines[64][RELAY_FRAME_LINE]; int count; } sink_t;

static void collect(char *line, size_t length, void *context)
{
    sink_t *state = context;
    ok(strlen(line) == length && line[length] == '\0', "the emitted line is NUL-terminated at its length", "");
    if (state->count < 64) snprintf(state->lines[state->count++], RELAY_FRAME_LINE, "%s", line);
}

static const char *text_of(cJSON *object, const char *key) { cJSON *value = cJSON_GetObjectItem(object, key); return cJSON_IsString(value) ? value->valuestring : ""; }
static int number_of(cJSON *object, const char *key) { cJSON *value = cJSON_GetObjectItem(object, key); return cJSON_IsNumber(value) ? (int) value->valuedouble : -1; }

static void case_frames(cJSON *root)
{
    cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "frames")) {
        static unsigned char data[RELAY_FRAME_BYTES];
        size_t count = unhex(text_of(item, "data_hex"), data, sizeof(data));
        static relay_stream_t stream;
        sink_t out = {0};
        relay_stream_begin(&stream, text_of(item, "rid"), collect, &out);
        stream.sequence = (uint32_t) cJSON_GetObjectItem(item, "seq")->valuedouble;
        ok(relay_stream_data(&stream, data, count) && relay_stream_flush(&stream), "a frame is sent", text_of(item, "name"));
        ok(out.count == 1 && !strcmp(out.lines[0], text_of(item, "line")), "the frame line is the vector's", text_of(item, "name"));
        ok(out.count == 1 && strlen(out.lines[0]) < 6144, "a frame fits the 6144-byte reply line", text_of(item, "name"));
    }
}

static void case_ends(cJSON *root)
{
    cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "ends")) {
        static relay_stream_t stream;
        sink_t out = {0};
        relay_stream_begin(&stream, text_of(item, "rid"), collect, &out);
        stream.sequence = (uint32_t) number_of(item, "seq");
        stream.bytes = (uint64_t) cJSON_GetObjectItem(item, "bytes")->valuedouble;
        cJSON *outcome = cJSON_GetObjectItem(item, "outcome");
        relay_stream_end(&stream, number_of(item, "status"), text_of(item, "type"), cJSON_IsString(outcome) ? outcome->valuestring : NULL);
        ok(out.count == 1 && !strcmp(out.lines[0], text_of(item, "line")), "the end frame is the vector's", text_of(item, "name"));
    }
}

static void case_streams(cJSON *root)
{
    cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "streams")) {
        static relay_stream_t stream;
        sink_t out = {0};
        relay_stream_begin(&stream, text_of(item, "rid"), collect, &out);
        cJSON *cancel = cJSON_GetObjectItem(item, "cancel_after");
        int index = 0;
        bool refused_after_cancel = true;
        cJSON *chunk;
        cJSON_ArrayForEach(chunk, cJSON_GetObjectItem(item, "chunks_hex")) {
            static unsigned char data[8192];
            size_t count = unhex(chunk->valuestring, data, sizeof(data));
            if (cJSON_IsNumber(cancel) && index == (int) cancel->valuedouble) {
                stream.cancel = true;
                refused_after_cancel = !relay_stream_data(&stream, data, count);
                break;
            }
            ok(relay_stream_data(&stream, data, count), "a piece is taken", text_of(item, "name"));
            index++;
        }
        ok(refused_after_cancel, "a piece after the cancel is refused", text_of(item, "name"));
        if (!cJSON_IsNumber(cancel)) ok(relay_stream_flush(&stream), "the last frame is sent", text_of(item, "name"));
        cJSON *outcome = cJSON_GetObjectItem(item, "outcome");
        relay_stream_end(&stream, number_of(item, "status"), text_of(item, "type"), cJSON_IsString(outcome) ? outcome->valuestring : NULL);
        cJSON *lines = cJSON_GetObjectItem(item, "lines");
        ok(out.count == cJSON_GetArraySize(lines), "the stream says as many lines as the vector", text_of(item, "name"));
        int row = 0;
        cJSON *want;
        cJSON_ArrayForEach(want, lines) {
            ok(row < out.count && !strcmp(out.lines[row], want->valuestring), "the stream line is the vector's", text_of(item, "name"));
            row++;
        }
        ok((int) stream.bytes == number_of(item, "bytes"), "the byte count is the vector's", text_of(item, "name"));
    }
}

static void case_requests(cJSON *root)
{
    cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "requests")) {
        static relay_request_t request;
        const char *why = "";
        bool parsed = relay_parse_request(text_of(item, "args"), &request, &why);
        if (!cJSON_IsTrue(cJSON_GetObjectItem(item, "ok"))) {
            ok(!parsed, "a refused request is refused", text_of(item, "name"));
            ok(!strcmp(why, text_of(item, "why")), "and the reason is the vector's", parsed ? "(accepted)" : why);
            continue;
        }
        ok(parsed, "an accepted request is accepted", parsed ? "" : why);
        if (!parsed) continue;
        ok(!strcmp(request.request_id, text_of(item, "rid")) && !strcmp(request.method, text_of(item, "method")) && !strcmp(request.url, text_of(item, "url")), "id, method and url", text_of(item, "name"));
        cJSON *headers = cJSON_GetObjectItem(item, "headers");
        ok((int) request.header_count == cJSON_GetArraySize(headers), "the header count", text_of(item, "name"));
        for (int header_index = 0; header_index < cJSON_GetArraySize(headers) && header_index < (int) request.header_count; header_index++) {
            cJSON *pair = cJSON_GetArrayItem(headers, header_index);
            ok(!strcmp(request.header_name[header_index], cJSON_GetArrayItem(pair, 0)->valuestring) && !strcmp(request.header_value[header_index], cJSON_GetArrayItem(pair, 1)->valuestring), "a header", text_of(item, "name"));
        }
        unsigned char want[RELAY_BODY_MAX + 8];
        size_t count = unhex(text_of(item, "body_hex"), want, sizeof(want));
        ok(request.body_length == count && !memcmp(request.body, want, count), "the body", text_of(item, "name"));
    }
}

static int paced_calls, pace_limit;

static bool pace_to_limit(uint32_t sequence, void *context)
{
    (void) context;
    paced_calls++;
    return (int) sequence < pace_limit;
}

static void case_acknowledgements(cJSON *root)
{
    cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(root, "acknowledgements")) {
        char request_id[RELAY_REQUEST_ID_MAX + 1] = "";
        uint32_t sequence = 0;
        bool accepted = relay_parse_acknowledgement(text_of(item, "args"), request_id, &sequence);
        bool want = cJSON_IsTrue(cJSON_GetObjectItem(item, "ok"));
        ok(accepted == want, text_of(item, "name"), "");
        if (accepted && want) {
            cJSON *number = cJSON_GetObjectItem(item, "seq");
            ok(!strcmp(request_id, text_of(item, "rid")) && (double) sequence == number->valuedouble, "an ack is read as the vector says", text_of(item, "name"));
        }
    }
    ok(number_of(root, "window") == RELAY_WINDOW_FRAMES, "the vectors name this build's window", "");

    /* A stream asks its pace before each frame, and stops at the first refusal without sending that frame. */
    static unsigned char body[RELAY_FRAME_BYTES * 5];
    memset(body, 7, sizeof(body));
    static relay_stream_t stream;
    sink_t out = {0};
    relay_stream_begin(&stream, "r1", collect, &out);
    stream.pace = pace_to_limit;
    pace_limit = 3;
    paced_calls = 0;
    bool more = relay_stream_data(&stream, body, sizeof(body));
    ok(!more && out.count == 3 && stream.sequence == 3 && paced_calls == 4, "a refused pace stops the stream before the frame it refused", "");
    relay_stream_begin(&stream, "r1", collect, &out);
    out.count = 0;
    more = relay_stream_data(&stream, body, sizeof(body));
    ok(more && out.count == 5, "a stream with no pace never waits", "");
}

static void case_limits(void)
{
    /* The frame is sized from the reply line the core truncates at, and the test holds that number to the source. */
    char *core = read_file("../caps/cap_control/cap_control.c");
    ok(core && strstr(core, "#define CAP_CONTROL_LINE_MAX 6144"), "cap_control.c still truncates a reply line at 6144", "");
    free(core);
    static unsigned char full[RELAY_FRAME_BYTES];
    memset(full, 0xFF, sizeof(full));
    static relay_stream_t stream;
    sink_t out = {0};
    relay_stream_begin(&stream, "abcdefghijklmnop", collect, &out);
    stream.sequence = 4294967295u;
    relay_stream_data(&stream, full, sizeof(full));
    ok(out.count == 1 && strlen(out.lines[0]) < RELAY_FRAME_LINE && strlen(out.lines[0]) < 6144 - 2048, "the largest frame line leaves room in the 6144-byte reply line", "");
    ok(RELAY_LINE_MAX + 25 <= 512, "a request line plus its correlator fits MQTT_LINK_LINE_MAX (512)", "");

    for (size_t count = 0; count <= 300; count++) {
        unsigned char in[300], back[300];
        char text[4 * 100 + 8];
        for (size_t index = 0; index < count; index++) in[index] = (unsigned char) (index * 37 + count);
        relay_base64_encode(in, count, text);
        int got = relay_base64_decode(text, strlen(text), back, sizeof(back));
        if (count == 0) { ok(got == -1, "empty base64 is refused (the field says - for none)", ""); continue; }
        ok(got == (int) count && !memcmp(in, back, count), "base64 round-trips", "");
    }
    unsigned char sink[4];
    ok(relay_base64_decode("QUJD", 4, sink, 2) == -1, "base64 over the caller's capacity is refused", "");
    ok(relay_base64_decode("QUJ", 3, sink, 4) == -1 && relay_base64_decode("Q=JD", 4, sink, 4) == -1 && relay_base64_decode("QU\nD", 4, sink, 4) == -1, "malformed base64 is refused", "");

    char host[64];
    relay_host_of("https://user:pw@Example.com:8443/a/b?c=d#e", host, sizeof(host));
    ok(!strcmp(host, "Example.com"), "the host drops userinfo, port and path", host);
    relay_host_of("http://192.168.1.10/", host, sizeof(host));
    ok(!strcmp(host, "192.168.1.10"), "an address is its own host", host);
}

int main(void)
{
    char *text = read_file("../plugins/http-relay/test/frame_vectors.json");
    if (!text) { printf("test_http_relay: no frame_vectors.json\n"); return 1; }
    cJSON *root = cJSON_Parse(text);
    if (!root) { printf("test_http_relay: frame_vectors.json does not parse\n"); return 1; }
    ok(number_of(root, "frame_bytes") == RELAY_FRAME_BYTES && number_of(root, "line_max") == RELAY_LINE_MAX, "the vectors name this build's limits", "");
    case_frames(root);
    case_ends(root);
    case_streams(root);
    case_requests(root);
    case_acknowledgements(root);
    case_limits();
    cJSON_Delete(root);
    free(text);
    printf("test_http_relay: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
