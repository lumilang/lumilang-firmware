/* @req HW-173 @req PWR-9: wake_line_parse takes the setup line's wake= whole or not at all. */
#include <stdio.h>
#include <string.h>

#include "wake_line.h"

static int failures;
#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s\n", __LINE__, #condition); failures++; } } while (0)

static int parse(const char *text, wake_source_config_t *sources)
{
    char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
    return wake_line_parse(text, names, sources);
}

int main(void)
{
    wake_source_config_t sources[WAKE_SOURCE_MAX];
    char names[WAKE_SOURCE_MAX][WAKE_LINE_NAME];
    CHECK(wake_line_parse("prev.g.2.l.u.od.c,act.g.5.l.u.od.c", names, sources) == 2);
    CHECK(!strcmp(sources[0].name, "prev") && sources[0].wake_class == WAKE_CLASS_GPIO && sources[0].pin == 2);
    CHECK(sources[0].mode_mask == ((1 << SLEEP_MODE_DISPLAY_OFF) | (1 << SLEEP_MODE_DEEP)));
    CHECK(sources[1].pin == 5 && sources[1].action == WAKE_ACTION_CONSUME_PRESS);
    CHECK(parse("", sources) == 0);
    CHECK(parse("net.n.-.e.n.l.s", sources) == 1 && sources[0].pin < 0);
    CHECK(parse("a.g.2.l.u.od.c,a.g.3.l.u.od.c", sources) == -1);   /* an id twice */
    CHECK(parse("a.g.2.l.u.od.c,b.g.2.l.u.od.c", sources) == -1);   /* a pin twice */
    CHECK(parse("a.g.2.l.u.do.c", sources) == -1);                  /* modes out of order */
    CHECK(parse("a.g.02.l.u.d.c", sources) == -1);                  /* a leading zero */
    CHECK(parse("a.g.100.l.u.d.c", sources) == -1);                 /* three digits */
    CHECK(parse("a.g.2.l.u.dd.c", sources) == -1);                  /* a mode twice */
    CHECK(parse("a.g.64.l.u.d.c", sources) == -1);                  /* a pin past the top */
    CHECK(parse("a.q.2.l.u.d.c", sources) == -1);                   /* an unknown class */
    CHECK(parse("a.g.2.l.u.d", sources) == -1);                     /* a field short */
    CHECK(parse("a.g.2.l.u.d.c,", sources) == -1);                  /* an empty token */
    CHECK(parse("Abcdefghi.g.2.l.u.d.c", sources) == -1);           /* an id too long */
    char nine[256] = "";
    for (int at = 0; at < 9; at++) snprintf(nine + strlen(nine), sizeof nine - strlen(nine), "%ss%d.g.%d.l.u.d.c", at ? "," : "", at, at + 1);
    CHECK(parse(nine, sources) == -1);                              /* nine sources */
    printf("%s\n", failures ? "FAILED" : "wake_line: all checks passed");
    return failures != 0;
}
