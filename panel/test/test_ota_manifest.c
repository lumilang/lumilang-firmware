/* @req OTA-17 @req OTA-18 @req PLG-133
 *
 * Which image a chip takes from the dev manifest: a two-chip manifest, and one of today's shape; whether a channel's
 * manifest holds an image for this panel's own key, the question a switch asks before it stores the channel; and the
 * manifests read as before json_stream replaced cJSON: refused when malformed, cut short or cut at the panel's read,
 * the signature line after the JSON ignored, a member named twice read once, an `images` object naming no image.
 *
 *     bash plugin/test/host_tests.sh cc
 */
#include <stdio.h>
#include <string.h>

#include "ota_manifest.h"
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

/* The url the chip would fetch, "none" when the manifest offers it nothing, "refused" when it is not read at all;
 * `target` is what the log would name. */
static const char *url_for(const char *text, const char *chip, char *target_copy)
{
    static char url[64];
    ota_manifest_t *manifest = ota_manifest_read(text, strlen(text), chip);
    const char *found = manifest && manifest->offered ? manifest->url : NULL;
    snprintf(url, sizeof url, "%s", !manifest ? "refused" : found ? found : "none");
    snprintf(target_copy, 32, "%s", manifest && manifest->target ? manifest->target : "-");
    ota_manifest_close(manifest);
    return url;
}

#define TWO_CHIPS "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\"," \
                  "\"chips\":{\"esp32p4\":{\"version\":\"0.1.3+cc.bb\",\"url\":\"p4.bin\"}}}"
#define ESP32P4_REVISIONS "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\",\"chips\":{" \
                     "\"esp32p4\":{\"version\":\"0.1.3+cc.bb\",\"url\":\"p4.bin\"},\"esp32p4-rev3\":{\"version\":\"0.1.3+cc.bb\",\"url\":\"p4r3.bin\"}}}"
#define TODAY "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\"}"
#define NO_TARGET "{\"version\":\"0.0.9\",\"url\":\"old.bin\"}"
/* @req HW-274: the dev manifest with an experimental image beside the proven one. */
#define WITH_EXPERIMENTAL "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\"," \
                          "\"chips\":{\"esp32s3-exp\":{\"version\":\"0.1.3+ee.bb\",\"url\":\"s3-exp.bin\"}}}"

/* The stranding guard: a switch is stored only when this panel's key has an image in the channel's manifest. */
static const char *image_for_key(const char *text, const char *chip, const char *key)
{
    static char url[64];
    ota_manifest_t *manifest = ota_manifest_read(text, strlen(text), chip);
    const char *picked = manifest && manifest->offered
                             ? store_pick_url(key, manifest->image_count, manifest->digests, manifest->urls, "fallback.bin")
                             : NULL;
    snprintf(url, sizeof url, "%s", picked ? picked : "none");
    ota_manifest_close(manifest);
    return url;
}

#define TWINS "{\"version\":\"0.1.3+aa.bb\",\"url\":\"rel.bin\",\"target\":\"esp32s3\",\"images\":[" \
              "{\"key\":\"release\",\"digest\":\"aaaa\",\"url\":\"rel.bin\"},{\"key\":\"dev\",\"digest\":\"bbbb\",\"url\":\"dev.bin\"}]}"
#define DEV_TWIN_ONLY "{\"version\":\"0.1.3+aa.bb\",\"url\":\"dev.bin\",\"target\":\"esp32s3\",\"images\":[" \
                      "{\"key\":\"dev\",\"digest\":\"bbbb\",\"url\":\"dev.bin\"}]}"
/* What mksite writes with the key set: one JSON line, then the signature line (OTA-2). */
#define SIGNED TODAY "\nsig 0123456789abcdef\n"

