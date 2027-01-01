/* @req PLG-1
 * @req PLG-5
 * @req OTA-3
 * @req OTA-5
 * @req OTA-2
 * @req OTA-13
 * @req OTA-18
 *
 * The three decisions behind following a store channel, with nothing else in
 * them. See store_url.h for why they are separated out.
 */
#include "store_url.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Present, short enough to store, https when `origin` is, and no "..". */
static bool url_basics(const char *url, const char *origin, char *why, size_t whyn)
{
    if (why && whyn) {
        why[0] = '\0';
    }
    if (!url || !*url) {
        snprintf(why, whyn, "no url. `follow <url>` takes the channel of a "
                 "set from the store; `follow default` goes back to the "
                 "compiled-in one.");
        return false;
    }
    size_t len = strlen(url);
    if (len >= 240) {
        snprintf(why, whyn, "that url is %u characters and the panel stores "
                 "240. A truncated manifest url is a panel that stops "
                 "updating, quietly.", (unsigned) len);
        return false;
    }
    /* Against the origin, not the literal "https", so a bench origin needs a different image, not a relaxed check. */
    if (strncmp(origin, "https://", 8) == 0 && strncmp(url, "https://", 8) != 0) {
        snprintf(why, whyn, "a channel must be https. A manifest fetched in "
                 "the clear can be rewritten by anyone on the path.");
        return false;
    }
    if (strstr(url, "..")) {
        /* Checked before the prefix rather than after it: a prefix test that a
         * relative segment can climb out of is not a test. */
        snprintf(why, whyn, "a channel url may not contain '..' - a relative "
                 "segment can walk out of the origin this checks for.");
        return false;
    }
    return true;
}

static bool under(const char *url, const char *origin)
{
    return strncmp(url, origin, strlen(origin)) == 0;
}

bool store_url_host(const char *url, char *out, size_t out_size)
{
    size_t scheme = !strncmp(url, "https://", 8) ? 8 : !strncmp(url, "http://", 7) ? 7 : 0;
    const char *host = url + scheme;
    size_t length = scheme ? strcspn(host, ":/?#") : 0;
    if (!length || length >= out_size) return false;
    memcpy(out, host, length);
    out[length] = '\0';
    return true;
}

const char *store_url_shown(const char *url, char out[STORE_URL_SHOWN])
{
    const char *scheme = strstr(url, "://");
    const char *server = scheme ? scheme + 3 : url;
    size_t length = strcspn(server, "/?#");
    const char *end = server + strcspn(server, "?#"), *file = end;
    while (file > server + length && file[-1] != '/') file--;
    snprintf(out, STORE_URL_SHOWN, "%.*s/.../%.*s", (int) length, server, (int) (end - file), file);
    return out;
}

bool store_url_ok(const char *url, char *why, size_t whyn)
{
    if (!url_basics(url, PANEL_STORE_ORIGIN, why, whyn)) {
        return false;
    }
    if (!under(url, PANEL_STORE_ORIGIN)) {
        snprintf(why, whyn, "that is not a channel of this store. A panel that "
                 "a line on a console can point anywhere is a panel that can "
                 "be pointed at somebody else's build. This one follows "
                 "%s...", PANEL_STORE_ORIGIN);
        return false;
    }
    return true;
}

bool store_fw_url_ok(const char *url, char *why, size_t whyn)
{
    if (!url_basics(url, PANEL_FW_ORIGIN, why, whyn)) {
        return false;
    }
    if (!under(url, PANEL_STORE_ORIGIN) && !under(url, PANEL_FW_ORIGIN)) {
        snprintf(why, whyn, "an image comes from %s or %s, nowhere else", PANEL_STORE_ORIGIN, PANEL_FW_ORIGIN);
        return false;
    }
    return true;
}

#if PANEL_UPDATE_CHANNEL
static const char *const CHANNEL_NAME[STORE_CHANNEL_COUNT] = { "stable", "dev" };

const char *store_channel_name(store_channel_t channel)
{
    return CHANNEL_NAME[channel];
}

bool store_channel_parse(const char *name, store_channel_t *channel)
{
    for (int index = 0; name && index < STORE_CHANNEL_COUNT; index++) {
        if (!strcmp(name, CHANNEL_NAME[index])) {
            *channel = (store_channel_t) index;
            return true;
        }
    }
    return false;
}

bool store_channel_remote_word(const char *word)
{
    return word && !strcasecmp(word, CHANNEL_NAME[STORE_CHANNEL_STABLE]);
}

