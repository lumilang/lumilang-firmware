/* @req CAP-15 WebGL proof of concept: rast_fill() hands each polygon here and the page draws the list over the CPU's frame.
 * A later CPU draw rasterises the earlier polygons its area reaches, only inside it, and the page cuts that area out of them.
 * Shape words: count | convex << 8 | opacity << 16 | quality << 25 | coarse << 27, RGB565, clip x1 y1 x2 y2, snap, winding | RGB888 << 8, points. */
#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "lvgl_private.h"

enum { SHAPE_LIST_WORDS = 1 << 18, SHAPE_LIST_HEADER_WORDS = 8, SHAPE_LIST_SHAPES = 8192, SHAPE_CUTS = 4096, SHAPE_CUT_WORDS = 5 };
enum { SHAPE_QUALITY_SHIFT = 25, SHAPE_COARSE = 1 << 27, SHAPE_PIECES = 32 };

static int32_t s_words[2][SHAPE_LIST_WORDS];
static lv_area_t s_boxes[2][SHAPE_LIST_SHAPES];   /* the pixels each shape can touch, a soft edge's last one included */
static uint32_t s_at[2][SHAPE_LIST_SHAPES];   /* each shape's first word */
static int32_t s_cuts[2][SHAPE_CUTS][SHAPE_CUT_WORDS];
static int s_used[2], s_count[2], s_cut_count[2], s_building, s_enabled, s_dropped, s_replaying;
static lv_area_t s_live_box;   /* what every shape of the list being built can touch: x2 < x1 when none */
static int s_replayed_shapes, s_replayed_pixels;   /* what the CPU drew again, for the page's report */

bool lumilang_shape_take(const lv_layer_t *layer, const int32_t *points, int count, lv_color_t color, lv_opa_t opacity, uint8_t quality, bool coarse, int8_t winding, uint32_t snap);
void lumilang_shape_spill(lv_layer_t *layer, const lv_area_t *area);
void lumilang_shape_replay(lv_layer_t *layer, const int32_t *points, int count, lv_color_t color, lv_opa_t opacity, uint8_t quality, bool coarse,
                        int8_t winding, uint32_t snap, const lv_area_t *clip);

static bool on_display_layer(const lv_layer_t *layer)
{
    return layer->draw_buf && layer->draw_buf == lv_display_get_buf_active(lv_display_get_default());   /* a cache's or an opacity layer's buffer is not the glass */
}

static bool overlaps(const lv_area_t *first, const lv_area_t *second)
{
    return first->x1 <= second->x2 && second->x1 <= first->x2 && first->y1 <= second->y2 && second->y1 <= first->y2;
}

bool lumilang_shape_take(const lv_layer_t *layer, const int32_t *points, int count, lv_color_t color, lv_opa_t opacity, uint8_t quality, bool coarse, int8_t winding, uint32_t snap)
{
    if (!s_enabled || s_replaying || !on_display_layer(layer)) return false;
    int used = s_used[s_building], held = s_count[s_building];
    if (used + SHAPE_LIST_HEADER_WORDS + 2 * count > SHAPE_LIST_WORDS || held == SHAPE_LIST_SHAPES) {
        s_dropped++;   /* the page fails the run on this: the CPU's pixels would lie under the GPU's */
        return false;
    }
    int32_t low_x = points[0], high_x = points[0], low_y = points[1], high_y = points[1];
    for (int point = 1; point < count; point++) {
        low_x = LV_MIN(low_x, points[2 * point]), high_x = LV_MAX(high_x, points[2 * point]);
        low_y = LV_MIN(low_y, points[2 * point + 1]), high_y = LV_MAX(high_y, points[2 * point + 1]);
    }
    lv_area_t box = { (low_x >> 8) - 1, (low_y >> 8) - 1, (high_x >> 8) + 2, (high_y >> 8) + 2 };
    if (!lv_area_intersect(&box, &box, &layer->_clip_area)) return true;   /* none of it is inside the clip: the CPU would draw nothing */
    int32_t *out = s_words[s_building] + used;
    s_boxes[s_building][held] = box;
    s_at[s_building][held] = (uint32_t) used;
    *out++ = count | (winding ? 1 << 8 : 0) | (int32_t) opacity << 16 | (int32_t) quality << SHAPE_QUALITY_SHIFT | (coarse ? SHAPE_COARSE : 0);
    *out++ = lv_color_to_u16(color);
    *out++ = layer->_clip_area.x1, *out++ = layer->_clip_area.y1, *out++ = layer->_clip_area.x2, *out++ = layer->_clip_area.y2;
    *out++ = (int32_t) snap;
    *out++ = (winding & 0xFF) | (int32_t) (lv_color_to_u32(color) & 0xFFFFFF) << 8;
    for (int word = 0; word < 2 * count; word++) *out++ = points[word];
    s_used[s_building] = used + SHAPE_LIST_HEADER_WORDS + 2 * count;
    s_count[s_building] = held + 1;
    if (s_live_box.x2 < s_live_box.x1) s_live_box = box;
    else lv_area_join(&s_live_box, &s_live_box, &box);
    return true;
}

