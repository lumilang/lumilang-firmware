/* @req OTA-17
 *
 * Which image a chip takes from the dev manifest: a two-chip manifest, and one of today's shape.
 *
 *     cc -Wall -Wextra -Werror -o test_ota_manifest test_ota_manifest.c ../main/ota_manifest.c ../main/store_url.c \
 *        "$CJSON/cJSON.c" -I../main -I"$CJSON"
 */
#include <stdio.h>
#include <string.h>

#include "ota_manifest.h"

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

int main(void)
{
    char target[32];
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
