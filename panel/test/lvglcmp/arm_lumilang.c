/*
 * The lumilang arm: three screens as LumiLang documents, rendered by the shipping
 * lumilang/engine/lumilang.c.
 *
 * The documents are generated rather than pasted so that N can be swept, and
 * they are generated in arm_prepare(), outside every measured region: on a
 * panel a document arrives from the server and the device does not compose
 * it. What is measured is what a device does - parse it, cost it, build it.
 *
 * lumilang_load() is the path used, because
 * lumilang_load() is what a panel app calls: it is the one that owns a screen,
 * deletes the previous tree before building the replacement (CAP-1), retains
 * the parsed document so a refusal can be undone (DEV-9), and keeps it alive
 * because the widgets point into it. Every one of those is part
 * of what server-driven UI costs, and rendering into a container somebody
 * else owns would quietly leave them out of the bill.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "esp_err.h"
#include "lumilang.h"
#include "lumilang_colors.h"
#include "lumilang_debug.h"
#include "lumilang_icons.h"
#include "images/icons_compiled.h"
#include "lumilang_theme.h"
#include "cmp_heap.h"
#include "scale_screens.h"

static char *s_doc;                 /* the document text, as it would arrive */
static char s_state[512];
static cmp_screen_t s_screen;
static int s_n;
static bool s_hoist;

/* Which form of the fixture this run draws. The pair - flat and hoisted -
 * is what prices UI-19; see the fixtures above. */
void arm_set_hoist(bool on) { s_hoist = on; }
static lumilang_report_t s_rep;

const char *arm_name(void) { return "lumilang"; }

void arm_init(void)
{
    /* The theme resolves its palette here: OKLCH, a contrast ladder and an
     * APCA check per token, once. A hand-written screen has no equivalent
     * because its colours are numbers in the source. */
    lumilang_theme_init();
    lumilang_icons_set(&icons_compiled);
    lumilang_set_dpi(150);
    lumilang_set_shape("rect");
    lumilang_set_scale(1.0f);
    lumilang_set_seed(1);
    /* No gesture strips and no navigation bar: this harness is comparing two
     * ways of drawing one document, and a safe-area inset only one arm knows
     * about would be a difference in the picture rather than in the arm. */
    lumilang_set_safe_inset(0);
    lumilang_set_bar_inset(0);
}

/* The palette, once, so arm_raw.c can be written against the same numbers a
 * hand-written screen would have been given by a designer. Printed rather
 * than shared in a header: the raw arm must not link the theme, or it would
 * be carrying the very machinery the comparison is about. */
static void dump_tokens(void)
{
    static const char *TOKENS[] = {"bg", "surface-1", "surface-2", "surface-3", "fg",
                              "muted", "outline", "accent", "on-accent"};
    for (unsigned token_index = 0; token_index < sizeof(TOKENS) / sizeof(TOKENS[0]); token_index++) {
        lv_color_t colour = lumilang_token(TOKENS[token_index]);
        printf("@@TOKEN {\"name\":\"%s\",\"hex\":\"%02X%02X%02X\"}\n",
               TOKENS[token_index], colour.red, colour.green, colour.blue);
    }
    fflush(stdout);
}

/* ------------------------------------------------------------ documents */

#define DOC_MAX (256 * 1024)

/* The fixtures, in two forms each, and the pair is the measurement.
 *
 * FLAT is what documents in this tree look like today: a class carries the
 * LOOK - colour, font, radius, border - and every SHAPE property is repeated
 * inline on each node. `"width":"14mm","height":"9mm"` on all twenty-four keys.
 *
 * HOISTED is the same screen with the repeated shape moved into the class,
 * which is what UI-19 (#158) makes possible. Before that lands,
 * apply_style_obj() reads bg, color, border, border_w, radius, pad, opa and
 * font and nothing else, so a hoisted `width`/`height`/`gap` is silently dropped and
 * the screen lays out differently. That is not a defect in the fixture: it is
 * the demonstration, and the suite's framebuffer assertion is what states it.
 *
 * The classes are deliberately FAT rather than minimal. A shared style costs
 * by entries, not properties - +6.8% per entry against +1.3% per property,
 * about one entry per object - so a two-property class understates what a real
 * document does and would make the hoisted variant look dearer than it is.
 */
