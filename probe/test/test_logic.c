/*
 * Host tests for the probe's pure logic. No ESP-IDF, no hardware.
 *
 * Every case here is a bug that actually shipped and was found by flashing a
 * board and watching it misbehave. None of them needed a panel to catch, and
 * each cost a round trip through someone else's desk to find.
 *
 *   cc -o t test_logic.c ../main/logic.c -I../main && ./t
 */
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_orient.h"
#include "logic.h"
#include "board_io_letter.h"

static int fails;

__attribute__((format(printf, 2, 3)))
static void checkf(bool ok, const char *fmt, ...)
{
    if (!ok) {
        va_list ap;
        va_start(ap, fmt);
        printf("  FAIL  ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
        fails++;
    }
}

static void check(bool ok, const char *what)
{
    if (!ok) {
        printf("  FAIL  %s\n", what);
        fails++;
    }
}

/* @req HW-24 */
static void test_panel_init_pins(void)
{
    const signed char good[3] = {21, 47, 41};
    const signed char unsourced[3] = {-1, -1, -1};
    const signed char expander[3] = {-3, -3, -3};
    const signed char partial[3] = {21, -1, 41};
    const signed char zero[3] = {0, 17, 16};

    check(pl_panel_init_pins_usable(good), "three real GPIOs are usable");
    check(pl_panel_init_pins_usable(zero),
          "and GPIO 0 is a real pin - two corpus boards put cs there, so a "
          "falsy-zero test here would have made them untestable for nothing");
    check(!pl_panel_init_pins_usable(unsourced)
          && !pl_panel_init_pins_usable(expander)
          && !pl_panel_init_pins_usable(partial)
          && !pl_panel_init_pins_usable(NULL),
          "unsourced, behind an expander, or only partly known is not usable");
}

/* @req HW-26
 * The derived half of the settle wait. The floor is a stated guess about the
 * console and browser; the frame arithmetic is not, and this pins it so that
 * a wait which silently collapsed to the floor on every panel would be
 * caught - that would put the "answer is about the previous frame" bug back
 * for exactly the large, slow panels most likely to show it.
 */
static void test_settle_ms(void)
{
    check(pl_settle_ms(NULL) == PL_SETTLE_MIN_MS,
          "no timing known - a bus that is not rgb - is the floor alone");

    pl_rgb_timing_t t = {0};
    check(pl_settle_ms(&t) == PL_SETTLE_MIN_MS,
          "and so is a zeroed timing, rather than a division by zero");

    /* A deliberately slow panel, so the derived term clears the floor and the
     * arithmetic is what is being measured. 1024x600 with generous blanking
     * at 4 MHz is ~200 ms a frame, so two frames is far above it. */
    t.h_res = 1024; t.v_res = 600;
    t.hsync_pulse_width = 20; t.hsync_back_porch = 140; t.hsync_front_porch = 160;
    t.vsync_pulse_width = 3;  t.vsync_back_porch = 20;  t.vsync_front_porch = 12;
    t.pclk_hz = 4 * 1000 * 1000;
    long long h = 1024 + 20 + 140 + 160, v = 600 + 3 + 20 + 12;
    int want = (int) ((2 * h * v * 1000) / t.pclk_hz);
    check(want > PL_SETTLE_MIN_MS, "the fixture is slow enough to be a test "
                                   "of the arithmetic and not of the floor");
    check(pl_settle_ms(&t) == want, "two whole frames, blanking included - "
                                    "a frame is not h_res * v_res");

    /* A fast small panel is below the floor, and the floor wins. */
    pl_rgb_timing_t q = t;
    q.h_res = 240; q.v_res = 240;
    q.hsync_pulse_width = 10; q.hsync_back_porch = 20; q.hsync_front_porch = 20;
    q.vsync_pulse_width = 2;  q.vsync_back_porch = 8;   q.vsync_front_porch = 8;
    q.pclk_hz = 20 * 1000 * 1000;
    check(pl_settle_ms(&q) == PL_SETTLE_MIN_MS,
          "a panel faster than the floor still waits the floor, because the "
          "console and the browser are in the path and are not measured");
}

static void test_backlight_slot(void)
{
    /* Shipped bug: a constant 5, so every SPI board drove RST as backlight. */
    check(pl_backlight_slot(PL_BUS_I80) == 5, "i80 backlight is slot 5");
    check(pl_backlight_slot(PL_BUS_SPI) == 6, "spi backlight is slot 6");
    /* Found by this test: rgb packs de vsync hsync pclk bl, so the backlight
     * is slot 4 - the 7" board file said 2 and the generated candidate said
     * nothing at all. */
    check(pl_backlight_slot(PL_BUS_RGB) == 4, "rgb backlight is slot 4");
    check(pl_backlight_slot(PL_BUS_DSI) == 1, "dsi packs rst bl, so the backlight is slot 1 (the probe read 5)");
    check(pl_backlight_slot(PL_BUS_SPI) != pl_backlight_slot(PL_BUS_I80),
          "the two buses must not share a slot");
}

static void test_json_escape(void)
{
    char buf[64];
    /* Shipped bug: a board named `... 3.5"` made the line unparseable, so the
     * page drew no controls and nothing reported an error. */
    check(strcmp(pl_json_escape(buf, sizeof buf, "3.5\""), "3.5\\\"") == 0,
          "quotes are escaped");
    check(strcmp(pl_json_escape(buf, sizeof buf, "a\\b"), "a\\\\b") == 0,
          "backslashes are escaped");
    check(strcmp(pl_json_escape(buf, sizeof buf, "a\nb"), "ab") == 0,
          "control characters are dropped");
    check(strcmp(pl_json_escape(buf, sizeof buf, ""), "") == 0, "empty is empty");
    check(pl_json_escape(buf, sizeof buf, NULL) == buf, "NULL does not crash");

    char small[6];
    pl_json_escape(small, sizeof small, "\"\"\"\"\"\"\"\"");
    check(strlen(small) < sizeof small, "respects the buffer");
    /* A trailing lone backslash would escape the closing quote and break the
     * very line the escaping exists to protect. */
    size_t back = 0;
    for (size_t i = strlen(small); i > 0 && small[i - 1] == '\\'; i--) {
        back++;
    }
    check(back % 2 == 0, "never ends on an unpaired backslash");
}

static void test_degenerate(void)
{
    /* Shipped bug: a corpus placeholder with every signal 0 was offered as a
     * candidate and spent one of the operator's questions. */
    signed char all_zero[7] = {0, 0, 0, 0, 0, 0, 0};
    signed char real[7] = {12, 11, 13, 10, 14, 15, -1};
    signed char sparse[7] = {5, -1, -1, -1, -1, -1, -1};
    check(pl_signals_degenerate(all_zero, 7, 3), "all-identical is degenerate");
    check(!pl_signals_degenerate(real, 7, 3), "a real map is not");
    check(pl_signals_degenerate(sparse, 7, 3), "one pin is not a map");
}

/* --- bisection that survives a wrong answer ------------------------------
 * Driven by a real run: field [2,45,21,5,48,1,4,46], backlight on 46, and one
 * false positive on the first half. Plain bisection reported pin 2 once and
 * "no backlight" the next time. Neither could reach 46. */

/* --- a trial that could not be driven is not a trial ----------------------
 *
 * Recorded run, build a2c4173: the first rgb candidate had all sixteen colour
 * lines refused by the driver, which returned ESP_OK anyway. The probe
 * reported the panel up, asked whether stripes appeared, and read the
 * truthful "nothing" as evidence about the pin map - about twenty questions
 * about experiments that could not have produced an image. */
static void test_join_ints(void)
{
    char out[32];
    const int v[4] = {4, 7, -1, 48};

    check(pl_join_ints(out, sizeof out, v, 4) == 4 && !strcmp(out, "4,7,-1,48"),
          "a whole list joins with commas and no trailing one");
    check(pl_join_ints(out, sizeof out, v, 0) == 0 && out[0] == '\0',
          "an empty list is an empty string, not a stray comma");
    /* Truncation is the case that matters: the rgb refusal names up to twenty
     * pins into a fixed buffer, and a half-written number would be invalid
     * JSON rather than a short list. */
    check(pl_join_ints(out, 6, v, 4) == 2 && !strcmp(out, "4,7"),
          "a short buffer stops on a whole number");
    check(pl_join_ints(out, 1, v, 4) == 0 && out[0] == '\0',
          "and a buffer with room for nothing writes nothing");
}

static void test_unusable_pins(void)
{
    /* de, vsync, hsync, pclk, then the sixteen colour lines. */
    const int map[20] = {40, 41, 39, 42,
                         0, 3, 8, 9, 10, 12, 14, 15,
                         16, 17, 18, 21, 38, 45, 47, 48};
    int out[20];

    check(pl_unusable_pins(map, 20, 0ULL, out, 20) == 0,
          "nothing reserved, so the trial may run");

    /* The recorded mask: every pin the run reported as unusable. */
    unsigned long long res = 0;
    const int bad[] = {0, 3, 8, 9, 10, 12, 14, 15, 16, 17, 18, 21, 38, 39, 47, 48};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        res |= 1ULL << bad[i];
    }
    int n = pl_unusable_pins(map, 20, res, out, 20);
    checkf(n == 16, "sixteen of this map's pins were unavailable, got %d", n);
    check(out[0] == 39, "and the refusal names them, hsync first in map order");

    /* One blocked pin is still a trial that cannot run. There is no threshold
     * here on purpose: a map missing its pixel clock shows nothing at all,
     * and that is the pin the operator would have been asked to adjudicate. */
    check(pl_unusable_pins(map, 20, 1ULL << 42, out, 20) == 1,
          "one reserved pin is enough to refuse the trial");

    /* Unassigned signals are skipped rather than counted: the rgb driver does
     * not route a -1, so it cannot be blocked. */
    const int sparse[4] = {-1, -1, 7, -1};
    check(pl_unusable_pins(sparse, 4, ~0ULL, out, 20) == 1,
          "an unassigned pin is not a blocked pin");

    /* A map that names one pin twice must not report it twice, or the count
     * in the refusal disagrees with the list beside it. */
    const int dup[3] = {5, 5, 6};
    check(pl_unusable_pins(dup, 3, (1ULL << 5) | (1ULL << 6), out, 20) == 2,
          "a repeated pin is counted once");

    /* The caller's buffer bounds the list, never the count - a refusal that
     * can only name eight pins still has to say sixteen were blocked. */
    check(pl_unusable_pins(map, 20, res, out, 4) == 16,
          "a short buffer truncates the list, not the count");
}

