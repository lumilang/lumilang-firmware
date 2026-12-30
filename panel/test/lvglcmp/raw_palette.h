#pragma once
/*
 * The palette, as numbers.
 *
 * These are the exact colours lumilang/engine/theme/lumilang_theme.c resolves for the
 * default theme at run time, copied here once from arm_lumilang.c's @@TOKEN
 * dump. A hand-written screen has them as constants; that is the whole
 * difference, and it is why the raw arm links no theme.
 *
 * Regenerate with:  cmp.lumilang --screen value --n 1 | grep @@TOKEN
 */
#define TOK_BG          0x181008
#define TOK_SURFACE1    0x211C18
#define TOK_SURFACE2    0x312821
#define TOK_SURFACE3    0x423831
#define TOK_FG          0xF7EFEF
#define TOK_MUTED       0xCEB2A5
#define TOK_OUTLINE     0x5A4942
#define TOK_ACCENT      0xFFA66B
#define TOK_ON_ACCENT   0x100800
