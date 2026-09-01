/* @req PLG-21
 * A fake of the `store` capability. Exactly cap_store's exposes list,
 * cap_store_provide included - it is in the header, so it is in the surface,
 * and a fake that left it out would be a smaller boundary than the real one.
 *
 * What the fake does with it is what the capability does: it takes the
 * application's four functions and uses them. That is how the panel wires its
 * own store in at boot, and a test that wants to exercise that wiring can.
 */
#include "cap_store.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

static char s_origin[192]  = "https://example.invalid/store/";
static char s_channel[64]  = "stable";
static char s_set[64]      = "";
static char s_followed[256];
static bool s_did_follow;
static char s_refuse[128];

static const char *(*s_p_origin)(void);
static void      (*s_p_channel)(char *, size_t);
static bool      (*s_p_set)(char *, size_t);
static esp_err_t (*s_p_follow)(const char *, char *, size_t);

void fake_store_reset(void)
{
    snprintf(s_origin, sizeof(s_origin), "%s", "https://example.invalid/store/");
    snprintf(s_channel, sizeof(s_channel), "%s", "stable");
    s_set[0] = '\0';
    s_followed[0] = '\0';
    s_did_follow = false;
    s_refuse[0] = '\0';
    s_p_origin = NULL;
    s_p_channel = NULL;
    s_p_set = NULL;
    s_p_follow = NULL;
}

/* --- the capability's own surface ------------------------------------- */

const char *cap_store_origin(void)
{
    return s_p_origin ? s_p_origin() : s_origin;
}

void cap_store_channel(char *out, size_t n)
{
    if (s_p_channel) { s_p_channel(out, n); return; }
    if (out && n) snprintf(out, n, "%s", s_channel);
}

bool cap_store_set(char *out, size_t n)
{
    if (s_p_set) return s_p_set(out, n);
    if (!s_set[0]) return false;
    if (out && n) snprintf(out, n, "%s", s_set);
    return true;
}

esp_err_t cap_store_follow(const char *url, char *why, size_t whyn)
{
    if (s_p_follow) return s_p_follow(url, why, whyn);
    if (s_refuse[0]) {
        if (why && whyn) snprintf(why, whyn, "%s", s_refuse);
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_followed, sizeof(s_followed), "%s", url ? url : "");
    s_did_follow = true;
    return ESP_OK;
}

void cap_store_provide(const char *(*origin)(void),
                       void (*channel)(char *, size_t),
                       bool (*set)(char *, size_t),
                       esp_err_t (*follow)(const char *, char *, size_t))
{
    s_p_origin = origin;
    s_p_channel = channel;
    s_p_set = set;
    s_p_follow = follow;
}

/* --- what a test may ask it ------------------------------------------- */

void fake_store_set_origin(const char *url)
{
    snprintf(s_origin, sizeof(s_origin), "%s", url ? url : "");
}

void fake_store_set_channel(const char *channel)
{
    snprintf(s_channel, sizeof(s_channel), "%s", channel ? channel : "");
}

void fake_store_set_set(const char *set_id)
{
    snprintf(s_set, sizeof(s_set), "%s", set_id ? set_id : "");
}

void fake_store_refuse_follow(const char *why)
{
    snprintf(s_refuse, sizeof(s_refuse), "%s", why ? why : "refused");
}

const char *fake_store_followed(void)
{
    return s_did_follow ? s_followed : NULL;
}
