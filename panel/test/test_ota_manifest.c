/* @req OTA-17 @req OTA-18
 *
 * Which image a chip takes from the dev manifest: a two-chip manifest, and one of today's shape; and whether a channel's
 * manifest holds an image for this panel's own key, the question a switch asks before it stores the channel.
 *
 *     cc -Wall -Wextra -Werror -o test_ota_manifest test_ota_manifest.c ../main/ota_manifest.c ../main/store_url.c \
 *        "$CJSON/cJSON.c" -I../main -I"$CJSON"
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

/* The url the chip would fetch, "none" when the manifest offers it nothing; `target` is what the log would name. */
static const char *url_for(const char *text, const char *chip, char *target_copy)
{
    static char url[64];
    cJSON *manifest = cJSON_Parse(text);
    const char *target = NULL;
    const cJSON *offer = ota_manifest_offer(manifest, chip, &target);
    const char *found = offer ? cJSON_GetStringValue(cJSON_GetObjectItem(offer, "url")) : NULL;
    snprintf(url, sizeof url, "%s", found ? found : "none");
    snprintf(target_copy, 32, "%s", target ? target : "-");
    cJSON_Delete(manifest);
    return url;
}

#define TWO_CHIPS "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\"," \
                  "\"chips\":{\"esp32p4\":{\"version\":\"0.1.3+cc.bb\",\"url\":\"p4.bin\"}}}"
#define TODAY "{\"version\":\"0.1.3+aa.bb\",\"url\":\"s3.bin\",\"target\":\"esp32s3\"}"
#define NO_TARGET "{\"version\":\"0.0.9\",\"url\":\"old.bin\"}"

/* The stranding guard: a switch is stored only when this panel's key has an image in the channel's manifest. */
static const char *image_for_key(const char *text, const char *chip, const char *key)
{
    static char url[64];
    cJSON *manifest = cJSON_Parse(text);
    const char *target = NULL;
    const cJSON *offer = ota_manifest_offer(manifest, chip, &target);
    const char *digests[4], *urls[4];
    int count = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, cJSON_GetObjectItem(offer, "images")) {
        if (count < 4) {
            digests[count] = cJSON_GetStringValue(cJSON_GetObjectItem(entry, "digest"));
            urls[count++] = cJSON_GetStringValue(cJSON_GetObjectItem(entry, "url"));
        }
    }
    const char *picked = offer ? store_pick_url(key, count, digests, urls, "fallback.bin") : NULL;
    snprintf(url, sizeof url, "%s", picked ? picked : "none");
    cJSON_Delete(manifest);
    return url;
}

#define TWINS "{\"version\":\"0.1.3+aa.bb\",\"url\":\"rel.bin\",\"target\":\"esp32s3\",\"images\":[" \
              "{\"key\":\"release\",\"digest\":\"aaaa\",\"url\":\"rel.bin\"},{\"key\":\"dev\",\"digest\":\"bbbb\",\"url\":\"dev.bin\"}]}"
#define DEV_TWIN_ONLY "{\"version\":\"0.1.3+aa.bb\",\"url\":\"dev.bin\",\"target\":\"esp32s3\",\"images\":[" \
                      "{\"key\":\"dev\",\"digest\":\"bbbb\",\"url\":\"dev.bin\"}]}"

int main(void)
{
    char target[32];
    ok(!strcmp(image_for_key(TWINS, "esp32s3", "aaaa"), "rel.bin"), "a release panel takes the release twin of a channel");
    ok(!strcmp(image_for_key(TWINS, "esp32s3", "bbbb"), "dev.bin"), "a dev-key panel takes the dev twin of the same channel");
    ok(!strcmp(image_for_key(DEV_TWIN_ONLY, "esp32s3", "aaaa"), "none"),
       "a channel naming only the other key's twin offers a release panel nothing, so a switch to it is not stored");
    ok(!strcmp(image_for_key(TWINS, "esp32c3", "aaaa"), "none"), "nor does a channel with no image for this chip");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32p4", target), "p4.bin") && !strcmp(target, "esp32p4"), "the p4 takes its own entry");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32s3", target), "s3.bin") && !strcmp(target, "esp32s3"), "the s3 takes the top-level image");
    ok(!strcmp(url_for(TWO_CHIPS, "esp32c3", target), "none") && !strcmp(target, "esp32s3"), "a chip with no entry gets nothing");
    ok(!strcmp(url_for(TODAY, "esp32s3", target), "s3.bin"), "today's manifest still serves the s3");
    ok(!strcmp(url_for(TODAY, "esp32p4", target), "none") && !strcmp(target, "esp32s3"), "today's manifest offers the p4 nothing");
    ok(!strcmp(url_for(NO_TARGET, "esp32p4", target), "old.bin") && !strcmp(target, "-"), "a manifest naming no chip is let through");
    ok(!strcmp(url_for(TWO_CHIPS, NULL, target), "s3.bin"), "no chip to compare is not a reason to refuse");
    ok(!strcmp(url_for("{\"chips\":[],\"url\":\"x.bin\"}", "esp32p4", target), "x.bin"), "a chips value that is no object is ignored");
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