static void doc_value(char *p, size_t n, bool hoist)
{
    snprintf(p, n,
    "{\"lumilang\":1,\"id\":\"cmp_value\","
     "\"classes\":{"
       "\"page\":{\"opacity\":100,\"border-width\":0,\"border-radius\":0%s},"
       "\"big\":{\"font\":\"title\",\"color\":\"fg\",\"border-radius\":\"0.5mm\","
                 "\"border-width\":0,\"opacity\":100%s},"
       "\"sub\":{\"font\":\"label\",\"color\":\"muted\",\"border-radius\":\"0.5mm\","
                 "\"border-width\":0,\"opacity\":100%s}},"
     "\"root\":{\"type\":\"col\",\"class\":\"page\",\"width\":\"fill\",\"height\":\"fill\","
               "\"justify\":\"center\",\"align\":\"center\",%s"
      "\"children\":["
       "{\"type\":\"label\",\"id\":\"cmp_time\",\"text\":\"{time}\","
         "\"class\":\"big\",%s\"text-align\":\"center\"},"
       "{\"type\":\"label\",\"id\":\"cmp_note\",\"text\":\"{note}\","
         "\"class\":\"sub\",%s\"text-align\":\"center\"}]}}",
    /* `gap` is the property that makes this pair observable. `width` on a label
     * happens to draw the same pixels either way here - a centred label hugs
     * to the same place - so hoisting only `width` would have made this scenario
     * pass vacuously before #158 and prove nothing. `gap` moves the second
     * label, so a class that cannot carry it is visible. */
    hoist ? ",\"gap\":\"0.6mm\"" : "",
    hoist ? ",\"width\":\"fill\"" : "",
    hoist ? ",\"width\":\"fill\"" : "",
    hoist ? "" : "\"gap\":\"0.6mm\",",
    hoist ? "" : "\"width\":\"fill\",",
    hoist ? "" : "\"width\":\"fill\",");
}

/* The scale screens' document (scale_screens.h): `count` dials of one `scale` node each, as an author writes them; suite.py
 * lowers it through the library before the arm loads it, as a panel is sent it. @req UI-124 */
static void doc_scale(char *text, size_t capacity, bool knurl, int count)
{
    scale_screen_dial_t first = scale_screen_dial(knurl, count, 0);
    size_t at = (size_t) snprintf(text, capacity, "{\"lumilang\":1,\"id\":\"cmp_scale\",\"classes\":{\"dial\":{");
    if (knurl)
        at += (size_t) snprintf(text + at, capacity - at, "\"scale-color\":\"#%06X\",", KNURL_COLOR);
    at += (size_t) snprintf(text + at, capacity - at, "\"scale-width\":%d,\"scale-tick-length\":%d}},"
                            "\"root\":{\"type\":\"box\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[",
                            first.width, first.length);
    for (int index = 0; index < count; index++) {
        scale_screen_dial_t dial = scale_screen_dial(knurl, count, index);
        at += (size_t) snprintf(text + at, capacity - at,
            "%s{\"type\":\"scale\",\"id\":\"s%d\",\"width\":%d,\"height\":%d,\"at\":[%d,%d],\"class\":\"dial\","
            "\"scale-mode\":\"round-inner\",\"min\":%d,\"max\":%d,\"scale-ticks\":%d,\"scale-major-every\":%d,"
            "\"scale-labels\":%s,\"from\":%d,\"to\":%d}",
            index ? "," : "", index, dial.diameter, dial.diameter, dial.at_x, dial.at_y, dial.min, dial.max, dial.ticks,
            dial.major_every, dial.labels ? "true" : "false", dial.from, dial.to);
    }
    snprintf(text + at, capacity - at, "]}}");
}

static void doc_grid(char *p, size_t n, int keys, bool hoist)
{
    size_t at = 0;
    at += (size_t) snprintf(p + at, n - at,
    "{\"lumilang\":1,\"id\":\"cmp_grid\","
     "\"classes\":{"
       "\"read\":{\"font\":\"title\",\"color\":\"fg\",\"border-radius\":\"0.5mm\","
                  "\"border-width\":0,\"opacity\":100%s},"
       "\"key\":{\"background-color\":\"surface-2\",\"border-radius\":\"0.9mm\",\"font\":\"title\","
                 "\"color\":\"fg\",\"border-color\":\"outline\",\"border-width\":1,"
                 "\"opacity\":100%s}},"
     "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"1mm\","
               "\"gap\":\"1mm\",\"children\":["
       "{\"type\":\"label\",\"id\":\"cmp_read\",\"text\":\"{readout}\","
         "\"class\":\"read\",%s\"text-align\":\"end\"},"
       "{\"type\":\"row\",\"id\":\"cmp_keys\",\"width\":\"fill\",\"height\":\"fill\","
         "\"wrap\":true,\"gap\":\"1mm\",\"children\":[",
    hoist ? ",\"width\":\"fill\"" : "",
    hoist ? ",\"width\":\"14mm\",\"height\":\"9mm\"" : "",
    hoist ? "" : "\"width\":\"fill\",");
    for (int i = 0; i < keys; i++) {
        at += (size_t) snprintf(p + at, n - at,
            "%s{\"type\":\"button\",\"id\":\"cmp_k%d\",\"class\":\"key\","
             "%s\"text\":\"%d\"}",
            i ? "," : "", i,
            hoist ? "" : "\"width\":\"14mm\",\"height\":\"9mm\",", i % 10);
    }
    snprintf(p + at, n - at, "]}]}}");
}

