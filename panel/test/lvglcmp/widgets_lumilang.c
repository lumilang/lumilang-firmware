/*
 * The lumilang arm's widget screens (widget_screens.h): an arc gauge or ring, a stack of bars, a slider, a grid of buttons and a
 * mixed page of them, each a document the arm writes in widgets_prepare(), outside every measured region, and loads with
 * lumilang_load() as a panel app does. A value change is lumilang_patch(), the board's state-only update; touch reaches LumiLang through
 * lumilang_input() on each pointer read, as panel_input.c's does. @req CAP-3
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "esp_err.h"
#include "cmp_heap.h"
#include "touch_pointer.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "widget_screens.h"

#define DOCUMENT_MAX (16 * 1024)
#define STATE_MAX 512

static char *s_document;
static char s_state[STATE_MAX];
static cmp_screen_t s_screen;
static int s_count;
static lumilang_report_t s_report;
static char *s_list_state;   /* a long list's items, harness scratch outside the account */
#define LIST_STATE_MAX (LIST_ROWS_MAX * 64)
#define LIST_ID "cmp_rows"

/* Transitions are skipped, as the comparison measures a change from its arrival to its final picture: arcs opt out of the value
 * role (`motion` none) and the pressed look snaps (`duration` 0). */
/* The state the screen's widgets read: v0.. for arcs and bars, vol for the slider, p0.. for the page's rows, none for buttons. */
static void state_write(int step)
{
    bool own_values = s_screen == SCREEN_ARC || s_screen == SCREEN_BAR;
    int values = own_values || s_screen >= SCREEN_PAGE ? s_count : 0;
    size_t at = (size_t) snprintf(s_state, STATE_MAX, "{");
    for (int index = 0; index < values; index++)
        at += (size_t) snprintf(s_state + at, STATE_MAX - at, "%s\"%c%d\":%d", index ? "," : "", own_values ? 'v' : 'p', index,
                                widget_value(index, step));
    if (s_screen == SCREEN_SLIDER) at += (size_t) snprintf(s_state + at, STATE_MAX - at, "\"vol\":%d", widget_value(0, step));
    snprintf(s_state + at, STATE_MAX - at, "}");
}

static size_t text_arc(char *text, size_t room)
{
    size_t at = (size_t) snprintf(text, room,
        "{\"lumilang\":1,\"id\":\"cmp_arc\",\"classes\":{\"ring\":{\"arc-color\":\"#%06X\",\"track-color\":\"#%06X\","
        "\"arc-width\":%d,\"from\":%d,\"to\":%d,\"arc-knob\":false}},"
        "\"root\":{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[",
        WIDGET_LIT, WIDGET_TRACK, arc_width(s_count), ARC_FROM, ARC_TO);
    for (int index = 0; index < s_count; index++)
        at += (size_t) snprintf(text + at, room - at,
            "%s{\"type\":\"arc\",\"id\":\"a%d\",\"class\":\"ring\",\"width\":%d,\"height\":%d,\"at\":[50,50],\"motion\":{\"kind\":\"none\"},"
            "\"value\":{\"$\":\"v%d\",\"min\":0,\"max\":100}}", index ? "," : "", index,
            arc_diameter(s_count, index), arc_diameter(s_count, index), index);
    return at + (size_t) snprintf(text + at, room - at, "]}}");
}

static size_t text_bar(char *text, size_t room)
{
    size_t at = (size_t) snprintf(text, room,
        "{\"lumilang\":1,\"id\":\"cmp_bar\",\"classes\":{\"track\":{\"background-color\":\"#%06X\",\"border-radius\":6}},"
        "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\","
        "\"gap\":%d,\"children\":[", WIDGET_TRACK, BAR_PITCH - BAR_HEIGHT);
    for (int index = 0; index < s_count; index++)
        at += (size_t) snprintf(text + at, room - at,
            "%s{\"type\":\"bar\",\"id\":\"b%d\",\"class\":\"track\",\"width\":%d,\"height\":%d,"
            "\"value\":{\"$\":\"v%d\",\"min\":0,\"max\":100}}", index ? "," : "", index, BAR_WIDTH, BAR_HEIGHT, index);
    return at + (size_t) snprintf(text + at, room - at, "]}}");
}