static void test_rgb_map_drivable(void)
{
    /* The 7" CrowPanel, as the corpus has it (esp32_8048s070c): de 41,
     * vsync 40, hsync 39, bl 2. Being
     * able to say "this is a complete rgb map" is what lets the probe name the
     * bus it cannot drive, rather than leaving the right answer silently
     * absent from the ranking and indistinguishable from an unknown board. */
    signed char sig[8] = {41, 40, 39, 0, 2, -1, -1, -1};
    signed char data[16] = {15, 7, 6, 5, 4, 9, 46, 3, 8, 16,
                            1, 14, 21, 47, 48, 45};
    check(pl_map_drivable(sig, data, 16, PL_BUS_RGB),
          "a complete rgb map is a complete map");
    signed char nopclk[8] = {41, 40, 39, -1, 2, -1, -1, -1};
    check(!pl_map_drivable(nopclk, data, 16, PL_BUS_RGB),
          "without a pixel clock it is not");
    /* Complete and drivable stay two questions. They have to: the classic
     * ESP32 build still ranks nothing rgb, and it still has to be able to say
     * that the map which fits is a complete one. */
    check(pl_map_drivable(sig, data, 16, PL_BUS_RGB)
          && !pl_bus_probe_draws(PL_BUS_RGB, PL_CHIP_ESP32),
          "complete is not the same question as drivable");
}

static void test_escape_fits(void)
{
    /* The regression: question strings were escaped through a 160-byte buffer
     * and cut off mid-sentence, and the result was still valid JSON - so the
     * page rendered a question asking half of what was meant and nothing
     * anywhere errored. The length has to be checked before the line is built.
     *
     * These two are real questions this firmware asks, at their real lengths. */
    const char *headers =
        "Are GPIO numbers printed next to any headers or pads (IO40, IO19...)? "
        "Type them separated by spaces, or press enter to skip";
    const char *stripes =
        "Counting from the LEFT, which stripe is black? (1-16; the first 5 are "
        "blue, the next 6 green, the last 5 red) - list several separated by "
        "spaces if more than one";
    check(strlen(headers) > 96 && strlen(stripes) > 160,
          "both questions really are longer than the buffers they used");
    check(!pl_json_escape_fits(96, headers), "160-byte question, 96-byte buffer");
    check(!pl_json_escape_fits(160, stripes), "and the other one at 160");
    check(pl_json_escape_fits(512, headers) && pl_json_escape_fits(512, stripes),
          "both fit the sizes they are given now");

    /* An escaped character costs two bytes, and the escape stops while two
     * still fit - so "ab\"c" needs seven, not six, and certainly not five.
     * Counting on strlen gets every one of these wrong. */
    check(pl_json_escape_fits(7, "ab\"c"), "3.5\" style quotes count as two");
    check(!pl_json_escape_fits(6, "ab\"c"), "and are counted, not ignored");
    check(!pl_json_escape_fits(5, "ab\"c"), "still not at five");
    check(pl_json_escape_fits(5, "a\nb\nc"),
          "control characters are dropped, so they cost nothing");
    check(!pl_json_escape_fits(5, "abcde"),
          "and five printable ones in the same buffer do not fit");
    check(pl_json_escape_fits(1, ""), "empty fits anywhere");
    check(pl_json_escape_fits(16, NULL), "NULL does not crash");

    /* And the claim that matters: whatever fits according to this survives the
     * escape unchanged. */
    char buf[64];
    const char *src = "a \"quoted\" board 3.5\"";
    check(pl_json_escape_fits(sizeof buf, src), "this one fits");
    pl_json_escape(buf, sizeof buf, src);
    int quotes = 0;
    for (const char *q = buf; *q; q++) {
        quotes += (*q == '"');
    }
    check(quotes == 3, "every quote survived, escaped");
}


/* ---------------------------------------------------------------------------
 * RGB: a timing nobody wrote down, and a question that fits on the wire.
 *
 * The corpus records no timing for any of its 42 rgb boards - two mention in
 * prose that neighbouring variants "reuse the same pinout with different
 * timings", which is a warning and not a number. So the numbers are generated,
 * and what has to hold is not that they are right for some particular glass
 * (nothing here could know that) but that they are *usable*: a legal frame, a
 * clock the frame buffer can feed, and a ladder that actually moves when the
 * operator describes a fault.
 * ------------------------------------------------------------------------ */
static void test_rgb_timing(void)
{
    pl_rgb_timing_t t;

    /* No resolution is an answer, not a zero. An rgb panel has no controller
     * to ask how big it is, so a corpus entry that never recorded a size
     * cannot be driven - and several have not. */
    check(pl_rgb_timing(0, 0, &t) == PL_RGB_TIMING_NONE,
          "a map with no resolution yields no timing, because on this bus the "
          "resolution IS the driver");

    /* The four sizes the corpus's complete rgb maps actually are. */
    static const struct { int w, h; } SIZES[] = {
        {800, 480}, {480, 272}, {480, 480}, {1024, 600},
    };
    for (size_t i = 0; i < sizeof(SIZES) / sizeof(SIZES[0]); i++) {
        check(pl_rgb_timing(SIZES[i].w, SIZES[i].h, &t) == PL_RGB_TIMING_TABLE,
              "a size the corpus has many of is seeded from a shipped "
              "configuration rather than computed");
        check(t.h_res == SIZES[i].w && t.v_res == SIZES[i].h,
              "and the seed is for the size that was asked for");
    }
    /* Anything else still gets a frame. 376x960 is one real corpus board and
     * it is the only one of its size; inventing a table row for it would be a
     * lookup wearing a mechanism's clothes. */
    check(pl_rgb_timing(376, 960, &t) == PL_RGB_TIMING_COMPUTED,
          "an unseen size is computed rather than refused");

    /* Whatever the source, the frame has to be legal and the clock has to be
     * one the PSRAM frame buffer can actually feed. Past that the line runs
     * dry and the picture tears in a way that looks exactly like a timing
     * error - which would make the operator's description mean the wrong
     * thing, and their description is the only instrument on this bus. */
    static const struct { int w, h; } ALL[] = {
        {800, 480}, {480, 272}, {480, 480}, {1024, 600}, {376, 960},
        {320, 240}, {1280, 800},
    };
    for (size_t i = 0; i < sizeof(ALL) / sizeof(ALL[0]); i++) {
        pl_rgb_timing(ALL[i].w, ALL[i].h, &t);
        check(t.pclk_hz >= PL_RGB_PCLK_MIN_HZ && t.pclk_hz <= PL_RGB_PCLK_MAX_HZ,
              "the seeded pixel clock is inside what a PSRAM frame buffer feeds");
        check(t.hsync_pulse_width > 0 && t.hsync_back_porch > 0
              && t.hsync_front_porch > 0 && t.vsync_pulse_width > 0
              && t.vsync_back_porch > 0 && t.vsync_front_porch > 0,
              "every blanking interval is non-zero - a zero one is not a "
              "shorter frame, it is an illegal one");
    }
}

/* pl_native_usb_relaxed() - the one session-scoped exception to 19/20
 * being reserved outright. console.c is what actually observes "has a
 * real line arrived over UART0 yet" (target-only, no host test can
 * reach it), but the decision this function makes given that fact is
 * pure, and this is the part that must never get the boundary wrong -
 * relaxing the wrong pins, or relaxing before real evidence exists,
 * defeats an earlier fix's whole point. */
static void test_native_usb_relax(void)
{
    check(!pl_native_usb_relaxed(PL_CHIP_S3, false, 19),
          "no UART0 evidence yet - 19 stays reserved");
    check(!pl_native_usb_relaxed(PL_CHIP_S3, false, 20),
          "no UART0 evidence yet - 20 stays reserved");
    check(pl_native_usb_relaxed(PL_CHIP_S3, true, 19),
          "UART0 input seen - 19 is safe to relax");
    check(pl_native_usb_relaxed(PL_CHIP_S3, true, 20),
          "UART0 input seen - 20 is safe to relax");
    /* The relaxation is scoped to exactly these two pins - it must never
     * read as a general "UART0 is alive, trust everything" signal. A
     * board with a real UART bridge still has GPIO 43/44 (console UART0
     * itself) and the flash/PSRAM pins reserved by pl_pin_reserved() for
     * reasons that have nothing to do with native USB. */
    check(!pl_native_usb_relaxed(PL_CHIP_S3, true, 21),
          "UART0 input seen but this is not 19 or 20 - not this function's call");
    check(!pl_native_usb_relaxed(PL_CHIP_S3, true, 43),
          "UART0 input seen - console UART0's own pins are untouched by this");
    check(!pl_native_usb_relaxed(PL_CHIP_S3, true, -1),
          "an invalid gpio number is never relaxed by anything");
}

/* @req HW-80. The scan leaves 19/20 out only when the console is the chip's own USB. */
static void test_console_native_usb(void)
{
    check(logic_console_is_native_usb(PL_CHIP_S3, false, true) && logic_console_is_native_usb(PL_CHIP_S2_S3, false, true),
          "USB input and no UART0 input: native USB console");
    check(!logic_console_is_native_usb(PL_CHIP_S3, true, false), "UART0 console S3 (a bridge): not native USB");
    check(!logic_console_is_native_usb(PL_CHIP_S3, true, true), "both channels carry input: a bridge exists, not native USB");
    check(!logic_console_is_native_usb(PL_CHIP_S3, false, false), "no input yet: nothing known, 19/20 stay reserved as before");
    check(!logic_console_is_native_usb(PL_CHIP_C3, false, true) && !logic_console_is_native_usb(PL_CHIP_ESP32, false, true)
          && !logic_console_is_native_usb(PL_CHIP_P4, false, true), "other chips: never");
    check(logic_scan_skips_pair(true, 19, 20) && logic_scan_skips_pair(true, 19, 45) && logic_scan_skips_pair(true, 18, 20),
          "native USB: any pair on 19 or 20 is skipped");
    check(!logic_scan_skips_pair(true, 38, 39) && !logic_scan_skips_pair(true, 21, 22) && !logic_scan_skips_pair(true, 18, 17),
          "native USB: other pairs are scanned");
    check(!logic_scan_skips_pair(false, 19, 20), "not native USB: 19/20 is not skipped for this reason");
}

/* @req HW-71. On a C3, 20 is UART0 RX and 18/19 are USB: no UART0 evidence frees any of them,
 * and the flash, VDD_SPI and strapping pins are held back from every driven role. */