/* The sheet shape (cmp_arm.h): the host's own sheet, a local document in a named layer (lumilang_layer_load), over a list that
 * takes itself off the screen by its own `hidden` binding. The numbers are arm_raw.c's arm_sheet_open(): 13 rows of 40 px,
 * 6 px padding and gap, radius 4. */
#define SHEET_ROWS 13
#define SHEET_LAYER "cmp_sheet"
static bool s_sheet, s_covered;

static void doc_sheet(char *text, size_t capacity)
{
    size_t at = (size_t) snprintf(text, capacity,
        "{\"lumilang\":1,\"id\":\"" SHEET_LAYER "\",\"root\":{\"type\":\"col\",\"id\":\"cmp_sheet_rows\","
        "\"width\":\"fill\",\"height\":\"fill\",\"scroll\":\"y\",\"padding\":6,\"gap\":6,"
        "\"style\":{\"background-color\":\"#11161c\"},\"children\":[");
    for (int row_index = 0; row_index < SHEET_ROWS; row_index++)
        at += (size_t) snprintf(text + at, capacity - at,
            "%s{\"type\":\"box\",\"width\":\"fill\",\"height\":40,"
            "\"style\":{\"background-color\":\"#1c2430\",\"border-radius\":4}}", row_index ? "," : "");
    snprintf(text + at, capacity - at, "]}}");
}

static void doc_list(char *p, size_t n, int rows, bool hoist)
{
    snprintf(p, n,
    "{\"lumilang\":1,\"id\":\"cmp_list\","
     "\"classes\":{\"row\":{\"background-color\":\"surface-2\",\"border-radius\":\"0.9mm\","
                          "\"color\":\"fg\",\"border-color\":\"outline\","
                          "\"border-width\":1,\"opacity\":100,\"padding\":\"1mm\"%s}},"
     "\"root\":%s{\"type\":\"col\",\"id\":\"cmp_rows\",%s\"width\":\"fill\",\"height\":\"fill\","
               "\"scroll\":\"y\",\"gap\":\"1mm\",\"padding\":\"1mm\","
               "\"each\":{\"$\":\"items\",\"limit\":%d},\"children\":["
       "{\"type\":\"row\",\"id\":\"cmp_row\",\"class\":\"row\",%s"
         "\"align\":\"center\","
        "\"children\":["
         "{\"type\":\"label\",\"id\":\"cmp_name\",\"text\":\"{.name}\","
           "\"width\":\"fill\"}]}]}%s}",
    hoist ? ",\"width\":\"fill\",\"height\":\"9mm\"" : "",
    s_sheet ? "{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"children\":[" : "",
    s_sheet ? "\"hidden\":\"{covered}\"," : "",
    rows,
    hoist ? "" : "\"width\":\"fill\",\"height\":\"9mm\",",
    s_sheet ? "]}" : "");
}

/* --------------------------------------------------------------- state */

static void state_value(int step)
{
    snprintf(s_state, sizeof(s_state),
             "{\"time\":\"%02d:%02d:%02d\",\"note\":\"Tuesday\"}",
             12, (step / 60) % 60, step % 60);
}

static void state_grid(int step)
{
    snprintf(s_state, sizeof(s_state), "{\"readout\":\"%d\"}", 1000 + step);
}

/* The list's items are the one state that grows with N, so it is built into
 * the same heap allocation the document uses rather than a fixed buffer. */
static char *s_items;

static void state_list(int rows, int step)
{
    size_t at = 0, n = (size_t) rows * 48 + 64;
    if (s_sheet) at += (size_t) snprintf(s_items + at, n - at, "{\"covered\":%d,\"items\":[", s_covered);
    else at += (size_t) snprintf(s_items + at, n - at, "{\"items\":[");
    for (int i = 0; i < rows; i++)
        at += (size_t) snprintf(s_items + at, n - at,
                                "%s{\"name\":\"Item %d%s\"}",
                                i ? "," : "", i, (i == 0 && step) ? "*" : "");
    snprintf(s_items + at, n - at, "]}");
}