static size_t text_slider(char *text, size_t room)
{
    return (size_t) snprintf(text, room,
        "{\"lumilang\":1,\"id\":\"cmp_slider\",\"classes\":{\"track\":{\"background-color\":\"#%06X\",\"border-radius\":6},"
        "\"reading\":{\"font\":\"title\",\"color\":\"#%06X\"}},"
        "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"justify\":\"center\",\"align\":\"center\","
        "\"gap\":16,\"children\":[{\"type\":\"label\",\"id\":\"reading\",\"class\":\"reading\",\"text\":\"{vol}\"},"
        "{\"type\":\"slider\",\"id\":\"vol\",\"class\":\"track\",\"width\":%d,\"height\":%d,"
        "\"bind\":{\"$\":\"vol\",\"min\":0,\"max\":100,\"step\":1}}]}}",
        WIDGET_TRACK, WIDGET_TEXT, SLIDER_WIDTH, SLIDER_HEIGHT);
}

#define KEY_CLASS \
    "\"key\":{\"background-color\":\"#%06X\",\"border-radius\":6,\"border-color\":\"#%06X\",\"border-width\":1," \
    "\"color\":\"#%06X\",\"font\":\"title\",\"while\":[{\"state\":\"pressed\",\"background-color\":\"#%06X\",\"duration\":0}]}"

static size_t text_buttons(char *text, size_t room)
{
    size_t at = (size_t) snprintf(text, room, "{\"lumilang\":1,\"id\":\"cmp_buttons\",\"classes\":{");
    at += (size_t) snprintf(text + at, room - at, KEY_CLASS, WIDGET_KEY, WIDGET_KEY_LINE, WIDGET_TEXT, WIDGET_KEY_HELD);
    at += (size_t) snprintf(text + at, room - at,
        "},\"root\":{\"type\":\"row\",\"width\":\"fill\",\"height\":\"fill\",\"wrap\":true,\"padding\":%d,\"gap\":%d,\"children\":[",
        KEY_GAP, KEY_GAP);
    for (int index = 0; index < s_count; index++)
        at += (size_t) snprintf(text + at, room - at,
            "%s{\"type\":\"button\",\"id\":\"k%d\",\"class\":\"key\",\"width\":%d,\"height\":%d,\"text\":\"%d\","
            "\"on\":{\"tap\":\"key.%d\"}}", index ? "," : "", index, KEY_WIDTH, KEY_HEIGHT, index % 10, index);
    return at + (size_t) snprintf(text + at, room - at, "]}}");
}

/* One row of the page by kind: a bar, a slider, an arc with its reading, or four keys. */
static size_t text_page_row(char *text, size_t room, int index)
{
    size_t at = (size_t) snprintf(text, room, "{\"type\":\"row\",\"width\":\"fill\",\"height\":%d,\"gap\":12,\"align\":\"center\","
                                  "\"children\":[", PAGE_ROW_HEIGHT);
    switch (index % PAGE_ROW_KINDS) {
    case PAGE_BAR_ROW:
        at += (size_t) snprintf(text + at, room - at,
            "{\"type\":\"label\",\"class\":\"note\",\"width\":100,\"text\":\"Level %d\"},"
            "{\"type\":\"bar\",\"class\":\"track\",\"width\":300,\"height\":16,\"value\":{\"$\":\"p%d\",\"min\":0,\"max\":100}}",
            index, index);
        break;
    case PAGE_SLIDER_ROW:
        at += (size_t) snprintf(text + at, room - at,
            "{\"type\":\"label\",\"class\":\"note\",\"width\":100,\"text\":\"Gain %d\"},"
            "{\"type\":\"slider\",\"class\":\"track\",\"width\":300,\"height\":16,\"bind\":{\"$\":\"p%d\",\"min\":0,\"max\":100,\"step\":1}}",
            index, index);
        break;
    case PAGE_ARC_ROW:
        at += (size_t) snprintf(text + at, room - at,
            "{\"type\":\"arc\",\"class\":\"ring\",\"width\":56,\"height\":56,\"motion\":{\"kind\":\"none\"},\"value\":{\"$\":\"p%d\",\"min\":0,\"max\":100}},"
            "{\"type\":\"label\",\"class\":\"note\",\"text\":\"{p%d}\"}", index, index);
        break;
    default:
        for (int key = 0; key < 4; key++)
            at += (size_t) snprintf(text + at, room - at,
                "%s{\"type\":\"button\",\"class\":\"key\",\"width\":98,\"height\":44,\"text\":\"%d\",\"on\":{\"tap\":\"key.%d\"}}",
                key ? "," : "", key, key);
    }
    return at + (size_t) snprintf(text + at, room - at, "]}");
}

