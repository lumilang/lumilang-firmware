/* What a screen holds is never used after it is let go of: pages, rebuilds, the host's callback and keypad focus,
 * each case in its own process under the sanitizers (test_lumilang_lifetime.py). A name as argv[1] runs that case alone.
 * @req SEC-28 */
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lumilang_assets.h"
#include "lumilang_input.h"
#include "lumilang_records_rig.h"

static lumilang_report_t report;
size_t __sanitizer_get_current_allocated_bytes(void);   /* the sanitizer's runtime: no header on every host */

/* ---------------------------------------------------------------------------------------------------------- steps -- */

static void start_screen(const char *document, const char *state)
{
    rig_screen_replace();
    rig_load(document, state, &report);
    rig_run(rig_now() + 500);
}

static void patch(const char *state)
{
    if (lumilang_patch(state, &report) != ESP_OK) broke("the patch %s was refused", state);
    rig_run(rig_now() + 1000);
}

static lumilang_dump_record_t shown(const char *id)
{
    lumilang_dump_record_t row = { 0 };
    if (!rig_record(id, &row)) broke("no record '%s' is shown", id);
    return row;
}

static void tap(const char *id)
{
    lumilang_dump_record_t row = shown(id);
    rig_tap((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2);
    rig_run(rig_now() + 1000);
}

static void key(lumilang_key_role_t role)
{
    lumilang_focus_key(role);
    rig_run(rig_now() + 100);
}

/* An 8 x 8 RGB565 picture of one colour as a `src`'s {"data"}. */
static const char *picture(uint16_t colour)
{
    static const char DIGIT[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static char written[4][256];
    static int turn;
    uint8_t bytes[12 + 128 + 2] = { 0x19, 0x12, 0, 0, 8, 0, 8, 0, 16, 0, 0, 0 };
    for (int at = 12; at < 140; at += 2) bytes[at] = (uint8_t) colour, bytes[at + 1] = (uint8_t) (colour >> 8);
    char *out = written[turn = (turn + 1) % 4], *to = out + sprintf(out, "{\"data\":\"");
    for (int at = 0; at < 140; at += 3) {
        uint32_t three = (uint32_t) bytes[at] << 16 | (uint32_t) bytes[at + 1] << 8 | bytes[at + 2];
        for (int digit = 0; digit < 4; digit++) *to++ = at + digit <= 140 ? DIGIT[three >> (18 - 6 * digit) & 63] : '=';
    }
    strcpy(to, "\"}");
    return out;
}

/* A fetched 8 x 8 picture of one colour for the first slot that asks. */
static void deliver_frame(uint16_t colour)
{
    uint8_t frame[12 + 128] = { 0x19, 0x12, 0, 0, 8, 0, 8, 0, 16, 0, 0, 0 };
    for (int at = 12; at < 140; at += 2) frame[at] = (uint8_t) colour, frame[at + 1] = (uint8_t) (colour >> 8);
    lumilang_image_want_t want = { 0 };
    if (!lumilang_image_want(0, &want)) broke("no slot wants a picture");
    void *room = lumilang_image_begin(sizeof frame);
    memcpy(room, frame, sizeof frame);
    if (!lumilang_image_put(want.slot, room, sizeof frame)) broke("the frame was refused");
    rig_run(rig_now() + 100);
}

/* ------------------------------------------------------------------------------- pictures, across a page's cut -- */

#define LINK "\"http://example.invalid/a.png\""
static const char *const PICTURE_PAGES =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":["
    "{\"type\":\"image\",\"src\":{\"$\":\"art\"},\"width\":40,\"height\":40,\"alt\":\"Waiting\"},"
    "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":[{\"type\":\"label\",\"text\":\"one\"}]},"
    "{\"type\":\"col\",\"hidden\":\"{page != 2}\",\"children\":[{\"type\":\"label\",\"text\":\"two\"}]}]}}";

static void art_patch(const char *art, int page)
{
    char state[320];
    snprintf(state, sizeof state, "{\"art\":%s,\"page\":%d}", art, page);
    patch(state);
}

/* Page 1 shown, the picture outside it patched away, the page left: the tree holds no block it released. */
static void picture_then_page_leaves(void)
{
    char state[320];
    snprintf(state, sizeof state, "{\"art\":%s,\"page\":1}", picture(0xF800));
    start_screen(PICTURE_PAGES, state);
    art_patch("\"pause\"", 1);
    art_patch("\"pause\"", 2);
}

static void picture_page_then_replace(void)
{
    picture_then_page_leaves();
    rig_screen_replace();
    rig_load(PICTURE_PAGES, "{\"art\":\"pause\",\"page\":1}", &report);
}

static void picture_page_then_new_picture(void)
{
    picture_then_page_leaves();
    art_patch(picture(0x001F), 2);
}

static void picture_page_frame(void)
{
    start_screen(PICTURE_PAGES, "{\"art\":" LINK ",\"page\":1}");
    deliver_frame(0xF800);
    art_patch(LINK, 2);
    art_patch("\"pause\"", 2);
    art_patch("\"pause\"", 1);
    rig_screen_replace();
}

/* Two images with the same data share one block: after the page's cut, one changing leaves the other's drawn. */
static void shared_picture_outlives_a_cut(void)
{
    static const char *const DOCUMENT =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":["
        "{\"type\":\"image\",\"src\":{\"$\":\"first\"},\"width\":8,\"height\":8,\"alt\":\"a\"},"
        "{\"type\":\"image\",\"id\":\"second\",\"src\":{\"$\":\"second\"},\"width\":8,\"height\":8,\"alt\":\"b\"},"
        "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":[{\"type\":\"label\",\"text\":\"one\"}]}]}}";
    char shared[256], state[640];
    snprintf(shared, sizeof shared, "%s", picture(0xF800));
    snprintf(state, sizeof state, "{\"first\":%s,\"second\":%s,\"page\":1}", shared, shared);
    start_screen(DOCUMENT, state);
    snprintf(state, sizeof state, "{\"first\":%s,\"second\":%s,\"page\":2}", shared, shared);
    patch(state);
    snprintf(state, sizeof state, "{\"first\":%s,\"second\":%s,\"page\":2}", picture(0x001F), shared);
    patch(state);
    lumilang_dump_record_t row = shown("second");
    uint16_t drawn = rig_pixel(row.area.x1 + 4, row.area.y1 + 4);
    if (drawn != 0xF800) broke("the image that kept the shared picture drew %04x, not f800", drawn);
}

/* A picture and a link by turns: the memory in use stays where it was. */
static void picture_to_link_keeps_nothing(void)
{
    start_screen(PICTURE_PAGES, "{\"art\":\"pause\",\"page\":1}");
    size_t settled = 0;
    for (int turn = 0; turn < 60; turn++) {
        art_patch(picture((uint16_t) (turn * 331)), 1);
        art_patch(LINK, 1);
        if (turn == 9) settled = __sanitizer_get_current_allocated_bytes();
    }
    size_t last = __sanitizer_get_current_allocated_bytes();
    if (last > settled + 4096) broke("%zu bytes more in use after 50 further changes of picture", last - settled);
}

/* A page's own picture read after a fetched frame, over every place its data may lie in the document: never the
 * frame's pixels (env ASAN_OPTIONS=malloc_fill_byte=1 makes an unwritten field one of those places). */
static void picture_after_frame_is_its_own(void)
{
    for (int pad = 0; pad < 300; pad++) {
        char document[1024], label[320];
        memset(label, 'x', (size_t) pad);
        label[pad] = '\0';
        snprintf(document, sizeof document,
                 "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":[{\"type\":\"label\",\"text\":\"%s\",\"max-lines\":1,\"width\":40},"
                 "{\"type\":\"image\",\"alt\":\"a\",\"src\":" LINK ",\"width\":8,\"height\":8},"
                 "{\"type\":\"col\",\"hidden\":\"{view != 1}\",\"children\":[{\"type\":\"image\",\"id\":\"own\",\"alt\":\"b\",\"src\":%s,\"width\":8,\"height\":8}]}]}}",
                 label, picture(0x001F));
        start_screen(document, "{\"view\":0}");
        deliver_frame(0xF800);
        patch("{\"view\":1}");
        lumilang_dump_record_t row = shown("own");
        uint16_t drawn = rig_pixel(row.area.x1 + 4, row.area.y1 + 4);
        if (drawn != 0x001F) {
            broke("with %d bytes ahead of it the page's picture drew %04x, not its own 001f", pad, drawn);
            return;
        }
    }
}

/* ----------------------------------------------------------------------------------- looks, across a page's cut -- */

static const char *const TAP_TABS =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"col\",\"hidden\":\"{view != 0}\",\"children\":[{\"type\":\"label\",\"text\":\"page zero\"}]},"
    "{\"type\":\"col\",\"hidden\":\"{view != 1}\",\"children\":[{\"type\":\"label\",\"text\":\"page one\"}]},"
    "{\"type\":\"row\",\"children\":[{\"type\":\"button\",\"id\":\"t0\",\"text\":\"t0\",\"on\":{\"tap\":{\"set\":{\"view\":0}}}},"
    "{\"type\":\"button\",\"id\":\"t1\",\"text\":\"t1\",\"on\":{\"tap\":{\"set\":{\"view\":1}}}}]}]}}";

static void look_made_while_a_page_shows(void)
{
    start_screen(TAP_TABS, "{\"view\":0}");
    for (int round = 0; round < 3; round++) {
        tap("t1");
        tap("t0");
    }
    if (!strstr(rig_all_text(), "page zero")) broke("page zero is not shown: '%s'", rig_all_text());
}

static const char *const SHARED_LOOKS =
    "{\"lumilang\":1,\"components\":{\"chip\":{\"root\":{\"type\":\"box\",\"width\":20,\"height\":20,"
    "\"while\":[{\"state\":\"{/lit}\",\"background-color\":\"danger\",\"duration\":200}]}}},"
    "\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"chip\",\"id\":\"outer\"},"
    "{\"type\":\"col\",\"hidden\":\"{view != 1}\",\"children\":[{\"type\":\"chip\",\"id\":\"inner\"}]},"
    "{\"type\":\"label\",\"text\":\"end\"}]}}";

static void shared_look_outlives_a_copy(void)
{
    start_screen(SHARED_LOOKS, "{\"view\":0,\"lit\":0}");
    for (int round = 0; round < 3; round++) {
        patch("{\"view\":1,\"lit\":0}");
        patch("{\"view\":1,\"lit\":1}");
        patch("{\"view\":0,\"lit\":1}");
        patch("{\"view\":0,\"lit\":0}");
    }
    if (rig_screen() == NULL) broke("no screen is up");
}

/* ------------------------------------------------------------------------- a host that renders from its callback -- */

#define COLUMN(control) "{\"lumilang\":1,\"id\":\"first\",\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":[" control "]}}"
static const char *const NEXT_DOCUMENT = "{\"lumilang\":1,\"id\":\"next\",\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"text\":\"next\"}]}}";

static int s_events, s_local_events;
static char s_from[32];

static void render_on_event(const lumilang_event_t *event)
{
    s_local_events += event->local;
    snprintf(s_from, sizeof s_from, "%s", event->from ? event->from : "");
    if (s_events++) return;
    lumilang_report_t inner;
    if (lumilang_load(NEXT_DOCUMENT, NULL, &inner) != ESP_OK) broke("the next document was refused");
}

/* `control` loaded as a document of the firmware's own, then driven by `drive`: the host hears it before the input call
 * returns, each event still local, and its render stands. */
static void host_renders(const char *document, void (*drive)(const lumilang_dump_record_t *control))
{
    rig_screen_replace();
    if (lumilang_load_local(document, NULL, &report) != ESP_OK) broke("the document was refused");
    rig_run(rig_now() + 500);
    lumilang_on_event(render_on_event);
    lumilang_dump_record_t control = shown("control");
    drive(&control);
    if (!s_events) broke("the host heard nothing before the input returned");
    rig_run(rig_now() + 500);
    if (s_local_events != s_events) broke("%d of %d events were marked local", s_local_events, s_events);
    if (!strstr(rig_all_text(), "next")) broke("the host's screen is not up: '%s'", rig_all_text());
}

static void drive_tap(const lumilang_dump_record_t *control)
{
    rig_tap((control->area.x1 + control->area.x2) / 2, (control->area.y1 + control->area.y2) / 2);
}

static void drive_last_segment(const lumilang_dump_record_t *control) { rig_tap(control->area.x2 - 10, (control->area.y1 + control->area.y2) / 2); }

static void drive_hold(const lumilang_dump_record_t *control)
{
    int32_t x = (control->area.x1 + control->area.x2) / 2, y = (control->area.y1 + control->area.y2) / 2;
    uint32_t started = rig_now() + 20;
    for (int step = 0; step <= 12; step++) rig_finger(x, y, true, started + (uint32_t) step * 60u);
    rig_finger(x, y, false, started + 800);
}

static void drive_across(const lumilang_dump_record_t *control)
{
    int32_t x = control->area.x1 + 20, y = control->area.y1 + 10;
    uint32_t started = rig_now() + 20;
    for (int step = 0; step <= 8; step++) rig_finger(x + step * 15, y + (control->area.y2 - control->area.y1 > 100 ? step * 12 : 0), true, started + (uint32_t) step * 50u);
    rig_finger(x + 120, y + (control->area.y2 - control->area.y1 > 100 ? 96 : 0), false, started + 500);
}

static void drive_keyboard(const lumilang_dump_record_t *control)
{
    drive_tap(control);   /* opens the keys; enter is one back from the first */
    lumilang_focus_key(LUMILANG_KEY_NEXT);
    lumilang_focus_key(LUMILANG_KEY_ACT);
    lumilang_focus_key(LUMILANG_KEY_PREV);
    lumilang_focus_key(LUMILANG_KEY_ACT);
}

static void host_renders_on_tap(void)
{
    host_renders(COLUMN("{\"type\":\"button\",\"id\":\"control\",\"text\":\"tap\",\"width\":200,\"height\":60,\"on\":{\"tap\":\"app.open\"}}"), drive_tap);
}

static void host_renders_on_two_keys(void)
{
    host_renders(COLUMN("{\"type\":\"button\",\"id\":\"control\",\"text\":\"set\",\"width\":200,\"height\":60,"
                        "\"on\":{\"tap\":{\"set\":{\"first\":1,\"second\":2},\"emit\":\"scene.set\"}}}"), drive_tap);
    if (s_events < 2) broke("%d events, one for each key written", s_events);
}

static void host_renders_on_segment(void)
{
    host_renders(COLUMN("{\"type\":\"input\",\"id\":\"control\",\"kind\":\"segmented\",\"width\":200,\"height\":40,"
                        "\"options\":[\"day\",\"week\",\"month\"],\"on\":{\"submit\":\"range.set\"}}"), drive_last_segment);
}

static void host_renders_on_hold(void)
{
    host_renders(COLUMN("{\"type\":\"button\",\"id\":\"control\",\"text\":\"hold\",\"width\":200,\"height\":60,\"on\":{\"hold\":\"app.open\"}}"), drive_hold);
}

static void host_renders_on_slide(void)
{
    host_renders(COLUMN("{\"type\":\"slider\",\"id\":\"control\",\"width\":200,\"height\":30,\"value\":10,\"on\":{\"change\":\"level.set\"}}"), drive_across);
}

static void host_renders_on_drag_end(void)
{
    host_renders(COLUMN("{\"type\":\"box\",\"id\":\"control\",\"width\":200,\"height\":200,\"drag\":{\"x\":{\"set\":\"across\",\"min\":0,\"max\":100},"
                        "\"y\":{\"set\":\"down\",\"min\":0,\"max\":100}},\"on\":{\"drag-end\":\"pad.end\"}}"), drive_across);
}

static void host_renders_on_submit(void)
{
    rig_keypad();
    host_renders(COLUMN("{\"type\":\"input\",\"id\":\"control\",\"width\":300,\"height\":40,\"on\":{\"submit\":\"name.set\"}}"), drive_keyboard);
}

/* ------------------------------------------------------------------------- a `set` that moves the records itself -- */

#define EIGHT "{\"type\":\"label\",\"text\":\"one\"},{\"type\":\"label\",\"text\":\"two\"},{\"type\":\"label\",\"text\":\"three\"}," \
    "{\"type\":\"label\",\"text\":\"four\"},{\"type\":\"label\",\"text\":\"five\"},{\"type\":\"label\",\"text\":\"six\"}," \
    "{\"type\":\"label\",\"text\":\"seven\"},{\"type\":\"label\",\"text\":\"eight\"}"
#define MENU "{\"type\":\"col\",\"hidden\":\"{menu < 1}\",\"children\":[" EIGHT "]}"

static void set_on_hold_shows_a_part(void)
{
    start_screen(COLUMN("{\"type\":\"button\",\"id\":\"control\",\"text\":\"hold\",\"width\":200,\"height\":60,\"on\":{\"hold\":{\"set\":{\"menu\":1}}}}," MENU),
                 "{\"menu\":0}");
    lumilang_dump_record_t control = shown("control");
    drive_hold(&control);
    rig_run(rig_now() + 500);
    if (!strstr(rig_all_text(), "eight")) broke("the menu is not shown: '%s'", rig_all_text());
}

static void set_on_change_shows_a_part(void)
{
    start_screen(COLUMN("{\"type\":\"slider\",\"id\":\"control\",\"width\":200,\"height\":30,\"value\":{\"$\":\"level\",\"min\":0,\"max\":100},"
                        "\"on\":{\"change\":{\"set\":{\"menu\":1}}}}," MENU), "{\"menu\":0,\"level\":10}");
    lumilang_dump_record_t control = shown("control");
    drive_across(&control);
    rig_run(rig_now() + 500);
    if (!strstr(rig_all_text(), "eight")) broke("the menu is not shown: '%s'", rig_all_text());
}

static void hear_from(const lumilang_event_t *event)
{
    s_events++;
    snprintf(s_from, sizeof s_from, "%s", event->from ? event->from : "");
}

/* A button on a page leaves it by its own tap or hold: its records are cut under the press that is still going, and
 * the tap's event still names it. */
static const char *const LEAVING_PAGE =
    "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":["
    "{\"type\":\"button\",\"id\":\"go\",\"text\":\"go\",\"width\":200,\"height\":40,\"on\":{\"tap\":{\"set\":{\"page\":\"away\"},\"emit\":\"went\"}}},"
    "{\"type\":\"button\",\"id\":\"stay\",\"text\":\"stay\",\"width\":200,\"height\":40,\"on\":{\"hold\":{\"set\":{\"page\":2}}}}," EIGHT "]},"
    "{\"type\":\"col\",\"hidden\":\"{page != 2}\",\"children\":[" EIGHT "]}]}}";

static void show_leaving_page(void)
{
    start_screen(LEAVING_PAGE, "{\"page\":0}");
    patch("{\"page\":1}");
}

static void tap_leaves_the_page_it_is_on(void)
{
    lumilang_on_event(hear_from);
    show_leaving_page();
    tap("go");
    if (s_events != 1 || strcmp(s_from, "go")) broke("%d events, the last from '%s', not one from 'go'", s_events, s_from);
    lumilang_dump_record_t row;
    if (rig_record("go", &row)) broke("the page is still shown");
}

static void hold_leaves_the_page_it_is_on(void)
{
    show_leaving_page();
    lumilang_dump_record_t stay = shown("stay");
    drive_hold(&stay);
    rig_run(rig_now() + 500);
    if (rig_record("stay", &stay)) broke("the page is still shown");
    if (!strstr(rig_all_text(), "eight")) broke("the other page is not shown: '%s'", rig_all_text());
}

/* A pad's drag writes the page, which cuts the slider under the finger and builds it again: the press has ended, so
 * the slider that stands there now reports nothing. */
static void drag_cuts_the_slider_under_the_finger(void)
{
    lumilang_on_event(hear_from);
    start_screen(COLUMN("{\"type\":\"box\",\"width\":220,\"height\":220,\"drag\":{\"x\":{\"set\":\"page\",\"min\":1,\"max\":3}},\"children\":["
                        "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":["
                        "{\"type\":\"slider\",\"id\":\"control\",\"width\":200,\"height\":30,\"value\":10,\"on\":{\"change\":\"moved\"}}]}]}"),
                 "{\"page\":0}");
    patch("{\"page\":1}");
    lumilang_dump_record_t control = shown("control");
    drive_across(&control);
    rig_run(rig_now() + 500);
    if (s_events) broke("%d events from a slider that had left, the last from '%s'", s_events, s_from);
}

/* ------------------------------------------------------------------------------ a keypad edit and its keypad focus -- */

static const char *const HOME =
    "{\"lumilang\":1,\"id\":\"home\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"button\",\"id\":\"other\",\"text\":\"home\",\"width\":120,\"height\":40,\"on\":{\"tap\":{\"emit\":\"x\"}}}]}}";
static const char *const SLIDER_SHEET =
    "{\"lumilang\":1,\"id\":\"sheet\",\"root\":{\"type\":\"col\",\"children\":["
    "{\"type\":\"slider\",\"id\":\"bright\",\"width\":200,\"height\":20,\"bind\":{\"$\":\"sp\",\"min\":0,\"max\":100}}]}}";

static void edit_the_first_stop(void)
{
    key(LUMILANG_KEY_NEXT);
    key(LUMILANG_KEY_ACT);
    key(LUMILANG_KEY_RIGHT);
}

static void keys_after(void)
{
    key(LUMILANG_KEY_RIGHT);
    key(LUMILANG_KEY_ACT);
    key(LUMILANG_KEY_NEXT);
    key(LUMILANG_KEY_ACT);
}

static void edit_on_a_sheet(void)
{
    rig_keypad();
    start_screen(HOME, NULL);
    if (rig_sheet_load(SLIDER_SHEET, "{\"sp\":50}", &report) != LUMILANG_OK) broke("the sheet was refused");
    rig_run(rig_now() + 500);
    edit_the_first_stop();
}

static void edit_outlives_its_sheet(void)
{
    edit_on_a_sheet();
    lumilang_layer_close(RIG_SHEET);
    if (lumilang_load(HOME, NULL, &report) != ESP_OK) broke("home was refused");
    rig_run(rig_now() + 500);
    keys_after();
}

static void edit_outlives_a_reload(void)
{
    edit_on_a_sheet();
    if (rig_sheet_load(SLIDER_SHEET, "{\"sp\":20}", &report) != LUMILANG_OK) broke("the sheet was refused");
    rig_run(rig_now() + 500);
    keys_after();
}

static void focus_on_a_sheet_built_again(void)
{
    static const char *const LIST =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"height\":300,\"children\":["
        "{\"type\":\"button\",\"id\":\"scan\",\"text\":\"scan\",\"on\":{\"tap\":{\"emit\":\"x\"}}},"
        "{\"type\":\"col\",\"id\":\"list\",\"height\":200,\"scroll\":\"y\",\"each\":{\"$\":\"rows\",\"limit\":64},"
        "\"children\":[{\"type\":\"button\",\"id\":\"ap\",\"height\":40,\"text\":\"{.name}\"}]}]}}";
    static char rows[1024];
    rig_keypad();
    start_screen(HOME, NULL);
    if (rig_sheet_load(LIST, NULL, &report) != LUMILANG_OK) broke("the sheet was refused");
    rig_run(rig_now() + 500);
    for (int count = 30; count <= 32; count++) {   /* a list that has rows now is built again, its focused record dropped */
        size_t length = (size_t) snprintf(rows, sizeof rows, "{\"rows\":[");
        for (int row = 0; row < count; row++) length += (size_t) snprintf(rows + length, sizeof rows - length, "%s{\"name\":\"net %d\"}", row ? "," : "", row);
        snprintf(rows + length, sizeof rows - length, "]}");
        if (lumilang_layer_patch(RIG_SHEET, rows) != LUMILANG_OK) broke("the patch was refused");
        rig_run(rig_now() + 500);
        key(LUMILANG_KEY_NEXT);
        key(LUMILANG_KEY_NEXT);
    }
}

/* ------------------------------------------------------------------------------- a sheet's state, across its patches -- */

/* A box that `g.uptime` redraws every frame, as wide as the sheet's state says, and a button that writes it. */
static const char *const SHEET_GROUP =
    "{\"lumilang\":1,\"classes\":{\"red\":{\"background-color\":\"#ff0000\"}},\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":["
    "{\"type\":\"shapes\",\"id\":\"drawn\",\"width\":200,\"height\":40,\"children\":["
    "{\"type\":\"box\",\"class\":\"red\",\"width\":\"{w+g.uptime*0}\",\"height\":40}]},"
    "{\"type\":\"button\",\"id\":\"widen\",\"text\":\"widen\",\"on\":{\"tap\":{\"set\":{\"w\":160}}}}]}}";

static void load_sheet_group(void)
{
    start_screen(HOME, NULL);
    if (rig_sheet_load(SHEET_GROUP, "{\"w\":40}", &report) != LUMILANG_OK) broke("the sheet was refused");
    rig_run(rig_now() + 500);
}

static void box_is_wide(void)
{
    rig_run(rig_now() + 500);
    lumilang_dump_record_t row = shown("drawn");
    uint16_t pixel = rig_pixel(row.area.x1 + 40, row.area.y1 + 20);   /* inside a box 160 wide, outside one 40 wide */
    if (pixel != 0xF800) broke("the box is not as wide as the sheet's state says: %04x beside its middle", pixel);
}

static void sheet_group_after_a_patch(void)
{
    load_sheet_group();
    if (lumilang_layer_patch(RIG_SHEET, "{\"w\":160}") != LUMILANG_OK) broke("the patch was refused");
    box_is_wide();
}

static void sheet_group_after_a_key_set(void)
{
    rig_keypad();
    load_sheet_group();
    key(LUMILANG_KEY_NEXT);
    key(LUMILANG_KEY_ACT);
    box_is_wide();
}

/* A 3D scene reads its state again when its box changes, after the patch that changed it freed the state before. */
static void sheet_scene_after_a_resize(void)
{
    start_screen(HOME, NULL);
    if (rig_sheet_load("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":["
                       "{\"type\":\"shapes\",\"width\":\"{wide}\",\"height\":100,\"camera\":{\"angle\":30,\"pitch\":30},"
                       "\"children\":[{\"type\":\"cuboid\",\"position\":[\"{px}\",0,0],\"size\":[4,4,4]}]}]}}",
                       "{\"wide\":100,\"px\":0}", &report) != LUMILANG_OK) broke("the sheet was refused");
    rig_run(rig_now() + 500);
    if (lumilang_layer_patch(RIG_SHEET, "{\"wide\":160}") != LUMILANG_OK) broke("the patch was refused");
    rig_run(rig_now() + 500);
}

/* ------------------------------------------------------------------------------------------- what a build divides by -- */

static void wrapping_list_with_negative_gap(void)
{
    static const char *const GAPS[] = { "-40", "-41", "-90", "\"{gap}\"" };
    for (size_t way = 0; way < sizeof GAPS / sizeof GAPS[0]; way++) {
        char document[512];
        snprintf(document, sizeof document,
                 "{\"lumilang\":1,\"root\":{\"type\":\"row\",\"width\":200,\"height\":100,\"wrap\":true,\"scroll\":\"y\",\"gap\":%s,"
                 "\"each\":{\"$\":\"items\"},\"children\":[{\"type\":\"box\",\"width\":40,\"height\":20}]}}", GAPS[way]);
        rig_screen_replace();
        if (lumilang_load(document, "{\"items\":[1,2,3,4,5,6,7,8,9,10,11,12],\"gap\":-40}", &report) != ESP_OK) continue;
        for (int step = 0; step <= 5; step++) rig_finger(100, 80 - step * 15, true, rig_now() + 30);
        rig_finger(100, 5, false, rig_now() + 30);
        rig_run(rig_now() + 1000);
    }
}

static void turning_line_with_no_points(void)
{
    static const char *const SHAPES[] = { "", "\"points\":[],", "\"points\":[\"a\",\"b\"]," };
    for (size_t way = 0; way < sizeof SHAPES / sizeof SHAPES[0]; way++) {
        char document[512];
        snprintf(document, sizeof document,
                 "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"polygon\",\"width\":48,\"height\":48,%s"
                 "\"while\":[{\"state\":\"{on}\",\"rotate\":{\"from\":0,\"to\":90},\"duration\":250}]}]}}", SHAPES[way]);
        rig_screen_replace();
        if (lumilang_load(document, "{\"on\":0}", &report) != ESP_OK) continue;
        patch("{\"on\":1}");
        patch("{\"on\":0}");
    }
}

/* A choice of text inside a template is written from the line it is written to. */
static void text_written_over_itself(void)
{
    start_screen("{\"lumilang\":1,\"root\":{\"type\":\"col\",\"children\":[{\"type\":\"label\",\"id\":\"line\",\"text\":\"{n}: {e ? 'on' : 'currently off'}\"}]}}",
                 "{\"e\":0,\"n\":\"hall\"}");
    if (strcmp(rig_text("line"), "hall: currently off")) broke("the label reads '%s'", rig_text("line"));
}

/* -------------------------------------------------------------------------------------------------------------- run -- */

#define CASE(name) { #name, name }
static const struct { const char *name; void (*run)(void); } CASES[] = {
    CASE(picture_page_then_replace), CASE(picture_page_then_new_picture), CASE(picture_page_frame), CASE(picture_to_link_keeps_nothing),
    CASE(picture_after_frame_is_its_own), CASE(shared_picture_outlives_a_cut), CASE(look_made_while_a_page_shows), CASE(shared_look_outlives_a_copy),
    CASE(host_renders_on_tap), CASE(host_renders_on_two_keys), CASE(host_renders_on_segment), CASE(host_renders_on_hold),
    CASE(host_renders_on_slide), CASE(host_renders_on_drag_end), CASE(host_renders_on_submit), CASE(set_on_hold_shows_a_part),
    CASE(set_on_change_shows_a_part), CASE(tap_leaves_the_page_it_is_on), CASE(hold_leaves_the_page_it_is_on), CASE(drag_cuts_the_slider_under_the_finger),
    CASE(edit_outlives_its_sheet), CASE(edit_outlives_a_reload), CASE(focus_on_a_sheet_built_again), CASE(wrapping_list_with_negative_gap),
    CASE(turning_line_with_no_points), CASE(text_written_over_itself), CASE(sheet_group_after_a_patch),
    CASE(sheet_group_after_a_key_set), CASE(sheet_scene_after_a_resize),
};

int main(int argc, char **argv)
{
    int failed = 0, run = 0;
    for (size_t at = 0; at < sizeof CASES / sizeof CASES[0]; at++) {
        if (argc > 1 && strcmp(argv[1], CASES[at].name)) continue;
        run++;
        fflush(stdout);
        pid_t child = fork();   /* a sanitizer's report ends the case it is in, not the others */
        if (!child) {
            world();
            CASES[at].run();
            fflush(stdout);
            _exit(fails ? 1 : 0);
        }
        int status = 0;
        bool passed_case = child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status);
        printf("  %s  %s\n", passed_case ? "ok  " : "FAIL", CASES[at].name);
        failed += !passed_case;
    }
    printf("%d of %d cases failed\n", failed, run);
    return failed || !run;
}