static void test_esp32c3_pins_and_buses(void)
{
    check(!pl_native_usb_relaxed(PL_CHIP_C3, true, 19) && !pl_native_usb_relaxed(PL_CHIP_C3, true, 20),
          "C3: UART0 input never frees 19 or 20");
    check(pl_pin_reserved(PL_CHIP_C3, PL_PKG_USB_RELAXED, 18) && pl_pin_reserved(PL_CHIP_C3, PL_PKG_USB_RELAXED, 19)
          && pl_pin_reserved(PL_CHIP_C3, PL_PKG_USB_RELAXED, 20),
          "C3: USB and UART0 stay reserved even with the relaxation flag");
    bool flash_held = true;
    for (int pin = 11; pin <= 17; pin++) {
        flash_held &= pl_pin_reserved(PL_CHIP_C3, 0, pin);
    }
    check(flash_held && pl_pin_reserved(PL_CHIP_C3, 0, 21) && pl_pin_reserved(PL_CHIP_C3, 0, 22),
          "C3: VDD_SPI, flash, UART0 and pins past the die are reserved");
    check(!pl_pin_reserved(PL_CHIP_C3, 0, 0) && !pl_pin_reserved(PL_CHIP_C3, 0, 10),
          "C3: the free GPIOs are 0-10");
    check(!pl_pin_reserved(PL_CHIP_C3, 0, 2) && !pl_pin_reserved(PL_CHIP_C3, 0, 8) && !pl_pin_reserved(PL_CHIP_C3, 0, 9),
          "C3: GPIO 2, 8 and 9 are straps and free to drive");
    check(pl_bus_probe_draws(PL_BUS_SPI, PL_CHIP_C3) && !pl_bus_probe_draws(PL_BUS_I80, PL_CHIP_C3)
          && !pl_bus_probe_draws(PL_BUS_RGB, PL_CHIP_C3),
          "C3: spi only - it has no i80 or LCD_CAM unit");
    check(pl_bus_probe_cannot_draw_why(PL_BUS_I80, PL_CHIP_C3) != NULL
          && strstr(pl_bus_probe_cannot_draw_why(PL_BUS_RGB, PL_CHIP_C3), "ESP32-C3"),
          "C3: a refused bus names the chip");
}

/* @req HW-116. 43/44 follow the measured console: free on native USB alone, reserved on any UART0 input or none at all. */
static void test_console_uart_pins_follow_the_console(void)
{
    check(pl_console_uart_pin_free(PL_CHIP_S3, false, true, 43) && pl_console_uart_pin_free(PL_CHIP_S2_S3, false, true, 44),
          "S3 console input over native USB and none over UART0 frees GPIO 43 and 44");
    check(!pl_console_uart_pin_free(PL_CHIP_S3, true, true, 44) && !pl_console_uart_pin_free(PL_CHIP_S3, true, false, 43)
          && !pl_console_uart_pin_free(PL_CHIP_S3, false, false, 43),
          "a line over UART0, or no console input yet, keeps 43/44 reserved");
    check(!pl_console_uart_pin_free(PL_CHIP_S3, false, true, 19) && !pl_console_uart_pin_free(PL_CHIP_S3, false, true, 45)
          && !pl_console_uart_pin_free(PL_CHIP_C3, false, true, 43) && !pl_console_uart_pin_free(PL_CHIP_ESP32, false, true, 44)
          && !pl_console_uart_pin_free(PL_CHIP_P4, false, true, 43),
          "native-USB console frees neither 19/20 nor another pin, nor 43/44 on another chip");
}

/* @req HW-79 @req HW-85 @req HW-87. A strap is reported with its consequence and never reserved; flash, PSRAM, console and USB stay reserved. */
static void test_straps_are_driven_and_reported(void)
{
    static const struct { pl_chip_t chip; int pin; } STRAPS[] = {
        {PL_CHIP_S3, 0}, {PL_CHIP_S3, 3}, {PL_CHIP_S3, 45}, {PL_CHIP_S3, 46}, {PL_CHIP_ESP32, 0}, {PL_CHIP_ESP32, 2},
        {PL_CHIP_ESP32, 5}, {PL_CHIP_ESP32, 12}, {PL_CHIP_ESP32, 15}, {PL_CHIP_C3, 2}, {PL_CHIP_C3, 8}, {PL_CHIP_C3, 9},
    };
    bool free_and_named = true;
    for (size_t row = 0; row < sizeof STRAPS / sizeof *STRAPS; row++) {
        free_and_named &= pl_pin_caution(STRAPS[row].chip, STRAPS[row].pin) && !pl_pin_reserved(STRAPS[row].chip, 0, STRAPS[row].pin);
    }
    check(free_and_named, "S3 0/3/45/46, ESP32 0/2/5/12/15 and C3 2/8/9: a caution, not reserved");
    check(!pl_pin_caution(PL_CHIP_S3, 1) && !pl_pin_caution(PL_CHIP_ESP32, 4), "an ordinary pin has no caution");
    bool kept = true;
    for (int pin = 26; pin <= 37; pin++) {
        kept &= pl_pin_reserved(PL_CHIP_S3, 0, pin);
    }
    for (int pin = 6; pin <= 11; pin++) {
        kept &= pl_pin_reserved(PL_CHIP_ESP32, 0, pin);
    }
    check(kept && pl_pin_reserved(PL_CHIP_S3, 0, 43) && pl_pin_reserved(PL_CHIP_S3, 0, 44)
          && pl_pin_reserved(PL_CHIP_S3, 0, 19) && pl_pin_reserved(PL_CHIP_S3, 0, 20),
          "S3 flash and PSRAM 26-37, console 43/44 and native USB 19/20, ESP32 flash 6-11 stay reserved");
}

/* @req SRV-89. The ranker marks an offer probe_draws:false exactly when rank.js probeDraws is false; this is its matrix (rank.test.js holds the same one), so one moving alone fails. */
static void test_probe_draws_matches_ranker(void)
{
    static const struct { pl_chip_t chip; const char *name; bool spi, i80, rgb; } DRAWN[] = {
        {PL_CHIP_ESP32, "ESP32", true, true, false}, {PL_CHIP_S2_S3, "S2", true, true, false}, {PL_CHIP_S3, "S3", true, true, true},
        {PL_CHIP_C3, "C3", true, false, false}, {PL_CHIP_P4, "P4", true, true, true},
    };
    for (size_t row = 0; row < sizeof DRAWN / sizeof DRAWN[0]; row++) {
        checkf(pl_bus_probe_draws(PL_BUS_SPI, DRAWN[row].chip) == DRAWN[row].spi && pl_bus_probe_draws(PL_BUS_I80, DRAWN[row].chip) == DRAWN[row].i80
                   && pl_bus_probe_draws(PL_BUS_RGB, DRAWN[row].chip) == DRAWN[row].rgb && pl_bus_probe_draws(PL_BUS_QSPI, DRAWN[row].chip)
                   && !pl_bus_probe_draws(PL_BUS_UNKNOWN, DRAWN[row].chip),
               "%s: buses the probe draws on differ from the ranker's probeDraws", DRAWN[row].name);
        checkf(DRAWN[row].spi || pl_bus_probe_cannot_draw_why(PL_BUS_SPI, DRAWN[row].chip) != NULL, "%s: a bus the probe cannot draw on says why", DRAWN[row].name);
    }
}

/* @req HW-153. The hello's list is exactly the buses the gate allows, in bus order: the service believes what the probe says it draws on. */
static void test_bus_draws_list(void)
{
    static const struct { pl_chip_t chip; const char *list; } LISTED[] = {
        {PL_CHIP_ESP32, "\"spi\",\"i80\",\"qspi\""}, {PL_CHIP_S2_S3, "\"spi\",\"i80\",\"qspi\""}, {PL_CHIP_S3, "\"spi\",\"i80\",\"rgb\",\"qspi\""},
        {PL_CHIP_C3, "\"spi\",\"qspi\""}, {PL_CHIP_P4, "\"spi\",\"i80\",\"rgb\",\"dsi\",\"qspi\""},
    };
    char list[32];
    for (size_t row = 0; row < sizeof LISTED / sizeof LISTED[0]; row++) {
        pl_bus_draws_list(LISTED[row].chip, list, sizeof list);
        checkf(!strcmp(list, LISTED[row].list), "chip %d draws %s, the list says %s", (int) LISTED[row].chip, LISTED[row].list, list);
    }
    pl_bus_draws_list(PL_CHIP_S3, list, 8);
    check(strlen(list) < 8, "a list too long for its buffer is cut, not overrun");
}

/* @req HW-29 @req HW-8. A P4 draws on every bus its peripherals carry and keeps its C6 link, straps and USB. */
static void test_p4(void)
{
    check(pl_bus_probe_draws(PL_BUS_SPI, PL_CHIP_P4) && pl_bus_probe_draws(PL_BUS_I80, PL_CHIP_P4)
          && pl_bus_probe_draws(PL_BUS_RGB, PL_CHIP_P4), "a P4 draws SPI, i80 and rgb maps as its peripherals allow");
    check(pl_bus_probe_cannot_draw_why(PL_BUS_DSI, PL_CHIP_S3) != NULL, "a chip without MIPI-DSI says why");
    check(pl_bus_probe_draws(PL_BUS_DSI, PL_CHIP_P4) && !pl_bus_probe_draws(PL_BUS_DSI, PL_CHIP_S3) && !pl_bus_probe_draws(PL_BUS_DSI, PL_CHIP_ESP32),
          "only a P4 draws a MIPI-DSI map");
    bool kept = true;
    for (int p = 14; p <= 19; p++) {
        kept &= pl_pin_reserved(PL_CHIP_P4, 0, p);
    }
    kept &= pl_pin_reserved(PL_CHIP_P4, 0, 54) && pl_pin_reserved(PL_CHIP_P4, 0, 37)
            && pl_pin_reserved(PL_CHIP_P4, 0, 24);
    check(kept && pl_pin_reserved(PL_CHIP_P4, 0, 38), "a P4 keeps its C6 SDIO link, its reset, UART0 and USB");
    check(!pl_pin_reserved(PL_CHIP_P4, 0, 34) && !pl_pin_reserved(PL_CHIP_P4, 0, 35) && !pl_pin_reserved(PL_CHIP_P4, 0, 36),
          "and drives its strap pins 34 to 36 like any pin");
    check(!pl_pin_reserved(PL_CHIP_P4, 0, 7) && !pl_pin_reserved(PL_CHIP_P4, 0, 8),
          "and leaves the touch bus on 7/8 free to scan");
    check(!pl_pin_reserved(PL_CHIP_P4, 0, 31) && !pl_pin_reserved(PL_CHIP_P4, 0, 32),
          "and the Tab5's on 31/32: the reserved set does not block either pair");
}


/* @req HW-79. Two baselines filter a pin that flickers; the driven pin is never its own evidence. */
static void test_idle_changed(void)
{
    pl_idle_t base[49], again[49], now[49];
    for (int pin = 0; pin < 49; pin++) {
        base[pin] = again[pin] = now[pin] = (pl_idle_t) {1, 0};
    }
    base[3].up = -1; again[3].up = -1; now[3] = (pl_idle_t) {1, 1};      /* not watched */
    again[12] = (pl_idle_t) {0, 0}; now[12] = (pl_idle_t) {0, 0};        /* unstable */
    now[15] = (pl_idle_t) {1, 1};                                        /* the driven pin */
    now[17] = (pl_idle_t) {1, 1};
    now[18] = (pl_idle_t) {1, 1};
    check(pl_idle_changed(base, again, now, 15) == ((1ULL << 17) | (1ULL << 18)),
          "idle change: 17 and 18, not the driven, unwatched or unstable pins");
}