static size_t text_page(char *text, size_t room)
{
    bool scrolls = s_screen != SCREEN_MIXED;
    size_t at = (size_t) snprintf(text, room,
        "{\"lumilang\":1,\"id\":\"cmp_page\",\"classes\":{\"track\":{\"background-color\":\"#%06X\",\"border-radius\":6},"
        "\"note\":{\"font\":\"label\",\"color\":\"#%06X\"},"
        "\"ring\":{\"arc-color\":\"#%06X\",\"track-color\":\"#%06X\",\"arc-width\":8,\"from\":135,\"to\":45,\"arc-knob\":false},",
        WIDGET_TRACK, WIDGET_TEXT, WIDGET_LIT, WIDGET_TRACK);
    at += (size_t) snprintf(text + at, room - at, KEY_CLASS, WIDGET_KEY, WIDGET_KEY_LINE, WIDGET_TEXT, WIDGET_KEY_HELD);
    at += (size_t) snprintf(text + at, room - at,
        "},\"root\":{\"type\":\"col\",\"id\":\"cmp_page_rows\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":%d,\"gap\":%d%s%s,"
        "\"children\":[", PAGE_PADDING, PAGE_GAP, scrolls ? ",\"scroll\":\"y\"" : "",
        s_screen == SCREEN_PAGE_SNAP ? ",\"scroll-snap\":\"child\"" : "");
    for (int index = 0; index < s_count; index++) {
        if (index) text[at++] = ',';
        at += text_page_row(text + at, room - at, index);
    }
    return at + (size_t) snprintf(text + at, room - at, "]}}");
}


/* A long list (widget_screens.h): one `each` over the state's items, so only the rows on screen are built. */
static size_t text_list(char *text, size_t room)
{
    bool rich = s_screen == SCREEN_LIST_RICH;
    size_t at = (size_t) snprintf(text, room,
        "{\"lumilang\":1,\"id\":\"cmp_list\",\"classes\":{\"row\":{\"background-color\":\"#%06X\",\"color\":\"#%06X\",\"font\":\"body\"},"
        "\"muted\":{\"color\":\"#%06X\",\"font\":\"label\"}},"
        "\"root\":{\"type\":\"col\",\"id\":\"" LIST_ID "\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":0,\"gap\":%d,\"scroll\":\"y\","
        "\"each\":{\"$\":\"items\",\"limit\":%d},\"children\":[",
        WIDGET_KEY, WIDGET_TEXT, LIST_MUTED, LIST_GAP, s_count);
    if (!rich)
        at += (size_t) snprintf(text + at, room - at,
            "{\"type\":\"row\",\"class\":\"row\",\"width\":\"fill\",\"height\":%d,\"align\":\"center\",\"children\":["
            "{\"type\":\"label\",\"margin-left\":%d,\"text\":\"{.name}\"}]}", LIST_TEXT_HEIGHT, LIST_INSET);
    else
        at += (size_t) snprintf(text + at, room - at,
            "{\"type\":\"row\",\"class\":\"row\",\"width\":\"fill\",\"height\":%d,\"align\":\"center\",\"gap\":%d,\"children\":["
            "{\"type\":\"image\",\"src\":\"mdi:lightbulb\",\"alt\":\"light\",\"tint\":\"#%06X\",\"width\":%d,\"height\":%d,\"margin-left\":%d},"
            "{\"type\":\"col\",\"width\":\"fill\",\"gap\":0,\"justify\":\"center\",\"align\":\"start\",\"children\":[{\"type\":\"label\",\"text\":\"{.name}\"},"
            "{\"type\":\"label\",\"class\":\"muted\",\"text\":\"{.sub}\"}]},"
            "{\"type\":\"toggle\",\"width\":%d,\"height\":%d,\"margin-right\":%d,\"value\":\"{.on}\"}]}",
            LIST_RICH_HEIGHT, LIST_RICH_GAP, WIDGET_LIT, LIST_ICON, LIST_ICON, LIST_INSET,
            LIST_TOGGLE_WIDTH, LIST_TOGGLE_HEIGHT, LIST_INSET);
    return at + (size_t) snprintf(text + at, room - at, "]}}");
}

