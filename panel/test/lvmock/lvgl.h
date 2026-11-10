#pragma once
/* lumilang.c's own signal that it is compiled against THIS header, not real
 * LVGL - checked once, by name, where lumilang.c needs LVGL's software-draw
 * backend headers directly (lumilang.c's own `clip`/UI-48 comment) and this
 * header already declares the same names itself. */
#define LUMILANG_LVGL_MOCK 1
/*
 * LVGL's API surface, faked, so lumilang/engine/lumilang.c's own decisions can be
 * asked about directly.
 * @req CAP-1
 * @req DEV-9
 *
 * This is the same move plugin/host/shim/freertos/ makes for FreeRTOS and
 * plugin/host/board/host_board.c makes for board.h: a real application file
 * is compiled unchanged against a stand-in for the dependency, and the
 * stand-in carries a `lvmock_*` control surface the test drives. It sits
 * beside those rather than beyond them - this header declares the API, and
 * lv_mock.h declares what a test may do to it.
 *
 * What is NOT here, on purpose: layout, drawing, fonts, the style cascade,
 * anything that produces pixels. Those are what the *other* lumilang suite is
 * for - lumilang/test_layout.py's 45 recorded dumps and lumilang/uicheck.py grade
 * a tree that real host-compiled LVGL actually laid out, and no mock can or
 * should replace that. This one answers what that tier cannot ask cheaply:
 * what does lumilang.c charge a document, what does it resolve a cascade to,
 * what does it delete before it builds, and in what order.
 *
 * Deliberately not lifted from LVGL's headers. The constants that have to
 * agree with the real thing for lumilang.c to compile and mean the same thing
 * are here (the coordinate encodings, LV_GRID_*, the flags); nothing else
 * pretends to be LVGL's, and lv_mock.h states the boundary.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --------------------------------------------------------------- coords --- */
/* LVGL 9's own encoding, because lumilang.c builds static const int32_t track
 * tables out of LV_GRID_FR()/LV_GRID_CONTENT/LV_GRID_TEMPLATE_LAST and those
 * have to be integer constant expressions with distinct values. */
#define LV_COORD_TYPE_SHIFT   29
#define LV_COORD_TYPE_SPEC    (1 << LV_COORD_TYPE_SHIFT)
#define LV_COORD_MAX          ((1 << LV_COORD_TYPE_SHIFT) - 1)
#define LV_COORD_SET_SPEC(x)  ((int32_t) ((x) | LV_COORD_TYPE_SPEC))
/* @req UI-29 - build_line_points() (lumilang_build.inc) reads this before
 * treating `w`/`h` as pixels: real LVGL's own macro (lv_area.h), reproduced
 * here for the same reason the rest of this block is - lumilang.c has to build
 * against it. */
#define LV_COORD_IS_SPEC(x)   (((x) & LV_COORD_TYPE_SPEC) != 0)

#define LV_SIZE_CONTENT       LV_COORD_SET_SPEC(2001)
#define LV_GRID_CONTENT       LV_COORD_SET_SPEC(2001)
#define LV_GRID_TEMPLATE_LAST ((int32_t) LV_COORD_MAX)
#define LV_GRID_FR(x)         LV_COORD_SET_SPEC(100 + (x))
#define LV_PCT(x)             ((int32_t) ((x) < 0 ? LV_COORD_SET_SPEC(1000 - (x)) \
                                                  : LV_COORD_SET_SPEC(x)))
#define LV_RADIUS_CIRCLE      0x7FFF

/* ---------------------------------------------------------------- types --- */
typedef struct { union { uint32_t hex; struct { uint8_t blue, green, red, alpha; }; }; } lv_color_t;   // namecheck: ok LVGL's own channel names
typedef struct { uint8_t blue, green, red, alpha; } lv_color32_t;   // namecheck: ok LVGL's own channel names
typedef uint8_t  lv_opa_t;
typedef uint8_t  lv_dir_t;
typedef uint16_t lv_style_prop_t;
typedef uint32_t lv_style_selector_t;
typedef uint32_t lv_part_t;
typedef union { int32_t num; const void *ptr; lv_color_t color; } lv_style_value_t;
typedef enum { LV_STYLE_RES_NOT_FOUND = 0, LV_STYLE_RES_FOUND } lv_style_res_t;
typedef enum { LV_GRAD_DIR_NONE = 0, LV_GRAD_DIR_VER, LV_GRAD_DIR_HOR } lv_grad_dir_t;
typedef uint32_t lv_state_t;
typedef uint32_t lv_obj_flag_t;

typedef struct { const char *name; int32_t line_height; } lv_font_t;
int32_t lv_font_get_line_height(const lv_font_t *f);

typedef struct lv_obj_t lv_obj_t;
typedef struct lv_event_t lv_event_t;
/* Real LVGL's field order, so a class written for it (LumiLang's native kinds) names the same fields. */
typedef struct lv_obj_class_t {
    const struct lv_obj_class_t *base_class;
    void (*constructor_cb)(const struct lv_obj_class_t *cls, lv_obj_t *obj);   // namecheck: ok LVGL's own field and signature
    void (*destructor_cb)(const struct lv_obj_class_t *cls, lv_obj_t *obj);   // namecheck: ok LVGL's own field and signature
    void (*event_cb)(const struct lv_obj_class_t *cls, lv_event_t *e);   // namecheck: ok LVGL's own field and signature
    void *user_data;
    const char *name;
    int32_t width_def;   // namecheck: ok LVGL's own field and signature
    int32_t height_def;   // namecheck: ok LVGL's own field and signature
    uint32_t editable : 2;
    uint32_t group_def : 2;
    uint32_t instance_size : 16;
    uint32_t theme_inheritable : 1;
} lv_obj_class_t;
extern const lv_obj_class_t lv_obj_class;
/* A class's object: `instance_size` bytes, parented, constructors not yet run; init_obj runs them, base class first. */
lv_obj_t *lv_obj_class_create_obj(const lv_obj_class_t *cls, lv_obj_t *parent);
void lv_obj_class_init_obj(lv_obj_t *object);
extern const lv_obj_class_t lv_label_class;
extern const lv_obj_class_t lv_arc_class;
extern const lv_obj_class_t lv_slider_class;
extern const lv_obj_class_t lv_switch_class;
extern const lv_obj_class_t lv_bar_class;
extern const lv_obj_class_t lv_image_class;

/* @req UI-29 - real LVGL's is float or int32_t depending on LV_USE_FLOAT;
 * lumilang_build.inc only ever assigns it from an int, so either width types
 * the calls the same. */
typedef int32_t lv_value_precise_t;
typedef struct { lv_value_precise_t x, y; } lv_point_precise_t;

typedef struct lv_event_dsc_t lv_event_dsc_t;
typedef struct lv_indev_t lv_indev_t;
typedef struct lv_display_t lv_display_t;

typedef void (*lv_event_cb_t)(lv_event_t *e);
typedef void (*lv_anim_exec_xcb_t)(void *var, int32_t value);

/* @req UI-28 @req UI-43 - lumilang.c's arc_animate_to() declares one of these
 * on its own stack, so its size has to be known here, not left opaque like
 * lv_obj_t. Only the fields lumilang.c's own setters reach: var/exec_cb/
 * values/duration/repeat_cnt/early_apply. `early_apply` defaults true (lv_mock.c's
 * lv_anim_init()) - line_pt_expr_run() (lumilang_style.inc) is the first
 * caller to turn it off. */
typedef struct lv_anim_t {
    void *var;
    lv_anim_exec_xcb_t exec_cb;
    int32_t start_value, end_value, current_value;
    int32_t duration, act_time;   /* act_time: lumilang_trigger.inc reads a path at a time of its own */
    uint32_t repeat_cnt;          /* LV_ANIM_REPEAT_INFINITE: kept for lvmock_anim_frame() */
    bool early_apply;
    void (*completed_cb)(struct lv_anim_t *a);   // namecheck: ok LVGL's own API, as the mock declares it
} lv_anim_t;

typedef int32_t (*lv_anim_path_cb_t)(const lv_anim_t *a);
int32_t lv_anim_path_linear(const lv_anim_t *a);
int32_t lv_anim_path_ease_in(const lv_anim_t *a);
int32_t lv_anim_path_ease_out(const lv_anim_t *a);
int32_t lv_anim_path_ease_in_out(const lv_anim_t *a);

void lv_anim_init(lv_anim_t *a);
void lv_anim_set_var(lv_anim_t *a, void *var);
void lv_anim_set_exec_cb(lv_anim_t *a, lv_anim_exec_xcb_t exec_cb);
void lv_anim_set_values(lv_anim_t *a, int32_t start, int32_t end);
void lv_anim_set_duration(lv_anim_t *a, uint32_t duration);
void lv_anim_set_path_cb(lv_anim_t *a, lv_anim_path_cb_t path_cb);
void lv_anim_set_early_apply(lv_anim_t *a, bool en);
/* Nothing here ever runs, so there is never one to delete: always false. */
bool lv_anim_delete(void *var, lv_anim_exec_xcb_t exec_cb);
/* Nothing here ever runs, so there is never one to find: always NULL. */
lv_anim_t *lv_anim_get(void *var, lv_anim_exec_xcb_t exec_cb);
uint16_t lv_anim_count_running(void);
uint32_t lv_tick_get(void);
void lv_anim_set_delay(lv_anim_t *a, uint32_t delay);
static inline void lv_anim_set_completed_cb(lv_anim_t *a, void (*cb)(lv_anim_t *a)) { a->completed_cb = cb; }   // namecheck: ok LVGL's own API, as the mock declares it
#define LV_ANIM_REPEAT_INFINITE 0xFFFFu
void lv_anim_set_repeat_count(lv_anim_t *a, uint32_t n);
int32_t lv_obj_get_index(const lv_obj_t *o);
void lv_obj_move_to_index(lv_obj_t *o, int32_t index);
/* No press is ever in flight here: NULL. */
lv_obj_t *lv_indev_get_active_obj(void);
int32_t lv_anim_path_overshoot(const lv_anim_t *a);
int32_t lv_anim_path_bounce(const lv_anim_t *a);
int32_t lv_anim_path_step(const lv_anim_t *a);
/* Real LVGL's early_apply (default on) calls exec_cb(var, start_value) the
 * moment an animation starts, before any time has passed - so the widget is
 * wherever the animation is ABOUT to leave from, never behind. Modelled
 * exactly that far and no further: nothing here advances a clock or calls
 * exec_cb a second time, because nothing in this suite asserts on an arc
 * mid-sweep (test_lumilang_algo.c's own bound-value-patch case,
 * a_patched_render_charges_the_pool_nothing(), moves a bar, not an arc). */
