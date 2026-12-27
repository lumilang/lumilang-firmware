/* The C beside the XML of the room-climate screen. LVGL 9.4's XML cannot tell whether it heats (a condition reads one subject),
 * run the smoke (a timeline does not repeat) or show the arc's half degrees as "21.5°". The other temperatures need LVGL's float
 * option in XML, and the chosen mode four buttons in place of the button matrix; both are done here. */
#include "climate.h"

#define TEXTS (CLIMATE_ROOMS + 2)
static lv_subject_t s_texts[TEXTS], s_heating;
static char s_buffers[TEXTS][2][20];

static void show_tenths(lv_observer_t *observer, lv_subject_t *subject)
{
    int32_t tenths = lv_subject_get_int(subject);
    lv_subject_snprintf(lv_observer_get_user_data(observer), subject == &climate_now ? "now %d.%d°" : "%d.%d°", (int) (tenths / 10), (int) (tenths % 10));
}

static void show_target(lv_observer_t *observer, lv_subject_t *subject)
{
    int32_t halves = lv_subject_get_int(subject);
    lv_subject_snprintf(lv_observer_get_user_data(observer), "%d.%d°", (int) (halves / 2), halves % 2 ? 5 : 0);
}

static void heating_changes(lv_observer_t *observer, lv_subject_t *subject)
{
    LV_UNUSED(observer);
    LV_UNUSED(subject);
    int32_t heating = lv_subject_get_int(&climate_now) < lv_subject_get_int(&climate_target) * 5;
    if (heating != lv_subject_get_int(&s_heating)) lv_subject_set_int(&s_heating, heating);
}

static void smoke_runs(lv_observer_t *observer, lv_subject_t *subject)
{
    climate_smoke_run(lv_observer_get_target_obj(observer), lv_subject_get_int(subject) != 0);
}

void climate_xml_init(void)
{
    static const char *const names[TEXTS] = {"kitchen_text", "bath_text", "bedroom_text", "study_text", "now_text", "target_text"};
    static const char *const heats[CLIMATE_ROOMS] = {"kitchen_heat", "bath_heat", "bedroom_heat", "study_heat"};
    lv_xml_register_font(NULL, "caption", &hearth_caption_12);
    lv_xml_register_font(NULL, "label", &hearth_label_14);
    lv_xml_register_font(NULL, "title", &hearth_title_22);
    lv_xml_register_font(NULL, "numeral", &hearth_numeral_44);
    lv_subject_init_int(&s_heating, 0);
    lv_xml_register_subject(NULL, "heating", &s_heating);
    lv_xml_register_subject(NULL, "target", &climate_target);
    for (int index = 0; index < TEXTS; index++) {
        lv_subject_init_string(&s_texts[index], s_buffers[index][0], s_buffers[index][1], sizeof s_buffers[index][0], "");
        lv_xml_register_subject(NULL, names[index], &s_texts[index]);
        if (index < CLIMATE_ROOMS) {
            lv_xml_register_subject(NULL, heats[index], &climate_rooms[index].heat);
            lv_subject_add_observer(&climate_rooms[index].tenths, show_tenths, &s_texts[index]);
        }
    }
    lv_subject_add_observer(&climate_now, show_tenths, &s_texts[CLIMATE_ROOMS]);
    lv_subject_add_observer(&climate_target, show_target, &s_texts[CLIMATE_ROOMS + 1]);
    lv_subject_add_observer(&climate_now, heating_changes, NULL);
    lv_subject_add_observer(&climate_target, heating_changes, NULL);
    lv_xml_register_event_cb(NULL, "mode_pressed", climate_mode_pressed);
}

/* The two files, as they come off the network, and the C they need. LVGL keeps what it registers, so once. */
lv_obj_t *climate_xml_screen(const char *room, const char *climate)
{
    static bool registered;
    if (!registered && (lv_xml_register_component_from_data("room", room) != LV_RESULT_OK
                        || lv_xml_register_component_from_data("climate", climate) != LV_RESULT_OK)) return NULL;
    registered = true;
    lv_obj_t *view = lv_xml_create_screen("climate");
    if (!view) return NULL;
    lv_obj_t *smoke = lv_obj_find_by_name(view, "smoke");
    lv_obj_add_event_cb(smoke, climate_smoke_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_subject_add_observer_obj(&s_heating, smoke_runs, smoke, NULL);
    lv_subject_add_observer_obj(&climate_mode, climate_show_mode, lv_obj_find_by_name(view, "modes"), NULL);
    return view;
}
