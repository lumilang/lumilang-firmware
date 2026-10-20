/* @req NET-5 */
#include "http_relay_frames.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- base64 */

static const char BASE64_ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t relay_base64_encode(const unsigned char *in, size_t length, char *out)
{
    size_t at = 0;
    for (size_t index = 0; index < length; index += 3) {
        uint32_t group = (uint32_t) in[index] << 16;
        if (index + 1 < length) group |= (uint32_t) in[index + 1] << 8;
        if (index + 2 < length) group |= in[index + 2];
        out[at++] = BASE64_ALPHABET[(group >> 18) & 63];
        out[at++] = BASE64_ALPHABET[(group >> 12) & 63];
        out[at++] = index + 1 < length ? BASE64_ALPHABET[(group >> 6) & 63] : '=';
        out[at++] = index + 2 < length ? BASE64_ALPHABET[group & 63] : '=';
    }
    out[at] = '\0';
    return at;
}

static int base64_value(char character)
{
    if (character >= 'A' && character <= 'Z') return character - 'A';
    if (character >= 'a' && character <= 'z') return character - 'a' + 26;
    if (character >= '0' && character <= '9') return character - '0' + 52;
    return character == '+' ? 62 : character == '/' ? 63 : -1;
}

int relay_base64_decode(const char *in, size_t length, unsigned char *out, size_t cap)
{
    if (length == 0 || length % 4) return -1;
    size_t at = 0;
    for (size_t index = 0; index < length; index += 4) {
        int first_group = base64_value(in[index]), second_group = base64_value(in[index + 1]);
        bool last = index + 4 == length;
        bool pad2 = last && in[index + 2] == '=' && in[index + 3] == '=';
        bool pad1 = last && !pad2 && in[index + 3] == '=';
        int third_group = pad2 ? 0 : base64_value(in[index + 2]), fourth_group = pad2 || pad1 ? 0 : base64_value(in[index + 3]);
        if (first_group < 0 || second_group < 0 || third_group < 0 || fourth_group < 0) return -1;
        size_t take = pad2 ? 1 : pad1 ? 2 : 3;
        if (at + take > cap) return -1;
        uint32_t group = ((uint32_t) first_group << 18) | ((uint32_t) second_group << 12) | ((uint32_t) third_group << 6) | (uint32_t) fourth_group;
        out[at++] = (unsigned char) (group >> 16);
        if (take > 1) out[at++] = (unsigned char) (group >> 8);
        if (take > 2) out[at++] = (unsigned char) group;
    }
    return (int) at;
}

/* --------------------------------------------------------------- request */

static char lower_case(char letter) { return letter >= 'A' && letter <= 'Z' ? (char) (letter + 32) : letter; }

static bool same_name(const char *left, const char *right)
{
    for (; *left && *right; left++, right++) if (lower_case(*left) != lower_case(*right)) return false;
    return *left == *right;
}

