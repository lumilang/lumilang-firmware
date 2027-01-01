/* @req PLG-1
 * @req PLG-5
 * @req OTA-5
 * @req OTA-2
 * @req OTA-13
 * @req OTA-1
 * @req OTA-18
 * @req OTA-3
 *
 * What a panel will and will not follow.
 *
 * Following a set is the whole of "install a plugin" on this device, so the
 * url is the whole of the new surface. These are the awkward cases, asked of
 * the real code with cc, in a millisecond, with no board:
 *
 *     cc -Wall -Wextra -Werror -DPANEL_UPDATE_CHANNEL=1 -o test_store_url test_store_url.c \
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

    ok(!allowed("http://origin.example.invalid/q3wnp/"
                "sets/1cb10bdc/firmware.json"),
       "http is refused: a manifest anyone on the path can rewrite is an "
       "image anyone on the path can choose");

    ok(!allowed("https://example.invalid/firmware.json"),
       "a channel somewhere else is refused - a panel a console line can "
       "point anywhere can be pointed at somebody else's build");

    ok(!allowed("https://origin.example.invalid/q3wnp/"
                "../../elsewhere/firmware.json"),
       "a relative segment that climbs out of the origin is refused");
    ok(!allowed("https://origin.example.invalid/q3wnp/"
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

    /* OTA-5 appends the build after a dot. The set is still the set: the
     * store keys its channels on it, and mkstore.py files the image under it,
     * so a parser that returned "7c0eacd6.4dfa0c7" here would put every
     * CI-published panel in a store with no channel for it. */
    ok(store_url_set_id("0.1.1+7c0eacd6.4dfa0c7", id, sizeof(id))
       && !strcmp(id, "7c0eacd6"),
       "with a build attached the set is the part before the dot");
    ok(store_url_set_id("0.1.1+7c0eacd6.dev", id, sizeof(id))
       && !strcmp(id, "7c0eacd6"),
       "and the same for a hand build");
    ok(!store_url_set_id("0.1.1+.dev", id, sizeof(id)) && id[0] == '\0',
       "a build with no set in front of it is not a set");
}

