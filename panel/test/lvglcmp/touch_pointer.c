/* One pointer indev for both arms, so touch costs the same code in each and a difference in a figure is the arm's. @req CAP-3 */
#include "lvgl.h"

#include "touch_pointer.h"

static int32_t s_x, s_y;
static bool s_down;
static void (*s_sample)(int32_t x, int32_t y, bool down);

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void) indev;
    data->point.x = s_x;
    data->point.y = s_y;
    data->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (s_sample) s_sample(s_x, s_y, s_down);
}

void touch_pointer_open(void (*sample)(int32_t x, int32_t y, bool down))
{
    s_sample = sample;
    lv_indev_t *pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, touch_read);
    lv_indev_set_display(pointer, lv_display_get_default());
}

void touch_pointer_set(int32_t x, int32_t y, bool down)
{
    s_x = x;
    s_y = y;
    s_down = down;
}
