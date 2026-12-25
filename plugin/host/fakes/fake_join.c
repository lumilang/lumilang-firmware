/* @req PROV-2 @req SEC-36. mqtt-link's LAN browse and MAC on the host: the servers a test says answered, and whether a
 * MAC verifies. The real MAC runs against the shared vectors in plugin/test/test_lan_join.py. */
#include <string.h>

#include "fakes.h"
#include "mqtt_link_join.h"
#include "mqtt_link_lan.h"

static join_server_t s_rows[JOIN_SERVERS_MAX];
static size_t s_row_count;
static int s_browses;
static bool s_mac_matches;

void fake_join_reset(void)
{
    s_row_count = 0;
    s_browses = 0;
    s_mac_matches = false;
}

void fake_join_answer(const char *id, const char *name, const char *uri)
{
    if (s_row_count < JOIN_SERVERS_MAX) {
        join_server_t *row = &s_rows[s_row_count++];
        memset(row, 0, sizeof *row);
        strncpy(row->id, id, sizeof row->id - 1);
        strncpy(row->name, name, sizeof row->name - 1);
        strncpy(row->uri, uri, sizeof row->uri - 1);
    }
}

int fake_join_browses(void)
{
    return s_browses;
}

void fake_join_mac_matches(bool matches)
{
    s_mac_matches = matches;
}

size_t lan_browse(join_server_t *rows)
{
    s_browses++;
    memcpy(rows, s_rows, s_row_count * sizeof *rows);
    return s_row_count;
}

/* A matching MAC is the bytes ANSWER-style test payloads spell, "0123456789abcdef" four times; another is all zero. */
bool join_mac(const char *key, const char *const *parts, size_t count, uint8_t mac[32])
{
    (void) key;
    (void) parts;
    (void) count;
    static const uint8_t SPELLED[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
    for (size_t index = 0; index < 32; index++) {
        mac[index] = s_mac_matches ? SPELLED[index % 8] : 0;
    }
    return true;
}

bool join_mac_verify(const char *key, const char *const *parts, size_t count, const uint8_t mac[32])
{
    uint8_t mine[32];
    return join_mac(key, parts, count, mine) && !memcmp(mine, mac, sizeof mine);
}
