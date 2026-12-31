/* @req PROV-2 @req SEC-36. mqtt-link's LAN browse and the join's arithmetic on the host: the servers a test says answered,
 * and whether a tag verifies. The real arithmetic runs against the shared vectors in plugin/test/test_lan_join.py. */
#include <string.h>

#include "esp_crt_bundle.h"
#include "fakes.h"
#include "freertos/task.h"
#include "mqtt_link_guest.h"
#include "mqtt_link_join.h"
#include "mqtt_link_lan.h"

static join_server_t s_rows[JOIN_SERVERS_MAX];
static size_t s_row_count;
static int s_browses, s_stops;
static bool s_mac_matches;
static int s_browse_ms;

void fake_join_reset(void)
{
    s_row_count = 0;
    s_browses = s_stops = 0;
    s_mac_matches = false;
    s_browse_ms = 0;
}

static void answer_add(const char *id, const char *name, const char *uri, bool pairs)
{
    if (s_row_count < JOIN_SERVERS_MAX) {
        join_server_t *row = &s_rows[s_row_count++];
        memset(row, 0, sizeof *row);
        strncpy(row->id, id, sizeof row->id - 1);
        strncpy(row->name, name, sizeof row->name - 1);
        strncpy(row->uri, uri, sizeof row->uri - 1);
        row->pairs = pairs;
    }
}

void fake_join_answer_secure(const char *id, const char *name, const char *uri, const char *secure)
{
    answer_add(id, name, uri, true);
    strncpy(s_rows[s_row_count - 1].secure, secure, sizeof s_rows->secure - 1);
}

void fake_join_answer(const char *id, const char *name, const char *uri)
{
    answer_add(id, name, uri, true);
}

void fake_join_answer_outdated(const char *id, const char *name, const char *uri)
{
    answer_add(id, name, uri, false);
}

int fake_join_browses(void)
{
    return s_browses;
}

void fake_join_mac_matches(bool matches)
{
    s_mac_matches = matches;
}

int fake_join_browse_stops(void)
{
    return s_stops;
}

void lan_browse_stop(void)
{
    s_stops++;
}

bool guest_dial_cut(esp_mqtt_client_handle_t client, bool secure)
{
    (void) client;
    (void) secure;
    return false;
}

void guest_socket_cut(esp_mqtt_client_handle_t client, bool secure)
{
    (void) client;
    (void) secure;
}

void fake_join_browse_takes(int milliseconds)
{
    s_browse_ms = milliseconds;
}

size_t lan_browse(join_server_t *rows)
{
    s_browses++;
    if (s_browse_ms) {
        vTaskDelay(pdMS_TO_TICKS(s_browse_ms));
    }
    memcpy(rows, s_rows, s_row_count * sizeof *rows);
    return s_row_count;
}

/* A matching MAC or tag is the bytes test payloads spell, "0123456789abcdef" four times; another is all zero. */
static void spelled(uint8_t mac[32], bool matches)
{
    static const uint8_t SPELLED[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
    for (size_t index = 0; index < 32; index++) {
        mac[index] = matches ? SPELLED[index % 8] : 0;
    }
}

bool join_mac(const uint8_t *key, size_t key_length, const void *text, size_t length, uint8_t mac[32])
{
    (void) key;
    (void) key_length;
    (void) text;
    (void) length;
    spelled(mac, s_mac_matches);
    return true;
}

/* The capability tier has no fake_ota.c; the OS tier's own takes its place. */
__attribute__((weak)) esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void) conf;
    return ESP_OK;
}

/* The hash of a "certificate" is its own bytes, so a test names the pin it wants. */
bool join_sha256(const void *bytes, size_t length, uint8_t hash[32])
{
    memset(hash, 0, 32);
    memcpy(hash, bytes, length < 32 ? length : 32);
    return true;
}

void join_wipe(void *secret, size_t length)
{
    memset(secret, 0, length);
}

/* The arithmetic is plugin/test/test_lan_join.py's; here a share is any bytes and what is sealed lies open. */
bool pair_answer(const pair_exchange_t *exchange, pair_random_t random_fill, uint8_t share[PAIR_SHARE], uint8_t secret[PAIR_SECRET])
{
    (void) exchange;
    random_fill(share, PAIR_SHARE);
    memset(secret, 0x5a, PAIR_SECRET);
    return true;
}

bool pair_open(const uint8_t secret[PAIR_SECRET], const uint8_t tag[PAIR_TAG], const uint8_t *sealed, size_t length, char *text, size_t room)
{
    (void) secret;
    uint8_t mine[PAIR_TAG];
    spelled(mine, s_mac_matches);
    if (length >= room || memcmp(mine, tag, sizeof mine)) {
        return false;
    }
    memcpy(text, sealed, length);
    text[length] = '\0';
    return true;
}

bool pair_confirm(const uint8_t secret[PAIR_SECRET], uint8_t tag[PAIR_TAG])
{
    (void) secret;
    spelled(tag, true);
    return true;
}

bool pair_key(const uint8_t secret[PAIR_SECRET], uint8_t key[PAIR_TAG])
{
    return pair_confirm(secret, key);
}
