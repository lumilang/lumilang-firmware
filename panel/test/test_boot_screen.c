/* @req PROV-1
 * The first screen of a boot: only a missing configuration or stored credentials differ.
 *
 *     cc -Wall -Wextra -Werror -o test_boot_screen test_boot_screen.c ../main/boot_screen.c -I../main && ./test_boot_screen
 */
#include <stdio.h>

#include "boot_screen.h"

static int fails;

static void expect(bool configured, bool credentials, boot_screen_t want, const char *what)
{
    if (boot_screen_choose(configured, credentials) != want) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

int main(void)
{
    expect(false, false, BOOT_NEEDS_CONFIG, "no configuration waits for a setup line");
    expect(false, true, BOOT_NEEDS_CONFIG, "credentials do not stand in for a configuration");
    expect(true, true, BOOT_CONNECT, "credentials connect");
    expect(true, false, BOOT_OWN_SCREEN, "configured without credentials shows its own screen, not the picker");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
