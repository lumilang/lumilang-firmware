/* What the C and the XML version share: many shapes drawn by one object, the chimney's smoke, the choice of a mode. */
#include "climate.h"

#define PUFFS 3
#define SMOKE_MS 3000

void climate_draw_shapes(lv_layer_t *layer, const lv_area_t *home, const climate_shape_t *shapes, int count, lv_opa_t opa)
{
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = opa;
    for (const climate_shape_t *shape = shapes; shape < shapes + count; shape++) {
        int32_t x = home->x1 + shape->x, y = home->y1 + shape->y;
        const lv_area_t area = {x, y, x + shape->w - 1, y + shape->h - 1};
        const lv_area_t *clip = &layer->_clip_area;   /* the area drawn now: a shape outside it is not even queued */
        if (area.x2 < clip->x1 || area.x1 > clip->x2 || area.y2 < clip->y1 || area.y1 > clip->y2) continue;
        rect.bg_color = lv_color_hex(shape->color);
        rect.radius = shape->radius;
        lv_draw_rect(layer, &rect, &area);
    }
}

/* The puffs over SMOKE_MS, a third of the way apart: they rise, drift and grow. */
static climate_shape_t s_puffs[PUFFS];

void climate_smoke_draw(lv_event_t *event)
{
    lv_area_t home;
    lv_obj_get_coords(lv_event_get_target_obj(event), &home);
    climate_draw_shapes(lv_event_get_layer(event), &home, s_puffs, PUFFS, LV_OPA_70);
}

/* A frame in which no puff moved by a pixel draws nothing. */
static void smoke_moves(void *smoke, int32_t now)
{
    bool moved = false;
    for (int index = 0; index < PUFFS; index++) {
        int32_t age = (now + index * SMOKE_MS / PUFFS) % SMOKE_MS, size = 5 + age * 9 / SMOKE_MS;
        const climate_shape_t puff = {(int16_t) (2 + age * 14 / SMOKE_MS - size / 2), (int16_t) (50 - age * 45 / SMOKE_MS - size / 2),
                                      (int16_t) size, (int16_t) size, 10, 0xF4F1EC};
        moved |= puff.x != s_puffs[index].x || puff.y != s_puffs[index].y || puff.w != s_puffs[index].w;
        s_puffs[index] = puff;
    }
    if (moved) lv_obj_invalidate(smoke);
}

/* Keeps the smoke moving, or stops it: nothing runs while it does not smoke. */
void climate_smoke_run(lv_obj_t *smoke, bool on)
{
    lv_anim_delete(smoke, smoke_moves);
    if (!on) return;
    lv_anim_t rise;
    lv_anim_init(&rise);
    lv_anim_set_var(&rise, smoke);
    lv_anim_set_exec_cb(&rise, smoke_moves);
    lv_anim_set_values(&rise, 0, SMOKE_MS);
    lv_anim_set_duration(&rise, SMOKE_MS);
    lv_anim_set_repeat_count(&rise, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&rise);
}

/* The button matrix and the chosen mode follow each other; only the two buttons that change are drawn again. */
void climate_mode_pressed(lv_event_t *event)
{
    lv_subject_set_int(&climate_mode, (int32_t) lv_buttonmatrix_get_selected_button(lv_event_get_target_obj(event)));
}

void climate_show_mode(lv_observer_t *observer, lv_subject_t *subject)
{
    lv_buttonmatrix_clear_button_ctrl(lv_observer_get_target_obj(observer), (uint32_t) lv_subject_get_previous_int(subject), LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_buttonmatrix_set_button_ctrl(lv_observer_get_target_obj(observer), (uint32_t) lv_subject_get_int(subject), LV_BUTTONMATRIX_CTRL_CHECKED);
}