void lv_anim_start(lv_anim_t *a);

/* LVGL's own field order (lv_style.h), so a descriptor written as a constant
 * initialiser in lumilang.c means the same thing here and on the target. */
typedef struct {
    const lv_style_prop_t *props;
    void *user_data;
    lv_anim_path_cb_t path_xcb;
    uint32_t time, delay;
} lv_style_transition_dsc_t;

typedef struct {
    size_t total_size, free_size, free_biggest_size;
    uint32_t free_cnt, used_cnt, max_used;
    uint8_t used_pct, frag_pct;
} lv_mem_monitor_t;

typedef enum { LV_ALIGN_TOP_MID = 1, LV_ALIGN_CENTER, LV_ALIGN_BOTTOM_MID } lv_align_t;
typedef enum { LV_TEXT_ALIGN_AUTO = 0, LV_TEXT_ALIGN_LEFT = 1, LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_RIGHT } lv_text_align_t;
typedef enum {
    LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
    LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_SPACE_BETWEEN
} lv_flex_align_t;
typedef enum {
    LV_FLEX_FLOW_ROW, LV_FLEX_FLOW_COLUMN, LV_FLEX_FLOW_ROW_WRAP,
    LV_FLEX_FLOW_COLUMN_WRAP
} lv_flex_flow_t;
typedef enum {
    LV_GRID_ALIGN_START, LV_GRID_ALIGN_CENTER, LV_GRID_ALIGN_END, LV_GRID_ALIGN_STRETCH
} lv_grid_align_t;
typedef enum {
    LV_LABEL_LONG_MODE_WRAP, LV_LABEL_LONG_MODE_DOTS, LV_LABEL_LONG_MODE_CLIP
} lv_label_long_mode_t;
#define LV_LABEL_LONG_WRAP LV_LABEL_LONG_MODE_WRAP
typedef enum { LV_SCROLLBAR_MODE_OFF, LV_SCROLLBAR_MODE_ON, LV_SCROLLBAR_MODE_AUTO } lv_scrollbar_mode_t;
typedef enum { LV_SCROLL_SNAP_NONE, LV_SCROLL_SNAP_START } lv_scroll_snap_t;
typedef enum { LV_INDEV_TYPE_NONE, LV_INDEV_TYPE_POINTER, LV_INDEV_TYPE_KEYPAD } lv_indev_type_t;
typedef enum { LV_INDEV_STATE_RELEASED, LV_INDEV_STATE_PRESSED } lv_indev_state_t;

typedef enum {
    LV_EVENT_ALL = 0,
    LV_EVENT_CLICKED = 1, LV_EVENT_LONG_PRESSED, LV_EVENT_VALUE_CHANGED,
    LV_EVENT_DRAW_TASK_ADDED, LV_EVENT_DRAW_MAIN_END, LV_EVENT_STYLE_CHANGED, LV_EVENT_GET_SELF_SIZE, LV_EVENT_COVER_CHECK, LV_EVENT_SCROLL, LV_EVENT_SCROLL_BEGIN, LV_EVENT_SCROLL_END, LV_EVENT_DELETE, LV_EVENT_DRAW_MAIN,
    LV_EVENT_REFR_EXT_DRAW_SIZE,
    /* @req UI-43 - a line's own box-resize trigger
     * (line_pt_expr_resize_cb(), lumilang_style.inc). Nothing here runs a
     * layout pass, so nothing fires this on its own - lvmock_fire_size_changed()
     * is the explicit "LVGL noticed this object was resized" a host test
     * calls, the same shape lvmock_fire_draw() already is for
     * LV_EVENT_DRAW_MAIN. */
    LV_EVENT_SIZE_CHANGED,
    /* The drag gesture's (lumilang_drag.inc); nothing here fires them. */
    LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST,
    /* lv_obj_set_state() fires it when the state moved; a `while` look listens. */
    LV_EVENT_STATE_CHANGED,
    /* A press asks whether a point is on the object (lumilang_hit.inc); lv_mock_hit_test() sends it. */
    LV_EVENT_HIT_TEST,
    /* A text field's enter (lumilang_input.inc): it sends it to itself. */
    LV_EVENT_READY,
    /* A held node's run (on.repeat, lumilang_action.inc's repeat_gate); lvmock_fire() sends it. */
    LV_EVENT_LONG_PRESSED_REPEAT,
    /* A focused node's ring band (lumilang_style.inc); nothing here draws. */
    LV_EVENT_DRAW_POST
} lv_event_code_t;

/* The rest of this event's listeners on the object are skipped (repeat_gate). */
void lv_event_stop_processing(lv_event_t *e);

lv_event_code_t lv_event_get_code(lv_event_t *e);
/* @req UI-29 - line_draw_cb (lumilang_style.inc) reserves margin the same way
 * lv_scale.c's own tick ring does (its own LV_EVENT_REFR_EXT_DRAW_SIZE
 * handler): a stroke's rounded cap and clip-area rounding can paint a
 * little outside the object's own declared box, and a plain lv_obj clips a
 * custom draw to that box unless told otherwise. */
void lv_event_set_ext_draw_size(lv_event_t *e, int32_t size);

/* @req UI-29 - a `line` node draws itself directly (lumilang_build.inc's
 * line_draw_cb, lumilang_style.inc), the same primitive LVGL's own lv_scale.c
 * uses for its tick ring and lv_example_bar_6.c documents on a plain
 * lv_obj: one lv_draw_line() per segment inside LV_EVENT_DRAW_MAIN, no
 * custom lv_obj_class_t. Of `lv_layer_t` only the pass's clip and opacity exist here. */
typedef struct lv_layer_t lv_layer_t;
/* What every draw record starts with: the layer it draws on (LVGL's lv_draw_dsc_base_t, the fields LumiLang reads). */
typedef struct { lv_layer_t *layer; lv_opa_t drop_shadow_opa; lv_obj_t *obj; lv_part_t part; } lv_draw_dsc_base_t;   // namecheck: ok LVGL's own record
lv_layer_t *lv_event_get_layer(lv_event_t *e);

typedef struct {
    lv_draw_dsc_base_t base;
    lv_point_precise_t p1, p2;
    lv_color_t color;
    lv_opa_t opa;
    int32_t width;
    uint8_t round_start, round_end;
} lv_draw_line_dsc_t;
void lv_draw_line_dsc_init(lv_draw_line_dsc_t *dsc);
void lv_draw_line(lv_layer_t *layer, const lv_draw_line_dsc_t *dsc);

/* Style properties: only the four a lumilang document may put in a transition. */
#define LV_STYLE_BG_COLOR      1
#define LV_STYLE_TEXT_COLOR    2
#define LV_STYLE_OPA           3
#define LV_STYLE_BORDER_COLOR  4
#define LV_STYLE_RADIUS        5
#define LV_STYLE_LINE_COLOR    6
#define LV_STYLE_LINE_WIDTH    7
#define LV_STYLE_BG_OPA        8
#define LV_STYLE_ARC_COLOR     9
/* lumilang_retheme()'s other colours; the mock holds no local style to find them in. */
#define LV_STYLE_BG_GRAD_COLOR 10
#define LV_STYLE_OUTLINE_COLOR 11
#define LV_STYLE_SHADOW_COLOR  12
#define LV_STYLE_IMAGE_RECOLOR 13
/* lumilang_trigger.inc's fade: a part's own opacity. @req UI-66 */
#define LV_STYLE_TEXT_OPA      14
#define LV_STYLE_IMAGE_OPA     15
#define LV_STYLE_TRANSFORM_SCALE_X  16
#define LV_STYLE_TRANSFORM_SCALE_Y  17
#define LV_STYLE_TRANSFORM_ROTATION 18
#define LV_STYLE_RECOLOR_OPA   19
#define LV_STYLE_RECOLOR       20
#define LV_STYLE_TRANSFORM_WIDTH  21
#define LV_STYLE_TRANSFORM_HEIGHT 22
#define LV_STYLE_TRANSLATE_X   23
#define LV_STYLE_TRANSLATE_Y   24
#define LV_STYLE_TRANSITION    25
#define LV_STYLE_BORDER_WIDTH  26
#define LV_STYLE_BORDER_OPA    27
#define LV_STYLE_OUTLINE_WIDTH 28
#define LV_STYLE_OUTLINE_OPA   29
#define LV_STYLE_SHADOW_WIDTH  30
#define LV_STYLE_SHADOW_OPA    31
#define LV_SCALE_NONE          256

#define LV_PART_MAIN        0x000000u
#define LV_PART_SCROLLBAR   0x010000u
#define LV_PART_INDICATOR   0x020000u
#define LV_PART_KNOB        0x030000u
#define LV_PART_ITEMS       0x040000u
#define LV_PART_ANY         0x0F0000u
#define LV_STYLE_PROP_ANY   0xFFu

