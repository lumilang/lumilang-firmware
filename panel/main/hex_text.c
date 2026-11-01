#include "hex_text.h"

int hex_nibble(char character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    character = (char) (character | 0x20);
    return character >= 'a' && character <= 'f' ? character - 'a' + 10 : -1;
}

bool hex_decode(const char *hex, size_t hex_length, uint8_t *out, size_t out_length)
{
    if (hex_length != out_length * 2) {
        return false;
    }
    for (size_t index = 0; index < out_length; index++) {
        int high = hex_nibble(hex[2 * index]), low = hex_nibble(hex[2 * index + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[index] = (uint8_t) (high << 4 | low);
    }
    return true;
}
