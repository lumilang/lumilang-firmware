/* @req DEV-21
 *
 * cJSON as the panel image builds it: CJSON_NESTING_LIMIT is
 * panel/sdkconfig.defaults' CONFIG_CJSON_NESTING_LIMIT (host_tests.sh passes
 * it), so a network document nested past it is refused before cJSON recurses
 * deeper, and every real one still parses. At the default 1000 levels the
 * deep cases below recursed parse_value once a level on the LVGL task.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* `n` opens, `mid`, `n` closes, e.g. [[[1]]] or {"a":{"a":1}}. */
static char *nest(int n, const char *open, const char *mid, const char *close)
{
    size_t len = n * (strlen(open) + strlen(close)) + strlen(mid) + 1;
    char *s = malloc(len), *p = s;
    for (int k = 0; k < n; k++) p += sprintf(p, "%s", open);
    p += sprintf(p, "%s", mid);
    for (int k = 0; k < n; k++) p += sprintf(p, "%s", close);
    return s;
}

static int parses(int n, const char *open, const char *mid, const char *close)
{
    char *s = nest(n, open, mid, close);
    cJSON *j = cJSON_Parse(s);
    int parsed = j != NULL;
    free(s);
    cJSON_Delete(j);
    return parsed;
}

int main(void)
{
    char what[96];
    ok(CJSON_NESTING_LIMIT < 1000, "built with the panel's limit, not cJSON's default");
    static const char *const WAYS[][3] = { { "[", "1", "]" }, { "{\"a\":", "1", "}" }, { "[{\"a\":", "1", "}]" } };
    for (unsigned w = 0; w < 3; w++) {
        int per = w == 2 ? 2 : 1;   /* `[{` is two levels */
        snprintf(what, sizeof what, "%s...%s at the limit parses", WAYS[w][0], WAYS[w][2]);
        ok(parses(CJSON_NESTING_LIMIT / per, WAYS[w][0], WAYS[w][1], WAYS[w][2]), what);
        snprintf(what, sizeof what, "%s...%s one more is refused", WAYS[w][0], WAYS[w][2]);
        ok(!parses(CJSON_NESTING_LIMIT / per + 1, WAYS[w][0], WAYS[w][1], WAYS[w][2]), what);
        /* 1 KB: the store manifest's MANIFEST_MAX (panel_ota.c) of nothing but nesting. */
        snprintf(what, sizeof what, "%s...%s 500 deep is refused", WAYS[w][0], WAYS[w][2]);
        ok(!parses(500 / per, WAYS[w][0], WAYS[w][1], WAYS[w][2]), what);
    }
    /* The deepest real document a panel parse reads: a Samsung TV's ms.channel.connect. */
    cJSON *j = cJSON_Parse("{\"event\":\"ms.channel.connect\",\"data\":{\"clients\":[{\"attributes\":"
                           "{\"name\":\"x\"}}],\"token\":\"1\"}}");
    ok(j != NULL, "a Samsung connect event (5 deep) parses");
    cJSON_Delete(j);

    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
