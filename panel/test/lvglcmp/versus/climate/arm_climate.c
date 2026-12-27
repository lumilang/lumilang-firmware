/* The lvglcmp arm of the room-climate screen: LVGL C (CLIMATE_XML 0) or LVGL XML (1), built, changed and touched by cmp_main.c. */
#ifndef CLIMATE_XML
#define CLIMATE_XML 0
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cmp_arm.h"
#include "touch_pointer.h"
#include "climate.h"

static char *s_files[2];
static int s_now = 208;   /* the measured temperature in tenths; CLIMATE_NOW above the target: no smoke */

const char *arm_name(void) { return CLIMATE_XML ? "climate-xml" : "climate-c"; }

void arm_init(void)
{
    climate_values();
    if (getenv("CLIMATE_NOW")) s_now = atoi(getenv("CLIMATE_NOW"));
    lv_subject_set_int(&climate_now, s_now);
#if CLIMATE_XML
    climate_xml_init();
#endif
}

static char *slurp(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.xml", getenv("CLIMATE_XML_DIR") ? getenv("CLIMATE_XML_DIR") : ".", name);
    FILE *file = fopen(path, "rb");
    if (!file) { fprintf(stderr, "no %s\n", path); exit(2); }
    char *text = calloc(1, 65536);
    if (!text || !fread(text, 1, 65535, file)) exit(2);
    fclose(file);
    return text;
}

void arm_prepare(cmp_screen_t screen, int count)
{
    (void) screen; (void) count;
    static const char *const names[] = {"room", "climate"};
    for (int index = 0; CLIMATE_XML && index < 2; index++) if (!s_files[index]) s_files[index] = slurp(names[index]);
}

void arm_build(void)
{
    lv_obj_t *old = lv_screen_active();
#if CLIMATE_XML
    lv_obj_t *screen = climate_xml_screen(s_files[0], s_files[1]);
    if (!screen) { fprintf(stderr, "the XML screen did not load\n"); exit(3); }
#else
    lv_obj_t *screen = climate_screen();
#endif
    lv_screen_load(screen);
    if (old && old != screen) lv_obj_delete(old);
    lv_obj_update_layout(screen);
}

/* One value changes: the room's measured temperature, a tenth up and back. */
void arm_update(int step) { lv_subject_set_int(&climate_now, s_now + step % 2); }
void arm_frame(void) { lv_refr_now(NULL); }
void arm_touch_open(void) { touch_pointer_open(NULL); }

void arm_teardown(void)
{
    lv_obj_t *old = lv_screen_active(), *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
    printf("@@STATE {\"target\":%d,\"heat\":[%d,%d,%d,%d],\"mode\":%d}\n", (int) lv_subject_get_int(&climate_target),
           (int) lv_subject_get_int(&climate_rooms[0].heat), (int) lv_subject_get_int(&climate_rooms[1].heat),
           (int) lv_subject_get_int(&climate_rooms[2].heat), (int) lv_subject_get_int(&climate_rooms[3].heat), (int) lv_subject_get_int(&climate_mode));
}

/* The driver's calls this screen has no use for. */
void arm_set_files(const char *doc, const char *state) { (void) doc; (void) state; }
void arm_set_state2(const char *state) { (void) state; }
void arm_set_scroll_id(const char *id) { (void) id; }
void arm_set_hoist(bool on) { (void) on; }
const char *arm_document(void) { return NULL; }
void arm_scroll(int px) { (void) px; }
void arm_swap(cmp_screen_t to, int count) { (void) to; (void) count; arm_build(); }
void arm_set_sheet(bool on) { (void) on; }
void arm_sheet_open(void) {}
void arm_sheet_cover(void) {}
void arm_sheet_scroll(int px) { (void) px; }
void widgets_scroll_to(int px) { (void) px; }
int widgets_scroll_offset(int *first) { *first = 0; return 0; }
int arm_nodes(void) { return 0; }