/* ------------------------------------------------------------- the arm */

/* A document off the disk, for the shipped screens.
 *
 * The synthetic screens isolate one variable each and are what the arm-vs-arm
 * ratios come off. A real document answers the other question - what the
 * product actually costs - and there is no hand-written twin for one, so those
 * scenarios run this arm alone. cmp_main.c's identity check skips a scenario
 * with one arm in it rather than pretending to compare. */
static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = malloc((size_t) n + 1);
    if (!buf || fread(buf, 1, (size_t) n, f) != (size_t) n) {
        free(buf); fclose(f); return NULL;
    }
    buf[n] = 0;
    fclose(f);
    if (len) *len = (size_t) n;
    return buf;
}

static char *s_file_doc, *s_file_state, *s_file_state2;
static const char *s_scroll_id = "cmp_rows";
static const char *s_file_now;   /* the file state rendered whole, with --state2-file */
static const char *state_now(void);

void arm_set_state2(const char *state)
{
    s_file_state2 = slurp(state, NULL);
    if (!s_file_state2) {
        fprintf(stderr, "lvglcmp: cannot read %s\n", state);
        exit(3);
    }
}

void arm_set_scroll_id(const char *id) { s_scroll_id = id; }

void arm_set_files(const char *doc, const char *state)
{
    if (doc) {
        s_file_doc = slurp(doc, NULL);
        if (!s_file_doc) {
            fprintf(stderr, "lvglcmp: cannot read %s\n", doc);
            exit(3);
        }
    }
    if (state) {
        s_file_state = slurp(state, NULL);
        if (!s_file_state) {
            fprintf(stderr, "lvglcmp: cannot read %s\n", state);
            exit(3);
        }
    }
}

/* A shipped document replaces the generated one wholesale. Its `n` is
 * whatever the document says; the sweep does not apply to it. */
static void prepare_file(void)
{
    if (!s_doc) s_doc = cmp_heap_untracked(DOC_MAX);
    if (!s_doc) { fprintf(stderr, "lvglcmp: no memory\n"); exit(5); }
    snprintf(s_doc, DOC_MAX, "%s", s_file_doc);
    const char *st = s_file_state ? s_file_state : "{}";
    snprintf(s_state, sizeof(s_state), "%s", st);
    /* Only with a second state: s_state cuts a state past 511 bytes, and the baseline was taken so. */
    if (s_file_state2) s_file_now = st;
    printf("@@DOC {\"bytes\":%zu}\n", strlen(s_doc) + strlen(state_now()));
}

void arm_prepare(cmp_screen_t screen, int n)
{
#ifdef LVGLCMP_DOC   /* the chip app, one screen: its document as the host arm wrote it, in flash as the other documents' buffer is uncounted */
    extern const char cmp_doc[] asm("_binary_cmp_doc_json_start");
    s_screen = screen;
    s_n = n;
    s_doc = (char *) cmp_doc;
    snprintf(s_state, sizeof s_state, "{}");
    return;
#endif
    ARM_WIDGETS(screen, { s_screen = screen; widgets_prepare(screen, n); return; });
    if (s_file_doc) {
        s_screen = screen;
        s_n = n;
        prepare_file();
        return;
    }
    static bool tokens_done;
    if (!tokens_done) { tokens_done = true; dump_tokens(); }

    s_screen = screen;
    s_n = n;
    if (!s_doc) s_doc = cmp_heap_untracked(DOC_MAX);
    if (!s_items) s_items = cmp_heap_untracked(512 * 1024);
    /* Scratch the harness holds, not something lumilang allocates - it is served
     * by mmap and stays flat across every measured window, which cmp_main.c's
     * @@HEAP `mmapped` field is there to show. A failure here is still the
     * harness failing, and it says so rather than segfaulting into a column
     * that would read as an arm crashing. */
    if (!s_doc || !s_items) {
        fprintf(stderr, "lvglcmp: no memory for the document buffers "
                        "(this is the harness, not an arm)\n");
        exit(5);
    }
    switch (screen) {
    case SCREEN_VALUE: doc_value(s_doc, DOC_MAX, s_hoist); state_value(0); break;
    case SCREEN_GRID:  doc_grid(s_doc, DOC_MAX, n, s_hoist); state_grid(0); break;
    case SCREEN_LIST:  doc_list(s_doc, DOC_MAX, n, s_hoist); state_list(n, 0); break;
    case SCREEN_SCALE41:
    case SCREEN_KNURL121:
        doc_scale(s_doc, DOC_MAX, screen == SCREEN_KNURL121, n);
        snprintf(s_state, sizeof s_state, "{}");
        break;
    default: break;
    }
    printf("@@DOC {\"bytes\":%zu}\n",
           strlen(screen == SCREEN_LIST ? s_items : s_state) + strlen(s_doc));
}