/* `pieces` with `cut` taken out of each, as up to four rectangles apiece; the count after. */
static int pieces_minus(lv_area_t *pieces, int count, const lv_area_t *cut)
{
    int kept = 0;
    lv_area_t out[SHAPE_PIECES];
    for (int piece = 0; piece < count; piece++) {
        const lv_area_t whole = pieces[piece];
        if (!overlaps(&whole, cut)) { if (kept < SHAPE_PIECES) out[kept++] = whole; continue; }
        const lv_area_t parts[4] = {
            { whole.x1, whole.y1, whole.x2, cut->y1 - 1 }, { whole.x1, cut->y2 + 1, whole.x2, whole.y2 },
            { whole.x1, LV_MAX(whole.y1, cut->y1), cut->x1 - 1, LV_MIN(whole.y2, cut->y2) },
            { cut->x2 + 1, LV_MAX(whole.y1, cut->y1), whole.x2, LV_MIN(whole.y2, cut->y2) } };
        for (int part = 0; part < 4; part++)
            if (parts[part].x1 <= parts[part].x2 && parts[part].y1 <= parts[part].y2) {
                if (kept == SHAPE_PIECES) { s_dropped++; break; }   /* too many fragments: the page fails the run */
                out[kept++] = parts[part];
            }
    }
    for (int piece = 0; piece < kept; piece++) pieces[piece] = out[piece];
    return kept;
}

/* @cost O(shapes x cuts) per call that reaches a shape; shapes <= SHAPE_LIST_SHAPES, cuts <= SHAPE_CUTS, a quick reject first */
void lumilang_shape_spill(lv_layer_t *layer, const lv_area_t *area)
{
    int held = s_count[s_building], cuts = s_cut_count[s_building];
    if (!s_enabled || s_replaying || !held || !overlaps(area, &s_live_box) || !on_display_layer(layer)) return;
    bool reached = false;
    s_replaying = 1;
    for (int shape = 0; shape < held; shape++) {
        if (!overlaps(&s_boxes[s_building][shape], area)) continue;
        int32_t *words = s_words[s_building] + s_at[s_building][shape];
        lv_area_t pieces[SHAPE_PIECES] = { { words[2], words[3], words[4], words[5] } };
        int count = lv_area_intersect(&pieces[0], &pieces[0], area) ? 1 : 0;
        for (int cut = 0; cut < cuts && count; cut++)   /* where an earlier draw of the CPU's already took the shape's place */
            if (s_cuts[s_building][cut][0] > shape) {
                const int32_t *bounds = s_cuts[s_building][cut] + 1;
                count = pieces_minus(pieces, count, &(lv_area_t) { bounds[0], bounds[1], bounds[2], bounds[3] });
            }
        for (int piece = 0; piece < count; piece++) {
            lumilang_shape_replay(layer, words + SHAPE_LIST_HEADER_WORDS, words[0] & 0xFF, lv_color_hex((uint32_t) words[7] >> 8), (lv_opa_t) (words[0] >> 16 & 0xFF),
                               (uint8_t) (words[0] >> SHAPE_QUALITY_SHIFT & 3), (words[0] & SHAPE_COARSE) != 0, (int8_t) (words[7] & 0xFF), (uint32_t) words[6], &pieces[piece]);
            s_replayed_pixels += lv_area_get_size(&pieces[piece]);
        }
        s_replayed_shapes += count;
        reached |= count > 0;   /* a shape an earlier cut took already is no new one */
    }
    s_replaying = 0;
    if (!reached) return;
    if (cuts == SHAPE_CUTS) { s_dropped++; return; }
    int32_t *cut = s_cuts[s_building][s_cut_count[s_building]++];
    cut[0] = held, cut[1] = area->x1, cut[2] = area->y1, cut[3] = area->x2, cut[4] = area->y2;
}

