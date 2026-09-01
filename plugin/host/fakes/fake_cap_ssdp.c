/* @req PLG-21
 * A fake of the `ssdp` capability. Exactly cap_ssdp's exposes list.
 *
 * Finds nothing until a test says otherwise, and honours a callback that
 * returns false by stopping - because "stop after the first match" is a
 * property of the contract and a fake that ignored it would let a plugin get
 * that wrong on the panel and right here.
 */
#include "cap_ssdp.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

#define MAX_HITS 8

static struct { char location[192]; char usn[128]; } s_hits[MAX_HITS];
static int  s_n;
static int  s_searches;
static char s_last_st[96];

void fake_ssdp_reset(void)
{
    s_n = 0;
    s_searches = 0;
    s_last_st[0] = '\0';
}

/* --- the capability's own surface ------------------------------------- */

esp_err_t cap_ssdp_search(const char *st, int timeout_ms, cap_ssdp_hit_t cb,
                          void *user)
{
    (void) timeout_ms;
    s_searches++;
    snprintf(s_last_st, sizeof(s_last_st), "%s", st ? st : "");
    if (!cb) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < s_n; i++) {
        if (!cb(s_hits[i].location, s_hits[i].usn, user)) break;
    }
    return ESP_OK;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_ssdp_add_hit(const char *location, const char *usn)
{
    if (s_n >= MAX_HITS) return;
    snprintf(s_hits[s_n].location, sizeof(s_hits[s_n].location), "%s",
             location ? location : "");
    snprintf(s_hits[s_n].usn, sizeof(s_hits[s_n].usn), "%s", usn ? usn : "");
    s_n++;
}

int fake_ssdp_search_count(void) { return s_searches; }

const char *fake_ssdp_last_st(void)
{
    return s_last_st[0] ? s_last_st : NULL;
}