/* The rail record's pin lists. */
static void test_join_bits(void)
{
    char out[32];
    check(pl_join_bits(out, sizeof out, (1ULL << 16) | (1ULL << 17) | (1ULL << 48)) == 3
          && !strcmp(out, "16,17,48"), "join bits: lowest first");
}

/* The id bytes and the hello's panel build, both as lowercase hex. */
static void test_hex(void)
{
    static const unsigned char BYTES[] = {0x00, 0x9f, 0xab, 0x10};
    char out[2 * sizeof BYTES + 1];
    pl_hex(out, BYTES, sizeof BYTES);
    check(!strcmp(out, "009fab10"), "hex: two lowercase digits a byte");
}

/* @req HW-86. A setup line's display keys staged for a white frame. */
static void test_lamp_map(void)
{
    static const char *const TAKEN[][2] = {
        {"ctrl", "ST7789"}, {"bus", "i80"}, {"sig", "8,9,7,6,5,38,-1"}, {"data", "39,40"}, {"pwr", "15:1,10:0"},
        {"invert", "1"}, {"rgb", "12500000,8,50,10,8,20,10,9"},
    };
    lamp_map_t map;
    lamp_map_clear(&map);
    check(!lamp_map_ready(&map) && lamp_map_pins(&map) == 0, "lamp map: empty is not ready and drives nothing");
    for (size_t row = 0; row < sizeof TAKEN / sizeof TAKEN[0]; row++) {
        check(!lamp_map_word(&map, TAKEN[row][0], TAKEN[row][1]), TAKEN[row][0]);
    }
    check(lamp_map_ready(&map) && map.invert && map.power_count == 2 && map.power[1][0] == 10 && map.power[1][1] == 0,
          "lamp map: flags and power enables land where the panel reads them");
    check(map.rgb.pclk_hz == 12500000 && map.rgb.hsync_idle_low && !map.rgb.vsync_idle_low && map.rgb.pclk_active_neg,
          "lamp map: rgb timing and its flags");
    unsigned long long want = 0;
    static const int PINS[] = {5, 6, 7, 8, 9, 10, 15, 38, 39, 40};
    for (size_t index = 0; index < sizeof PINS / sizeof PINS[0]; index++) {
        want |= 1ULL << PINS[index];
    }
    check(lamp_map_pins(&map) == want, "lamp map: bus, data and power enables are its pins");
    check(!lamp_map_word(&map, "sig", "1,2") && map.signals[2] == -1 && !(lamp_map_pins(&map) >> 38 & 1),
          "lamp map: a list sent again replaces the old one whole");
}

/* @req HW-92. The keys a drawn picture needs besides the pins. */
static void test_lamp_map_picture(void)
{
    lamp_map_t map;
    lamp_map_clear(&map);
    check(!lamp_map_word(&map, "bgr", "1") && !lamp_map_word(&map, "swap_bytes", "1") && !lamp_map_word(&map, "gap", "35,0")
          && map.bgr && map.swap_bytes && map.gap[0] == 35 && map.gap[1] == 0, "lamp map: colour order, byte swap and window gap");
}

/* One name on one bus: what is kept, whether it was cut, and whether the guard bytes after the map survived. */
static void check_lamp_controller(const char *name, bool cut, const char *kept, bool rgb)
{
    struct { lamp_map_t map; char guard[8]; } held;
    memset(held.guard, 0x5A, sizeof held.guard);
    lamp_map_clear(&held.map);
    check(!lamp_map_word(&held.map, "ctrl", name) && !lamp_map_word(&held.map, "bus", rgb ? "rgb" : "spi")
          && !lamp_map_word(&held.map, "sig", "1,2"), name);
    check(held.map.controller_cut == cut && !strcmp(held.map.controller, kept) && held.guard[0] == 0x5A && held.guard[7] == 0x5A,
          "lamp map: a name is kept to what the field holds, flagged when cut");
    bool ready = rgb || !cut;
    check(lamp_map_ready(&held.map) == ready && (ready || !strcmp(lamp_map_missing(&held.map), "ctrl")),
          "lamp map: a cut name leaves only an RGB map ready, and a refused one says ctrl");
}

/* @req HW-86. A '+'-joined controller keeps its first part and the map stays ready on RGB, never on a bus that picks a driver by name. */
static void test_lamp_map_controller(void)
{
    static const struct { const char *name; bool cut; const char *kept; } NAMES[] = {
        {"EK9716BD3+EK73002ACGB", true, "EK9716BD3"}, {"EK9716BD3", false, "EK9716BD3"}, {"ST7262", false, "ST7262"},
        {"ST7701", false, "ST7701"}, {"123456789012345", false, "123456789012345"},
        {"1234567890123456", true, "123456789012345"}, {"12345678901234567", true, "123456789012345"},
        {"0123456789012345678901234567890123456789012345678901234567890123", true, "012345678901234"},
    };
    for (size_t row = 0; row < sizeof NAMES / sizeof NAMES[0]; row++) {
        check_lamp_controller(NAMES[row].name, NAMES[row].cut, NAMES[row].kept, false);
        check_lamp_controller(NAMES[row].name, NAMES[row].cut, NAMES[row].kept, true);
    }
    lamp_map_t map;
    lamp_map_clear(&map);
    check(lamp_map_word(&map, "ctrl", "ST 7701") && lamp_map_word(&map, "ctrl", "ST7701;x") && lamp_map_word(&map, "ctrl", "+X")
          && lamp_map_word(&map, "ctrl", "") && !map.controller[0], "lamp map: a space, a ';', a leading '+' and nothing are refused");
    check(!panel_init_unavailable("ST7701") && !panel_init_unavailable("EK9716BD3") && panel_init_unavailable("gc9503"),
          "lamp map: GC9503 alone is an RGB controller whose init is missing");
}

/* @req HW-86. What the probe does not take, and what it keeps out but names. */
/* HW-107: shape=round is kept; any other shape, long or unknown, is kept out and never refuses the line */
static void test_lamp_map_shape(void)
{
    static const char *const OTHER[] = {"rectangle", "rect", "square", "a.very.long.shape"};
    for (size_t row = 0; row < sizeof OTHER / sizeof OTHER[0]; row++) {
        lamp_map_t map;
        lamp_map_clear(&map);
        check(!lamp_map_word(&map, "shape", OTHER[row]) && !strcmp(map.ignored, "shape"), OTHER[row]);
    }
    lamp_map_t map;
    lamp_map_clear(&map);
    check(!lamp_map_word(&map, "shape", "round") && !map.ignored[0], "shape=round is taken");
}

static void test_lamp_map_refused(void)
{
    static const char *const REFUSED[][2] = {
        {"bus", "i2c"}, {"sig", "1,2,49"}, {"data", "1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17"}, {"pwr", "15"},
        {"pwr", "15:2"}, {"pwr", "1:1,2:1,3:1,4:1,5:1"}, {"invert", "yes"}, {"ctrl", "ST7789\""}, {"w", "0"},
        {"rgb", "0,1,2,3,4,5,6,7"},
    };
    lamp_map_t map;
    lamp_map_clear(&map);
    for (size_t row = 0; row < sizeof REFUSED / sizeof REFUSED[0]; row++) {
        check(lamp_map_word(&map, REFUSED[row][0], REFUSED[row][1]) != NULL, REFUSED[row][1]);
    }
    check(!lamp_map_word(&map, "tsda", "18") && !lamp_map_word(&map, "hue", "1") && !strcmp(map.ignored, "tsda,hue"),
          "lamp map: other keys are kept out and named");
    static const signed char WHOLE[8] = {1, 2, 3, 4, 5, 6, 7, 8}, HALF[8] = {1, 2, 3, -1, 5, 6, 7, 8};
    signed char none[16] = {0};
    check(!lamp_map_word(&map, "bus", "qspi") && map.bus == PL_BUS_QSPI && !strcmp(pl_bus_name(PL_BUS_QSPI), "qspi")
          && pl_map_drivable(WHOLE, none, 0, PL_BUS_QSPI) && !pl_map_drivable(HALF, none, 0, PL_BUS_QSPI),
          "lamp map: a QSPI map needs its clock and all four data lines");
}

/* Each key and value pair is taken by the map. */
static void map_words_taken(lamp_map_t *map, const char *const (*words)[2], size_t count)
{
    for (size_t row = 0; row < count; row++) {
        check(!lamp_map_word(map, words[row][0], words[row][1]), words[row][0]);
    }
}

/* @req HW-152. The Tab5's expander keys as the setup line writes them: stored, the I2C pair counted among the map's pins, a refusal kept whole. */
static void test_lamp_map_expander(void)
{
    lamp_map_t map;
    lamp_map_clear(&map);
    check(map.expander_low == -1 && map.expander_bus[0] == -1 && map.expander_pins[3] == -1 && !map.expander[0], "expander: unstated is unstated");
    static const char *const TAB5[][2] = {
        {"exp", "PI4IOE5V6408"}, {"expa", "67"}, {"expbus", "31,32"}, {"expio", "-1,4,-1,5,-1,-1,-1"}, {"explow", "10"}, {"expup", "2"},
        {"exhold", "0x44:0:1"},
    };
    map_words_taken(&map, TAB5, sizeof TAB5 / sizeof TAB5[0]);
    check(!strcmp(map.expander, "PI4IOE5V6408") && map.expander_address == 67 && map.expander_bus[1] == 32 && map.expander_pins[1] == 4
          && map.expander_pins[3] == 5, "expander: the chip, address, pair and pins land in their fields");
    check(map.expander_low == 10 && map.expander_pull_up == 2 && !strcmp(map.expander_holds, "0x44:0:1") && !map.ignored[0],
          "expander: the polarity, pull-up and holds land, and no key is ignored");
    check(lamp_map_pins(&map) == (1ULL << 31 | 1ULL << 32), "expander: only the I2C pair is a GPIO of the map");
    static const char *const REFUSED[][2] = {
        {"expio", "16"}, {"expio", "1,2,3,4,5,6,7,8"}, {"expbus", "49,1"}, {"expa", "128"}, {"explow", "-1"}, {"exhold", "0x44:0:1;"},
        {"exhold", "0x44:0:1,0x44:0:1,0x44:0:1,0x44:0:1,0x44:0:1"}, {"exp", "PI4 IOE"},
    };
    for (size_t row = 0; row < sizeof REFUSED / sizeof REFUSED[0]; row++) {
        check(lamp_map_word(&map, REFUSED[row][0], REFUSED[row][1]) != NULL, REFUSED[row][1]);
    }
    check(!strcmp(map.expander_holds, "0x44:0:1") && map.expander_address == 67, "expander: a refused value leaves the stored one");
}

