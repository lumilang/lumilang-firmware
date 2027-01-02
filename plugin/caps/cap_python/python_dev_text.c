/* text.casefold(), as Python's, for ASCII, Latin-1, Latin Extended-A (to U+017F), Greek (U+0386 to U+03CE), Cyrillic (U+0400 to
 * U+045F) and the capital sharp s. Any other letter stays as it is, and so do U+0149, U+0390 and U+03B0, which Python takes apart.
 * @req PLG-207 */
#include "py/objstr.h"
#include "py/runtime.h"

static unsigned folded(unsigned letter)
{
    if (letter - 'A' < 26u || (letter - 0xC0 < 31u && letter != 0xD7)) return letter + 32;
    if (letter < 0x100) return letter == 0xB5 ? 0x3BC : letter;
    if (letter < 0x180) {
        if (letter == 0x17F) return 's';
        if (letter == 0x178) return 0xFF;
        if (letter == 0x138) return letter;
        return letter - 0x139 < 16u || letter > 0x178 ? letter + (letter & 1) : letter | 1;
    }
    if (letter - 0x391 < 27u || letter - 0x410 < 32u) return letter + 32;
    if (letter - 0x400 < 16u) return letter + 80;
    if (letter - 0x388 < 3u) return letter + 37;
    return letter == 0x386 ? 0x3AC : letter == 0x38C ? 0x3CC : letter == 0x38E || letter == 0x38F ? letter + 63 : letter == 0x3C2 ? 0x3C3 : letter;
}

static mp_obj_t text_casefold(mp_obj_t self)
{
    size_t length;
    const byte *text = (const byte *) mp_obj_str_get_data(self, &length), *end = text + length;
    vstr_t out;
    vstr_init(&out, length + 1);
    while (text < end) {
        unsigned letter = utf8_get_char(text);
        text = utf8_next_char(text);
        if (letter == 0xDF || letter == 0x1E9E) vstr_add_str(&out, "ss");
        else if (letter == 0x130) vstr_add_str(&out, "i\xCC\x87");
        else vstr_add_char(&out, folded(letter));
    }
    return mp_obj_new_str_from_vstr(&out);
}
static MP_DEFINE_CONST_FUN_OBJ_1(text_casefold_obj, text_casefold);

/* `str`'s methods with this one: genembed.py writes the table from the pinned objstr.c, and the link's
 * --wrap=mp_obj_str_locals_dict gives it to `str`, so MicroPython stays unpatched. */
#include "str_methods.h"
MP_DEFINE_CONST_DICT(__wrap_mp_obj_str_locals_dict, str_methods_table);
