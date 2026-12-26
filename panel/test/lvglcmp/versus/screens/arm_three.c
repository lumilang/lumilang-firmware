/* lvglcmp arm for the three-form comparison: the value, keypad and list screens in plain LVGL C (THREE_XML 0) or
 * through LVGL 9.4's lv_xml from files read before the build (THREE_XML 1). Lab-only measurement harness. */
#ifndef THREE_XML
#define THREE_XML 0   /* the chip app builds the C screens */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "cmp_arm.h"
#include "ground.h"
#include "lumilang_fonts.h"
#include "touch_pointer.h"

static cmp_screen_t s_screen;
static int s_n;
static lv_obj_t *s_list;   /* what scrolls, for the driver's fling */

#if THREE_XML
static const char *NAMES[] = {"value", "key", "keypad", "row", "list"};
static char *s_xml[5];
static char *slurp(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.xml", getenv("THREE_XML_DIR") ? getenv("THREE_XML_DIR") : ".", name);
    FILE *file = fopen(path, "rb");
    if (!file) { fprintf(stderr, "no %s\n", path); exit(2); }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *text = malloc((size_t) size + 1);
    if (fread(text, 1, (size_t) size, file) != (size_t) size) exit(2);
    text[size] = 0;
    fclose(file);
    return text;
}
#else
void screen_value(lv_obj_t *screen);
void screen_keypad(lv_obj_t *screen, int keys);
lv_obj_t *screen_list(lv_obj_t *screen, int rows);
#endif

const char *arm_name(void) { return THREE_XML ? "xml" : "c"; }
void arm_init(void)
{
#if THREE_XML
    lv_xml_register_font(NULL, "title", &hearth_title_22);
    lv_xml_register_font(NULL, "label", &hearth_label_14);
    lv_xml_register_font(NULL, "body", &hearth_body_17);
#endif
}
void ground(lv_obj_t *object) { ground_of(object, &hearth_body_17); }
void arm_prepare(cmp_screen_t screen, int n)
{
    s_screen = screen;
    s_n = n;
#if THREE_XML
    for (int name_index = 0; name_index < 5; name_index++) if (!s_xml[name_index]) s_xml[name_index] = slurp(NAMES[name_index]);
#endif
}
void arm_set_files(const char *doc, const char *state) { (void) doc; (void) state; fprintf(stderr, "three: no files\n"); exit(2); }
void arm_set_state2(const char *state) { arm_set_files(NULL, state); }
void arm_set_scroll_id(const char *id) { arm_set_files(id, NULL); }
void arm_set_hoist(bool on) { (void) on; }
const char *arm_document(void) { return NULL; }

void arm_build(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *screen = lv_obj_create(NULL);
    ground(screen);
#if THREE_XML
    const char *name = s_screen == SCREEN_VALUE ? "value" : s_screen == SCREEN_GRID ? "keypad" : "list";
    if (s_screen == SCREEN_GRID) lv_xml_register_component_from_data("key", s_xml[1]);
    if (s_screen == SCREEN_LIST) lv_xml_register_component_from_data("row", s_xml[3]);
    lv_xml_register_component_from_data(name, s_xml[s_screen == SCREEN_VALUE ? 0 : s_screen == SCREEN_GRID ? 2 : 4]);
    lv_obj_t *made = lv_xml_create(screen, name, NULL);
    if (!made) { fprintf(stderr, "lv_xml_create %s failed\n", name); exit(3); }
    s_list = made;
#else
    if (s_screen == SCREEN_VALUE) screen_value(screen);
    else if (s_screen == SCREEN_GRID) screen_keypad(screen, s_n);
    else s_list = screen_list(screen, s_n);
#endif
    lv_screen_load(screen);
    if (old && old != screen) lv_obj_delete(old);
    lv_obj_update_layout(screen);
}
void arm_update(int step) { (void) step; }
void arm_frame(void) { lv_refr_now(NULL); }
void arm_scroll(int px) { (void) px; }
void arm_swap(cmp_screen_t to, int n) { s_screen = to; s_n = n; arm_build(); }
void arm_set_sheet(bool on) { (void) on; }
void arm_sheet_open(void) {}
void arm_sheet_cover(void) {}
void arm_sheet_scroll(int px) { (void) px; }
void arm_teardown(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
}
int arm_nodes(void) { return 0; }
void arm_touch_open(void) { touch_pointer_open(NULL); }
void widgets_scroll_to(int px)
{
    lv_obj_scroll_to_y(s_list, px, LV_ANIM_OFF);
    lv_obj_update_layout(s_list);
}
int widgets_scroll_offset(int *first)
{
    int offset = (int) lv_obj_get_scroll_y(s_list);
    *first = offset / 60;
    return offset;
}