/* @req HW-154. The Tab5's map: a DSI link, a timing, no reset GPIO (the expander resets it); each lacking piece is named. */
static void test_lamp_map_dsi(void)
{
    lamp_map_t map;
    lamp_map_clear(&map);
    static const char *const TAB5[][2] = {
        {"ctrl", "ST7123"}, {"bus", "dsi"}, {"w", "720"}, {"h", "1280"}, {"sig", "-1,22"}, {"dsi", "2,1000,3,2500"},
    };
    map_words_taken(&map, TAB5, sizeof TAB5 / sizeof TAB5[0]);
    check(map.bus == PL_BUS_DSI && map.dsi_link[0] == 2 && map.dsi_link[1] == 1000 && map.dsi_link[2] == 3 && map.dsi_link[3] == 2500,
          "dsi: the link lands in its fields");
    check(lamp_map_missing(&map) && !strcmp(lamp_map_missing(&map), "rgb"), "dsi: a map without its timing is not ready");
    check(!lamp_map_word(&map, "rgb", "70000000,2,40,40,2,8,220,0") && !lamp_map_missing(&map), "dsi: the timing makes it ready though sig[0] is none");
    lamp_map_clear(&map);
    lamp_map_word(&map, "ctrl", "ST7123");
    lamp_map_word(&map, "bus", "dsi");
    lamp_map_word(&map, "rgb", "70000000,2,40,40,2,8,220,0");
    check(lamp_map_missing(&map) && !strcmp(lamp_map_missing(&map), "dsi"), "dsi: a map without its link is not ready");
    check(lamp_map_word(&map, "dsi", "2,1000,3") == NULL && map.dsi_link[3] == -1, "dsi: a short list leaves the rest unstated");
    check(lamp_map_word(&map, "dsi", "2,5000,3,2500") != NULL, "dsi: a link out of range is refused");
}

/* ---- HW-87: an XPT2046 on SPI ------------------------------------------- */

/* How a fresh part judges one sample seen twice: a light press needs the second. */
static bool pressed_twice(const xpt2046_sample_t *sample)
{
    xpt2046_rule_t press = {0};
    xpt2046_sample_press(&press, sample);
    return xpt2046_sample_press(&press, sample) == XPT2046_DOWN;
}

/* @req HW-87 @req HW-277. The probe reads a press by the panel's rule; a line stuck at a rail is neither at rest nor pressed. */
static void test_xpt2046_pressure(void)
{
    const xpt2046_sample_t rest = {2, 4093, 0, 0}, pressed = {480, 3350, 2010, 1890};
    const xpt2046_sample_t stuck_low = {0, 0, 0, 0}, stuck_high = {4095, 4095, 4095, 4095};
    const xpt2046_sample_t below = {0, 3696, 2000, 2000}, at = {0, 3695, 2000, 2000}, rail = {480, 3350, 4080, 1890};
    check(xpt2046_at_rest(&rest) && !pressed_twice(&rest), "xpt2046: untouched reads at rest");
    check(!xpt2046_at_rest(&pressed) && pressed_twice(&pressed), "xpt2046: a press reads pressed");
    check(!xpt2046_at_rest(&stuck_low) && !pressed_twice(&stuck_low), "xpt2046: MISO stuck low is neither");
    check(!xpt2046_at_rest(&stuck_high) && !pressed_twice(&stuck_high), "xpt2046: MISO stuck high is neither");
    check(xpt2046_at_rest(&below) && !xpt2046_at_rest(&at) && pressed_twice(&at), "xpt2046: a controller is at rest under Z1 + 4095 - Z2 = 400");
    check(!pressed_twice(&rail), "xpt2046: X within 50 counts of a rail is not a press");
    check(pin_read_only(PL_CHIP_ESP32, 36) && pin_read_only(PL_CHIP_ESP32, 34) && !pin_read_only(PL_CHIP_ESP32, 33)
          && !pin_read_only(PL_CHIP_S3, 36) && pl_pin_reserved(PL_CHIP_ESP32, 0, 36),
          "xpt2046: ESP32 34-39 stay reserved for driving and are read-only for watching");
}

/* @req HW-87. Present needs rest, a press and a release; each missing part is named. */
static void test_xpt2046_verdict(void)
{
    const xpt2046_tally_t present = {16, 16, 28, 30, 16, 16}, silent = {3, 16, 0, 0, 0, 0};
    const xpt2046_tally_t unpressed = {16, 16, 14, 30, 16, 16}, held = {16, 16, 30, 30, 11, 16};
    const xpt2046_tally_t edge = {12, 16, 15, 30, 12, 16};
    check(xpt2046_verdict(&present) == XPT2046_PRESENT, "xpt2046: rest, press, release is present");
    check(xpt2046_verdict(&silent) == XPT2046_SILENT && !xpt2046_answers_at_rest(&silent),
          "xpt2046: a CS mostly not at rest is silent");
    check(xpt2046_verdict(&unpressed) == XPT2046_NOT_PRESSED, "xpt2046: under half pressed while held");
    check(xpt2046_verdict(&held) == XPT2046_NOT_RELEASED, "xpt2046: still pressed after release");
    check(xpt2046_verdict(&edge) == XPT2046_PRESENT, "xpt2046: three quarters at rest and half pressed suffice");
    check(!strcmp(xpt2046_verdict_name(XPT2046_NOT_RELEASED), "not_released"), "xpt2046: verdict names");
}

/* esp_lcd_touch's own transform: mirror against the native maxima, then swap. */
static void touch_to_configured(const xpt2046_frame_t *frame, int native_x, int native_y, int *x, int *y)
{
    int width = frame->swap_xy ? frame->height : frame->width, height = frame->swap_xy ? frame->width : frame->height;
    native_x = frame->mirror_x ? width - native_x : native_x;
    native_y = frame->mirror_y ? height - native_y : native_y;
    *x = frame->swap_xy ? native_y : native_x;
    *y = frame->swap_xy ? native_x : native_y;
}

/* A glass whose raw counts run 369..3862 and 3820..557 along native x and y, crossed when `crossed`. */
static void glass_raw(const xpt2046_frame_t *frame, bool crossed, int x, int y, int *raw_x, int *raw_y)
{
    int width = frame->swap_xy ? frame->height : frame->width, height = frame->swap_xy ? frame->width : frame->height;
    for (int native_x = 0; native_x < width; native_x++) {
        for (int native_y = 0; native_y < height; native_y++) {
            int at_x, at_y;
            touch_to_configured(frame, native_x, native_y, &at_x, &at_y);
            if (at_x == x && at_y == y) {
                int along_x = 369 + (3862 - 369) * native_x / (width - 1);
                int along_y = 3820 + (557 - 3820) * native_y / (height - 1);
                *raw_x = crossed ? along_y : along_x;
                *raw_y = crossed ? along_x : along_y;
                return;
            }
        }
    }
    *raw_x = *raw_y = -1;
}

/* @req HW-87. Four corner taps, fitted, then read through the panel's xpt_apply and esp_lcd_touch land on their targets. */
static void test_xpt2046_corner_fit(void)
{
    int worst = 0, fitted = 0;
    for (int shape = 0; shape < 16; shape++) {
        xpt2046_frame_t frame = {240, 320, shape & 1, (shape & 2) != 0, (shape & 4) != 0};
        if (frame.swap_xy) {
            frame = (xpt2046_frame_t) {320, 240, true, frame.mirror_x, frame.mirror_y};
        }
        bool crossed = (shape & 8) != 0;
        xpt2046_tap_t taps[4];
        for (int corner = 0; corner < 4; corner++) {
            taps[corner].target_x = corner & 1 ? frame.width - 24 : 24;
            taps[corner].target_y = corner & 2 ? frame.height - 24 : 24;
            glass_raw(&frame, crossed, taps[corner].target_x, taps[corner].target_y, &taps[corner].raw_x,
                      &taps[corner].raw_y);
        }
        xpt_cal_t fit;
        if (!xpt2046_corner_fit(&frame, taps, &fit)) {
            checkf(false, "xpt2046: shape %d did not fit", shape);
            continue;
        }
        fitted++;
        checkf(fit.swap == crossed, "xpt2046: shape %d swap %d, glass crossed %d", shape, fit.swap, crossed);
        xpt_cal_t panel_fit = {fit.x0, fit.x1, fit.y0, fit.y1, fit.swap};
        int width = frame.swap_xy ? frame.height : frame.width, height = frame.swap_xy ? frame.width : frame.height;
        for (int corner = 0; corner < 4; corner++) {
            uint16_t native_x, native_y;
            int x, y;
            xpt_apply(&panel_fit, width, height, (uint16_t) taps[corner].raw_x, (uint16_t) taps[corner].raw_y,
                      &native_x, &native_y);
            touch_to_configured(&frame, native_x, native_y, &x, &y);
            int applied_x, applied_y;
            xpt2046_apply(&frame, &fit, taps[corner].raw_x, taps[corner].raw_y, &applied_x, &applied_y);
            checkf(applied_x == x && applied_y == y, "xpt2046: shape %d corner %d applies to %d,%d, the panel's chain to %d,%d", shape, corner,
                   applied_x, applied_y, x, y);
            int miss = abs(x - taps[corner].target_x) + abs(y - taps[corner].target_y);
            worst = miss > worst ? miss : worst;
        }
    }
    checkf(fitted == 16 && worst <= 3, "xpt2046: %d of 16 shapes fitted, worst corner off by %d px", fitted, worst);

    const xpt2046_frame_t upright = {240, 320, false, false, false};
    xpt2046_tap_t still[4] = {{24, 24, 2000, 2000}, {216, 24, 2000, 2000}, {24, 296, 2000, 2000},
                              {216, 296, 2000, 2000}};
    xpt_cal_t fit;
    check(!xpt2046_corner_fit(&upright, still, &fit), "xpt2046: taps whose counts never move are refused");
    xpt2046_tap_t slipped[4] = {{24, 24, 400, 3700}, {216, 24, 3800, 3700}, {24, 296, 3600, 700},
                                {216, 296, 3800, 700}};
    check(!xpt2046_corner_fit(&upright, slipped, &fit), "xpt2046: a tap that slipped across the glass is refused");
    xpt2046_tap_t narrow[4] = {{24, 24, 1900, 2100}, {216, 24, 2100, 2100}, {24, 296, 1900, 1900},
                               {216, 296, 2100, 1900}};
    check(!xpt2046_corner_fit(&upright, narrow, &fit), "xpt2046: a span under 400 counts is refused");
}

/* @req HW-280. A press is its middle: the landing, the lift and a stray sample move nothing. */
static void test_xpt2046_press_point(void)
{
    xpt2046_press_t press = {.count = 0};
    int x = -1, y = -1;
    check(!xpt2046_press_point(&press, &x, &y), "xpt2046 press: none is no point");
    for (int sample = 0; sample < 100; sample++) {
        bool edge = sample < 2, stray = sample == 9 || sample == 10;
        xpt2046_press_add(&press, &(xpt2046_sample_t) {800, 3000, 2000 + sample % 3 - 1 + (edge ? 900 : 0) + (stray ? -1500 : 0), 1000 + (edge ? -400 : 0)});
    }
    check(press.count == XPT2046_PRESS_SAMPLES && xpt2046_press_point(&press, &x, &y) && abs(x - 2000) <= 1 && y == 1000,
          "xpt2046 press: a long one is its first samples' median, whatever lands, lifts or strays");
    press.count = 0;
    xpt2046_press_add(&press, &(xpt2046_sample_t) {800, 3000, 700, 900});
    check(xpt2046_press_point(&press, &x, &y) && x == 700 && y == 900, "xpt2046 press: one sample is its own point");
}