static lv_display_flush_cb_t s_flush;
static int32_t (*s_dispatch)(lv_draw_unit_t *unit, lv_layer_t *layer);

/* FULL render mode only: one flush is one whole frame. A frame that renders nothing keeps the last list. */
static void frame_flushed(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    s_building ^= 1;
    s_used[s_building] = s_count[s_building] = s_cut_count[s_building] = 0;
    s_live_box = (lv_area_t) { 0, 0, -1, -1 };
    s_flush(display, area, pixels);
}

/* The software unit takes the next task right after this: what the task covers is drawn over the polygons it overlaps. */
static int32_t spill_dispatch(lv_draw_unit_t *unit, lv_layer_t *layer)
{
    lv_draw_task_t *task = lv_draw_get_available_task(layer, NULL, (uint8_t) unit->idx);
    lv_area_t area;
    if (task && lv_area_intersect(&area, &task->area, &task->clip_area)) lumilang_shape_spill(layer, &area);
    return s_dispatch(unit, layer);
}

/* Once per display, after a frame has made it: a second call on one display would make frame_flushed() call itself. */
__attribute__((export_name("lumilang_shape_enable"))) void lumilang_shape_enable(void)
{
    lv_display_t *display = lv_display_get_default();
    lv_area_t whole = { 0, 0, lv_display_get_horizontal_resolution(display) - 1, lv_display_get_vertical_resolution(display) - 1 };
    s_enabled = 1;
    s_live_box = (lv_area_t) { 0, 0, -1, -1 };
    s_flush = display->flush_cb;
    lv_display_set_flush_cb(display, frame_flushed);
    lv_draw_unit_t *unit = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
    if (unit && !unit->next) {   /* one unit: its dispatch is the only place a task is taken */
        s_dispatch = unit->dispatch_cb;
        unit->dispatch_cb = spill_dispatch;
    }
    lv_inv_area(display, &whole);   /* a still document draws once more, now into the list */
}

__attribute__((export_name("lumilang_shape_list"))) const int32_t *lumilang_shape_list(void) { return s_words[s_building ^ 1]; }

__attribute__((export_name("lumilang_shape_list_words"))) int lumilang_shape_list_words(void) { return s_used[s_building ^ 1]; }

__attribute__((export_name("lumilang_shape_cuts"))) const int32_t *lumilang_shape_cuts(void) { return s_cuts[s_building ^ 1][0]; }

__attribute__((export_name("lumilang_shape_cut_count"))) int lumilang_shape_cut_count(void) { return s_cut_count[s_building ^ 1]; }

__attribute__((export_name("lumilang_shape_dropped"))) int lumilang_shape_dropped(void) { return s_dropped; }

/* Shapes the CPU drew again since the engine started, and the pixels of the pieces. */
__attribute__((export_name("lumilang_shape_replayed_shapes"))) int lumilang_shape_replayed_shapes(void) { return s_replayed_shapes; }

__attribute__((export_name("lumilang_shape_replayed_pixels"))) int lumilang_shape_replayed_pixels(void) { return s_replayed_pixels; }
