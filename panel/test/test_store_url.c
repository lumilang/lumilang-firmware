/* @req PLG-1
 * @req PLG-5
 *
 * What a panel will and will not follow.
 *
 * Following a set is the whole of "install a plugin" on this device, so the
 * url is the whole of the new surface. These are the awkward cases, asked of
 * the real code with cc, in a millisecond, with no board:
 *
 *     cc -Wall -Wextra -Werror -o test_store_url test_store_url.c \
 *        ../main/store_url.c -I../main
 */
#include <stdio.h>
#include <string.h>

#include "store_url.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static bool allowed(const char *url)
{
    char why[256];
    return store_url_ok(url, why, sizeof(why));
}

static void urls(void)
{
    char why[256];

    ok(allowed(PANEL_STORE_ORIGIN "sets/1cb10bdc/firmware.json"),
       "a channel of this store is followed");

    ok(!store_url_ok(NULL, why, sizeof(why)) && why[0],
       "no url is refused, with a reason");
    ok(!allowed(""), "an empty url is refused");

    ok(!allowed("http://OWNER.github.io/lumilang/q3wnp/"
                "sets/1cb10bdc/firmware.json"),
       "http is refused: a manifest anyone on the path can rewrite is an "
       "image anyone on the path can choose, and there is no signature yet");

    ok(!allowed("https://example.invalid/firmware.json"),
       "a channel somewhere else is refused - a panel a console line can "
       "point anywhere can be pointed at somebody else's build");

    ok(!allowed("https://OWNER.github.io/lumilang/q3wnp/"
                "../../elsewhere/firmware.json"),
       "a relative segment that climbs out of the origin is refused");
    ok(!allowed("https://OWNER.github.io/lumilang/q3wnp/"
                "sets/../../x/firmware.json"),
       "and so is one buried in the middle of the path");

    /* A url longer than the panel stores would be truncated on the way into
     * NVS, and a truncated manifest url is a panel that silently stops
     * updating - which is the failure OTA-3 is least able to notice. */
    char big[300];
    memset(big, 'a', sizeof(big));
    memcpy(big, PANEL_STORE_ORIGIN, strlen(PANEL_STORE_ORIGIN));
    big[sizeof(big) - 1] = '\0';
    ok(!allowed(big), "a url too long to store is refused rather than cut");

    ok(store_url_ok(PANEL_STORE_ORIGIN "sets/abc/firmware.json",
                    why, sizeof(why)) && why[0] == '\0',
       "an accepted url leaves no complaint behind");
}

static void sets(void)
{
    char id[32];

    ok(store_url_set_id("0.1.0+1cb10bdc", id, sizeof(id))
       && !strcmp(id, "1cb10bdc"),
       "the set identifier comes out of the version string (PLG-5), so a "
       "panel already knows what it is running");
    ok(!store_url_set_id("a1b2c3d", id, sizeof(id)) && id[0] == '\0',
       "a firmware that was not composed has no set, and says so rather than "
       "inventing one - which is this application today");
    ok(!store_url_set_id("0.1.0+", id, sizeof(id)),
       "a trailing plus with nothing after it is not a set identifier");
    ok(!store_url_set_id(NULL, id, sizeof(id)), "and neither is nothing");
}

static void apps(void)
{
    ok(store_app_ok("panel", "panel"), "a panel image on a panel");
    ok(!store_app_ok("plugin-host", "panel"),
       "a plugin-host image is refused on a panel: following a channel must "
       "not mean becoming a different application");
    ok(!store_app_ok("panel", "plugin-host"), "and the same in reverse");
    ok(store_app_ok(NULL, "panel"),
       "a manifest that names no application is accepted - that is every "
       "manifest published before the field existed, and refusing them would "
       "stop the fleet updating at all");
    ok(store_app_ok("", "panel"), "an empty one is the same case");
    ok(store_app_ok("panel", NULL),
       "nothing to compare against is not a reason to refuse");
}

static void targets(void)
{
    ok(store_target_ok("esp32c3", "esp32c3"), "an image built for this chip");
    ok(!store_target_ok("esp32s3", "esp32c3"),
       "an image built for a different chip is refused: esp_https_ota only "
       "checks image format, not chip identity, and the bootloader's own "
       "header check catches the mismatch only after it has been downloaded "
       "and written - refusing it here means it is never downloaded at all");
    ok(!store_target_ok("esp32c3", "esp32s3"), "and the same in reverse");
    ok(store_target_ok(NULL, "esp32c3"),
       "a manifest that names no target is accepted - that is every "
       "manifest published before the field existed, and refusing them "
       "would stop the fleet updating at all");
    ok(store_target_ok("", "esp32c3"), "an empty one is the same case");
    ok(store_target_ok("esp32c3", NULL),
       "nothing to compare against is not a reason to refuse");
}

int main(void)
{
    urls();
    sets();
    apps();
    targets();
    printf("panel store urls: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