/* A person's taps on a glass: `aim` pixels of spread an axis, the glass `turned` (radians); deterministic. */
static double spread_draw(unsigned *seed)
{
    double sum = 0;   /* twelve uniform draws: a normal one, near enough */
    for (int draw = 0; draw < 12; draw++) {
        *seed = *seed * 1664525u + 1013904223u;
        sum += (*seed >> 8) / 16777216.0;
    }
    return sum - 6;
}

static void glass_read(int width, int height, double x, double y, double turned, int *raw_x, int *raw_y)
{
    double across = x - width / 2.0, down = y - height / 2.0;
    double real_x = width / 2.0 + across - down * turned, real_y = height / 2.0 + down + across * turned;
    *raw_x = (int) (369 + 3493 * real_x / (width - 1) + 0.5);
    *raw_y = (int) (3820 - 3263 * real_y / (height - 1) + 0.5);
}

static void aimed_taps(const xpt2046_frame_t *frame, double aim, double turned, unsigned *seed, xpt2046_tap_t taps[4])
{
    for (int corner = 0; corner < 4; corner++) {
        touch_mark_centre(corner, frame->width, frame->height, false, &taps[corner].target_x, &taps[corner].target_y);
        glass_read(frame->width, frame->height, taps[corner].target_x + aim * spread_draw(seed), taps[corner].target_y + aim * spread_draw(seed), turned,
                   &taps[corner].raw_x, &taps[corner].raw_y);
    }
}

/* @req HW-280. The smallest key is 6.5 mm, so a tap may be read 3.25 mm off. With a finger's own spread at a point (1 mm an axis: Bi, Li, Zhai,
 * CHI 2013) and a glass laid half a degree askew, 95 of 100 fits read every corner of the screen that well, on 2.4, 3.5 and 7 inches. */
static void test_xpt2046_aim(void)
{
    static const struct { const char *name; int width, height; double density; } GLASS[] = {
        {"2.4 in", 240, 320, 6.54}, {"3.5 in", 320, 480, 6.54}, {"7 in", 800, 480, 5.19},
    };
    for (int size = 0; size < 3; size++) {
        xpt2046_frame_t frame = {GLASS[size].width, GLASS[size].height, false, false, false};
        int limit = (int) (2.5 * GLASS[size].density), good = 0, fitted = 0, again = 0, off;
        unsigned seed = 7;
        for (int person = 0; person < 1000; person++) {
            xpt2046_tap_t taps[4];
            xpt_cal_t fit;
            aimed_taps(&frame, GLASS[size].density, 0.0087, &seed, taps);
            again += xpt2046_worst_tap(&frame, taps, limit, 0, &off) >= 0;
            if (!xpt2046_corner_fit(&frame, taps, &fit)) {
                continue;
            }
            fitted++;
            double worst = 0;
            for (int corner = 0; corner < 4; corner++) {
                int x = corner & 1 ? frame.width - 5 : 4, y = corner & 2 ? frame.height - 5 : 4, raw_x, raw_y, read_x, read_y;
                glass_read(frame.width, frame.height, x, y, 0.0087, &raw_x, &raw_y);
                xpt2046_apply(&frame, &fit, raw_x, raw_y, &read_x, &read_y);
                double square = (double) (read_x - x) * (read_x - x) + (double) (read_y - y) * (read_y - y);
                worst = square > worst ? square : worst;
            }
            good += worst <= 3.25 * 3.25 * GLASS[size].density * GLASS[size].density;
        }
        checkf(fitted == 1000 && good >= 950 && again <= 50, "xpt2046 aim: %s: %d of 1000 fitted, %d within 3.25 mm at all four corners, %d asked again",
               GLASS[size].name, fitted, good, again);
    }
}

/* @req HW-280. The corner that slipped is the one asked again, whichever it is and however the picture is turned; an askew glass is no slip. */
static void test_xpt2046_worst(void)
{
    int named = 0, off;
    for (int shape = 0; shape < 8; shape++) {
        xpt2046_frame_t frame = {320, 480, shape & 1, (shape & 2) != 0, (shape & 4) != 0};
        for (int corner = 0; corner < 4; corner++) {
            unsigned seed = 3;
            xpt2046_tap_t taps[4];
            aimed_taps(&frame, 0, 0, &seed, taps);
            check(xpt2046_worst_tap(&frame, taps, 3, 0, &off) == -1, "xpt2046 worst: four clean taps name none");
            taps[corner].raw_x += 400;
            taps[corner].raw_y -= 300;
            named += xpt2046_worst_tap(&frame, taps, 16, 0, &off) == corner;
            check(xpt2046_worst_tap(&frame, taps, 16, 1u << corner, &off) != corner, "xpt2046 worst: a corner asked again is not named again");
        }
    }
    checkf(named == 32, "xpt2046 worst: %d of 32 slipped corners named", named);
    xpt2046_frame_t wide = {800, 480, false, false, false};
    unsigned seed = 3;
    xpt2046_tap_t taps[4];
    aimed_taps(&wide, 0, 0.0175, &seed, taps);
    checkf(xpt2046_worst_tap(&wide, taps, 13, 0, &off) == -1 && off >= 5, "xpt2046 worst: 7 in, one degree askew, %d px off, is within the limit", off);
    taps[2].raw_x += 2600;   /* a slip so wide that no fit is made still names its corner */
    taps[2].raw_y += 2600;
    xpt_cal_t fit;
    check(!xpt2046_corner_fit(&wide, taps, &fit) && xpt2046_worst_tap(&wide, taps, 13, 0, &off) == 2, "xpt2046 worst: a slip that refuses the fit is named");
}

/* One way a panel is wired, keyed, mounted, shown and its glass laid. */
typedef struct {
    board_io_flip_t wiring, keys;
    int mount, shown, lies;
} panel_way_t;

enum { WAY_WIDTH = 240, WAY_HEIGHT = 320, WAY_POINTS = 6 };

static void way_point(int point, int *x, int *y)
{
    touch_mark_centre(point, WAY_WIDTH, WAY_HEIGHT, false, x, y);
    if (point > 3) {
        *x = point == 4 ? 60 : 200;
        *y = point == 4 ? 210 : 90;
    }
}

static void way_raw(int lies, int x, int y, int *raw_x, int *raw_y)
{
    int across = x * 3400 / (WAY_WIDTH - 1), down = y * 3400 / (WAY_HEIGHT - 1);
    across = lies & 1 ? 3700 - across : 300 + across;
    down = lies & 2 ? 3700 - down : 300 + down;
    *raw_x = lies & 4 ? down : across;
    *raw_y = lies & 4 ? across : down;
}

static bool way_fit(const panel_way_t *way, xpt_cal_t *fit)
{
    board_io_flip_t drawn = board_io_touch_flip(way->wiring, way->keys, way->mount, 0);   /* the probe's touch_frame() */
    xpt2046_frame_t frame = {WAY_WIDTH, WAY_HEIGHT, drawn.swap_xy, drawn.mirror_x, drawn.mirror_y};
    xpt2046_tap_t taps[4];
    for (int point = 0; point < 4; point++) {
        way_point(point, &taps[point].target_x, &taps[point].target_y);
        way_raw(way->lies, taps[point].target_x, taps[point].target_y, &taps[point].raw_x, &taps[point].raw_y);
    }
    return xpt2046_corner_fit(&frame, taps, fit);
}

/* How far, in pixels, the panel reads a press at `point` from it: panel_xpt2046_open()'s frame, xpt_apply, esp_lcd_touch's mirror and swap. */
static int way_miss(const panel_way_t *way, const xpt_cal_t *fit, int point)
{
    int x, y, raw_x, raw_y;
    way_point(point, &x, &y);
    way_raw(way->lies, x, y, &raw_x, &raw_y);
    bool across = board_io_touch_across(way->wiring.swap_xy != way->keys.swap_xy, way->mount);
    uint16_t native_x, native_y;
    xpt_apply(fit, across ? WAY_HEIGHT : WAY_WIDTH, across ? WAY_WIDTH : WAY_HEIGHT, (uint16_t) raw_x, (uint16_t) raw_y, &native_x, &native_y);
    int read_x = native_x, read_y = native_y;
    board_io_touch_read(way->wiring, way->keys, way->mount, way->shown, WAY_WIDTH, WAY_HEIGHT, &read_x, &read_y);
    board_io_area_t lands = board_io_area_turned((board_io_area_t) {read_x, read_y, read_x, read_y}, way->shown, WAY_WIDTH, WAY_HEIGHT);
    return abs(lands.x1 - x) + abs(lands.y1 - y);
}

/* @req HW-280 @req HW-191. The probe's fit, handed on as tcal, reads a press at the pixel under it on the panel, under every picture wiring, touch-only
 * key setting, mounting and shown rotation and every way the glass can lie. */
static void test_xpt2046_handed_on(void)
{
    int worst = 0, fitted = 0;
    for (int bits = 0; bits < 8192; bits++) {
        panel_way_t way = {{bits & 1, bits & 2, bits & 4}, {bits & 8, bits & 16, bits & 32}, (bits >> 6 & 3) * 90, (bits >> 8 & 3) * 90, bits >> 10};
        xpt_cal_t fit;
        fitted += way_fit(&way, &fit);
        for (int point = 0; point < WAY_POINTS; point++) {
            int miss = way_miss(&way, &fit, point);
            worst = miss > worst ? miss : worst;
        }
    }
    checkf(fitted == 8192 && worst <= 4, "xpt2046 handed on: %d of 8192 ways fitted, worst press %d px off", fitted, worst);
}

/* One CS's samples from a replay, and what the fixture expects of it. */
typedef struct {
    int chip_select;
    char expected[16];
    xpt2046_tally_t tally;
    xpt2046_rule_t press;
} replay_entry_t;

typedef struct {
    replay_entry_t entries[4];
    int count, samples, interrupt_pin;
    char interrupt_expected[16];
    xpt2046_tally_t interrupt;
} replay_t;

static void replay_count(xpt2046_tally_t *tally, const char *phase, bool rest, bool pressed)
{
    bool idle = !strcmp(phase, "idle"), held = !strcmp(phase, "held");
    *(idle ? &tally->idle_count : held ? &tally->held_count : &tally->released_count) += 1;
    *(idle ? &tally->idle_at_rest : held ? &tally->held_pressed : &tally->released_at_rest) += held ? pressed : rest;
}

