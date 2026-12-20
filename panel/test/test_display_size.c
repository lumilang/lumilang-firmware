/* lumilang_display_size() in document pixels at density 1 and 2: the display test sizes its picture by it (UI-118), so a
 * 2x panel (the Android app) drew every box of it twice too large about its centre. On the records build, LUMILANG_DENSITY.
 * @req UI-118 */
#include <stdio.h>

#include "lumilang_records_rig.h"

int main(void)
{
    static const struct { int density, display_width, display_height, width, height; } CASES[] = {
        {1, 480, 480, 480, 480}, {1, 320, 240, 320, 240}, {2, 822, 1714, 411, 857}, {2, 960, 640, 480, 320}};
    for (size_t row = 0; row < sizeof CASES / sizeof CASES[0]; row++) {
        rig_boot(CASES[row].display_width, CASES[row].display_height);
        lumilang_set_density(CASES[row].density);
        int width = 0, height = 0;
        bool sized = lumilang_display_size(&width, &height);
        char what[96], why[96];
        snprintf(what, sizeof what, "a %dx%d display at density %d is a %dx%d document", CASES[row].display_width,
                 CASES[row].display_height, CASES[row].density, CASES[row].width, CASES[row].height);
        snprintf(why, sizeof why, "lumilang_display_size gave %dx%d", width, height);
        check(what, sized && width == CASES[row].width && height == CASES[row].height, why);
    }
    lumilang_set_density(1);
    printf("%s test_display_size: %d checks, %d failed\n", fails ? "FAIL" : "ok  ", checks, fails);
    return fails ? 1 : 0;
}
