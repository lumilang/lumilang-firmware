/*
 * The python capability is announced by lumilang_capabilities() once it is up, and not before.
 * @req PLG-102
 *
 *     python3 panel/test/test_lumilang_python_caps.py
 */
#include <stdio.h>
#include <string.h>

#include "lumilang.h"
#include "../../plugin/host/fakes/fake_cap_python.c"   /* the capability's double: ready after cap_python_up() */

static int fails;

static void check(const char *what, bool ok)
{
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}

static bool announced(void) { return strstr(lumilang_capabilities(), "\"python\"") != NULL; }

int main(void)
{
    check("python is not announced before it is up", !announced());
    check("it comes up", lumilang_python_up());
    check("and is announced once it is", announced());
    printf("%d failed\n", fails);
    return fails ? 1 : 0;
}