/* One line of the fixture: an expectation, or a sample tallied as the probe tallies it. */
static void replay_line(replay_t *replay, const char *line)
{
    char phase[16];
    int chip_select, z1, z2, x, y, level = 1;
    if (sscanf(line, "{\"_expect\":{\"int\":%d,\"follows\":\"%15[a-z_]\"", &replay->interrupt_pin,
               replay->interrupt_expected) == 2) {
        return;
    }
    if (sscanf(line, "{\"_expect\":{\"cs\":%d,\"verdict\":\"%15[a-z_]\"", &chip_select, phase) == 2) {
        if (replay->count < 4) {
            replay->entries[replay->count].chip_select = chip_select;
            strcpy(replay->entries[replay->count++].expected, phase);
        }
        return;
    }
    if (sscanf(line, "{\"t\":\"xpt2046\",\"phase\":\"%15[a-z]\",\"cs\":%d,\"s\":[%d,%d,%d,%d],\"int\":[%d", phase,
               &chip_select, &z1, &z2, &x, &y, &level) < 6) {
        return;
    }
    const xpt2046_sample_t sample = {z1, z2, x, y};
    for (int index = 0; index < replay->count; index++) {
        if (replay->entries[index].chip_select == chip_select) {
            replay->samples++;
            replay_count(&replay->entries[index].tally, phase, xpt2046_at_rest(&sample),
                         xpt2046_sample_press(&replay->entries[index].press, &sample) != XPT2046_UP);
            if (index == 0) {   /* INT is read once a round, before the first CS */
                replay_count(&replay->interrupt, phase, level == 1, level == 0);
            }
        }
    }
}

/* @req HW-87. vectors/xpt2046_samples.jsonl, as the probe prints it, tallied and judged as the probe does. */
static void test_xpt2046_replay(void)
{
    FILE *file = fopen("vectors/xpt2046_samples.jsonl", "r");
    if (!file) {
        check(false, "xpt2046: vectors/xpt2046_samples.jsonl is readable (run from probe/test)");
        return;
    }
    replay_t replay;
    memset(&replay, 0, sizeof replay);
    replay.interrupt_pin = -1;
    char line[256];
    while (fgets(line, sizeof line, file)) {
        replay_line(&replay, line);
    }
    fclose(file);
    checkf(replay.count >= 2 && replay.samples > 100, "xpt2046 replay: %d chip selects, %d samples", replay.count,
           replay.samples);
    for (int index = 0; index < replay.count; index++) {
        const replay_entry_t *entry = &replay.entries[index];
        const char *verdict = xpt2046_verdict_name(xpt2046_verdict(&entry->tally));
        checkf(!strcmp(verdict, entry->expected), "xpt2046 replay: cs %d is %s, expected %s", entry->chip_select,
               verdict, entry->expected);
    }
    const char *follows = xpt2046_verdict_name(xpt2046_verdict(&replay.interrupt));
    checkf(replay.interrupt_pin >= 0 && !strcmp(follows, replay.interrupt_expected),
           "xpt2046 replay: INT %d is %s, expected %s", replay.interrupt_pin, follows, replay.interrupt_expected);
}

/* @req HW-163: the F has no symmetry, so the eight turns and mirrors of it are eight different pictures. */
#define LETTER_SIDE 36
static void letter_picture(char picture[LETTER_SIDE][LETTER_SIDE + 1], bool swap, bool mirror_x, bool mirror_y)
{
    for (int y = 0; y < LETTER_SIDE; y++) {
        for (int x = 0; x < LETTER_SIDE; x++) {
            int across = swap ? y : x, down = swap ? x : y;   /* the driver swaps first, then mirrors the result */
            int to_x = mirror_x ? LETTER_SIDE - 1 - across : across, to_y = mirror_y ? LETTER_SIDE - 1 - down : down;
            picture[to_y][to_x] = board_io_letter_covers(LETTER_SIDE, LETTER_SIDE, x, y) ? '#' : '.';
        }
        picture[y][LETTER_SIDE] = '\0';
    }
}

static void test_letter_is_asymmetric(void)
{
    static char pictures[8][LETTER_SIDE][LETTER_SIDE + 1];
    board_io_letter_rect_t rects[BOARD_IO_LETTER_RECTS];
    board_io_letter_rects(LETTER_SIDE, LETTER_SIDE, rects);
    check(rects[0].x >= 0 && rects[1].x + rects[1].width <= LETTER_SIDE && rects[0].y + rects[0].height <= LETTER_SIDE, "the F fits the screen");
    for (int turn = 0; turn < 8; turn++) {
        letter_picture(pictures[turn], turn & 4, turn & 2, turn & 1);
    }
    for (int first = 0; first < 8; first++) {
        for (int second = first + 1; second < 8; second++) {
            check(memcmp(pictures[first], pictures[second], sizeof pictures[first]) != 0, "no two of the eight turns look alike");
        }
    }
    check(!board_io_letter_covers(LETTER_SIDE, LETTER_SIDE, 0, 0) && board_io_letter_covers(LETTER_SIDE, LETTER_SIDE, LETTER_SIDE / 2 - 4, LETTER_SIDE / 2), "the F sits in the middle, the corner is black");
}

/* @req HW-107 */
static void test_touch_reach(void)
{
    int x, y;
    touch_mark_centre(0, 480, 480, false, &x, &y);
    check(x == 24 && y == 24, "touch: the top-left mark's centre is 24, 24");
    touch_mark_centre(3, 480, 480, false, &x, &y);
    check(x == 456 && y == 456, "touch: the bottom-right mark's centre is 24 px in from each edge");
    /* HW-107: on a round glass every mark lies wholly inside the circle, and one mark's centre is out of its neighbour's reach */
    static const int ROUND[] = {240, 360, 412, 466, 720, 800};
    for (size_t size = 0; size < sizeof ROUND / sizeof ROUND[0]; size++) {
        int side = ROUND[size], inside = 1;
        for (int corner = 0; corner < 4; corner++) {
            touch_mark_centre(corner, side, side, true, &x, &y);
            long across = labs(2L * x - side) + 2 * TOUCH_SQUARE_HALF, down = labs(2L * y - side) + 2 * TOUCH_SQUARE_HALF;
            inside = inside && across * across + down * down <= (long) side * side;
        }
        check(inside, "touch: round, the whole square is inside the circle");
        check(side - 2 * (TOUCH_SQUARE_HALF + touch_mark_inset(side, side, true)) > touch_reach(side, side, 0, 0), "touch: round, neighbouring marks are out of reach of each other");
    }
    check(touch_reach(480, 480, 0, 0) == 59, "touch: no size is 150 dpi, 24 + 35 px");
    check(touch_reach(480, 480, 71, 0) == 24 + 40, "touch: the width in millimetres wins: 6.7 px a mm, 6 mm");
    check(touch_reach(480, 480, 0, 102) == 24 + 40, "touch: the diagonal over 102 mm: 6.65 px a mm");
    check(touch_reach(480, 480, 71, 102) == touch_reach(480, 480, 71, 0), "touch: the width is believed over the diagonal");
    check(touch_within(0, 0, 0) && touch_within(3, 4, 5) && !touch_within(4, 4, 5), "touch: within is the Euclidean distance, the edge included");
    check(touch_within(-5, 0, 5) && !touch_within(-6, 0, 5) && !touch_within(1280, 720, 100), "touch: a tap across the glass is a long way off");
    check(!touch_within(240, 240, touch_reach(480, 480, 71, 102)), "touch: a tap at the centre of a 480x480 glass misses a corner mark");
}

/* @req WEB-106: the ramps as a glass shows them, faultless or with one fault planted; each fault must fail the picture's check. */
enum { GLASS_TRUE, GLASS_INVERTED, GLASS_RED_BLUE, GLASS_MIRRORED };
static const uint16_t RAMP_FULL_WORDS[3] = {0xF800, 0x07E0, 0x001F};

static uint16_t glass_pixel(int width, int height, int x, int y, int fault)
{
    uint16_t word = pl_ramps_pixel(width, height, fault == GLASS_MIRRORED ? width - 1 - x : x, y);
    if (fault == GLASS_INVERTED) {
        return (uint16_t) ~word;
    }
    return fault == GLASS_RED_BLUE ? (uint16_t) ((word & 0x07E0) | (word >> 11) | (word << 11)) : word;
}

/* The row each full colour first shows on, top down; false when a lit pixel lies outside the inscribed circle. */
static bool ramp_lines(int width, int height, int fault, int line[3])
{
    int side = width < height ? width : height;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint16_t word = glass_pixel(width, height, x, y, fault);
            long across = 2L * x + 1 - width, down = 2L * y + 1 - height;
            if (word && across * across + down * down > (long) side * side) {
                return false;
            }
            for (int channel = 0; channel < 3; channel++) {
                line[channel] = line[channel] < 0 && word == RAMP_FULL_WORDS[channel] ? y : line[channel];
            }
        }
    }
    return true;
}

/* Walking left from the full end along `y`: the x where the ramp is black, or -1 unless it passes every level of its channel on the way. */
static int ramp_black_end(int width, int height, int fault, int channel, int y)
{
    int full = width - 1, levels = 0, previous = 1 << 6;
    while (full >= 0 && glass_pixel(width, height, full, y, fault) != RAMP_FULL_WORDS[channel]) {
        full--;
    }
    for (int x = full; x >= 0; x--) {
        uint16_t word = glass_pixel(width, height, x, y, fault);
        int level = word / (RAMP_FULL_WORDS[channel] & -RAMP_FULL_WORDS[channel]);
        if (word & ~RAMP_FULL_WORDS[channel] || level > previous) {
            return -1;
        }
        levels += level < previous;
        previous = level;
        if (level == 0) {
            return levels == (channel == 1 ? 64 : 32) ? x : -1;
        }
    }
    return -1;
}

/* The height of the white label left of `black_end` around row `y`. */
static int label_height(int width, int height, int fault, int y, int black_end)
{
    int side = width < height ? width : height, top = height, bottom = -1;
    for (int row = y - side / 16; row <= y + side / 16; row++) {
        for (int x = 0; x < black_end; x++) {
            if (glass_pixel(width, height, x, row, fault) == 0xFFFF) {
                top = row < top ? row : top;
                bottom = row > bottom ? row : bottom;
            }
        }
    }
    return bottom - top + 1;
}

/* The first way the picture is not what the page's reference shows, or NULL. */
static const char *ramps_fault(int width, int height, int fault)
{
    int side = width < height ? width : height, line[3] = {-1, -1, -1}, zero_above = 0;
    if (!ramp_lines(width, height, fault, line)) {
        return "a lit pixel lies outside the inscribed circle";
    }
    if (line[0] < 0 || line[1] <= line[0] || line[2] <= line[1]) {
        return "the full red, green and blue ramps are not there from the top in that order";
    }
    for (int channel = 0; channel < 3; channel++) {
        int black_end = ramp_black_end(width, height, fault, channel, line[channel]);
        if (black_end < 0) {
            return "a ramp does not climb through every level from black to full, left to right";
        }
        for (int y = 0; channel == 0 && y < line[0] - side / 16; y++) {
            zero_above += glass_pixel(width, height, black_end, y, fault) == 0xFFFF || glass_pixel(width, height, black_end + side / 40, y, fault) == 0xFFFF;
        }
        if (label_height(width, height, fault, line[channel], black_end) < side / 12 || (channel == 0 && !zero_above)) {
            return "a ramp's black end has no label beside it, or the first has no 0 above it";
        }
    }
    return NULL;
}