static void chip_and_key(void)
{
    char target[32];
    ok(!strcmp(image_for_key(TWINS, "esp32s3", "aaaa"), "rel.bin"), "a release panel takes the release twin of a channel");
    ok(!strcmp(image_for_key(TWINS, "esp32s3", "bbbb"), "dev.bin"), "a dev-key panel takes the dev twin of the same channel");
    ok(!strcmp(image_for_key(DEV_TWIN_ONLY, "esp32s3", "aaaa"), "none"),
       "a channel naming only the other key's twin offers a release panel nothing, so a switch to it is not stored");
    ok(!strcmp(image_for_key(TWINS, "esp32c3", "aaaa"), "none"), "nor does a channel with no image for this chip");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32p4", target), "p4.bin") && !strcmp(target, "esp32p4"), "the p4 takes its own entry");
    /* @req HW-208 */
    ok(!strcmp(url_for(ESP32P4_REVISIONS, "esp32p4-rev3", target), "p4r3.bin") && !strcmp(url_for(ESP32P4_REVISIONS, "esp32p4", target), "p4.bin"),
       "a rev 3 P4 takes the rev 3 entry, a rev 1 P4 its own");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32p4-rev3", target), "none"), "a rev 3 P4 never takes the rev 1 image");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32s3", target), "s3.bin") && !strcmp(target, "esp32s3"), "the s3 takes the top-level image");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32c3", target), "none") && !strcmp(target, "esp32s3"), "a chip with no entry gets nothing");
    ok(!strcmp(url_for(TODAY, "esp32s3", target), "s3.bin"), "today's manifest still serves the s3");
    ok(!strcmp(url_for(WITH_EXPERIMENTAL, "esp32s3-exp", target), "s3-exp.bin") && !strcmp(target, "esp32s3-exp"),
       "an experimental image takes the experimental entry");
    ok(!strcmp(url_for(WITH_EXPERIMENTAL, "esp32s3", target), "s3.bin"), "and a proven image of the same chip keeps its own");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32s3-exp", target), "none") && !strcmp(target, "esp32s3"),
       "an experimental image never takes its chip's proven image when no experimental one is published");
    ok(!strcmp(url_for(TODAY, "esp32p4", target), "none") && !strcmp(target, "esp32s3"), "today's manifest offers the p4 nothing");
    ok(!strcmp(url_for(NO_TARGET, "esp32p4", target), "old.bin") && !strcmp(target, "-"), "a manifest naming no chip is let through");
    ok(!strcmp(url_for(TWO_CHIPS, NULL, target), "s3.bin"), "no chip to compare is not a reason to refuse");
    ok(!strcmp(url_for("{\"chips\":[],\"url\":\"x.bin\"}", "esp32p4", target), "x.bin"), "a chips value that is no object is ignored");
    ok(!strcmp(url_for("{\"chips\":{\"esp32p4\":\"p4.bin\"},\"url\":\"x.bin\"}", "esp32p4", target), "x.bin"),
       "nor is a chip entry that is no object");
    ok(!strcmp(url_for("{\"chips\":{\"esp32p4\":{}},\"url\":\"x.bin\"}", "esp32p4", target), "none")
       && !strcmp(target, "esp32p4"), "an empty chip entry is the chip's, and offers no url");
}

/* Each way a body fails to be a manifest is refused before anything in it is used. */
static void refusals(void)
{
    char target[32];
    ok(!strcmp(url_for("", "esp32s3", target), "refused"), "an empty body is refused");
    ok(!strcmp(url_for("<html>404</html>", "esp32s3", target), "refused"), "a page that is not JSON is refused");
    ok(!strcmp(url_for("{\"url\":\"s3.bin\",}", "esp32s3", target), "refused"), "a trailing comma is refused");
    ok(!strcmp(url_for("{\"url\":\"s3\\q.bin\"}", "esp32s3", target), "refused"), "a bad escape is refused");
    ok(!strcmp(url_for("\"s3.bin\"", "esp32s3", target), "refused"), "a bare string is refused");
    int every_prefix_refused = 1;
    for (size_t cut = 0; cut < strlen(TWO_CHIPS); cut++) {
        char prefix[sizeof TWO_CHIPS];
        memcpy(prefix, TWO_CHIPS, cut);
        prefix[cut] = '\0';
        every_prefix_refused &= !strcmp(url_for(prefix, "esp32p4", target), "refused");
    }
    ok(every_prefix_refused, "a manifest cut short at any byte is refused, as one cut at the panel's 2047-byte read is");
    char deep[64], deeper[64];
    snprintf(deep, sizeof deep, "{\"a\":%.15s%.15s,\"url\":\"s3.bin\"}", "[[[[[[[[[[[[[[[", "]]]]]]]]]]]]]]]");
    snprintf(deeper, sizeof deeper, "{\"a\":%.16s%.16s,\"url\":\"s3.bin\"}", "[[[[[[[[[[[[[[[[", "]]]]]]]]]]]]]]]]");
    ok(!strcmp(url_for(deep, "esp32s3", target), "s3.bin"), "16 nested levels are read");
    ok(!strcmp(url_for(deeper, "esp32s3", target), "refused"), "and 17 are refused");
    ok(!strcmp(url_for(SIGNED, "esp32s3", target), "s3.bin"), "a panel that holds no key reads past nothing after the JSON");
    static const char with_zero[] = "{\"url\":\"s3\0.bin\"}";
    ota_manifest_t *cut = ota_manifest_read(with_zero, sizeof with_zero - 1, "esp32s3");
    ok(cut == NULL, "the body is read to its NUL, so a NUL inside a string leaves the manifest unfinished");
    ota_manifest_close(cut);
    ota_manifest_t *manifest = ota_manifest_read(TODAY, 12, "esp32s3");
    ok(manifest == NULL, "and no further than the length it is given");
    ota_manifest_close(manifest);
}