static bool token_char(char character)
{
    return (character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') || (character && strchr("!#$%&'*+-.^_`|~", character));
}

static const char *const METHODS[] = { "GET", "POST", "PUT", "DELETE", "HEAD" };
static const char *const CLIENT_OWNED[] = { "Host", "Content-Length", "Transfer-Encoding", "Connection" };

/* The headers: a JSON object of string values, nothing else. Escapes are \" and \\ only; a value is printable ASCII. */
static bool parse_headers(const unsigned char *json, size_t length, relay_request_t *out, const char **why)
{
    size_t at = 0, pool = 0;
#define SKIP while (at < length && (json[at] == ' ' || json[at] == '\n' || json[at] == '\t' || json[at] == '\r')) at++
    SKIP;
    if (at >= length || json[at++] != '{') { *why = "headers are not a JSON object"; return false; }
    SKIP;
    if (at < length && json[at] == '}') { at++; goto done; }
    for (;;) {
        char *strings[2];
        for (int part = 0; part < 2; part++) {
            SKIP;
            if (at >= length || json[at++] != '"') { *why = "headers are not a JSON object of strings"; return false; }
            strings[part] = out->header_pool + pool;
            size_t start = pool;
            for (;;) {
                if (at >= length) { *why = "a header string does not end"; return false; }
                unsigned char character = json[at++];
                if (character == '"') break;
                if (character == '\\') {
                    if (at >= length || (json[at] != '"' && json[at] != '\\')) { *why = "a header string uses an escape other than \\\" and \\\\"; return false; }
                    character = json[at++];
                } else if (character < 0x20 || character > 0x7e) { *why = "a header string holds a control or non-ASCII character"; return false; }
                if (pool + 1 >= RELAY_HEADER_POOL) { *why = "headers are over the 256 bytes this build holds"; return false; }
                out->header_pool[pool++] = (char) character;
            }
            out->header_pool[pool++] = '\0';
            if (pool > RELAY_HEADER_POOL) { *why = "headers are over the 256 bytes this build holds"; return false; }
            size_t text_length = pool - 1 - start;
            if (part == 0 && (text_length == 0 || text_length >= RELAY_HEADER_NAME)) { *why = "a header name is empty or over 31 characters"; return false; }
            if (part == 1 && text_length >= RELAY_HEADER_VALUE) { *why = "a header value is over 127 characters"; return false; }
            SKIP;
            if (part == 0) {
                if (at >= length || json[at++] != ':') { *why = "headers are not a JSON object of strings"; return false; }
            }
        }
        for (const char *cursor = strings[0]; *cursor; cursor++) if (!token_char(*cursor)) { *why = "a header name is not a token"; return false; }
        for (size_t owned = 0; owned < sizeof(CLIENT_OWNED) / sizeof(CLIENT_OWNED[0]); owned++) {
            if (same_name(strings[0], CLIENT_OWNED[owned])) { *why = "Host, Content-Length, Transfer-Encoding and Connection are set by the client"; return false; }
        }
        if (out->header_count >= RELAY_HEADERS_MAX) { *why = "more than 8 headers"; return false; }
        out->header_name[out->header_count] = strings[0];
        out->header_value[out->header_count] = strings[1];
        out->header_count++;
        SKIP;
        if (at < length && json[at] == ',') { at++; continue; }
        if (at < length && json[at] == '}') { at++; break; }
        *why = "headers are not a JSON object of strings";
        return false;
    }
done:
    SKIP;
    if (at != length) { *why = "headers have text after the object"; return false; }
#undef SKIP
    return true;
}

bool relay_parse_request(const char *args, relay_request_t *out, const char **why)
{
    static char text[RELAY_LINE_MAX + 1];
    memset(out, 0, sizeof(*out));
    *why = "";
    size_t length = strlen(args);
    if (length > RELAY_LINE_MAX) {
        static char over[80];
        snprintf(over, sizeof(over), "the line is %u bytes, over the %u this build takes", (unsigned) length, (unsigned) RELAY_LINE_MAX);
        *why = over;
        return false;
    }
    memcpy(text, args, length + 1);
    char *field[6];
    size_t count = 0;
    for (char *cursor = text; count < 6;) {
        field[count++] = cursor;
        char *space = strchr(cursor, ' ');
        if (!space) break;
        *space = '\0';
        cursor = space + 1;
    }
    for (size_t index = 0; index < count; index++) {
        if (!field[index][0]) { *why = "a field is empty: fields are separated by one space"; return false; }
    }
    if (count > 5) { *why = "more than five fields"; return false; }
    if (count != 5) { *why = "HREQ takes <rid> <METHOD> <url> <headers|-> <body|->"; return false; }
    const char *request_id = field[0], *method = field[1], *url = field[2], *headers = field[3], *body = field[4];

    size_t request_id_length = strlen(request_id);
    if (request_id_length == 0 || request_id_length > RELAY_REQUEST_ID_MAX) { *why = "the request id is empty or over 16 characters"; return false; }
    for (size_t index = 0; index < request_id_length; index++) {
        if (!((request_id[index] >= '0' && request_id[index] <= '9') || (request_id[index] >= 'A' && request_id[index] <= 'Z') || (request_id[index] >= 'a' && request_id[index] <= 'z'))) {
            *why = "the request id is not letters and digits";
            return false;
        }
    }
    bool known = false, bodiless = false;
    for (size_t row = 0; row < sizeof(METHODS) / sizeof(METHODS[0]); row++) {
        if (!strcmp(method, METHODS[row])) { known = true; bodiless = row == 0 || row == 4; }
    }
    if (!known) { *why = "the method is not GET, POST, PUT, DELETE or HEAD"; return false; }
    size_t url_length = strlen(url);
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) { *why = "the url does not start with http:// or https://"; return false; }
    if (url_length > RELAY_URL_MAX) { *why = "the url is over 200 characters"; return false; }
    for (size_t index = 0; index < url_length; index++) {
        if ((unsigned char) url[index] < 0x21 || (unsigned char) url[index] > 0x7e) { *why = "the url holds a space, control or non-ASCII character"; return false; }
    }
    memcpy(out->request_id, request_id, request_id_length + 1);
    memcpy(out->method, method, strlen(method) + 1);
    memcpy(out->url, url, url_length + 1);

    if (strcmp(headers, "-")) {
        unsigned char json[RELAY_HEADER_POOL * 2];
        int json_length = relay_base64_decode(headers, strlen(headers), json, sizeof(json));
        if (json_length < 0) { *why = "the headers are not base64 or are over 512 bytes decoded"; return false; }
        if (!parse_headers(json, (size_t) json_length, out, why)) return false;
    }
    if (strcmp(body, "-")) {
        if (bodiless) { *why = "GET and HEAD carry no body"; return false; }
        int body_length = relay_base64_decode(body, strlen(body), out->body, sizeof(out->body));
        if (body_length < 0) { *why = "the body is not base64 or is over 360 bytes decoded"; return false; }
        out->body_length = (size_t) body_length;
    }
    return true;
}

void relay_host_of(const char *url, char *out, size_t cap)
{
    const char *cursor = strstr(url, "://");
    cursor = cursor ? cursor + 3 : url;
    size_t span = strcspn(cursor, "/?#");
    const char *at = memchr(cursor, '@', span);
    if (at) { span -= (size_t) (at + 1 - cursor); cursor = at + 1; }
    size_t host = strcspn(cursor, ":/?#");
    if (host >= cap) host = cap - 1;
    memcpy(out, cursor, host);
    out[host] = '\0';
}

/* ---------------------------------------------------------------- frames */

/* A text safe inside a JSON string: printable ASCII, minus the quote and the backslash. */
static void json_text(char *out, size_t cap, const char *in)
{
    size_t at = 0;
    for (; in && *in && at + 1 < cap; in++) {
        out[at++] = ((unsigned char) *in < 0x20 || (unsigned char) *in > 0x7e || *in == '"' || *in == '\\') ? '.' : *in;
    }
    out[at] = '\0';
}

void relay_stream_begin(relay_stream_t *stream, const char *request_id, relay_emit_function emit, void *context)
{
    memset(stream, 0, sizeof(*stream));
    snprintf(stream->request_id, sizeof(stream->request_id), "%s", request_id);
    stream->emit = emit;
    stream->context = context;
}

static bool send_held(relay_stream_t *stream)
{
    if (stream->held == 0) return true;
    if (stream->cancel || (stream->pace && !stream->pace(stream->sequence, stream->context))) return false;
    uint32_t number = stream->sequence++;   /* before the line goes out: a HACK for it may be read while it is still being written */
    int head = snprintf(stream->line, sizeof(stream->line), "@@HRES {\"rid\":\"%s\",\"seq\":%u,\"n\":%u,\"b64\":\"", stream->request_id, (unsigned) number, (unsigned) stream->held);
    size_t at = (size_t) head + relay_base64_encode(stream->hold, stream->held, stream->line + head);
    stream->line[at++] = '"';
    stream->line[at++] = '}';
    stream->line[at] = '\0';
    stream->emit(stream->line, at, stream->context);
    stream->bytes += stream->held;
    stream->held = 0;
    return true;
}

bool relay_stream_data(relay_stream_t *stream, const unsigned char *data, size_t length)
{
    while (length > 0) {
        if (stream->cancel) return false;
        size_t room = RELAY_FRAME_BYTES - stream->held;
        size_t take = length < room ? length : room;
        memcpy(stream->hold + stream->held, data, take);
        stream->held += take;
        data += take;
        length -= take;
        if (stream->held == RELAY_FRAME_BYTES && !send_held(stream)) return false;
    }
    return !stream->cancel;
}

bool relay_stream_flush(relay_stream_t *stream)
{
    return send_held(stream);
}

void relay_stream_end(relay_stream_t *stream, int status, const char *content_type, const char *outcome)
{
    stream->held = 0;   /* what was not flushed was not sent: the end frame counts only frames */
    char type[100], text[100];
    json_text(type, sizeof(type), content_type);
    json_text(text, sizeof(text), outcome);
    int at = snprintf(stream->line, sizeof(stream->line), "@@HEND {\"rid\":\"%s\",\"seq\":%u,\"status\":%d,\"type\":\"%s\",\"bytes\":%llu", stream->request_id, (unsigned) stream->sequence, status, type, (unsigned long long) stream->bytes);
    if (outcome && !strcmp(outcome, "cancelled")) {
        at += snprintf(stream->line + at, sizeof(stream->line) - (size_t) at, ",\"cancelled\":true");
    } else if (outcome && *outcome) {
        at += snprintf(stream->line + at, sizeof(stream->line) - (size_t) at, ",\"err\":\"%s\"", text);
    }
    snprintf(stream->line + at, sizeof(stream->line) - (size_t) at, "}");
    stream->emit(stream->line, (size_t) at + 1, stream->context);
}

bool relay_parse_acknowledgement(const char *args, char *request_id, uint32_t *sequence)
{
    size_t name = strspn(args, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-");
    if (name == 0 || name > RELAY_REQUEST_ID_MAX || args[name] != ' ') return false;
    const char *digits = args + name + 1;
    size_t count = strspn(digits, "0123456789");
    if (count == 0 || count > 10 || digits[count] != '\0') return false;
    unsigned long long value = strtoull(digits, NULL, 10);
    if (value > 0xffffffffull) return false;
    memcpy(request_id, args, name);
    request_id[name] = '\0';
    *sequence = (uint32_t) value;
    return true;
}