static void builds(void)
{
    char b[16];

    ok(store_url_build("0.1.1+7c0eacd6.4dfa0c7", b, sizeof(b))
       && !strcmp(b, "4dfa0c7"),
       "the build is what follows the dot - the commit CI composed it from");
    ok(store_url_build("0.1.1+7c0eacd6.dev", b, sizeof(b)) && !strcmp(b, "dev"),
       "or dev, for anything composed without one");
    ok(!store_url_build("0.1.0+1cb10bdc", b, sizeof(b)) && b[0] == '\0',
       "the older form has no build, and says so rather than inventing one");
    ok(!store_url_build("0.1.1+7c0eacd6.", b, sizeof(b)),
       "a trailing dot with nothing after it is not a build");
    ok(!store_url_build("4dfa0c7", b, sizeof(b)), "no set, no build");
    ok(!store_url_build(NULL, b, sizeof(b)), "and neither is nothing");

    /* The rule the hold rests on: dev holds, a CI build follows, the older
     * form follows (it is what every image before OTA-5 says about itself),
     * and dev is the whole word. */
    ok(store_url_dev_build("0.1.1+7c0eacd6.dev"), "a hand build holds");
    ok(store_url_dev_build("0.1.0+uncomposed.dev"),
       "a bare idf.py build is a hand build too");
    ok(!store_url_dev_build("0.1.1+7c0eacd6.4dfa0c7"),
       "a CI-published image never holds by itself");
    ok(!store_url_dev_build("0.1.0+1cb10bdc"),
       "an image from before the build was stamped follows, as it always did");
    ok(!store_url_dev_build("0.1.1+7c0eacd6.devel"), "dev is the whole word");
    ok(!store_url_dev_build(NULL), "nothing is not a hand build");

    /* esp_app_desc_t.version is 32 bytes including the NUL. The longest form
     * the composer produces is base + '+' + eight hex + '.' + seven hex, and
     * plugc.py refuses one that does not fit; this is the same arithmetic
     * on the string a panel actually compares. */
    ok(strlen("10.10.10+7c0eacd6.4dfa0c7") <= 31,
       "the longest version the composer stamps fits the descriptor");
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

static void tables(void)
{
    ok(store_table_ok(NULL, NULL, NULL), "a board without a loader slot takes the chip's manifest");
    ok(!store_table_ok(NULL, "esp32s3", "chain-4mb"),
       "a chain-load board refuses the chip's manifest: its image is for another flash layout");
    ok(!store_table_ok("chain-4mb", NULL, "chain-4mb"), "and one naming its table but no chip");
    ok(store_table_ok("chain-4mb", "esp32c3", "chain-4mb"), "and takes one naming both");
    ok(!store_table_ok("chain-4mb", "esp32c3", NULL), "a board without a loader slot refuses a chain-load manifest");
    ok(!store_table_ok("chain-4mb", "esp32", NULL), "a classic ESP32 still on the single factory slot does too: its move is a USB flash");
    ok(store_table_ok("esp32p4", "esp32p4", "esp32p4"), "a P4 on its own table takes the manifest naming it");
    ok(!store_table_ok(NULL, "esp32p4", "esp32p4"), "and refuses one naming none: that image is for the 3 MB slots");
    ok(!store_table_ok("esp32p4", "esp32p4", NULL), "a P4 still on partitions.csv refuses the 6 MB image before any download");
    ok(!store_table_ok("esp32p4", "esp32p4", "chain-4mb") && !store_table_ok("chain-4mb", "esp32p4", "esp32p4"),
       "one table's manifest is not another's");
    ok(store_table_ok(NULL, "esp32s3", NULL), "an S3, whose manifests name no table, is not asked for one");
}

static void versions(void)
{
    ok(store_version_older("0.1.1+aa.bb", "0.1.2+aa.bb"), "a lower patch is older");
    ok(store_version_older("0.9.9+x.y", "1.0.0+x.y"), "the major decides first");
    ok(store_version_older("0.1+x.y", "0.1.2+x.y"), "a shorter equal prefix is older");
    ok(!store_version_older("0.1.2+x.dev", "0.1.2+y.abc1234"),
       "the same base is not older: sets and builds carry no order");
    ok(!store_version_older("0.1.10+x.y", "0.1.9+x.y"), "numbers, not strings");
    ok(!store_version_older("0.2.0+x.y", "0.1.9+x.y"), "newer is not older");
    ok(!store_version_older("0.1.2.1+x.y", "0.1.2+x.y"), "a longer base is newer");
    ok(!store_version_older("abc1234", "0.1.2+x.y"), "no base is no order");
    ok(!store_version_older("0.1.2+x.y", "v1"), "nor on the running side");
    ok(!store_version_older(NULL, "0.1.2"), "nothing is not older");
}

/* The floor against replay: a signed image built before the newest this panel ran or kept is refused. @req OTA-2 */
static void build_numbers(void)
{
    ok(store_build_number_ok(6612, 6611, 6611), "a later build installs");
    ok(store_build_number_ok(6611, 6611, 6611), "the same build installs: one run publishes every set and chip");
    ok(!store_build_number_ok(6600, 6611, 0), "an older signed build is refused below the running one");
    ok(!store_build_number_ok(6600, 0, 6611), "and below the kept floor when the running image has no number");
    ok(!store_build_number_ok(6611, 6000, 6612), "the kept floor holds after a rollback or a hand flash");
    ok(!store_build_number_ok(0, 6611, 0), "an image with no number is older than any numbered one");
    ok(store_build_number_ok(0, 0, 0), "a panel that never ran a numbered image takes one without");
    ok(store_build_number_ok(4000000000u, 6611, 6611), "the number is unsigned");
}

static void keys(void)
{
    const char *d[] = {"aaaa", "bbbb"}, *u[] = {"rel.bin", "dev.bin"};
    ok(!strcmp(store_pick_url("bbbb", 2, d, u, "rel.bin"), "dev.bin"),
       "a dev board gets the dev image");
    ok(!strcmp(store_pick_url("aaaa", 2, d, u, "rel.bin"), "rel.bin"),
       "a release board gets the release image");
    ok(store_pick_url("cccc", 2, d, u, "rel.bin") == NULL,
       "a board whose key the manifest does not name gets nothing");
    ok(!strcmp(store_pick_url(NULL, 2, d, u, "rel.bin"), "rel.bin"),
       "a board that checks no key takes url");
    ok(!strcmp(store_pick_url("bbbb", 0, d, u, "rel.bin"), "rel.bin"),
       "a manifest naming no keys is url, as before");
}

/* Where a chain loader may fetch an image from. @req OTA-13 */
static void fw_urls(void)
{
    char why[256];
    ok(store_fw_url_ok(PANEL_FW_ORIGIN "firmware/panel-esp32c3.bin", why, sizeof(why)) && !why[0], "fw: the firmware site");
    ok(store_fw_url_ok(PANEL_STORE_ORIGIN "c/abc/panel.bin", why, sizeof(why)), "fw: the store");
    ok(!store_fw_url_ok("https://evil.example/panel.bin", why, sizeof(why)) && why[0], "fw: elsewhere refused, with a reason");
    ok(!store_fw_url_ok("http://origin.example.invalid/cvsfl/x.bin", why, sizeof(why)), "fw: plaintext refused");
    ok(!store_fw_url_ok(PANEL_FW_ORIGIN "../../x.bin", why, sizeof(why)), "fw: .. refused");
    ok(!store_fw_url_ok("", why, sizeof(why)), "fw: empty refused");
}

/* The host a check resolves before it asks, so an offline panel logs one line, not esp-tls's four. @req OTA-3 */
static void hosts(void)
{
    char host[16];
    ok(store_url_host("https://pages.example:8443/f.json", host, sizeof host) && !strcmp(host, "pages.example")
           && store_url_host("http://10.0.2.2/f", host, sizeof host) && !strcmp(host, "10.0.2.2"),
       "host: the name or address alone, without port or path");
    ok(!store_url_host("https://a-host-name-too-long.example/f", host, sizeof host) && !store_url_host("firmware/f.json", host, sizeof host)
           && !store_url_host("https:///f.json", host, sizeof host) && !store_url_host("ftp://host/f", host, sizeof host),
       "host: one that does not fit, none, or another scheme is false");
}

/* What a log line says of a link. @req SEC-70 */
static void shown(void)
{
    static const struct { const char *url, *said; } cases[] = {
        {"https://pages.example:8443/a/channel/panel.json", "pages.example:8443/.../panel.json"},
        {"http://10.0.2.2:8123/api/b7f3c1/manifest.json", "10.0.2.2:8123/.../manifest.json"},
        {"https://pages.example/a/panel.bin?part=a/b#c", "pages.example/.../panel.bin"},
        {"https://pages.example", "pages.example/.../"},
        {"https://pages.example?a=b/c", "pages.example/.../"},
        {"", "/.../"},
    };
    char out[STORE_URL_SHOWN];
    for (size_t at = 0; at < sizeof cases / sizeof *cases; at++) {
        ok(!strcmp(store_url_shown(cases[at].url, out), cases[at].said), cases[at].said);
    }
    char longer[STORE_URL_SHOWN + 20] = "https://";
    memset(longer + 8, 'a', sizeof longer - 9);
    ok(strlen(store_url_shown(longer, out)) == sizeof out - 1, "shown: cut to the room there is");
}

#if PANEL_UPDATE_CHANNEL
/* The channel a Settings choice stores, and the manifest it names. @req OTA-18 */
static void channel_words(void)
{
    store_channel_t channel = STORE_CHANNEL_DEV;

    ok(store_channel_parse("stable", &channel) && channel == STORE_CHANNEL_STABLE, "channel: stable parses");
    ok(store_channel_parse("dev", &channel) && channel == STORE_CHANNEL_DEV, "channel: dev parses");
    ok(!store_channel_parse("Dev", &channel) && !store_channel_parse("beta", &channel) && !store_channel_parse("", &channel)
           && !store_channel_parse("dev ", &channel) && !store_channel_parse(NULL, &channel),
       "channel: only the two names, spelled as stored");
    ok(!strcmp(store_channel_name(STORE_CHANNEL_STABLE), "stable") && !strcmp(store_channel_name(STORE_CHANNEL_DEV), "dev"),
       "channel: the names the NVS holds");

    ok(store_channel_remote_word("stable") && store_channel_remote_word("STABLE") && store_channel_remote_word("Stable"),
       "remote: FOLLOW takes stable in any case");
    ok(!store_channel_remote_word("dev") && !store_channel_remote_word("DEV") && !store_channel_remote_word("")
           && !store_channel_remote_word("stable x") && !store_channel_remote_word(NULL),
       "remote: FOLLOW never takes dev, nor anything else");
}

static void channel_urls(void)
{
    char out[256], why[256];

    ok(store_channel_url(STORE_CHANNEL_DEV, NULL, out, sizeof(out)) && !strcmp(out, PANEL_DEV_MANIFEST),
       "url: dev is the one fixed manifest, with no set needed");
    ok(store_channel_url(STORE_CHANNEL_STABLE, "1cb10bdc", out, sizeof(out))
           && !strcmp(out, PANEL_STORE_ORIGIN "sets/1cb10bdc/stable/firmware.json") && store_url_ok(out, why, sizeof(why)),
       "url: stable is the store's manifest for the running set, and passes the store's pin");
#ifndef ESP_PLATFORM
    ok(!strcmp(PANEL_DEV_MANIFEST, "https://origin.example.invalid/cvsfl/firmware/firmware.json")
           && !allowed(PANEL_DEV_MANIFEST),
       "url: dev is Pages' manifest, and the store's pin still refuses a pinned address there");
#endif
    ok(!store_channel_url(STORE_CHANNEL_STABLE, NULL, out, sizeof(out)) && !store_channel_url(STORE_CHANNEL_STABLE, "", out, sizeof(out)),
       "url: stable with no set names nothing");
    ok(!store_channel_url(STORE_CHANNEL_STABLE, "a/../b", out, sizeof(out)) && !store_channel_url(STORE_CHANNEL_STABLE, "ab..", out, sizeof(out))
           && !store_channel_url(STORE_CHANNEL_STABLE, "Ab", out, sizeof(out)) && !store_channel_url(STORE_CHANNEL_STABLE, "a b", out, sizeof(out))
           && !store_channel_url(STORE_CHANNEL_STABLE, "a?x=1", out, sizeof(out)),
       "url: a set id that is not letters, digits, - and _ cannot steer the address");
    ok(!store_channel_url(STORE_CHANNEL_DEV, NULL, out, 20) && !store_channel_url(STORE_CHANNEL_STABLE, "1cb10bdc", out, 20),
       "url: one that does not fit is refused, never cut");
}

static void channel_order(void)
{
    char out[256];

    /* The order the panel reads them in: the pin, else the stored channel, else the caller's default. */
    snprintf(out, sizeof(out), "%s", PANEL_STORE_ORIGIN "sets/pinned/firmware.json");
    ok(store_channel_manifest(out, sizeof(out), "dev", "1cb10bdc") && !strcmp(out, PANEL_STORE_ORIGIN "sets/pinned/firmware.json"),
       "order: a pinned ota/url wins over the stored channel");
    out[0] = '\0';
    ok(store_channel_manifest(out, sizeof(out), "dev", "1cb10bdc") && !strcmp(out, PANEL_DEV_MANIFEST), "order: no pin, channel dev");
    out[0] = '\0';
    ok(store_channel_manifest(out, sizeof(out), "stable", "1cb10bdc") && strstr(out, "/stable/"), "order: no pin, channel stable");
    out[0] = '\0';
    ok(!store_channel_manifest(out, sizeof(out), "", "1cb10bdc") && !out[0], "order: no pin and no channel is the default, out left empty");
    ok(!store_channel_manifest(out, sizeof(out), "beta", "1cb10bdc") && !store_channel_manifest(out, sizeof(out), "https://x/", "1cb10bdc")
           && !out[0], "order: a stored word that is no channel, an address among them, is the default");
    ok(!store_channel_manifest(out, sizeof(out), "stable", NULL) && !out[0], "order: stable with no set is the default, not a broken address");
}
#endif

int main(void)
{
    fw_urls();
    hosts();
    shown();
    urls();
    sets();
    builds();
    apps();
    targets();
    tables();
    build_numbers();
    versions();
    keys();
#if PANEL_UPDATE_CHANNEL
    channel_words();
    channel_urls();
    channel_order();
#endif
    printf("panel store urls: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