static void list_state_write(void)
{
    if (!s_list_state) s_list_state = cmp_heap_untracked(LIST_STATE_MAX);
    if (!s_list_state) { fprintf(stderr, "lvglcmp: no memory for the list state (the harness, not an arm)\n"); exit(5); }
    bool rich = s_screen == SCREEN_LIST_RICH;
    size_t at = (size_t) snprintf(s_list_state, LIST_STATE_MAX, "{\"items\":[");
    for (int index = 0; index < s_count; index++)
        at += rich ? (size_t) snprintf(s_list_state + at, LIST_STATE_MAX - at, "%s{\"name\":\"Room %d\",\"sub\":\"Sensor %d\",\"on\":%d}",
                                       index ? "," : "", index, index, index % 2)
                   : (size_t) snprintf(s_list_state + at, LIST_STATE_MAX - at, "%s{\"name\":\"Item %d\"}", index ? "," : "", index);
    snprintf(s_list_state + at, LIST_STATE_MAX - at, "]}");
}

void widgets_scroll_to(int px)
{
    void *scroller = lumilang_tree_scroller_debug(LIST_ID, strlen(LIST_ID));
    if (scroller) lumilang_tree_scroll_debug(scroller, px, NULL);
}

int widgets_scroll_offset(int *first)
{
    void *scroller = lumilang_tree_scroller_debug(LIST_ID, strlen(LIST_ID));
    int32_t offset = 0;
    if (!scroller) return -1;
    lumilang_tree_sweep_debug(scroller, INT32_MIN, &offset);   /* reads, moves nothing */
    if (first) *first = (int) offset / ((s_screen == SCREEN_LIST_RICH ? LIST_RICH_HEIGHT : LIST_TEXT_HEIGHT) + LIST_GAP);
    return (int) offset;
}

void widgets_prepare(cmp_screen_t screen, int count)
{
    s_screen = screen;
    s_count = count;
    if (!s_document) s_document = cmp_heap_untracked(DOCUMENT_MAX);
    if (!s_document) { fprintf(stderr, "lvglcmp: no memory for the document buffer (the harness, not an arm)\n"); exit(5); }
    switch (screen) {
    case SCREEN_ARC:     text_arc(s_document, DOCUMENT_MAX); break;
    case SCREEN_BAR:     text_bar(s_document, DOCUMENT_MAX); break;
    case SCREEN_SLIDER:  text_slider(s_document, DOCUMENT_MAX); break;
    case SCREEN_BUTTONS: text_buttons(s_document, DOCUMENT_MAX); break;
    case SCREEN_LIST_TEXT: case SCREEN_TABLE_TEXT: case SCREEN_LIST_RICH: text_list(s_document, DOCUMENT_MAX); break;
    default:             text_page(s_document, DOCUMENT_MAX); break;
    }
    if (screen >= SCREEN_LIST_TEXT) list_state_write();
    else state_write(0);
    printf("@@DOC {\"bytes\":%zu}\n", strlen(s_document) + strlen(screen >= SCREEN_LIST_TEXT ? s_list_state : s_state));
}

void widgets_build(void)
{
    if (lumilang_load(s_document, s_screen >= SCREEN_LIST_TEXT ? s_list_state : s_state, &s_report) != ESP_OK) printf("@@REFUSED {\"where\":\"build\"}\n");
}

void widgets_update(int step)
{
    if (s_screen >= SCREEN_LIST_TEXT) return;
    state_write(step);
    if (lumilang_patch(s_state, &s_report) != ESP_OK) printf("@@REFUSED {\"where\":\"update\"}\n");
}

void widgets_teardown(void) { lumilang_unload(); }

const char *widgets_document(void) { return s_document; }

int widgets_nodes(void) { return s_report.nodes; }

static void sample_to_lumilang(int32_t x, int32_t y, bool down) { lumilang_input(x, y, down, lv_tick_get()); }

void arm_touch_open(void) { touch_pointer_open(sample_to_lumilang); }
