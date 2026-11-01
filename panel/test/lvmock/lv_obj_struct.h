#pragma once
/* The fake LVGL's object record, in the open so a class whose instance begins with an lv_obj_t (`lv_obj_t base;`, as
 * LumiLang's own native kinds do) compiles against it. Nothing outside lv_mock.c reads a field. */

#define LVM_MAX_EV     8
#define LVM_MAX_TRACE  4096
#define LVM_MAX_TEXT   96
#define LVM_MAX_INDEV  4

typedef struct { lv_event_cb_t cb; lv_event_code_t code; void *user_data; } ev_t;

struct lv_obj_t {
    struct lv_obj_t *parent;
    struct lv_obj_t **kids;
    uint32_t n_kids, cap_kids;
    const char *cls;
    const lv_obj_class_t *own_class;   /* a class made by lv_obj_class_create_obj(); NULL for the mock's own kinds */
    void *user_data;
    uint32_t flags;
    lv_state_t state;
    /* Bit 0: a DEFAULT-state transition was set; bit 1: a PRESSED one. */
    unsigned transitions;
    int32_t w, h, x, y;
    lv_area_t coords;   /* LVGL's own field: what a drawn class reads (the mock lays nothing out, so zero) */   // namecheck: ok LVGL's own API, as the mock declares it
    uint8_t w_layout, h_layout;   /* LVGL's: set when a layout sizes the object; the mock has none */   // namecheck: ok LVGL's own API, as the mock declares it
    uint8_t scrollable;   /* LVGL's bit: whether the object scrolls; LumiLang's scale clears it before it is drawn */
    bool rendered;      /* LVGL's: set once an object has been drawn; the mock draws nothing */
    /* The size lv_obj_update_layout() last announced with LV_EVENT_SIZE_CHANGED. */
    int32_t laid_w, laid_h;
    int32_t border_width, pad_top, pad_bottom, pad_left, pad_right, pad_row, line_space;
    /* lv_obj_align()'s offset, and whether it was asked for (@req UI-51). */
    int32_t align_x, align_y;
    bool aligned;
    int32_t radius;
    /* Was read back by the now-removed scale-needle mechanism
     * (@req UI-31); kept only as LV_STYLE_LENGTH scratch storage now. */
    int32_t style_length;
    const lv_font_t *font;
    lv_dir_t scroll_dir;
    int32_t value;
    /* An arc's sweep, seeded to LVGL's own 135..45 in lv_arc_create(): the
     * renderer reads one end back when a class states only the other, so a
     * mock that started them at zero would answer a question wrong rather
     * than not answer it. */
    int32_t arc_from, arc_to, arc_rot, arc_mode;
    /* @req UI-28 - an arc's value range, seeded to LVGL's own 0..100
     * default. arc_range() (lumilang.c) reads these back at both ends of a
     * sweep, so lv_arc_set_range() has to keep them - see lv_arc_set_range()
     * below for why bar/slider's own range setters still do not. */
    int32_t arc_min, arc_max;
    int32_t scroll_x, scroll_y;
    const void *image_src;     /* @req UI-60 */
    ev_t ev[LVM_MAX_EV];
    uint32_t n_ev;
    char text[LVM_MAX_TEXT];
    int serial;
};


/* LVGL's event descriptor: a callback, the code it is filtered on and its user data, the order ev_t keeps them in, so a
 * descriptor the mock hands out (a pointer to an ev_t) reads as LVGL's. */
struct lv_event_dsc_t { lv_event_cb_t cb; lv_event_code_t filter; void *user_data; };   // namecheck: ok LVGL's own record
_Static_assert(offsetof(struct lv_event_dsc_t, user_data) == offsetof(ev_t, user_data) && sizeof(struct lv_event_dsc_t) == sizeof(ev_t), "the mock's event record is LVGL's descriptor");
