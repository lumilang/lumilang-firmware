#pragma once
/*
 * The seam between the driver and the two arms.
 *
 * One driver, two arms, one framebuffer. `cmp_main.c` owns the display, the
 * clock, the pool sampling and the dump; an arm owns nothing but "put this
 * screen up". That split is what makes the comparison a comparison: every
 * line outside the arm is identical in both binaries, so a difference in a
 * figure is a difference in the arm.
 *
 * The arms are:
 *   arm_lumilang.c  a LumiLang document, parsed and built by lumilang/engine/lumilang.c
 *   arm_raw.c    the same screen written by hand against the LVGL C API
 *
 * They are never linked together. Two binaries, because half the question is
 * what each arm costs in .bss/.data/.text, and one binary carrying both
 * cannot answer that.
 */
#include <stdbool.h>

/* SCREEN_SCALE41 and SCREEN_KNURL121: `n` dials, see scale_screens.h. The lumilang arm's are `scale` nodes (lowered, suite.py), the raw arm's
 * lv_scale: the one pair of arms that do not draw one framebuffer (UI-124). */
typedef enum {
    SCREEN_VALUE = 0, SCREEN_GRID, SCREEN_LIST, SCREEN_SCALE41, SCREEN_KNURL121,
    /* The widget screens (widget_screens.h, @req CAP-3): arcs, bars, a slider, buttons and a mixed page, which arm_*.c hand to
     * widgets_lumilang.c or widgets_native.c; SCREEN_PAGE scrolls, and SCREEN_PAGE_SNAP rests on a row. */
    SCREEN_ARC, SCREEN_BAR, SCREEN_SLIDER, SCREEN_BUTTONS, SCREEN_PAGE, SCREEN_PAGE_SNAP, SCREEN_MIXED,
    /* The long lists (widget_screens.h, lists.py): text rows or rich rows; the lumilang arm's an `each`, the stock arm's an lv_list
     * with every row an object. SCREEN_TABLE_TEXT is the text rows as an lv_table on the stock arm, the text list on the other. */
    SCREEN_LIST_TEXT, SCREEN_LIST_RICH, SCREEN_TABLE_TEXT
} cmp_screen_t;   // namecheck: ok the harness's own type, named for lvglcmp

/* The widget screens, the second half of each arm, linked where LVGLCMP_WIDGETS is 1 (the host build; the chip images
 * flashcompare measures leave it 0 and stay what they were). ARM_WIDGETS(screen, { ... }) runs the block for one. */
#if LVGLCMP_WIDGETS
#define ARM_WIDGETS(screen, block) if ((screen) >= SCREEN_ARC) block
#else
#define ARM_WIDGETS(screen, block)
#endif
void widgets_prepare(cmp_screen_t screen, int count);
void widgets_build(void);
void widgets_update(int step);
void widgets_teardown(void);
const char *widgets_document(void);
int widgets_nodes(void);
/* Puts a pointer on the display, through this arm's input path: LVGL's indev, and for the lumilang arm lumilang_input() on each read. */
void arm_touch_open(void);
/* A long list put at `px` from its top outside any region, and where it is: its offset, and in *first the first row built. */
void widgets_scroll_to(int px);
int widgets_scroll_offset(int *first);

/* Which arm this binary is, for the dump header. */
const char *arm_name(void);

/* One-time, before any screen. Fonts, styles a hand-written screen would
 * build once, the theme. Outside every measured region on purpose: it is a
 * fixed cost and the fixed/per-screen split is the report's whole point, so
 * it is measured separately rather than smeared into the first build. */
void arm_init(void);

/* Everything that is not the render: generating the document text for the
 * lumilang arm, filling the item table for the raw one. Outside the measured
 * region, because on a panel the document arrives from the server and is not
 * built by the device. */
void arm_prepare(cmp_screen_t screen, int n);

/* A shipped document and its state, off the disk, instead of a generated one.
 * Only the lumilang arm answers this - there is no hand-written twin for
 * `calculator.lumi.json` - so a scenario that uses it runs one arm and the
 * identity check knows to skip it rather than pretend to compare. */
void arm_set_files(const char *doc, const char *state);

/* A second state off the disk: arm_update() then alternates the two, so an
 * update is one real change of a shipped document's state, and the node a
 * scroll moves, by id (default the list's `cmp_rows`). LumiLang arm only. */
void arm_set_state2(const char *state);
void arm_set_scroll_id(const char *id);

/* Draw the HOISTED form of the fixture: the same screen with its repeated
 * shape properties moved off every node and into the style class, which is
 * what UI-19 (#158) makes expressible. The flat and hoisted forms must draw
 * byte-identical framebuffers - that is the acceptance bar for #158, and the
 * suite's identity assertion is what holds it. */
void arm_set_hoist(bool on);

/* The document this arm is about to render, written out, so that the tree's
 * own validator can be pointed at the suite's fixtures rather than only at
 * documents somebody typed. Returns NULL for an arm that has no document -
 * which is the hand-written one, and is the answer rather than an omission. */
const char *arm_document(void);

/* The three measured operations. */
void arm_build(void);              /* first build: nothing on the glass yet */
void arm_update(int step);         /* one state change */
void arm_frame(void);              /* a frame drawn now: LumiLang's refresh clock, or LVGL's refresh timer */
void arm_scroll(int px);           /* one scroll step, along the node's own axis */

/* One document replacing another, which is the case retained memory bites in:
 * the outgoing screen's document is still held while the incoming one is
 * parsed. Distinct from arm_build() because a first build has nothing to
 * replace, and distinct from arm_update() because the document text changes,
 * which takes every renderer off every fast path it has. */
void arm_swap(cmp_screen_t to, int n);

/* The sheet shape (UI-22): a full-screen opaque overlay of 13 scrolling rows over the screen already built. The lumilang arm's is
 * a layer of its document, which arm_set_sheet(true) writes in before arm_prepare(); the raw arm's is an object on
 * lv_layer_top(), made by arm_sheet_open(). `cover` hides the app beneath, as the panel does while a sheet is up. */
void arm_set_sheet(bool on);
void arm_sheet_open(void);
void arm_sheet_cover(void);
void arm_sheet_scroll(int px);     /* the rows scrolled px from the top, not drawn */

/* Put the screen down and release everything the arm holds for it, so the
 * pool can be asked whether it came back. */
void arm_teardown(void);

/* How many widgets the arm believes it built, for the sanity check that the
 * two arms built the same screen. -1 if the arm does not count. */
int arm_nodes(void);
