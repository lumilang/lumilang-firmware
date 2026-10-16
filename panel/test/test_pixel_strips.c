/* @req HW-95. The PPA's strips, host-built: every one hits its columns exactly, together all of them, near the linear map. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "pixel_strips.h"

static int failures;

#define CHECK(cond, ...)                                                                                              \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            failures++;                                                                                               \
            printf("FAIL " __VA_ARGS__);                                                                              \
            printf("\n");                                                                                             \
        }                                                                                                             \
    } while (0)

static void strips(int physical, int logical)
{
    CHECK(pixel_strips_fit(logical, physical), "%d onto %d fits the PPA's sixteenths", logical, physical);
    int worst = 0, last = 0, narrow = 99, wide = 0;
    for (int strip = 0; strip * PIXEL_STRIP_COLUMNS < logical; strip++) {
        int start = pixel_strips_start(strip, logical, physical);
        int next = pixel_strips_start(strip + 1, logical, physical);
        int64_t linear2 = (int64_t) strip * PIXEL_STRIP_COLUMNS * physical * 2 / logical;   /* twice the exact start */
        int off = (int) llabs(2 * (int64_t) start - linear2);
        worst = off > worst ? off : worst;
        if ((strip + 1) * PIXEL_STRIP_COLUMNS <= logical) {
            narrow = next - start < narrow ? next - start : narrow;
            wide = next - start > wide ? next - start : wide;
        }
        last = next;
    }
    CHECK(last == physical, "%d onto %d: the strips end at %d", logical, physical, last);
    CHECK(worst <= 2, "%d onto %d: a strip starts within a column of the linear map (%d half-columns)", logical,
          physical, worst);
    CHECK(narrow >= 15 && wide <= 16, "%d onto %d: whole strips land 15 or 16 wide (%d..%d)", logical, physical,
          narrow, wide);
}

static void sixteenths(void)
{
    CHECK(pixel_strips_sixteenths(16, 15) == 15 && pixel_strips_sixteenths(16, 16) == 16 &&
              pixel_strips_sixteenths(5, 5) == 16 && pixel_strips_sixteenths(5, 4) == 13 &&
              !pixel_strips_sixteenths(5, 0),
          "sixteenths: 16->15, 16->16, 5->5 and 5->4 (13/16, floored) exact, none onto zero");
}

static void touch(void)
{
    int previous = 0;
    for (int x = 0; x < 1024; x++) {
        int column = pixel_strips_touch_column(x, 1073, 1024);
        CHECK(column >= previous && column < 1073, "touch column %d -> %d", x, column);
        previous = column;
    }
    CHECK(pixel_strips_touch_column(0, 1073, 1024) == 0 && pixel_strips_touch_column(1023, 1073, 1024) == 1072,
          "the touch map reaches both edges");
}

static void widths(void)
{
    CHECK(pixel_strips_logical_width(1024, 1048) == 1073, "1024 columns of 1.048 pixels draw 1073");
    CHECK(pixel_strips_logical_width(800, 1000) == 800, "square pixels draw as many as the glass has");
}

int main(void)
{
    strips(1024, 1077);
    strips(1024, 1074);
    strips(1024, 1073);
    sixteenths();
    touch();
    widths();
    printf("%s\n", failures ? "FAILED" : "PASS test_pixel_strips");
    return failures != 0;
}
