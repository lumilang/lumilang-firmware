/* The values the room-climate screen shows, all made up. */
#include "climate.h"
climate_room_t climate_rooms[CLIMATE_ROOMS] = {{.name = "Kitchen"}, {.name = "Bath"}, {.name = "Bedroom"}, {.name = "Study"}};
lv_subject_t climate_target, climate_now, climate_mode;
int32_t climate_day[25] = {190, 187, 184, 182, 181, 183, 192, 203, 209, 208, 206, 207, 209, 210, 209, 206, 203, 204, 209, 213, 212, 208,
                                LV_CHART_POINT_NONE, LV_CHART_POINT_NONE, LV_CHART_POINT_NONE};
void climate_values(void)
{
    static const int16_t tenths[] = {204, 221, 180, 196}, heat[] = {1, 1, 0, 1};
    for (int index = 0; index < CLIMATE_ROOMS; index++) {
        lv_subject_init_int(&climate_rooms[index].tenths, tenths[index]);
        lv_subject_init_int(&climate_rooms[index].heat, heat[index]);
    }
    lv_subject_init_int(&climate_target, 43);
    lv_subject_init_int(&climate_now, 208);
    lv_subject_init_int(&climate_mode, 0);
}
