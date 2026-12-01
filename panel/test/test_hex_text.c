/* @req PLG-170. hex_text against an independent reference: every pair of characters in both case modes, every length and byte. */
#include <stdio.h>
#include <string.h>

#include "hex_text.h"

static int failures;

#define CHECK(condition, ...)                \
    do {                                     \
        if (!(condition)) {                  \
            failures++;                      \
            printf("FAIL " __VA_ARGS__);     \
            printf("\n");                    \
        }                                    \
    } while (0)

/* The digit's value by search in the two spellings, not by the arithmetic the component uses. */
static int reference_digit(int character, int lowercase_only)
{
    const char *lower = strchr("0123456789abcdef", character);
    const char *upper = strchr("0123456789ABCDEF", character);
    if (character == 0) {
        return -1;
    }
    if (lower) {
        return (int) (lower - "0123456789abcdef");
    }
    return upper && !lowercase_only ? (int) (upper - "0123456789ABCDEF") : -1;
}

static void every_pair(int lowercase_only)
{
    for (int first = 1; first < 256; first++) {
        for (int second = 1; second < 256; second++) {
            const char text[2] = {(char) first, (char) second};
            uint8_t out[1] = {0};
            int high = reference_digit(first, lowercase_only), low = reference_digit(second, lowercase_only);
            int expected = high >= 0 && low >= 0;
            int got = hex_decode_case(text, 2, out, 1, lowercase_only);
            CHECK(got == expected, "pair %02x %02x lowercase_only=%d got %d", first, second, lowercase_only, got);
            CHECK(!expected || out[0] == high * 16 + low, "pair %02x %02x value %02x", first, second, out[0]);
        }
    }
}

static void lengths_and_wrappers(void)
{
    uint8_t out[4];
    CHECK(hex_decode("0a1B2c3D", 8, out, 4) && out[0] == 0x0a && out[1] == 0x1b && out[2] == 0x2c && out[3] == 0x3d, "either case");
    CHECK(!hex_decode_lowercase("0a1B2c3d", 8, out, 4), "an uppercase digit refused in lowercase mode");
    CHECK(hex_decode_lowercase("0a1b2c3d", 8, out, 4) && out[3] == 0x3d, "lowercase accepted in lowercase mode");
    CHECK(!hex_decode("0a1b2c3d", 7, out, 4) && !hex_decode("0a1b2c3d", 9, out, 4), "a length off by one refused");
    CHECK(!hex_decode("0a1b2c3", 7, out, 4) && !hex_decode("0a1b2c3d", 8, out, 3) && !hex_decode("0a", 2, out, 0), "other lengths refused");
    CHECK(hex_decode("", 0, out, 0), "empty into nothing");
    CHECK(hex_nibble('g') < 0 && hex_nibble('F') == 15 && hex_nibble('f') == 15 && hex_nibble('/') < 0 && hex_nibble(':') < 0, "nibble");
}

static void encoding(void)
{
    uint8_t bytes[256];
    char text[2 * sizeof bytes + 1], again[sizeof bytes];
    for (int value = 0; value < 256; value++) {
        bytes[value] = (uint8_t) value;
    }
    HEX_ENCODE(bytes, sizeof bytes, text);
    CHECK(strlen(text) == 512 && strncmp(text, "000102", 6) == 0 && strcmp(text + 500, "fafbfcfdfeff") == 0, "all byte values lowercase");
    CHECK(hex_decode_lowercase(text, 512, (uint8_t *) again, 256) && memcmp(again, bytes, 256) == 0, "round trip");

    char short_text[13];
    memset(short_text, 'x', sizeof short_text);
    HEX_ENCODE(bytes + 250, 6, short_text);
    CHECK(strcmp(short_text, "fafbfcfdfeff") == 0, "six bytes into thirteen");
    char none[1] = {'x'};
    HEX_ENCODE(bytes, 0, none);
    CHECK(none[0] == '\0', "no bytes is the empty string");
}

int main(void)
{
    every_pair(0);
    every_pair(1);
    lengths_and_wrappers();
    encoding();
    printf(failures ? "test_hex_text: %d failure(s)\n" : "test_hex_text: ok\n", failures);
    return failures != 0;
}