/* What cJSON_GetObjectItem() found, json_pick finds: the first of a member named twice, and every type checked. */
static void members(void)
{
    char target[32];
    ok(!strcmp(url_for("{\"url\":\"a.bin\",\"url\":\"b.bin\"}", "esp32s3", target), "a.bin"), "a url named twice is its first");
    ok(!strcmp(url_for("{\"url\":7,\"url\":\"b.bin\"}", "esp32s3", target), "none"), "a first url that is no string is none");
    ok(!strcmp(url_for("{\"chips\":{\"esp32p4\":{\"url\":\"a.bin\"},\"esp32p4\":{\"url\":\"b.bin\"}}}", "esp32p4", target),
               "a.bin"), "a chip named twice is its first entry");
    ok(!strcmp(url_for("{\"chips\":{},\"chips\":{\"esp32p4\":{\"url\":\"b.bin\"}},\"url\":\"x.bin\"}", "esp32p4", target),
               "x.bin"), "a second chips object is not read");
    ok(!strcmp(url_for("{\"target\":\"esp32p4\",\"target\":\"esp32s3\",\"url\":\"x.bin\"}", "esp32p4", target), "x.bin"),
       "a target named twice is its first");
    ok(!strcmp(url_for("{\"URL\":\"x.bin\"}", "esp32s3", target), "none"), "a member's name is matched by case");
    ota_manifest_t *manifest = ota_manifest_read("{\"app\":\"panel\",\"table\":\"chain-4mb\",\"version\":1}", 64, "esp32s3");
    ok(manifest && !strcmp(manifest->app, "panel") && !strcmp(manifest->table, "chain-4mb") && !manifest->version,
       "app and table are read, a version that is no string is none");
    ota_manifest_close(manifest);
}

static void images(void)
{
    ok(!strcmp(image_for_key("{\"images\":[\"x\",{\"digest\":\"aaaa\",\"url\":\"a.bin\"}]}", NULL, "aaaa"), "a.bin"),
       "an entry that is no object is skipped");
    ok(!strcmp(image_for_key("{\"images\":[{},{},{},{},{\"digest\":\"aaaa\",\"url\":\"a.bin\"}]}", NULL, "aaaa"), "none"),
       "only the first four entries are read");
    ok(!strcmp(image_for_key("{\"images\":[{\"digest\":\"aaaa\",\"digest\":\"bbbb\",\"url\":\"a.bin\"}]}", NULL, "bbbb"),
               "none"), "an entry's digest named twice is its first");
    ok(!strcmp(image_for_key("{\"images\":{\"r\":{\"digest\":\"aaaa\",\"url\":\"a.bin\"}}}", NULL, "aaaa"), "none"),
       "an images object names no image to a keyed panel");
    ok(!strcmp(image_for_key("{\"images\":{\"r\":{\"digest\":\"aaaa\",\"url\":\"a.bin\"}}}", NULL, NULL), "fallback.bin"),
       "and leaves a panel with no key the manifest's url");
    ok(!strcmp(image_for_key("{\"images\":\"x\"}", NULL, "aaaa"), "fallback.bin"), "an images string names nothing");
    ok(!strcmp(image_for_key("{\"images\":[{\"digest\":\"aaaa\",\"url\":\"a.bin\"}],\"images\":[]}", NULL, "aaaa"), "a.bin"),
       "a second images array is not read");
}

int main(void)
{
    chip_and_key();
    refusals();
    members();
    images();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
