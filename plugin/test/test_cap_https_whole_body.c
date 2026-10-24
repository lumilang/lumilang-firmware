/* @req PLG-58
 * cap_https.c's whole-buffer body read (whole_body.c) against a scripted esp_http_client: each shape replays the
 * returns esp_http_client_read() and esp_http_client_is_complete_data_received() give for it (IDF v6.1
 * esp_http_client.c: 0 once the framing is done or the peer closed, below 0 only for a failure with nothing read).
 * Built by plugin/test/host_tests.sh, which also breaks each check in a copy and requires this test to fail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "whole_body.h"

static int checks, fails;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

typedef struct {
    size_t length;       /* body bytes the peer sends */
    size_t piece;        /* at most this many per read */
    int end;             /* what a read answers once they are sent: 0, or -1 for a failure */
    bool complete;       /* the framing finished (a declared length reached, the last chunk, a close-framed end) */
    size_t sent;
    int reads;
} peer_t;

static char byte_at(size_t index)
{
    return (char) ('a' + index % 26);
}

static int peer_read(void *client, char *into, int room)
{
    peer_t *peer = client;
    peer->reads++;
    size_t left = peer->length - peer->sent;
    if (!left) {
        return peer->end;
    }
    size_t take = left < peer->piece ? left : peer->piece;
    take = take < (size_t) room ? take : (size_t) room;
    for (size_t index = 0; index < take; index++) {
        into[index] = byte_at(peer->sent + index);
    }
    peer->sent += take;
    return (int) take;
}

static bool peer_complete(void *client)
{
    peer_t *peer = client;
    return peer->sent == peer->length && peer->complete;
}

/* `capacity` bytes on the heap, exactly, so a read past them is an ASan report. */
static esp_err_t read_into(peer_t *peer, size_t capacity, char **buffer, size_t *received)
{
    *buffer = malloc(capacity ? capacity : 1);
    memset(*buffer, 'X', capacity ? capacity : 1);
    whole_body_source_t source = { peer_read, peer_complete, peer };
    return whole_body_read(&source, *buffer, capacity, received);
}

static bool body_is(const char *buffer, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        if (buffer[index] != byte_at(index)) {
            return false;
        }
    }
    return buffer[length] == '\0';
}

static void case_whole(const char *what, size_t length, size_t piece, size_t capacity)
{
    peer_t peer = { .length = length, .piece = piece, .complete = true };
    char *buffer;
    size_t received = 0;
    esp_err_t result = read_into(&peer, capacity, &buffer, &received);
    char line[160];
    snprintf(line, sizeof line, "%s: ESP_OK with every byte", what);
    ok(result == ESP_OK && received == length && body_is(buffer, length), line);
    free(buffer);
}

static void case_refused(const char *what, peer_t *peer, size_t capacity, esp_err_t expected, size_t expected_received)
{
    char *buffer;
    size_t received = 0;
    esp_err_t result = read_into(peer, capacity, &buffer, &received);
    char line[200];
    snprintf(line, sizeof line, "%s: 0x%x, %zu bytes said (got 0x%x, %zu)", what, (unsigned) expected,
             expected_received, (unsigned) result, received);
    ok(result == expected && received == expected_received, line);
    snprintf(line, sizeof line, "%s: the buffer holds no body", what);
    ok(!capacity || buffer[0] == '\0', line);
    free(buffer);
}

int main(void)
{
    case_whole("a declared 300 bytes into 512", 300, 4096, 512);
    case_whole("511 bytes, no length, into 512 (the last that fits)", 511, 4096, 512);
    case_whole("2000 bytes in 7-byte reads into 4096", 2000, 7, 4096);
    case_whole("an empty body into 1", 0, 4096, 1);

    case_refused("512 bytes, no length, into 512",
                 &(peer_t) { .length = 512, .piece = 4096, .complete = true }, 512, ESP_ERR_INVALID_SIZE, 512);
    case_refused("2 KB chunked into 512 (#3327)",
                 &(peer_t) { .length = 2048, .piece = 1024, .complete = true }, 512, ESP_ERR_INVALID_SIZE, 512);
    case_refused("a declared 2000 bytes, closed after 300",
                 &(peer_t) { .length = 300, .piece = 4096, .complete = false }, 512, ESP_FAIL, 300);
    case_refused("chunked, closed before its last chunk",
                 &(peer_t) { .length = 100, .piece = 64, .complete = false }, 512, ESP_FAIL, 100);
    case_refused("a read that fails after 100 bytes",
                 &(peer_t) { .length = 100, .piece = 4096, .end = -1, .complete = false }, 512, ESP_FAIL, 100);

    peer_t untouched = { .length = 10, .piece = 10, .complete = true };
    case_refused("a capacity of 0", &untouched, 0, ESP_ERR_INVALID_SIZE, 0);
    ok(untouched.reads == 0, "a capacity of 0 reads nothing");

    printf("cap_https whole body: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