bool store_channel_url(store_channel_t channel, const char *set_id, char *out, size_t out_size)
{
    char why[8];
    int wrote;
    if (channel == STORE_CHANNEL_DEV) {
        wrote = snprintf(out, out_size, "%s", PANEL_DEV_MANIFEST);
    } else if (set_id && *set_id && !set_id[strspn(set_id, "0123456789abcdefghijklmnopqrstuvwxyz-_")]) {
        wrote = snprintf(out, out_size, "%ssets/%s/stable/firmware.json", PANEL_STORE_ORIGIN, set_id);
    } else {
        return false;
    }
    /* The pin again, on what was built: a channel names a manifest of the two origins and no other. */
    return wrote > 0 && (size_t) wrote < out_size && store_fw_url_ok(out, why, sizeof(why));
}

bool store_channel_manifest(char *out, size_t out_size, const char *channel_name, const char *set_id)
{
    store_channel_t channel;
    if (out[0]) {
        return true;
    }
    return store_channel_parse(channel_name, &channel) && store_channel_url(channel, set_id, out, out_size);
}
#endif

bool store_url_set_id(const char *version, char *out, size_t n)
{
    if (out && n) {
        out[0] = '\0';
    }
    if (!version) {
        return false;
    }
    const char *plus = strrchr(version, '+');
    if (!plus || !plus[1] || plus[1] == '.') {
        return false;
    }
    const char *dot = strchr(plus + 1, '.');
    size_t len = dot ? (size_t) (dot - (plus + 1)) : strlen(plus + 1);
    snprintf(out, n, "%.*s", (int) len, plus + 1);
    return true;
}

bool store_url_build(const char *version, char *out, size_t n)
{
    if (out && n) {
        out[0] = '\0';
    }
    if (!version) {
        return false;
    }
    const char *plus = strrchr(version, '+');
    if (!plus) {
        return false;
    }
    const char *dot = strchr(plus + 1, '.');
    if (!dot || !dot[1]) {
        return false;
    }
    snprintf(out, n, "%s", dot + 1);
    return true;
}

bool store_url_dev_build(const char *version)
{
    char build[16];
    return store_url_build(version, build, sizeof(build))
        && strcmp(build, "dev") == 0;
}

bool store_app_ok(const char *manifest_app, const char *running_app)
{
    if (!manifest_app || !*manifest_app) {
        return true;    /* every manifest published before the field existed */
    }
    if (!running_app || !*running_app) {
        return true;    /* nothing to compare against; not a reason to refuse */
    }
    return strcmp(manifest_app, running_app) == 0;
}

bool store_target_ok(const char *manifest_target, const char *running_target)
{
    if (!manifest_target || !*manifest_target) {
        return true;    /* every manifest published before the field existed */
    }
    if (!running_target || !*running_target) {
        return true;    /* nothing to compare against; not a reason to refuse */
    }
    return strcmp(manifest_target, running_target) == 0;
}

bool store_table_ok(const char *manifest_table, const char *manifest_target, const char *running_table)
{
    bool named = manifest_table && *manifest_table;
    if (!running_table || !*running_table) {
        return !named;
    }
    return named && !strcmp(manifest_table, running_table) && manifest_target && *manifest_target;
}

/* One dotted number off the base; false at anything that is not one. */
static bool base_num(const char **p, unsigned long *out)
{
    if (!isdigit((unsigned char) **p)) {
        return false;
    }
    char *end;
    *out = strtoul(*p, &end, 10);
    *p = end;
    return true;
}

static bool base_end(char c)
{
    return c == '\0' || c == '+';
}

bool store_version_older(const char *candidate, const char *running)
{
    if (!candidate || !running) {
        return false;
    }
    const char *a = candidate, *b = running;
    for (;;) {
        unsigned long x, y;
        if (!base_num(&a, &x) || !base_num(&b, &y)) {
            return false;
        }
        if (x != y) {
            return x < y;
        }
        if (*a == '.' && *b == '.') {
            a++;
            b++;
            continue;
        }
        return base_end(*a) && *b == '.';
    }
}

bool store_build_number_ok(uint32_t candidate, uint32_t running, uint32_t kept)
{
    return candidate >= running && candidate >= kept;
}

const char *store_pick_url(const char *mine, int n, const char *const digests[],
                           const char *const urls[], const char *fallback)
{
    if (!mine || !*mine || n <= 0) {
        return fallback;
    }
    for (int index = 0; index < n; index++) {
        if (digests[index] && urls[index] && strcmp(digests[index], mine) == 0) {
            return urls[index];
        }
    }
    return NULL;
}
