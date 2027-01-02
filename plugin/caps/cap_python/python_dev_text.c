/* text.casefold(), as Python's, for ASCII, Latin-1, Latin Extended-A (to U+017F), Greek (U+0386 to U+03CE), Cyrillic (U+0400 to
 * U+045F) and the capital sharp s. Any other letter stays as it is, and so do U+0149, U+0390 and U+03B0, which Python takes apart.
 * @req PLG-207 */
#include "py/objstr.h"
#include "py/runtime.h"

/* `count` letters from `first` on are `add` away from what they fold to. */
static const struct { uint16_t first, count; int16_t add; } FOLDS[] = {
    { 'A', 26, 32 }, { 0xB5, 1, 0x3BC - 0xB5 }, { 0xC0, 23, 32 }, { 0xD8, 7, 32 }, { 0x178, 1, 0xFF - 0x178 }, { 0x17F, 1, 's' - 0x17F },
    { 0x386, 1, 38 }, { 0x388, 3, 37 }, { 0x38C, 1, 64 }, { 0x38E, 2, 63 }, { 0x391, 17, 32 }, { 0x3A3, 9, 32 }, { 0x3C2, 1, 1 }, { 0x400, 16, 80 }, { 0x410, 32, 32 },
};

static unsigned folded(unsigned letter)
{
    for (size_t at = 0; at < MP_ARRAY_SIZE(FOLDS); at++)
        if (letter - FOLDS[at].first < FOLDS[at].count) return letter + FOLDS[at].add;
    if (letter - 0x100 >= 0x80 || letter == 0x138) return letter;
    return letter - 0x139 < 16 || letter > 0x178 ? letter + (letter & 1) : letter | 1;   /* in pairs, the capital even or odd */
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
