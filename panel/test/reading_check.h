#pragma once
/* What the reading tests share: a counted check, and up/env's object as text. @req DEV-67 */
#include <stdio.h>
#include <string.h>

#include "reading.h"

static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* What the panel would send, "" for nothing. */
static const char *env(void)
{
    static char json[256];
    return reading_env_json(json, sizeof json) ? json : "";
}