static const char *state_now(void)
{
    if (s_file_now) return s_file_now;
    return s_screen == SCREEN_LIST ? s_items : s_state;
}

void arm_build(void)
{
    ARM_WIDGETS(s_screen, { widgets_build(); return; });
    esp_err_t err = lumilang_load(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"build\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

void arm_update(int step)
{
    ARM_WIDGETS(s_screen, { widgets_update(step); return; });
    if (s_file_doc && s_file_state2) {
        /* A board's state-only update: no document text, the retained tree patched or rebuilt. */
        s_file_now = step % 2 ? s_file_state2 : s_file_state;
        esp_err_t err = lumilang_patch(s_file_now, &s_rep);
        if (err != ESP_OK) printf("@@REFUSED {\"where\":\"update\",\"err\":%d}\n", (int) err);
        return;
    }
    switch (s_screen) {
    case SCREEN_VALUE: state_value(step); break;
    case SCREEN_GRID:  state_grid(step); break;
    case SCREEN_LIST:  state_list(s_n, step); break;
    case SCREEN_SCALE41:
    case SCREEN_KNURL121: break;   /* a dial has no state: these screens are priced by build, draw and redraw */
    default: break;
    }
    esp_err_t err = lumilang_load(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"update\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

void arm_scroll(int px)
{
    /* @lv-obj-del FS1 arm_scroll.arm: lv_obj_get_child_count lv_obj_get_child -> lumilang_tree_scroller_debug */
    void *scroller = lumilang_tree_scroller_debug(s_scroll_id, strlen(s_scroll_id));
    if (!scroller) { printf("@@SCROLL {\"found\":false}\n"); return; }
    /* @lv-obj-del FS1 arm_scroll.arm: lv_obj_get_scroll_dir lv_obj_scroll_to_x lv_obj_scroll_to_y -> lumilang_tree_scroll_debug */
    lumilang_tree_scroll_debug(scroller, px, NULL);
}

void arm_set_sheet(bool on) { s_sheet = on; }

void arm_sheet_open(void)
{
    static const char *const names[] = { SHEET_LAYER };
    char document[2048];
    lumilang_report_t report;
    doc_sheet(document, sizeof document);
    if (lumilang_layers_name(names, 1) != ESP_OK || lumilang_layer_load(SHEET_LAYER, document, "{}", &report) != ESP_OK)
        printf("@@REFUSED {\"where\":\"sheet\"}\n");
}

void arm_sheet_cover(void)
{
    s_covered = true;
    state_list(s_n, 0);
    esp_err_t refusal = lumilang_load(s_doc, state_now(), &s_rep);
    if (refusal != ESP_OK) printf("@@REFUSED {\"where\":\"cover\",\"err\":%d}\n", (int) refusal);
}

void arm_sheet_scroll(int px)
{
    void *scroller = lumilang_tree_scroller_debug("cmp_sheet_rows", sizeof "cmp_sheet_rows" - 1);
    if (!scroller) { printf("@@SCROLL {\"found\":false}\n"); return; }
    lumilang_tree_scroll_debug(scroller, px, NULL);
}

void arm_swap(cmp_screen_t to, int n)
{
    /* Regenerating the document is not part of the measured swap - on a panel
     * it arrives from the server - but arm_prepare() is where that happens and
     * a swap has to change documents, so the generation is here and the render
     * is the line after it. The cost this reports is therefore the render, the
     * same as arm_build(). */
    cmp_screen_t was = s_screen;
    int was_n = s_n;
    arm_prepare(to, n);
    (void) was; (void) was_n;
    esp_err_t err = lumilang_load(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"swap\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

void arm_teardown(void)
{
    ARM_WIDGETS(s_screen, { widgets_teardown(); return; });
    /* @lv-obj-del SW1 arm_teardown.arm: lv_obj_create lv_obj_delete -> lumilang_unload */
    lumilang_unload();   /* the document is LumiLang's tree, not LVGL's screen: deleting that closes nothing */
    lumilang_resume();   /* unload refuses every later load until resumed (OTA-14): the next build must be measured, not refused */
}

const char *arm_document(void)
{
    ARM_WIDGETS(s_screen, return widgets_document());
    return s_doc;
}

int arm_nodes(void)
{
    ARM_WIDGETS(s_screen, return widgets_nodes());
    return s_rep.nodes;
}

void arm_frame(void) { lumilang_refresh_now(); }