#define LV_STATE_DEFAULT   0x0000u
#define LV_STATE_CHECKED   0x0001u
#define LV_STATE_FOCUSED   0x0002u
#define LV_STATE_FOCUS_KEY 0x0004u
#define LV_STATE_EDITED    0x0008u
#define LV_STATE_PRESSED   0x0020u
#define LV_STATE_DISABLED  0x0080u
#define LV_STATE_USER_1    0x1000u

#define LV_OPA_TRANSP  0
#define LV_OPA_50      127
#define LV_OPA_60      153
#define LV_OPA_70      178
#define LV_OPA_COVER   255
#define LV_OPA_MAX     253
#define LV_OPA_MIN     2
#define LV_OPA_MIX2(a, b) ((lv_opa_t) (((int32_t) (a) * (b)) >> 8))

#define LV_DIR_HOR  0x03
#define LV_DIR_VER  0x0C

#define LV_OBJ_FLAG_HIDDEN          (1u << 0)
#define LV_OBJ_FLAG_CLICKABLE       (1u << 1)
#define LV_OBJ_FLAG_CHECKABLE       (1u << 3)
#define LV_OBJ_FLAG_SCROLLABLE      (1u << 4)
#define LV_OBJ_FLAG_SCROLL_ELASTIC  (1u << 5)
#define LV_OBJ_FLAG_SCROLL_MOMENTUM (1u << 6)
#define LV_OBJ_FLAG_SCROLL_ONE      (1u << 7)
#define LV_OBJ_FLAG_SCROLL_CHAIN_HOR (1u << 8)
#define LV_OBJ_FLAG_SCROLL_CHAIN_VER (1u << 9)
#define LV_OBJ_FLAG_SCROLL_CHAIN    (LV_OBJ_FLAG_SCROLL_CHAIN_HOR | LV_OBJ_FLAG_SCROLL_CHAIN_VER)
#define LV_OBJ_FLAG_PRESS_LOCK      (1u << 12)
#define LV_OBJ_FLAG_ADV_HITTEST     (1u << 16)
#define LV_OBJ_FLAG_SNAPPABLE       (1u << 14)
#define LV_OBJ_FLAG_SCROLL_ON_FOCUS (1u << 15)
#define LV_OBJ_FLAG_EVENT_BUBBLE    (1u << 13)
#define LV_OBJ_FLAG_IGNORE_LAYOUT   (1u << 10)
#define LV_OBJ_FLAG_FLOATING        (1u << 11)
#define LV_OBJ_FLAG_OVERFLOW_VISIBLE (1u << 23)
#define LV_OBJ_FLAG_USER_1          (1u << 19)
#define LV_OBJ_FLAG_USER_2          (1u << 20)
/* @req UI-48 - `clip`'s own per-object marker, real LVGL's own free-for-use
 * flag (src/core/lv_obj.h: USER_1..USER_4, this codebase already spends the
 * first two on gesture-exclude and the virt sizer). */
#define LV_OBJ_FLAG_USER_3          (1u << 21)
#define LV_OBJ_FLAG_USER_4          (1u << 22)

#define LV_ANIM_OFF 0

/* A face this build "carries". lv_mock.c defines every one lumilang.c names. */
#define LV_FONT_DECLARE(f) extern const lv_font_t f;

/* Real LVGL spins here forever when the pool is out. Nothing in the mock
 * allocates from the accounted pool, so this is unreachable; it is defined
 * because lumilang.c's own header quotes it as the failure it exists to avoid. */
#define LV_ASSERT_MALLOC(p) do { (void) (p); } while (0)

/* ------------------------------------------------------------ functions --- */
lv_color_t lv_color_hex(uint32_t c);
static inline bool lv_color_eq(lv_color_t a, lv_color_t b) { return a.hex == b.hex; }
uint32_t   lv_color_to_u32(lv_color_t c);
static inline uint16_t lv_color_to_u16(lv_color_t c)
{
    return (uint16_t) (((c.hex >> 8) & 0xF800) | ((c.hex >> 5) & 0x07E0) | ((c.hex >> 3) & 0x001F));
}
lv_style_res_t lv_obj_get_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_value_t *v,
                                           lv_style_selector_t s);
void lv_obj_set_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_value_t v, lv_style_selector_t s);
lv_obj_t *lv_layer_sys(void);
void lv_refr_now(lv_display_t *d);
/* `mix` of c1 to 255-`mix` of c2, per channel, as LVGL's own does. */
lv_color_t lv_color_mix(lv_color_t c1, lv_color_t c2, uint8_t mix);
lv_style_value_t lv_obj_get_style_prop(const lv_obj_t *o, lv_part_t part, lv_style_prop_t p);
bool lv_obj_remove_local_style_prop(lv_obj_t *o, lv_style_prop_t p, lv_style_selector_t s);

/* lumilang_trigger.inc's one timer: created, paused and resumed, never fired here. @req UI-66 */
typedef struct lv_timer_t lv_timer_t;
typedef void (*lv_timer_cb_t)(lv_timer_t *t);
#define LV_DEF_REFR_PERIOD 33
lv_timer_t *lv_timer_create(lv_timer_cb_t cb, uint32_t period, void *user_data);
void lv_timer_pause(lv_timer_t *t);
void lv_timer_reset(lv_timer_t *t);
void lv_timer_resume(lv_timer_t *t);
bool lv_timer_get_paused(lv_timer_t *t);
void lv_timer_delete(lv_timer_t *t);
void lv_obj_set_style_transform_pivot_x(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_transform_pivot_y(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_image_set_rotation(lv_obj_t *o, int32_t angle);
int32_t lv_image_get_rotation(lv_obj_t *o);
int32_t    lv_pct(int32_t x);

void lv_mem_monitor(lv_mem_monitor_t *m);

int32_t lv_display_get_horizontal_resolution(lv_display_t *d);
int32_t lv_display_get_vertical_resolution(lv_display_t *d);
typedef struct { struct { uint32_t w, h; } header; } lv_draw_buf_t;
lv_draw_buf_t *lv_display_get_buf_active(lv_display_t *d);   /* NULL: the mock has no render band */

lv_obj_t *lv_obj_create(lv_obj_t *parent);
lv_obj_t *lv_label_create(lv_obj_t *parent);
lv_obj_t *lv_button_create(lv_obj_t *parent);
lv_obj_t *lv_bar_create(lv_obj_t *parent);
lv_obj_t *lv_arc_create(lv_obj_t *parent);
lv_obj_t *lv_slider_create(lv_obj_t *parent);
lv_obj_t *lv_switch_create(lv_obj_t *parent);
/* @req UI-31 */

void lv_obj_delete(lv_obj_t *o);
void lv_obj_clean(lv_obj_t *o);
void lv_obj_remove_style_all(lv_obj_t *o);
void lv_obj_invalidate(lv_obj_t *o);

/* The style-refresh switch. In real LVGL (9.4, lv_obj_style.c) this is one
 * global bool that gates lv_obj_refresh_style(), and the two places that turn
 * it back on unconditionally - lv_obj_class_init_obj() and lv_obj_destructor()
 * - are modelled here too, in make() and destroy(). A mock that accepted the
 * calls and forgot them would let lumilang.c pass with every re-arm removed,
 * which is the trap ~/research/lumilang-build-architecture.md section 2c names
 * one layer down. lvmock_style_refresh_enabled()/lvmock_style_refreshes() in
 * lv_mock.h are how a test reads the account back. */
void lv_obj_enable_style_refresh(bool en);
void lv_obj_refresh_style(lv_obj_t *o, lv_style_selector_t part, lv_style_prop_t prop);
void lv_obj_update_layout(lv_obj_t *o);

lv_obj_t *lv_screen_active(void);
void      lv_screen_load(lv_obj_t *scr);
lv_obj_t *lv_layer_top(void);
lv_obj_t *lv_obj_get_screen(lv_obj_t *o);

uint32_t  lv_obj_get_child_count(const lv_obj_t *o);
lv_obj_t *lv_obj_get_child(const lv_obj_t *o, int32_t i);
/* Used to be how the now-removed scale-needle mechanism (@req UI-31) found
 * a needle's own scale: a needle carries no pointer of its own back to it,
 * the same as real LVGL's lv_line has none either. */
lv_obj_t *lv_obj_get_parent(const lv_obj_t *o);
bool      lv_obj_check_type(const lv_obj_t *o, const lv_obj_class_t *cls);

void  lv_obj_set_user_data(lv_obj_t *o, void *d);
void *lv_obj_get_user_data(const lv_obj_t *o);

void lv_obj_add_flag(lv_obj_t *o, lv_obj_flag_t f);
void lv_obj_remove_flag(lv_obj_t *o, lv_obj_flag_t f);
bool lv_obj_has_flag(const lv_obj_t *o, lv_obj_flag_t f);
bool lv_obj_has_flag_any(const lv_obj_t *o, lv_obj_flag_t f);
void lv_obj_add_state(lv_obj_t *o, lv_state_t s);
/* The other half of the state API, which lumilang.c needs since a state change
 * may be patched into a widget that is already up rather than rebuilt: a
 * `disabled` binding that goes false has to take LV_STATE_DISABLED off, and
 * a rebuild used to do that by making a new widget. */
void lv_obj_remove_state(lv_obj_t *o, lv_state_t s);
void lv_obj_set_state(lv_obj_t *o, lv_state_t s, bool v);
bool lv_obj_has_state(const lv_obj_t *o, lv_state_t s);

void lv_obj_set_size(lv_obj_t *o, int32_t w, int32_t h);
void lv_obj_set_width(lv_obj_t *o, int32_t w);
void lv_obj_set_height(lv_obj_t *o, int32_t h);
void lv_obj_set_pos(lv_obj_t *o, int32_t x, int32_t y);
void lv_obj_align(lv_obj_t *o, lv_align_t a, int32_t x, int32_t y);
void lv_obj_center(lv_obj_t *o);
int32_t lv_obj_get_width(const lv_obj_t *o);
int32_t lv_obj_get_height(const lv_obj_t *o);
int32_t lv_obj_get_content_width(const lv_obj_t *o);
int32_t lv_obj_get_content_height(const lv_obj_t *o);

/* @req UI-29 - line_draw_cb (lumilang_style.inc) needs the object's LAYER-
 * ABSOLUTE box: lv_draw_line() draws in the layer's own coordinate system,
 * not the object's local one, the same fact lv_example_bar_6.c's
 * lv_obj_get_coords(obj, &indic_area) call is there to get right. */
typedef struct { int32_t x1, y1, x2, y2; } lv_area_t;
struct lv_layer_t { lv_area_t _clip_area; lv_opa_t opa; struct { uint8_t blue, green, red, alpha; } recolor; };   // namecheck: ok LVGL's own field names
#define LV_MIN(a, b) ((a) < (b) ? (a) : (b))
#define LV_MAX(a, b) ((a) > (b) ? (a) : (b))
#define LV_ABS(x) ((x) > 0 ? (x) : -(x))
static inline int32_t lv_area_get_width(const lv_area_t *a) { return a->x2 - a->x1 + 1; }
static inline int32_t lv_area_get_height(const lv_area_t *a) { return a->y2 - a->y1 + 1; }
void lv_obj_get_content_coords(const lv_obj_t *o, lv_area_t *a);
void lv_obj_get_coords(const lv_obj_t *o, lv_area_t *coords);
void lv_obj_invalidate_area(const lv_obj_t *o, const lv_area_t *a);
bool lv_obj_area_is_visible(const lv_obj_t *o, lv_area_t *a);

void lv_obj_set_flex_flow(lv_obj_t *o, lv_flex_flow_t f);
void lv_obj_set_flex_align(lv_obj_t *o, lv_flex_align_t m, lv_flex_align_t c, lv_flex_align_t t);
void lv_obj_set_flex_grow(lv_obj_t *o, uint8_t g);
void lv_obj_set_grid_cell(lv_obj_t *o, lv_grid_align_t xa, int32_t col, int32_t colspan,
                          lv_grid_align_t ya, int32_t row, int32_t rowspan);
void lv_obj_set_grid_dsc_array(lv_obj_t *o, const int32_t *cols, const int32_t *rows);
void lv_obj_set_style_grid_column_dsc_array(lv_obj_t *o, const int32_t *cols, lv_style_selector_t s);

void lv_obj_set_scroll_dir(lv_obj_t *o, lv_dir_t d);
void lv_obj_set_scrollbar_mode(lv_obj_t *o, lv_scrollbar_mode_t m);
void lv_obj_set_scroll_snap_x(lv_obj_t *o, lv_scroll_snap_t s);
void lv_obj_set_scroll_snap_y(lv_obj_t *o, lv_scroll_snap_t s);
void lv_obj_scroll_to_x(lv_obj_t *o, int32_t x, bool anim);
void lv_obj_scroll_to_y(lv_obj_t *o, int32_t y, bool anim);
int32_t lv_obj_get_scroll_x(const lv_obj_t *o);
int32_t lv_obj_get_scroll_y(const lv_obj_t *o);
int32_t lv_obj_get_scroll_bottom(lv_obj_t *o);
int32_t lv_obj_get_scroll_right(lv_obj_t *o);
const lv_obj_class_t *lv_obj_get_class(const lv_obj_t *o);
lv_dir_t lv_obj_get_scroll_dir(const lv_obj_t *o);

void lv_obj_set_style_bg_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_bg_grad_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_bg_grad_dir(lv_obj_t *o, lv_grad_dir_t d, lv_style_selector_t s);
void lv_obj_set_style_bg_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s);
void lv_obj_set_style_text_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_text_font(lv_obj_t *o, const lv_font_t *f, lv_style_selector_t s);
void lv_obj_set_style_text_align(lv_obj_t *o, lv_text_align_t a, lv_style_selector_t s);
void lv_obj_set_style_border_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_border_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s);
void lv_obj_set_style_border_width(lv_obj_t *o, int32_t w, lv_style_selector_t s);
void lv_obj_set_style_arc_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_arc_rounded(lv_obj_t *o, bool r, lv_style_selector_t s);
void lv_obj_set_style_arc_width(lv_obj_t *o, int32_t w, lv_style_selector_t s);
/* @req UI-31 - a scale's ring/ticks and a needle's own line, both painted
 * through LVGL's generic line style props rather than arc's. */
