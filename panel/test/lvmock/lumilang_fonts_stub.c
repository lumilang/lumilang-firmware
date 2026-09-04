/*
 * The eight faces lumilang.c names, as eight distinct objects. @req CAP-1
 *
 * Not the real theme/lumilang_fonts.c: that one is 1.4 MB of generated glyph
 * tables and a fallback chain, and none of it is a decision lumilang.c makes.
 * What lumilang.c does with a face is pick one by role name and, later, name the
 * role back from the pointer (font_role() / lumilang_font_role()), so what a
 * stand-in has to provide is eight addresses that are not each other. The
 * line heights are the faces' own px sizes, which is the right order of
 * magnitude for the one arithmetic that reads one - the label overflow cap -
 * and is not evidence of anything: what a real face's line height is, is
 * lumilang/test_theme.py's and glyphcheck.py's question, on the tier that has
 * the real tables.
 *
 * theme/lumilang_theme.c is NOT stubbed. It is portable C with no LVGL in it, so
 * the suite links the real one and lumilang_token()/lumilang_token_known() answer
 * from the real UI-11 derivation.
 */
#include "theme/lumilang_fonts.h"

lv_font_t lumilang_display_62  = { "display", 62 };
lv_font_t lumilang_numeral_44  = { "numeral", 44 };
lv_font_t lumilang_title_22    = { "title",   22 };
lv_font_t lumilang_body_17     = { "body",    17 };
lv_font_t lumilang_label_14    = { "label",   14 };
lv_font_t lumilang_caption_12  = { "caption", 12 };
lv_font_t lumilang_icon_24     = { "icon",    24 };
lv_font_t lumilang_icon_fill_24 = { "icon_fill", 24 };

void lumilang_fonts_ready(void) { }
