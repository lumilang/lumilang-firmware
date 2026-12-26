#pragma once
/* What the room-climate screen shows, the same for the C and the XML version: the values, made up, as subjects. */
#include "lvgl.h"
#include "lumilang_fonts.h"
#define CLIMATE_ROOMS 4
#define CLIMATE_HOURS 22
typedef struct { const char *name; lv_subject_t tenths, heat; } climate_room_t;
extern climate_room_t climate_rooms[CLIMATE_ROOMS];
extern lv_subject_t climate_target, climate_now, climate_mode;   /* half degrees, tenths, 0 to 3 */
extern int32_t climate_day[25];   /* tenths, one an hour, a chart reads it in place; the hours to come are LV_CHART_POINT_NONE */
void climate_values(void);
lv_obj_t *climate_screen(void);
void climate_xml_init(void);
lv_obj_t *climate_xml_screen(const char *room, const char *climate);   /* NULL: refused */

typedef struct { int16_t x, y, w, h, radius; uint32_t color; } climate_shape_t;
void climate_draw_shapes(lv_layer_t *layer, const lv_area_t *home, const climate_shape_t *shapes, int count, lv_opa_t opa);
void climate_smoke_draw(lv_event_t *event);   /* LV_EVENT_DRAW_MAIN of the smoke's object */
void climate_smoke_run(lv_obj_t *smoke, bool on);
void climate_mode_pressed(lv_event_t *event);
void climate_show_mode(lv_observer_t *observer, lv_subject_t *subject);
