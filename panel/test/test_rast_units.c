/* UI-181: two draw units drawing at once draw the pictures each draws alone, and a draw leaves no scratch held.
 * UI-93: a span writer gives every pixel format it writes the size LVGL's buffers hold it in.
 *
 *     python3 panel/test/test_rast_units.py
 */
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "lumilang_records_rig.h"

void lumilang_raster_debug(lv_layer_t *layer, int32_t side, int variant);   /* LUMILANG_TEST_HOOKS */
int32_t lumilang_raster_format_debug(lv_color_format_t format);   /* LUMILANG_TEST_HOOKS */

#define ROUNDS 300
#define SIDES 3

typedef struct {
    lv_layer_t layer;
    lv_draw_buf_t buffer;
    int32_t side;
    int variant, rounds;
} unit_t;

static pthread_barrier_t s_start;

static void unit_make(unit_t *unit, int32_t side, int variant, int rounds)
{
    uint32_t stride = lv_draw_buf_width_to_stride((uint32_t) side, LV_COLOR_FORMAT_RGB565), size = stride * (uint32_t) side;
    void *data = malloc(size);
    if (!data || lv_draw_buf_init(&unit->buffer, (uint32_t) side, (uint32_t) side, LV_COLOR_FORMAT_RGB565, stride, data, size) != LV_RESULT_OK) abort();
    memset(unit, 0, offsetof(unit_t, buffer));
    unit->layer.draw_buf = &unit->buffer;
    unit->layer.buf_area = (lv_area_t) { 0, 0, side - 1, side - 1 };
    unit->layer._clip_area = unit->layer.buf_area;
    unit->layer.phy_clip_area = unit->layer.buf_area;
    unit->layer.color_format = LV_COLOR_FORMAT_RGB565;
    unit->side = side;
    unit->variant = variant;
    unit->rounds = rounds;
}

static void unit_draw(unit_t *unit)
{
    memset(unit->buffer.data, 0xFF, unit->buffer.data_size);
    lumilang_raster_debug(&unit->layer, unit->side, unit->variant);
}

static void *unit_run(void *arg)
{
    unit_t *unit = arg;
    pthread_barrier_wait(&s_start);
    for (int round = 0; round < unit->rounds; round++) unit_draw(unit);
    return NULL;
}

/* UI-93: whether a span writer sizes a pixel of some format otherwise than LVGL's buffers do, or writes none itself. */
static int formats_sized_unlike(void)
{
    int written = 0, sized_unlike = 0;
    for (int format = 0; format < 256; format++) {   /* a draw buffer's header holds its format in 8 bits */
        int32_t bytes = lumilang_raster_format_debug((lv_color_format_t) format);
        written += bytes != 0;
        if (bytes && bytes != lv_color_format_get_size((lv_color_format_t) format)) {
            printf("FAIL format 0x%02x: a span writes %d B a pixel, LVGL holds %d B\n", format, (int) bytes, lv_color_format_get_size((lv_color_format_t) format));
            sized_unlike++;
        }
    }
    printf("%s %d formats a span writes itself, %d of them sized unlike LVGL\n", sized_unlike || !written ? "FAIL" : "PASS", written, sized_unlike);
    return sized_unlike || !written;
}

int main(void)
{
    printf("UI-181 - two draw units draw what one draws; UI-93 - a span sizes a pixel as LVGL does\n\n");
    rig_boot(240, 240);
    int fails = 0;
    static const int32_t SIDE[SIDES] = { 24, 64, 128 };
    for (int at = 0; at < SIDES; at++) {
        unit_t together[2], alone[2];
        for (int unit = 0; unit < 2; unit++) {
            unit_make(&together[unit], unit ? SIDE[at] : SIDE[SIDES - 1 - at], unit, ROUNDS);   /* two sizes at once: scratch of different widths */
            unit_make(&alone[unit], together[unit].side, unit, 1);
        }
        pthread_t thread[2];
        pthread_barrier_init(&s_start, NULL, 2);
        for (int unit = 0; unit < 2; unit++) pthread_create(&thread[unit], NULL, unit_run, &together[unit]);
        for (int unit = 0; unit < 2; unit++) pthread_join(thread[unit], NULL);
        pthread_barrier_destroy(&s_start);
        int differ = 0;
        for (int unit = 0; unit < 2; unit++) {
            unit_draw(&alone[unit]);
            differ += memcmp(together[unit].buffer.data, alone[unit].buffer.data, together[unit].buffer.data_size) != 0;
        }
        printf("%s units of %d and %d px, %d rounds: %d of 2 layers differ from one unit drawing alone\n", differ ? "FAIL" : "PASS",
               (int) together[0].side, (int) together[1].side, ROUNDS, differ);
        fails += differ != 0;
    }
    unit_t one;
    unit_make(&one, 128, 0, 1);
    mallopt(M_MXFAST, 0);   /* a freed chunk counts as free, not as held by a bin (the runner also sets tcache_count=0) */
    unit_draw(&one);
    size_t held = mallinfo2().uordblks;
    unit_draw(&one);
    size_t left = mallinfo2().uordblks - held;
    printf("%s a draw of 128 px leaves %zu B held\n", left ? "FAIL" : "PASS", left);
    fails += left != 0;
    fails += formats_sized_unlike();
    printf("\nUI-181, UI-93: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
