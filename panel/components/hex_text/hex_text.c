#include "hex_text.h"

static const char DIGITS[] = "0123456789abcdef";

static int nibble(char character, bool lowercase_only)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (!lowercase_only) {
        character = (char) (character | 0x20);
    }
    return character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

int hex_nibble(char character)
{
    return nibble(character, false);
}

bool percent_decode(char *text)
{
    char *out = text;
    for (; *text; text++) {
        if (*text != '%') {
            *out++ = *text;
            continue;
        }
        int high = hex_nibble(text[1]), low = high < 0 ? -1 : hex_nibble(text[2]);
        if (low < 0 || (high | low) == 0) {
            return false;
        }
        *out++ = (char) (high << 4 | low);
        text += 2;
    }
    *out = '\0';
    return true;
}

bool hex_decode_case(const char *hex, size_t hex_length, uint8_t *out, size_t out_length, bool lowercase_only)
{
    if (hex_length != out_length * 2) {
        return false;
    }
    for (size_t index = 0; index < out_length; index++) {
        int high = nibble(hex[2 * index], lowercase_only), low = nibble(hex[2 * index + 1], lowercase_only);
        if (high < 0 || low < 0) {
            return false;
        }
        out[index] = (uint8_t) (high << 4 | low);
    }
    return true;
}

void hex_encode(const uint8_t *bytes, size_t count, char *out)
{
    for (size_t index = 0; index < count; index++) {
        out[2 * index] = DIGITS[bytes[index] >> 4];
        out[2 * index + 1] = DIGITS[bytes[index] & 15];
    }
    out[2 * count] = '\0';
}
