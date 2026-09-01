/* @req PLG-21
 *
 * The `ssdp` capability's double.
 *
 * @mirrors plugin/caps/cap_ssdp/cap_ssdp.c
 *   refuse  the stack is not up        -> whatever cap_tcp_up() said, passed
 *                                         through unchanged (unlike https,
 *                                         which flattens it to ESP_FAIL)
 *   answer  no responder answered      -> ESP_ERR_NOT_FOUND
 *   answer  at least one did           -> ESP_OK
 *   skip    a reply with no LOCATION   -> not a hit, callback never sees it
 *   accept  a reply with no USN        -> a hit, with an empty usn
 *   stop    the callback returns false -> the search ends, and the result is
 *                                         still ESP_OK because there was a hit
 *   NULL cb                            -> still searches, still counts hits,
 *                                         still returns OK or NOT_FOUND
 *
 * Three of those the first draft of this file got wrong: it always returned
 * ESP_OK, it refused a NULL callback with ESP_ERR_INVALID_ARG, and it had no
 * notion of a reply that is not a hit. A plugin that treats NOT_FOUND as "no
 * devices" - which is the whole point of a discovery capability - would never
 * have taken that branch under test.
 */
#include "cap_ssdp.h"

#include <stdio.h>
#include <string.h>

#include "cap_tcp.h"
#include "fakes.h"

#define MAX_HITS 16

typedef struct {
    char location[192];
    char usn[128];
    bool has_location;
} hit_t;

static hit_t s_hit[MAX_HITS];
static int   s_n;
static int   s_searches;
static char  s_last_st[96];
static int   s_last_timeout = -1;
static esp_err_t s_fail;

void fake_ssdp_reset(void)
{
    s_n = 0;
    s_searches = 0;
    s_last_st[0] = '\0';
    s_last_timeout = -1;
    s_fail = ESP_OK;
}

esp_err_t cap_ssdp_search(const char *st, int timeout_ms, cap_ssdp_hit_t cb,
                          void *user)
{
    esp_err_t up = cap_tcp_up();
    if (up != ESP_OK) {
        return up;                    /* passed through, not flattened */
    }
    s_searches++;
    snprintf(s_last_st, sizeof(s_last_st), "%s", st ? st : "");
    s_last_timeout = timeout_ms;
    if (s_fail != ESP_OK) {
        return s_fail;
    }

    int hits = 0;
    for (int i = 0; i < s_n; i++) {
        if (!s_hit[i].has_location) {
            continue;                 /* not a hit at all */
        }
        hits++;
        if (cb && !cb(s_hit[i].location, s_hit[i].usn, user)) {
            break;
        }
    }
    printf("@@SSDP %s: %d responder(s)\n", st ? st : "", hits);
    return hits ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ------------------------------------------------------- what a test says */

void fake_ssdp_add_hit(const char *location, const char *usn)
{
    if (s_n >= MAX_HITS) {
        return;
    }
    hit_t *h = &s_hit[s_n++];
    memset(h, 0, sizeof(*h));
    /* The real capability truncates into these buffers rather than skipping a
     * long header, so a double that refused a long LOCATION would be stricter
     * than the panel. */
    snprintf(h->location, sizeof(h->location), "%s", location ? location : "");
    snprintf(h->usn, sizeof(h->usn), "%s", usn ? usn : "");
    h->has_location = true;
}

void fake_ssdp_add_headerless(void)
{
    if (s_n >= MAX_HITS) {
        return;
    }
    memset(&s_hit[s_n], 0, sizeof(s_hit[0]));
    s_hit[s_n++].has_location = false;
}

void fake_ssdp_fail(esp_err_t err) { s_fail = err; }
int  fake_ssdp_search_count(void)  { return s_searches; }
const char *fake_ssdp_last_st(void) { return s_last_st[0] ? s_last_st : NULL; }
int  fake_ssdp_last_timeout_ms(void) { return s_last_timeout; }