void lv_obj_set_style_line_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);
void lv_obj_set_style_line_width(lv_obj_t *o, int32_t w, lv_style_selector_t s);
void lv_obj_set_style_line_rounded(lv_obj_t *o, bool r, lv_style_selector_t s);
void lv_obj_set_style_length(lv_obj_t *o, int32_t v, lv_style_selector_t s);
/* Used to be how the now-removed scale-needle mechanism (@req UI-31) read a
 * needle's own length back, not through `user_data` (lumilang_build.inc's own
 * comment said why); `scale_needles` is gone, so nothing calls this any
 * more, but it is real LVGL API and costs nothing to keep mocked. */
int32_t lv_obj_get_style_length(const lv_obj_t *o, lv_style_selector_t s);
void lv_obj_set_style_opa(lv_obj_t *o, lv_opa_t v, lv_style_selector_t s);
lv_opa_t lv_obj_get_style_opa(const lv_obj_t *o, lv_style_selector_t s);
void lv_obj_set_style_radius(lv_obj_t *o, int32_t r, lv_style_selector_t s);
void lv_obj_set_style_shadow_width(lv_obj_t *o, int32_t w, lv_style_selector_t s);
void lv_obj_set_style_pad_all(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_pad_bottom(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_pad_right(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_pad_row(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_margin_top(lv_obj_t *object, int32_t value, lv_style_selector_t selector);
void lv_obj_set_style_margin_right(lv_obj_t *object, int32_t value, lv_style_selector_t selector);
void lv_obj_set_style_margin_bottom(lv_obj_t *object, int32_t value, lv_style_selector_t selector);
void lv_obj_set_style_margin_left(lv_obj_t *object, int32_t value, lv_style_selector_t selector);
int32_t lv_obj_get_style_margin_top(const lv_obj_t *object, lv_style_selector_t selector);
int32_t lv_obj_get_style_margin_right(const lv_obj_t *object, lv_style_selector_t selector);
int32_t lv_obj_get_style_margin_bottom(const lv_obj_t *object, lv_style_selector_t selector);
int32_t lv_obj_get_style_margin_left(const lv_obj_t *object, lv_style_selector_t selector);
void lv_obj_set_style_text_line_space(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_pad_column(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_width(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_height(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_min_width(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_min_height(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_max_width(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_max_height(lv_obj_t *o, int32_t v, lv_style_selector_t s);
void lv_obj_set_style_transition(lv_obj_t *o, const lv_style_transition_dsc_t *d, lv_style_selector_t s);

int32_t lv_obj_get_style_border_width(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_pad_top(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_pad_left(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_width(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_height(const lv_obj_t *o, lv_style_selector_t s);
/* Minimums are not kept: 0, never LV_SIZE_CONTENT. */
int32_t lv_obj_get_style_min_width(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_min_height(const lv_obj_t *o, lv_style_selector_t s);
/* Layouts and grid cells are not kept: no layout, so no cell is stretched (lumilang_virt.inc hugs_axis_of()). */
enum { LV_LAYOUT_NONE, LV_LAYOUT_FLEX, LV_LAYOUT_GRID };
uint32_t lv_obj_get_style_layout(const lv_obj_t *o, lv_style_selector_t s);
lv_grid_align_t lv_obj_get_style_grid_cell_x_align(const lv_obj_t *o, lv_style_selector_t s);
lv_grid_align_t lv_obj_get_style_grid_cell_y_align(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_pad_bottom(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_pad_right(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_pad_row(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_text_line_space(const lv_obj_t *o, lv_style_selector_t s);
int32_t lv_obj_get_style_text_letter_space(const lv_obj_t *o, lv_style_selector_t s);
const lv_font_t *lv_obj_get_style_text_font(const lv_obj_t *o, lv_style_selector_t s);

void lv_style_transition_dsc_init(lv_style_transition_dsc_t *d, const lv_style_prop_t *props,
                                  lv_anim_path_cb_t path, uint32_t time, uint32_t delay,
                                  void *user_data);

lv_event_dsc_t *lv_obj_add_event_cb(lv_obj_t *o, lv_event_cb_t cb, lv_event_code_t code, void *user_data);   // namecheck: ok LVGL's own API, as the mock declares it
bool lv_obj_remove_event_cb(lv_obj_t *o, lv_event_cb_t cb);
uint32_t        lv_obj_get_event_count(lv_obj_t *o);
lv_event_dsc_t *lv_obj_get_event_dsc(lv_obj_t *o, uint32_t i);
lv_event_cb_t   lv_event_dsc_get_cb(lv_event_dsc_t *d);
void           *lv_event_dsc_get_user_data(lv_event_dsc_t *d);
void      *lv_event_get_target(lv_event_t *e);
lv_obj_t  *lv_event_get_target_obj(lv_event_t *e);
lv_obj_t  *lv_event_get_current_target_obj(lv_event_t *e);
void      *lv_event_get_user_data(lv_event_t *e);

void lv_label_set_text(lv_obj_t *o, const char *t);
void lv_label_set_text_fmt(lv_obj_t *o, const char *fmt, ...);
void lv_label_set_long_mode(lv_obj_t *o, lv_label_long_mode_t m);
/* Read back, because the patch path compares what a binding now resolves to
 * against what the widget is showing and calls the setter only when they
 * differ. Real LVGL returns a non-const pointer from a const object; so does
 * this. */
char *lv_label_get_text(const lv_obj_t *o);

void lv_bar_set_range(lv_obj_t *o, int32_t lo, int32_t hi);
void lv_bar_set_value(lv_obj_t *o, int32_t v, bool anim);
typedef enum { LV_ARC_MODE_NORMAL, LV_ARC_MODE_SYMMETRICAL,
               LV_ARC_MODE_REVERSE } lv_arc_mode_t;
void lv_arc_set_range(lv_obj_t *o, int32_t lo, int32_t hi);
void lv_arc_set_bg_angles(lv_obj_t *o, int32_t start, int32_t end);
void lv_arc_set_rotation(lv_obj_t *o, int32_t rotation);
void lv_arc_set_mode(lv_obj_t *o, lv_arc_mode_t mode);
int32_t lv_arc_get_bg_angle_start(lv_obj_t *o);
int32_t lv_arc_get_bg_angle_end(lv_obj_t *o);
/* @req UI-28 - arc_range() (lumilang.c) reads these back at both ends of a
 * sweep: the shorter-direction choice and the exec_cb's per-frame wrap.
 * lv_arc_set_range() is what lumilang_build.inc's build() calls first, so the
 * mock has to actually keep what it was given rather than discard it the
 * way lv_bar_set_range()/lv_slider_set_range() still do - no @req here
 * needs those two read back. */
int32_t lv_arc_get_min_value(lv_obj_t *o);
int32_t lv_arc_get_max_value(lv_obj_t *o);
void lv_arc_set_value(lv_obj_t *o, int32_t v);

void lv_slider_set_range(lv_obj_t *o, int32_t lo, int32_t hi);
void lv_slider_set_value(lv_obj_t *o, int32_t v, bool anim);
/* The value the last setter left, for the same comparison. The mock keeps
 * one number per object: a bar, an arc and a slider are three widgets here,
 * never one object being all three. */
int32_t lv_bar_get_value(const lv_obj_t *o);
int32_t lv_arc_get_value(const lv_obj_t *o);
int32_t lv_slider_get_value(const lv_obj_t *o);

lv_indev_t      *lv_indev_get_next(lv_indev_t *d);
/* The drag gesture reads the pointer; the mock has none, so no drag runs here. */
typedef struct { int32_t x, y; } lv_point_t;
void lv_obj_get_scroll_end(lv_obj_t *object, lv_point_t *end);
/* @req UI-88 - what LV_EVENT_HIT_TEST carries; `res` is the handler's answer. */
typedef struct { const lv_point_t *point; bool res; } lv_hit_test_info_t;
void *lv_event_get_param(lv_event_t *e);
/* Test-only: whether (x, y) is on `o` as LVGL's lv_obj_hit_test() would answer it. */
bool lv_mock_hit_test(lv_obj_t *o, int32_t x, int32_t y);
void lv_obj_set_ext_click_area(lv_obj_t *o, int32_t size);   /* @req UI-88 - a polygon's pad ring joins the click area; the mock keeps no click area */
typedef enum { LV_TEXT_FLAG_NONE = 0, LV_TEXT_FLAG_EXPAND = 1, LV_TEXT_FLAG_FIT = 2, LV_TEXT_FLAG_BREAK_ALL = 4 } lv_text_flag_t;
void lv_text_get_size(lv_point_t *size_res, const char *text, const lv_font_t *font, int32_t letter_space,
                      int32_t line_space, int32_t max_width, lv_text_flag_t flag);
lv_indev_t      *lv_indev_active(void);
void             lv_indev_wait_release(lv_indev_t *indev);
lv_obj_t        *lv_indev_get_scroll_obj(const lv_indev_t *d);
void             lv_indev_get_point(const lv_indev_t *d, lv_point_t *p);
typedef void (*lv_async_cb_t)(void *user_data);
int              lv_async_call(lv_async_cb_t cb, void *user_data);
lv_indev_type_t  lv_indev_get_type(lv_indev_t *d);
lv_indev_state_t lv_indev_get_state(lv_indev_t *d);
void             lv_indev_set_scroll_limit(lv_indev_t *d, uint8_t px);
typedef struct { lv_point_t point; lv_indev_state_t state; } lv_indev_data_t;
typedef void (*lv_indev_read_cb_t)(lv_indev_t *d, lv_indev_data_t *data);
lv_indev_read_cb_t lv_indev_get_read_cb(lv_indev_t *d);
void             lv_indev_set_read_cb(lv_indev_t *d, lv_indev_read_cb_t cb);
lv_obj_t        *lv_indev_search_obj(lv_obj_t *o, lv_point_t *p);
bool             lv_obj_is_visible(const lv_obj_t *o);

/* @req HW-33 - keypad focus. The mock has no keypad, so no group is ever made and none of these runs. */
typedef struct lv_group_t lv_group_t;
typedef void (*lv_group_focus_cb_t)(lv_group_t *g);
typedef struct { int unused; } lv_style_t;
#define LV_KEY_NEXT  9
#define LV_KEY_ENTER 10
#define LV_ANIM_ON   1
static inline lv_group_t *lv_group_create(void) { return NULL; }
static inline void lv_group_set_focus_cb(lv_group_t *g, lv_group_focus_cb_t cb) { (void) g; (void) cb; }
static inline lv_obj_t *lv_group_get_focused(const lv_group_t *g) { (void) g; return NULL; }
static inline void lv_group_focus_next(lv_group_t *g) { (void) g; }
static inline void lv_group_add_obj(lv_group_t *g, lv_obj_t *o) { (void) g; (void) o; }
static inline void lv_group_focus_obj(lv_obj_t *o) { (void) o; }
static inline uint32_t lv_group_get_obj_count(lv_group_t *g) { (void) g; return 0; }
static inline lv_obj_t *lv_group_get_obj_by_index(lv_group_t *g, uint32_t i) { (void) g; (void) i; return NULL; }
static inline void lv_group_remove_obj(lv_obj_t *o) { (void) o; }
static inline void lv_indev_set_group(lv_indev_t *d, lv_group_t *g) { (void) d; (void) g; }
typedef int lv_anim_enable_t;
static inline void lv_obj_scroll_to_view_recursive(lv_obj_t *o, int anim) { (void) o; (void) anim; }
static inline void lv_obj_scroll_by_bounded(lv_obj_t *o, int32_t dx, int32_t dy, lv_anim_enable_t a) { (void) o; (void) dx; (void) dy; (void) a; }
static inline int32_t lv_obj_get_scroll_top(lv_obj_t *o) { (void) o; return 0; }
static inline lv_group_t *lv_obj_get_group(const lv_obj_t *o) { (void) o; return NULL; }
int32_t lv_slider_get_min_value(const lv_obj_t *object);
int32_t lv_slider_get_max_value(const lv_obj_t *object);
/* A no-op but for a text field's enter (LV_EVENT_READY, lumilang_input.inc), which runs its handlers. */
void lv_obj_send_event(lv_obj_t *object, int code, void *parameter);
static inline void lv_style_init(lv_style_t *s) { (void) s; }
void lv_obj_report_style_change(lv_style_t *style);
static inline void lv_style_set_outline_width(lv_style_t *s, int32_t v) { (void) s; (void) v; }
static inline void lv_style_set_outline_pad(lv_style_t *s, int32_t v) { (void) s; (void) v; }
static inline void lv_style_set_outline_opa(lv_style_t *s, uint8_t v) { (void) s; (void) v; }
static inline void lv_style_set_outline_color(lv_style_t *s, lv_color_t c) { (void) s; (void) c; }
static inline void lv_obj_add_style(lv_obj_t *o, const lv_style_t *s, uint32_t sel) { (void) o; (void) s; (void) sel; }   // namecheck: ok LVGL's own API, as the mock declares it
/* A style that LVGL keeps in ROM: its properties are listed, not set. The mock keeps no cascade, so the list is only
 * held to be well formed; what is built from it compiles as the engine writes it. */
typedef struct { lv_style_prop_t prop; lv_style_value_t value; } lv_style_const_prop_t;   // namecheck: ok LVGL's own API, as the mock declares it
#define LV_STYLE_CONST_PROPS_END { 0, { .num = 0 } }
#define LV_STYLE_CONST_BG_COLOR(c)    { LV_STYLE_BG_COLOR, { .color = (c) } }
#define LV_STYLE_CONST_TEXT_COLOR(c)  { LV_STYLE_TEXT_COLOR, { .color = (c) } }
#define LV_STYLE_CONST_BG_OPA(v)      { LV_STYLE_BG_OPA, { .num = (v) } }
#define LV_STYLE_CONST_RECOLOR(c)     { LV_STYLE_RECOLOR, { .color = (c) } }
#define LV_STYLE_CONST_RECOLOR_OPA(v) { LV_STYLE_RECOLOR_OPA, { .num = (v) } }
#define LV_STYLE_CONST_RADIUS(v)      { LV_STYLE_RADIUS, { .num = (v) } }
#define LV_STYLE_CONST_TRANSITION(p)  { LV_STYLE_TRANSITION, { .ptr = (p) } }
#define LV_STYLE_CONST_INIT(name, props) const lv_style_t name = { (props)[0].prop }
#define LV_COLOR_MAKE(r, g, b) ((lv_color_t) { .hex = ((uint32_t) (r) << 16) | ((uint32_t) (g) << 8) | (uint32_t) (b) })
void lv_style_reset(lv_style_t *s);   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_style_set_transform_width(lv_style_t *s, int32_t v) { (void) s; (void) v; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_style_set_transform_height(lv_style_t *s, int32_t v) { (void) s; (void) v; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_style_set_transition(lv_style_t *s, const lv_style_transition_dsc_t *d) { (void) s; (void) d; }   // namecheck: ok LVGL's own API, as the mock declares it
typedef enum { LV_PALETTE_RED = 0 } lv_palette_t;
static inline lv_color_t lv_palette_main(lv_palette_t p) { (void) p; return (lv_color_t) { .hex = 0xF44336 }; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_dpx(int32_t n) { return n; }   // namecheck: ok LVGL's own API, as the mock declares it
void lv_obj_set_scrollable(lv_obj_t *o, bool scrollable);   // namecheck: ok LVGL's own API, as the mock declares it
void lv_obj_set_scroll_on_focus(lv_obj_t *o, bool on);   // namecheck: ok LVGL's own API, as the mock declares it
#define LV_OBJ_CLASS_GROUP_DEF_TRUE 2
#define LV_DPI_DEF 130
#define LV_COLOR_DEPTH 16
#define LV_IMAGE_FLAGS_COMPRESSED 0x08
typedef enum { LV_COVER_RES_COVER = 0, LV_COVER_RES_NOT_COVER, LV_COVER_RES_MASKED } lv_cover_res_t;
typedef struct { lv_cover_res_t res; const lv_area_t *area; } lv_cover_check_info_t;   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_refresh_self_size(lv_obj_t *o) { (void) o; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_set_clickable(lv_obj_t *o, bool on) { (void) o; (void) on; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_set_adv_hittest(lv_obj_t *o, bool on) { (void) o; (void) on; }   // namecheck: ok LVGL's own API, as the mock declares it
/* A percentage as LV_PCT() stores it (negatives as 1000 - x); LV_SIZE_CONTENT and the grid codes sit above 2000 and pass through. */
static inline int32_t lv_pct_to_px(int32_t v, int32_t base)   // namecheck: ok LVGL's own API, as the mock declares it
{
    if (!LV_COORD_IS_SPEC(v)) return v;
    int32_t stored = v & ~LV_COORD_TYPE_SPEC;
    if (stored > 2000) return v;
    return (stored > 1000 ? 1000 - stored : stored) * base / 100;
}
static inline void lv_area_set(lv_area_t *a, int32_t x1, int32_t y1, int32_t x2, int32_t y2) { *a = (lv_area_t) { x1, y1, x2, y2 }; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_area_move(lv_area_t *a, int32_t dx, int32_t dy) { a->x1 += dx; a->x2 += dx; a->y1 += dy; a->y2 += dy; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline bool lv_area_is_point_on(const lv_area_t *a, const lv_point_t *p, int32_t radius)   // namecheck: ok LVGL's own API, as the mock declares it
{
    (void) radius;   /* the mock has no rounded-corner hit test */
    return p->x >= a->x1 && p->x <= a->x2 && p->y >= a->y1 && p->y <= a->y2;
}
/* A picture is never drawn here, so the placement and the transformed box are not asserted by any suite: the box is the
 * unturned one, scaled about the pivot, which is LVGL's when nothing is rotated. */
static inline void lv_area_align(const lv_area_t *base, lv_area_t *to_align, int align, int32_t ox, int32_t oy)   // namecheck: ok LVGL's own API, as the mock declares it
{
    (void) base; (void) align; lv_area_move(to_align, ox, oy);
}
static inline void lv_obj_get_click_area(const lv_obj_t *o, lv_area_t *a) { lv_obj_get_coords(o, a); }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_image_buf_get_transformed_area(lv_area_t *res, int32_t w, int32_t h, int32_t angle, int32_t sx, int32_t sy,   // namecheck: ok LVGL's own API, as the mock declares it
                                                     const lv_point_t *pivot)
{
    (void) angle;
    res->x1 = pivot->x - (pivot->x * sx >> 8); res->y1 = pivot->y - (pivot->y * sy >> 8);
    res->x2 = res->x1 + (w * sx >> 8) - 1;      res->y2 = res->y1 + (h * sy >> 8) - 1;
}

typedef enum { LV_BASE_DIR_LTR = 0, LV_BASE_DIR_RTL } lv_base_dir_t;
static inline lv_base_dir_t lv_obj_get_style_base_dir(const lv_obj_t *o, lv_part_t part) { (void) o; (void) part; return LV_BASE_DIR_LTR; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_set_checkable(lv_obj_t *o, bool on) { (void) o; (void) on; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_calculate_ext_draw_size(lv_obj_t *o, lv_part_t part) { (void) o; (void) part; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
lv_state_t lv_event_get_prev_state(lv_event_t *e);   // namecheck: ok LVGL's own API, as the mock declares it
typedef enum { LV_RESULT_INVALID = 0, LV_RESULT_OK } lv_result_t;
/* The base class's event step: the mock's base has nothing to do, so a class's handler always goes on. */
static inline lv_result_t lv_obj_event_base(const lv_obj_class_t *cls, lv_event_t *e) { (void) cls; (void) e; return LV_RESULT_OK; }   // namecheck: ok LVGL's own API, as the mock declares it
void *lv_event_get_current_target(lv_event_t *e);   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_area_increase(lv_area_t *a, int32_t w, int32_t h) { a->x1 -= w; a->y1 -= h; a->x2 += w; a->y2 += h; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline bool lv_area_is_in(const lv_area_t *inner, const lv_area_t *outer, int32_t radius)
{
    (void) radius;   /* the mock has no rounded-corner test: a box inside is inside */
    return inner->x1 >= outer->x1 && inner->x2 <= outer->x2 && inner->y1 >= outer->y1 && inner->y2 <= outer->y2;
}
static inline bool lv_area_is_on(const lv_area_t *a, const lv_area_t *b)   // namecheck: ok LVGL's own API, as the mock declares it
{
    return a->x1 <= b->x2 && a->x2 >= b->x1 && a->y1 <= b->y2 && a->y2 >= b->y1;
}
static inline void lv_area_join(lv_area_t *r, const lv_area_t *a, const lv_area_t *b)   // namecheck: ok LVGL's own API, as the mock declares it
{
    r->x1 = a->x1 < b->x1 ? a->x1 : b->x1; r->y1 = a->y1 < b->y1 ? a->y1 : b->y1;
    r->x2 = a->x2 > b->x2 ? a->x2 : b->x2; r->y2 = a->y2 > b->y2 ? a->y2 : b->y2;
}

/* A flow dot is one filled circle - the three fields lumilang.c sets. */
#define LV_RADIUS_CIRCLE 0x7FFF
/* A `shapes` box sets the border and gradient too (UI-59). */
typedef enum { LV_BORDER_SIDE_NONE = 0, LV_BORDER_SIDE_TOP = 0x02, LV_BORDER_SIDE_FULL = 0x0F } lv_border_side_t;
void lv_obj_set_style_border_side(lv_obj_t *object, lv_border_side_t side, lv_style_selector_t selector);
typedef struct { lv_color_t color; lv_opa_t opa; uint8_t frac; } lv_grad_stop_t;
typedef struct { lv_grad_stop_t stops[2]; lv_grad_dir_t dir; } lv_grad_dsc_t;
typedef struct {
    lv_draw_dsc_base_t base;
    lv_color_t bg_color; lv_opa_t bg_opa; int32_t radius; lv_grad_dsc_t bg_grad;
    lv_opa_t outline_opa, shadow_opa, bg_image_opa; const void *bg_image_src;   // namecheck: ok LVGL's own API, as the mock declares it
    lv_color_t border_color; lv_opa_t border_opa; int32_t border_width; lv_border_side_t border_side;
} lv_draw_rect_dsc_t;
void lv_draw_rect_dsc_init(lv_draw_rect_dsc_t *d);
/* A layer of its own, a mask over it, and its blit: the mock draws nothing, so these only take their arguments. */
typedef struct { lv_area_t area; int32_t radius; } lv_draw_mask_rect_dsc_t;
typedef enum { LV_BLEND_MODE_NORMAL = 0 } lv_blend_mode_t;
typedef struct {
    lv_draw_dsc_base_t base;
    const void *src;
    lv_point_t pivot;
    int32_t scale_x, scale_y, rotation, clip_radius;
    bool antialias;
    lv_blend_mode_t blend_mode;
    lv_area_t image_area;
    lv_opa_t opa;
} lv_draw_image_dsc_t;
static inline lv_layer_t *lv_draw_layer_create(lv_layer_t *parent, int format, const lv_area_t *area) { (void) format; (void) area; return parent; }
static inline void lv_draw_mask_rect_dsc_init(lv_draw_mask_rect_dsc_t *d) { d->area = (lv_area_t) { 0, 0, 0, 0 }; d->radius = 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_draw_mask_rect(lv_layer_t *layer, const lv_draw_mask_rect_dsc_t *d) { (void) layer; (void) d; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_draw_image_dsc_init(lv_draw_image_dsc_t *d) { *d = (lv_draw_image_dsc_t) { .src = NULL, .scale_x = 256, .scale_y = 256, .opa = LV_OPA_COVER }; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_init_draw_image_dsc(lv_obj_t *o, lv_part_t part, lv_draw_image_dsc_t *d) { (void) o; (void) part; (void) d; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_draw_image(lv_layer_t *layer, const lv_draw_image_dsc_t *d, const lv_area_t *area) { (void) layer; (void) d; (void) area; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_draw_layer(lv_layer_t *layer, const lv_draw_image_dsc_t *d, const lv_area_t *area) { (void) layer; (void) d; (void) area; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_transform_width(const lv_obj_t *o, lv_part_t part) { (void) o; (void) part; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_transform_height(const lv_obj_t *o, lv_part_t part) { (void) o; (void) part; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
#define LV_MIN4(a, b, c, d) LV_MIN(LV_MIN(a, b), LV_MIN(c, d))
#define LV_CLAMP(lo, v, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
bool lv_obj_has_class(const lv_obj_t *o, const lv_obj_class_t *cls);   // namecheck: ok LVGL's own API, as the mock declares it
bool lv_obj_is_editable(const lv_obj_t *o);   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_init_draw_rect_dsc(lv_obj_t *o, lv_part_t part, lv_draw_rect_dsc_t *d) { (void) o; (void) part; (void) d; }   // namecheck: ok LVGL's own API, as the mock declares it
void lv_draw_rect(lv_layer_t *layer, const lv_draw_rect_dsc_t *d, const lv_area_t *a);
/* A text field and the keyboard draw their own text (lumilang_input.inc, UI-106). */
typedef struct {
    lv_draw_dsc_base_t base;
    const char *text; const lv_font_t *font; lv_color_t color; lv_text_align_t align;
    lv_point_t text_size; lv_text_flag_t flag; uint8_t text_local, text_static, decor, bidi_dir, opa;
    int32_t letter_space, line_space;
} lv_draw_label_dsc_t;
void lv_draw_label_dsc_init(lv_draw_label_dsc_t *descriptor);
void lv_draw_label(lv_layer_t *layer, const lv_draw_label_dsc_t *descriptor, const lv_area_t *area);
void lv_obj_delete_async(lv_obj_t *object);
lv_color_t lv_obj_get_style_text_color(const lv_obj_t *object, lv_style_selector_t selector);
typedef struct { lv_point_precise_t p[3]; lv_color_t color; lv_opa_t opa; } lv_draw_triangle_dsc_t;
void lv_draw_triangle_dsc_init(lv_draw_triangle_dsc_t *d);
void lv_draw_triangle(lv_layer_t *layer, const lv_draw_triangle_dsc_t *d);
int32_t lv_obj_get_style_radius(lv_obj_t *o, lv_style_selector_t s);
/* The focus ring's band reads what it draws against (lumilang_style.inc ring_band_draw); the mock keeps none of it. */
lv_color_t lv_obj_get_style_bg_color(const lv_obj_t *object, lv_style_selector_t selector);
lv_opa_t lv_obj_get_style_bg_opa(const lv_obj_t *object, lv_style_selector_t selector);
int32_t lv_obj_get_style_outline_width(const lv_obj_t *object, lv_style_selector_t selector);
lv_opa_t lv_obj_get_style_outline_opa(const lv_obj_t *object, lv_style_selector_t selector);
uint8_t lv_color_brightness(lv_color_t colour);

/* `clip`'s masked fill path (lumilang_style.inc, @req UI-48): the names and
 * signatures real LVGL 9.4.0 declares in draw/sw/lv_draw_sw_mask.h, so
 * lumilang_style.inc compiles unchanged against either - NOT lifted from LVGL's
 * own source (same stance as the rest of this file). The mock's own
 * `lv_draw_sw_mask_apply()` (lv_mock.c) is a geometrically-real but
 * non-antialiased stand-in for the real per-scanline circle math: this tier
 * checks what lumilang.c *decides* (a corner IS masked, at the right radius),
 * never pixel-perfect antialiasing, which only a real render can show. */
typedef enum {
    LV_DRAW_SW_MASK_RES_TRANSP,
    LV_DRAW_SW_MASK_RES_FULL_COVER,
    LV_DRAW_SW_MASK_RES_CHANGED,
    LV_DRAW_SW_MASK_RES_UNKNOWN
} lv_draw_sw_mask_res_t;
typedef struct { lv_area_t rect; int32_t radius; bool inv; } lv_draw_sw_mask_radius_param_t;
void lv_draw_sw_mask_radius_init(lv_draw_sw_mask_radius_param_t *param, const lv_area_t *rect,
                                 int32_t radius, bool inv);
lv_draw_sw_mask_res_t lv_draw_sw_mask_apply(void *masks[], lv_opa_t *mask_buf, int32_t abs_x,
                                            int32_t abs_y, int32_t len);
void lv_draw_sw_mask_free_param(void *param);
void lv_draw_sw_mask_cleanup(void);   /* drops the circle cache; lv_mock.h counts the calls */

/* The scratch row buffer line_fill_polygon() allocates only when `clip` is
 * active - real LVGL's own name, a plain malloc()/free() here (lv_mock.c). */
void *lv_malloc(size_t n);
void lv_free(void *p);

/* @req UI-37 - the display-level refresh hook a routed line's live geometry
 * hangs on. The mock keeps the one callback and fires it from
 * lv_mock_refr() so a test can drive "before a refresh" by hand. */
#define LV_EVENT_REFR_START 60
/* @req UI-59 - a shapes group asks for a refresh; the mock counts the asks. */
#define LV_EVENT_REFR_REQUEST 61
/* the end of a refresh: the mock keeps no hook on it, as it draws no shared edges */
#define LV_EVENT_REFR_READY 62
#define LV_BEZIER_VAL_MAX 1024L
#define LV_BEZIER_VAL_FLOAT(f) ((int32_t) ((f) * LV_BEZIER_VAL_MAX))
int32_t lv_cubic_bezier(int32_t x, int32_t x1, int32_t y1, int32_t x2, int32_t y2);
lv_display_t *lv_obj_get_display(const lv_obj_t *o);
void lv_display_send_event(lv_display_t *d, lv_event_code_t code, void *param);
#define lv_display_is_invalidation_enabled(d) ((void) (d), true)
#define lv_display_enable_invalidation(d, on) ((void) (d), (void) (on))
lv_display_t *lv_display_get_default(void);
lv_timer_t *lv_display_get_refr_timer(lv_display_t *d);
void lv_display_add_event_cb(lv_display_t *d, lv_event_cb_t cb, lv_event_code_t filter, void *user_data);
uint32_t lv_display_remove_event_cb_with_user_data(lv_display_t *d, lv_event_cb_t cb, void *user_data);
void lv_mock_refr(void);

/* Test-only: an event a test can hand to a callback it read off a widget. */
lv_event_t *lv_mock_event(lv_obj_t *target, void *user_data, lv_event_code_t code);

/* @req UI-60 - lv_image as far as lumilang_image.inc reaches: the source it
 * shows and its recolour. The header and descriptor carry LVGL's own field
 * names, because LVGLImage.py's tables initialise them by name. */
typedef enum {
    LV_COLOR_FORMAT_I1 = 0x07, LV_COLOR_FORMAT_I2 = 0x08, LV_COLOR_FORMAT_I4 = 0x09, LV_COLOR_FORMAT_I8 = 0x0A,
    LV_COLOR_FORMAT_A8 = 0x0E, LV_COLOR_FORMAT_ARGB8888 = 0x10,
    LV_COLOR_FORMAT_RGB565 = 0x12, LV_COLOR_FORMAT_RGB565A8 = 0x14
} lv_color_format_t;
#define LV_IMAGE_HEADER_MAGIC 0x19
#define LV_ATTRIBUTE_LARGE_CONST
typedef struct {
    uint32_t magic : 8, cf : 8, flags : 16;
    uint32_t w : 16, h : 16;
    uint32_t stride : 16, reserved_2 : 16;
} lv_image_header_t;
typedef struct {
    lv_image_header_t header;
    uint32_t data_size;
    const uint8_t *data;
    const void *reserved, *reserved_2;
} lv_image_dsc_t;
typedef enum {
    LV_IMAGE_ALIGN_CENTER, LV_IMAGE_ALIGN_TOP_LEFT, _LV_IMAGE_ALIGN_AUTO_TRANSFORM, LV_IMAGE_ALIGN_STRETCH, LV_IMAGE_ALIGN_CONTAIN,
    LV_IMAGE_ALIGN_CONTAIN_DOWNSCALE, LV_IMAGE_ALIGN_COVER
} lv_image_align_t;
lv_obj_t *lv_image_create(lv_obj_t *parent);
void lv_image_set_src(lv_obj_t *o, const void *src);
const void *lv_image_get_src(lv_obj_t *o);
#define lv_image_set_inner_align(o, align) ((void) (o), (void) (align))
#define lv_image_get_inner_align(o) ((void) (o), LV_IMAGE_ALIGN_CONTAIN)
#define lv_image_set_scale(o, zoom) ((void) (o), (void) (zoom))
#define lv_image_set_scale_x(o, zoom) ((void) (o), (void) (zoom))
#define lv_image_set_scale_y(o, zoom) ((void) (o), (void) (zoom))
#define lv_image_set_pivot(o, x, y) ((void) (o), (void) (x), (void) (y))
#define lv_image_set_offset_x(o, x) ((void) (o), (void) (x))
#define lv_image_set_offset_y(o, y) ((void) (o), (void) (y))
#define lv_image_get_src_width(o) ((void) (o), 24)
#define lv_image_get_src_height(o) ((void) (o), 24)
#define lv_obj_refresh_ext_draw_size(o) ((void) (o))
lv_state_t lv_obj_get_state(const lv_obj_t *o);
bool lv_obj_remove_event_cb_with_user_data(lv_obj_t *o, lv_event_cb_t cb, void *user_data);
#define lv_image_cache_drop(src) ((void) (src))
void lv_obj_set_style_image_recolor(lv_obj_t *o, lv_color_t c, lv_style_selector_t s);

lv_result_t lv_image_decoder_get_info(const void *src, lv_image_header_t *header);
/* Whether a format carries an alpha channel, for the ones the mock names. */
#define LV_COLOR_FORMAT_IS_INDEXED(cf) ((cf) >= LV_COLOR_FORMAT_I1 && (cf) <= LV_COLOR_FORMAT_I8)
static inline uint8_t lv_color_format_get_bpp(lv_color_format_t cf)   // namecheck: ok LVGL's own API, as the mock declares it
{
    return cf == LV_COLOR_FORMAT_I1 ? 1 : cf == LV_COLOR_FORMAT_I2 ? 2 : cf == LV_COLOR_FORMAT_I4 ? 4 : 8;
}
static inline bool lv_color_format_has_alpha(lv_color_format_t cf)   // namecheck: ok LVGL's own API, as the mock declares it
{
    return cf == LV_COLOR_FORMAT_A8 || cf == LV_COLOR_FORMAT_ARGB8888 || cf == LV_COLOR_FORMAT_RGB565A8;
}
static inline lv_opa_t lv_obj_get_style_image_opa(const lv_obj_t *o, lv_part_t part) { (void) o; (void) part; return LV_OPA_COVER; }   // namecheck: ok LVGL's own API, as the mock declares it

/* What a label's own text code names beyond the mock's one text size. The mock lays out and draws nothing, so these answer
 * with the plainest figure; no suite reads a measured wrap, and the figures keep a loop that walks lines finite. */
typedef struct { int32_t letter_space, line_space, max_width; lv_text_flag_t text_flags; } lv_text_attributes_t;
#define LV_TEXT_LEN_MAX 0x7FFFFFFF
void lv_text_get_size_attributes(lv_point_t *size_res, const char *text, const lv_font_t *font, const lv_text_attributes_t *attributes);   // namecheck: ok LVGL's own API, as the mock declares it
uint32_t lv_text_get_encoded_length(const char *text);
/* The mock's text is bytes: one byte a letter, eight pixels wide, which is what lv_text_get_size() above measures. */
int32_t lv_font_get_glyph_width(const lv_font_t *font, uint32_t letter, uint32_t next);
int32_t lv_text_get_line_width(const char *text, uint32_t length, const lv_font_t *font, const lv_text_attributes_t *attributes);
uint32_t lv_text_get_next_line(const char *text, uint32_t length, const lv_font_t *font, int32_t *used_width,
                               const lv_text_attributes_t *attributes);
void lv_text_encoded_letter_next_2(const char *text, uint32_t *letter, uint32_t *letter_next, uint32_t *index);
uint32_t lv_text_encoded_prev(const char *text, uint32_t *index);
uint32_t lv_text_encoded_get_char_id(const char *text, uint32_t byte_id);
uint32_t lv_text_encoded_get_byte_id(const char *text, uint32_t char_id);
void *lv_malloc_zeroed(size_t n);   // namecheck: ok LVGL's own API, as the mock declares it
void *lv_realloc(void *p, size_t n);   // namecheck: ok LVGL's own API, as the mock declares it
char *lv_strdup(const char *s);   // namecheck: ok LVGL's own API, as the mock declares it
static inline bool lv_area_intersect(lv_area_t *res, const lv_area_t *a, const lv_area_t *b)   // namecheck: ok LVGL's own API, as the mock declares it
{
    res->x1 = a->x1 > b->x1 ? a->x1 : b->x1; res->y1 = a->y1 > b->y1 ? a->y1 : b->y1;
    res->x2 = a->x2 < b->x2 ? a->x2 : b->x2; res->y2 = a->y2 < b->y2 ? a->y2 : b->y2;
    return res->x1 <= res->x2 && res->y1 <= res->y2;
}
static inline void lv_bidi_calculate_align(lv_text_align_t *align, uint8_t *dir, const char *text)   // namecheck: ok LVGL's own API, as the mock declares it
{
    (void) text; if (*align == LV_TEXT_ALIGN_AUTO) *align = LV_TEXT_ALIGN_LEFT; *dir = 0;
}
static inline lv_color_t lv_color_make(uint8_t r, uint8_t g, uint8_t b) { return LV_COLOR_MAKE(r, g, b); }   // namecheck: ok LVGL's own API, as the mock declares it
static inline lv_text_align_t lv_obj_calculate_style_text_align(const lv_obj_t *o, lv_part_t part, const char *text)   // namecheck: ok LVGL's own API, as the mock declares it
{
    (void) o; (void) part; (void) text; return LV_TEXT_ALIGN_LEFT;
}
static inline int32_t lv_obj_get_ext_draw_size(const lv_obj_t *o) { (void) o; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_flex_main_place(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_flex_cross_place(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_flex_track_place(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_set_style_flex_cross_place(lv_obj_t *o, lv_flex_align_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_set_style_flex_track_place(lv_obj_t *o, lv_flex_align_t v, lv_style_selector_t s) { (void) o; (void) v; (void) s; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_max_width(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return LV_COORD_MAX; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_max_height(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return LV_COORD_MAX; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_pad_column(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline lv_text_align_t lv_obj_get_style_text_align(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return LV_TEXT_ALIGN_AUTO; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline int32_t lv_obj_get_style_text_decor(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return 0; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline lv_opa_t lv_obj_get_style_text_opa(const lv_obj_t *o, lv_part_t p) { (void) o; (void) p; return LV_OPA_COVER; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_init_draw_label_dsc(lv_obj_t *o, lv_part_t part, lv_draw_label_dsc_t *d) { (void) o; (void) part; (void) d; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline bool lv_obj_is_style_any_width_content(const lv_obj_t *o) { (void) o; return false; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline bool lv_obj_is_style_any_height_content(const lv_obj_t *o) { (void) o; return false; }   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_obj_mark_layout_as_dirty(lv_obj_t *o) { (void) o; }   // namecheck: ok LVGL's own API, as the mock declares it
/* What an arc draws: the mock draws nothing, so these take their arguments. The sine is real (LumiLang places the knob with it). */
typedef struct {
    lv_draw_dsc_base_t base;
    lv_color_t color;
    lv_opa_t opa;   // namecheck: ok LVGL's own API, as the mock declares it
    int32_t width, start_angle, end_angle, radius;
    lv_point_t center;
    uint8_t rounded;
} lv_draw_arc_dsc_t;
static inline void lv_draw_arc_dsc_init(lv_draw_arc_dsc_t *descriptor) { *descriptor = (lv_draw_arc_dsc_t) { .opa = LV_OPA_COVER }; }
static inline void lv_draw_arc(lv_layer_t *layer, const lv_draw_arc_dsc_t *descriptor) { (void) layer; (void) descriptor; }
static inline void lv_draw_arc_get_area(int32_t x, int32_t y, uint16_t radius, int32_t start_angle, int32_t end_angle,
                                        int32_t width, bool rounded, lv_area_t *area)
{
    (void) start_angle; (void) end_angle; (void) rounded;   /* the whole ring's box: a superset of the swept part */
    *area = (lv_area_t) { x - radius, y - radius, x + radius, y + radius };
    lv_area_increase(area, width, width);
}
#define LV_TRIGO_SHIFT 15
int16_t lv_trigo_sin(int16_t angle);
static inline lv_color_t lv_obj_get_style_arc_color_filtered(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return (lv_color_t) { .hex = 0 }; }
static inline lv_opa_t lv_obj_get_style_arc_opa(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return LV_OPA_COVER; }
static inline lv_opa_t lv_obj_get_style_opa_recursive(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return LV_OPA_COVER; }
static inline void lv_obj_set_scroll_chain(lv_obj_t *object, bool on) { (void) object; (void) on; }
#define LV_OBJ_CLASS_EDITABLE_TRUE 1

/* A scale draws a ring or ticks and fills: the mock draws nothing, so these take their arguments and answer a plain style. */
typedef struct { lv_draw_dsc_base_t base; lv_color_t color; lv_opa_t opa; int32_t radius; } lv_draw_fill_dsc_t;   // namecheck: ok LVGL's own API, as the mock declares it
static inline void lv_draw_fill_dsc_init(lv_draw_fill_dsc_t *descriptor) { *descriptor = (lv_draw_fill_dsc_t) { .opa = LV_OPA_COVER }; }
static inline void lv_draw_fill(lv_layer_t *layer, const lv_draw_fill_dsc_t *descriptor, const lv_area_t *area) { (void) layer; (void) descriptor; (void) area; }
static inline void lv_obj_init_draw_arc_dsc(lv_obj_t *object, lv_part_t part, lv_draw_arc_dsc_t *descriptor) { (void) object; (void) part; (void) descriptor; }
static inline void lv_obj_init_draw_line_dsc(lv_obj_t *object, lv_part_t part, lv_draw_line_dsc_t *descriptor) { (void) object; (void) part; (void) descriptor; }
static inline int32_t lv_obj_get_style_arc_width(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return 0; }
static inline int32_t lv_obj_get_style_line_width(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return 0; }
static inline lv_color_t lv_obj_get_style_line_color(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return (lv_color_t) { .hex = 0 }; }
static inline lv_opa_t lv_obj_get_style_line_opa(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return LV_OPA_COVER; }
static inline const void *lv_obj_get_style_bg_image_src(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return NULL; }
static inline int32_t lv_obj_get_style_text_outline_stroke_width(const lv_obj_t *object, lv_part_t part) { (void) object; (void) part; return 0; }
static inline void lv_style_set_arc_width(lv_style_t *style, int32_t width) { (void) style; (void) width; }
static inline void lv_style_set_line_width(lv_style_t *style, int32_t width) { (void) style; (void) width; }
static inline void lv_style_set_length(lv_style_t *style, int32_t length) { (void) style; (void) length; }
#define lv_snprintf snprintf
#define LV_PRId32 "d"

#include "lv_obj_struct.h"   /* last: its fields use the types above */