static void test_ramps(void)
{
    static const int SIZES[3][2] = {{240, 240}, {320, 240}, {480, 480}};
    for (int size = 0; size < 3; size++) {
        int width = SIZES[size][0], height = SIZES[size][1];
        const char *found = ramps_fault(width, height, GLASS_TRUE);
        checkf(!found, "ramps %dx%d: %s", width, height, found ? found : "");
        for (int fault = GLASS_INVERTED; fault <= GLASS_MIRRORED; fault++) {
            checkf(ramps_fault(width, height, fault) != NULL, "ramps %dx%d: planted fault %d passes the check", width, height, fault);
        }
    }
}

/* @req HW-163: the F lies inside the inscribed circle, so a round glass shows all of it. */
static void test_letter_inside_round(void)
{
    static const int SIDES[] = {240, 320, 480};
    for (int index = 0; index < 3; index++) {
        int side = SIDES[index], outside = 0, covered = 0;
        for (int y = 0; y < side; y++) {
            for (int x = 0; x < side; x++) {
                long across = 2L * x + 1 - side, down = 2L * y + 1 - side;
                bool lit = board_io_letter_covers(side, side, x, y);
                covered += lit;
                outside += lit && across * across + down * down > (long) side * side;
            }
        }
        checkf(!outside && covered * 5 > side * side, "letter %d: %d of %d F pixels outside the round area, or the F under a fifth of it", side, outside, covered);
    }
}

/* @req HW-8 */
static void test_picture_clock(void)
{
    pl_at_t at = PL_AT_SLOW;
    check(pl_at_parse("gentle", &at) && at == PL_AT_GENTLE && pl_at_parse("slow", &at) && at == PL_AT_SLOW
          && pl_at_parse("firmware", &at) && at == PL_AT_FIRMWARE && !strcmp(pl_at_name(at), "firmware"), "the three settings by name");
    check(!pl_at_parse("", &at) && !pl_at_parse("strong", &at) && at == PL_AT_FIRMWARE, "any other word is none, and changes nothing");
    static const struct { pl_at_t at; int firmware_hz, frame_clocks, expected; } ROWS[] = {
        {PL_AT_GENTLE, 40000000, 0, 10000000}, {PL_AT_SLOW, 40000000, 0, 5000000},  {PL_AT_FIRMWARE, 40000000, 0, 40000000},
        {PL_AT_GENTLE, 2000000, 0, 2000000},   {PL_AT_SLOW, 2000000, 0, 2000000},   {PL_AT_FIRMWARE, 2000000, 0, 2000000},
        /* RGB: 800x480 (487200 clocks a frame) slows to 30 frames a second, 480x272 to half, and 1024x600 (855360) not at all */
        {PL_AT_GENTLE, 20000000, 487200, 16000000},  {PL_AT_SLOW, 20000000, 487200, 14616000},  {PL_AT_FIRMWARE, 20000000, 487200, 20000000},
        {PL_AT_GENTLE, 9000000, 151525, 9000000},    {PL_AT_SLOW, 9000000, 151525, 8000000},
        {PL_AT_GENTLE, 21000000, 855360, 16000000},  {PL_AT_SLOW, 21000000, 855360, 16000000},
    };
    for (size_t row = 0; row < sizeof ROWS / sizeof ROWS[0]; row++) {
        int clock = pl_picture_clock_hz(ROWS[row].at, ROWS[row].firmware_hz, ROWS[row].frame_clocks);
        checkf(clock == ROWS[row].expected, "clock row %d: %d, not %d", (int) row, clock, ROWS[row].expected);
    }
}

/* @req HW-8. The band as the bus sends it, a pixel's high byte first and then its low byte first: every line changes at every clock. */
static void test_band_lines(void)
{
    static const int LINES[] = {1, 4, 8, 16};
    for (int run = 0; run < 16; run++) {
        int lines = LINES[run % 4], kept = 0;
        bool opposed = run & 4, low_first = run & 8;
        unsigned last = 0, every = (1u << lines) - 1;
        for (int column = 0; column < 8; column++) {
            unsigned pixel = pl_band_pixel(lines, opposed, column);
            pixel = low_first ? (pixel >> 8 | pixel << 8) & 0xFFFF : pixel;
            for (int shift = 16 - lines; shift >= 0; shift -= lines) {
                unsigned word = pixel >> shift & every;
                kept += (column || shift < 16 - lines) && (word ^ last) != every;
                last = word;
            }
        }
        checkf(!kept, "%d lines, opposed %d, low byte first %d: a line keeps its level at %d clocks", lines, opposed, low_first, kept);
    }
    pl_rgb_timing_t timing = {.h_res = 800, .v_res = 480, .hsync_pulse_width = 48, .hsync_back_porch = 40, .hsync_front_porch = 40,
                              .vsync_pulse_width = 1, .vsync_back_porch = 31, .vsync_front_porch = 13};
    check(pl_rgb_frame_clocks(&timing) == 487200, "an RGB frame's clocks count its blanking");
}

static const char *const YES[][2] = {{"stripes", "ok"}, {"blue", "blue"}, {"red", "red"}, {"green", "green"}, {"white", "white"}};

static pl_confirmed_t confirmed_on(const lamp_map_t *map, pl_at_t at)
{
    pl_confirmed_t confirmed;
    memset(&confirmed, 0, sizeof confirmed);
    for (int picture = 0; picture < 5; picture++) {
        checkf(!pl_confirmed(&confirmed, map), "confirmed after %d of the five pictures", picture);
        pl_confirm_note(&confirmed, map, at, YES[picture][0], YES[picture][1]);
    }
    check(pl_confirmed(&confirmed, map), "all five as drawn confirm the screen");
    return confirmed;
}

/* @req HW-8. Every key a repair may change keeps the yes; every key that says what is driven, and how, takes it away. */
static void test_confirmation(void)
{
    lamp_map_t map, other;
    lamp_map_clear(&map);
    lamp_map_word(&map, "ctrl", "ST7789");
    lamp_map_word(&map, "bus", "spi");
    lamp_map_word(&map, "sig", "1,2,-1,3,4,5,6");
    pl_confirmed_t confirmed = confirmed_on(&map, PL_AT_GENTLE);
    confirmed_on(&map, PL_AT_SLOW);
    static const char *const KEYS[][2] = {{"bgr", "1"}, {"invert", "1"}, {"swap_bytes", "1"}, {"swap_xy", "1"}, {"mirror_x", "1"}, {"mirror_y", "1"},
                                          {"gap", "35,0"}, {"tswap_xy", "1"}, {"tmirror_x", "1"}, {"tmirror_y", "1"}, {"wmm", "50"}, {"dmm", "60"},
                                          {"tsda", "8"},   /* a key the probe ignores, listed */
                                          /* and from here on, the wiring */
                                          {"ctrl", "ILI9341"}, {"bus", "i80"}, {"sig", "1,2,-1,3,4,5,7"}, {"data", "9"}, {"dw", "8"}, {"w", "320"}, {"h", "320"},
                                          {"pwr", "15:1"}, {"bl_low", "1"}, {"ispi", "9,10,11"}, {"rgb", "15000000,48,40,40,1,31,13,8"}, {"exp", "TCA9554"},
                                          {"borrow", "1"}, {"id", "another"}};
    for (int key = 0; key < (int) (sizeof KEYS / sizeof KEYS[0]); key++) {
        memcpy(&other, &map, sizeof other);
        const char *why = lamp_map_word(&other, KEYS[key][0], KEYS[key][1]);
        checkf(!why, "%s was not taken: %s", KEYS[key][0], why);
        checkf(pl_confirmed(&confirmed, &other) == (key <= 12), "%s %s the yes", KEYS[key][0], key <= 12 ? "lost" : "kept");
    }
    pl_confirm_note(&confirmed, &map, PL_AT_GENTLE, "red", NULL);
    pl_confirm_note(&confirmed, &map, PL_AT_GENTLE, "letter", "none");
    pl_confirm_note(&confirmed, &map, PL_AT_FIRMWARE, "stripes", "garbled");
    check(pl_confirmed(&confirmed, &map), "no answer, another picture and a picture at the panel's settings leave the yes");
    pl_confirm_note(&confirmed, &map, PL_AT_GENTLE, "red", "unknown");
    check(!pl_confirmed(&confirmed, &map), "an answer that is not the colour takes it back");
    pl_confirm_note(&confirmed, &map, PL_AT_GENTLE, "red", "red");
    check(pl_confirmed(&confirmed, &map), "and the right one gives it again");
    pl_confirm_note(&confirmed, &map, PL_AT_SLOW, "red", "blue");
    check(!pl_confirmed(&confirmed, &map) && confirmed.at == PL_AT_GENTLE, "a wrong answer at slow takes it back as well");
    pl_confirm_note(&confirmed, &map, PL_AT_SLOW, "red", "red");
    check(pl_confirmed(&confirmed, &map) && confirmed.at == PL_AT_SLOW, "a right one at slow counts with the gentle ones, and slow is remembered");
}

int main(void)
{
    printf("probe logic tests\n");
    test_panel_init_pins();
    test_settle_ms();
    test_backlight_slot();
    test_json_escape();
    test_degenerate();
    test_join_ints();
    test_lamp_map();
    test_lamp_map_refused();
    test_lamp_map_shape();
    test_lamp_map_expander();
    test_lamp_map_dsi();
    test_lamp_map_controller();
    test_lamp_map_picture();
    test_unusable_pins();
    test_escape_fits();
    test_rgb_map_drivable();
    test_probe_draws_matches_ranker();
    test_rgb_timing();
    test_native_usb_relax();
    test_console_native_usb();
    test_esp32c3_pins_and_buses();
    test_straps_are_driven_and_reported();
    test_console_uart_pins_follow_the_console();
    test_p4();
    test_bus_draws_list();
    test_idle_changed();
    test_join_bits();
    test_hex();
    test_xpt2046_pressure();
    test_xpt2046_verdict();
    test_xpt2046_corner_fit();
    test_xpt2046_press_point();
    test_xpt2046_aim();
    test_xpt2046_worst();
    test_xpt2046_handed_on();
    test_xpt2046_replay();
    test_touch_reach();
    test_letter_is_asymmetric();
    test_letter_inside_round();
    test_ramps();
    test_picture_clock();
    test_band_lines();
    test_confirmation();
    if (fails) {
        printf("%d FAILED\n", fails);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
