/* @req PLG-1
 * @req PLG-5
 * @req OTA-3
 * @req OTA-5
 *
 * The three decisions behind following a store channel, with nothing else in
 * them. See store_url.h for why they are separated out.
 */
#include "store_url.h"

#include <stdio.h>
#include <string.h>

bool store_url_ok(const char *url, char *why, size_t whyn)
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
    /* A channel's scheme must match the store's own.
     *
     * In the field that means https, because the origin compiled into a
     * shipped image is https - a manifest fetched in the clear can be
     * rewritten by anyone on the path, and there is no image signature yet to
     * catch what that would install (OTA-2). The rule is written against the
     * origin rather than against the literal "https" so that an image composed
     * against a mock origin on the bench can follow it, and so that doing so
     * requires building a different image rather than relaxing a check. An
     * image built for the field refuses http exactly as before. */
    if (strncmp(PANEL_STORE_ORIGIN, "https://", 8) == 0 &&
        strncmp(url, "https://", 8) != 0) {
        snprintf(why, whyn, "a channel must be https. A manifest fetched in "
                 "the clear can be rewritten by anyone on the path, and there "
                 "is no image signature yet to catch what that would install "
                 "(OTA-2).");
        return false;
    }
    if (strstr(url, "..")) {
        /* Checked before the prefix rather than after it: a prefix test that a
         * relative segment can climb out of is not a test. */
        snprintf(why, whyn, "a channel url may not contain '..' - a relative "
                 "segment can walk out of the origin this checks for.");
        return false;
    }
    if (strncmp(url, PANEL_STORE_ORIGIN, strlen(PANEL_STORE_ORIGIN)) != 0) {
        snprintf(why, whyn, "that is not a channel of this store. A panel that "
                 "a line on a console can point anywhere is a panel that can "
                 "be pointed at somebody else's build. This one follows "
                 "%s...", PANEL_STORE_ORIGIN);
        return false;
    }
    return true;
}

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
