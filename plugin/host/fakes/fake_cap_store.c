/* @req PLG-21
 *
 * The `store` capability's double, which is the capability.
 *
 * @double-uses-real plugin/caps/cap_store/cap_store.c
 *
 * cap_store.c is four function pointers and nothing else - the rules about
 * which URL a panel may follow live in panel/main/store_url.c, where a host
 * compiler already tests them. So the double is the real file plus the thing
 * it delegates to, and what a test scripts here is the *application*, which is
 * exactly the seam the capability was built around.
 *
 * The default matters and is easy to get wrong. With nothing registered the
 * real capability answers an empty origin, an empty channel, false for the
 * set, and refuses a follow with ESP_ERR_INVALID_STATE and the sentence "this
 * image has no store" - because an image composed with this capability whose
 * application forgot to register is a real composition mistake and should
 * show up as an empty catalogue rather than a crash. A test starts in that
 * state; fake_store_provide_defaults() is how it stops being in it.
 *
 * The first draft of this file invented its own state and answered a canned
 * origin with nothing registered, which is a panel that cannot exist.
 */
#include "cap_store.h"

#include <stdio.h>
#include <string.h>

#include "fakes.h"

static char s_origin[192];
static char s_channel[64];
static char s_set[64];
static char s_followed[256];
static char s_refuse[128];
static int  s_follows;
static bool s_did_follow;

static const char *p_origin(void)
{
    return s_origin;
}

static void p_channel(char *out, size_t n)
{
    if (out && n) {
        snprintf(out, n, "%s", s_channel);
    }
}

static bool p_set(char *out, size_t n)
{
    if (!s_set[0]) {
        return false;
    }
    if (out && n) {
        snprintf(out, n, "%s", s_set);
    }
    return true;
}

static esp_err_t p_follow(const char *url, char *why, size_t whyn)
{
    s_follows++;
    if (s_refuse[0]) {
        if (why && whyn) {
            snprintf(why, whyn, "%s", s_refuse);
        }
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_followed, sizeof(s_followed), "%s", url ? url : "");
    s_did_follow = true;
    return ESP_OK;
}

void fake_store_reset(void)
{
    /* Back to an image whose application never registered. */
    cap_store_provide(NULL, NULL, NULL, NULL);
    snprintf(s_origin, sizeof(s_origin), "%s", "https://example.invalid/store/");
    snprintf(s_channel, sizeof(s_channel), "%s", "stable");
    s_set[0] = '\0';
    s_followed[0] = '\0';
    s_refuse[0] = '\0';
    s_follows = 0;
    s_did_follow = false;
}

void fake_store_provide_defaults(void)
{
    cap_store_provide(p_origin, p_channel, p_set, p_follow);
}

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

int fake_store_follow_count(void)
{
    return s_follows;
}
