/* @req PLG-91
 *
 * calculator-wasm's pinned mpaland/printf, patched (deps/printf.json): every
 * signed conversion prints its most negative value, and under UBSan with
 * recovery off that is a failure if the magnitude is taken by signed
 * negation (#589).
 *
 *     bash plugin/test/host_tests.sh cc
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "printf.h"

/* printf.c's printf_() links against it; nothing here calls that. */
void _putchar(char c) { (void) c; }

static int failures;

static void expect(const char *got, const char *want)
{
    if (strcmp(got, want)) {
        fprintf(stderr, "  FAIL  printed '%s', want '%s'\n", got, want);
        failures++;
    }
}

int main(void)
{
    char b[32], w[32];
    snprintf_(b, sizeof b, "%ld", LONG_MIN);
    sprintf_(w, "-%lu", 0UL - (unsigned long) LONG_MIN);
    expect(b, w);
    snprintf_(b, sizeof b, "%d", INT_MIN);
    expect(b, "-2147483648");
    snprintf_(b, sizeof b, "%lld", LLONG_MIN);
    expect(b, "-9223372036854775808");
    snprintf_(b, sizeof b, "%ld|%d|%lld", -1L, 7, -42LL);
    expect(b, "-1|7|-42");
    fprintf(stderr, "test_printf_neg: %d failures\n", failures);
    return failures != 0;
}
