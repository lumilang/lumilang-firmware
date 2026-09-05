/*
 * The lumilang arm: three screens as LumiLang documents, rendered by the shipping
 * panel/main/lumilang.c.
 *
 * The documents are generated rather than pasted so that N can be swept, and
 * they are generated in arm_prepare(), outside every measured region: on a
 * panel a document arrives from the server and the device does not compose
 * it. What is measured is what a device does - parse it, cost it, build it.
 *
 * lumilang_render() is the path used, not lumilang_render_into(), because
 * lumilang_render() is what a panel app calls: it is the one that owns a screen,
 * deletes the previous tree before building the replacement (CAP-1), retains
 * the document text so a refusal can be undone (DEV-9), and keeps the parsed
 * cJSON alive because the widgets point into it. Every one of those is part
 * of what server-driven UI costs, and rendering into a container somebody
 * else owns would quietly leave them out of the bill.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"

#include "cmp_arm.h"
#include "lumilang.h"
#include "lumilang_theme.h"
#include "cmp_heap.h"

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
    static const char *T[] = {"bg", "surface1", "surface2", "surface3", "fg",
                              "muted", "outline", "accent", "on_accent"};
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        lv_color_t c = lumilang_token(T[i]);
        printf("@@TOKEN {\"name\":\"%s\",\"hex\":\"%02X%02X%02X\"}\n",
               T[i], c.red, c.green, c.blue);
    }
    fflush(stdout);
}

/* ------------------------------------------------------------ documents */

#define DOC_MAX (256 * 1024)

/* The fixtures, in two forms each, and the pair is the measurement.
 *
 * FLAT is what documents in this tree look like today: a class carries the
 * LOOK - colour, font, radius, border - and every SHAPE property is repeated
 * inline on each node. `"w":"14mm","h":"9mm"` on all twenty-four keys.
 *
 * HOISTED is the same screen with the repeated shape moved into the class,
 * which is what UI-19 (#158) makes possible. Before that lands,
 * apply_style_obj() reads bg, color, border, border_w, radius, pad, opa and
 * font and nothing else, so a hoisted `w`/`h`/`gap` is silently dropped and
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
     "\"styles\":{"
       "\"page\":{\"opa\":255,\"border_w\":0,\"radius\":0%s},"
       "\"big\":{\"font\":\"xl\",\"color\":\"fg\",\"radius\":\"0.5mm\","
                 "\"border_w\":0,\"opa\":255%s},"
       "\"sub\":{\"font\":\"sm\",\"color\":\"muted\",\"radius\":\"0.5mm\","
                 "\"border_w\":0,\"opa\":255%s}},"
     "\"root\":{\"t\":\"col\",\"s\":\"page\",\"w\":\"fill\",\"h\":\"fill\","
               "\"justify\":\"center\",\"align\":\"center\",%s"
      "\"children\":["
       "{\"t\":\"label\",\"id\":\"cmp_time\",\"text\":{\"$\":\"time\"},"
         "\"s\":\"big\",%s\"text_align\":\"center\"},"
       "{\"t\":\"label\",\"id\":\"cmp_note\",\"text\":{\"$\":\"note\"},"
         "\"s\":\"sub\",%s\"text_align\":\"center\"}]}}",
    /* `gap` is the property that makes this pair observable. `w` on a label
     * happens to draw the same pixels either way here - a centred label hugs
     * to the same place - so hoisting only `w` would have made this scenario
     * pass vacuously before #158 and prove nothing. `gap` moves the second
     * label, so a class that cannot carry it is visible. */
    hoist ? ",\"gap\":\"0.6mm\"" : "",
    hoist ? ",\"w\":\"fill\"" : "",
    hoist ? ",\"w\":\"fill\"" : "",
    hoist ? "" : "\"gap\":\"0.6mm\",",
    hoist ? "" : "\"w\":\"fill\",",
    hoist ? "" : "\"w\":\"fill\",");
}

static void doc_grid(char *p, size_t n, int keys, bool hoist)
{
    size_t at = 0;
    at += (size_t) snprintf(p + at, n - at,
    "{\"lumilang\":1,\"id\":\"cmp_grid\","
     "\"styles\":{"
       "\"read\":{\"font\":\"xl\",\"color\":\"fg\",\"radius\":\"0.5mm\","
                  "\"border_w\":0,\"opa\":255%s},"
       "\"key\":{\"bg\":\"surface2\",\"radius\":\"0.9mm\",\"font\":\"lg\","
                 "\"color\":\"fg\",\"border\":\"outline\",\"border_w\":1,"
                 "\"opa\":255%s}},"
     "\"root\":{\"t\":\"col\",\"w\":\"fill\",\"h\":\"fill\",\"pad\":\"1mm\","
               "\"gap\":\"1mm\",\"children\":["
       "{\"t\":\"label\",\"id\":\"cmp_read\",\"text\":{\"$\":\"readout\"},"
         "\"s\":\"read\",%s\"text_align\":\"end\"},"
       "{\"t\":\"row\",\"id\":\"cmp_keys\",\"w\":\"fill\",\"h\":\"fill\","
         "\"wrap\":true,\"gap\":\"1mm\",\"children\":[",
    hoist ? ",\"w\":\"fill\"" : "",
    hoist ? ",\"w\":\"14mm\",\"h\":\"9mm\"" : "",
    hoist ? "" : "\"w\":\"fill\",");
    for (int i = 0; i < keys; i++) {
        at += (size_t) snprintf(p + at, n - at,
            "%s{\"t\":\"button\",\"id\":\"cmp_k%d\",\"s\":\"key\","
             "%s\"text\":\"%d\"}",
            i ? "," : "", i,
            hoist ? "" : "\"w\":\"14mm\",\"h\":\"9mm\",", i % 10);
    }
    snprintf(p + at, n - at, "]}]}}");
}

static void doc_list(char *p, size_t n, int rows, bool hoist)
{
    snprintf(p, n,
    "{\"lumilang\":1,\"id\":\"cmp_list\","
     "\"styles\":{\"row\":{\"bg\":\"surface2\",\"radius\":\"0.9mm\","
                          "\"color\":\"fg\",\"border\":\"outline\","
                          "\"border_w\":1,\"opa\":255,\"pad\":\"1mm\"%s}},"
     "\"root\":{\"t\":\"col\",\"id\":\"cmp_rows\",\"w\":\"fill\",\"h\":\"fill\","
               "\"scroll\":\"y\",\"gap\":\"1mm\",\"pad\":\"1mm\","
               "\"each\":{\"$\":\"items\",\"max\":%d},\"children\":["
       "{\"t\":\"row\",\"id\":\"cmp_row\",\"s\":\"row\",%s"
         "\"align\":\"center\","
        "\"children\":["
         "{\"t\":\"label\",\"id\":\"cmp_name\",\"text\":{\"$\":\".name\"},"
           "\"w\":\"fill\"}]}]}}",
    hoist ? ",\"w\":\"fill\",\"h\":\"9mm\"" : "",
    rows,
    hoist ? "" : "\"w\":\"fill\",\"h\":\"9mm\",");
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
    at += (size_t) snprintf(s_items + at, n - at, "{\"items\":[");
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

static char *s_file_doc, *s_file_state;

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

void arm_prepare(cmp_screen_t screen, int n)
{
    if (s_file_doc) {
        /* A shipped document replaces the generated one wholesale. Its `n` is
         * whatever the document says; the sweep does not apply to it. */
        s_screen = screen;
        s_n = n;
        if (!s_doc) s_doc = cmp_heap_untracked(DOC_MAX);
        if (!s_doc) { fprintf(stderr, "lvglcmp: no memory\n"); exit(5); }
        snprintf(s_doc, DOC_MAX, "%s", s_file_doc);
        snprintf(s_state, sizeof(s_state), "%s",
                 s_file_state ? s_file_state : "{}");
        printf("@@DOC {\"bytes\":%zu}\n", strlen(s_doc) + strlen(s_state));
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
    }
    printf("@@DOC {\"bytes\":%zu}\n",
           strlen(screen == SCREEN_LIST ? s_items : s_state) + strlen(s_doc));
}

static const char *state_now(void)
{
    return s_screen == SCREEN_LIST ? s_items : s_state;
}

void arm_build(void)
{
    esp_err_t err = lumilang_render(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"build\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

void arm_update(int step)
{
    switch (s_screen) {
    case SCREEN_VALUE: state_value(step); break;
    case SCREEN_GRID:  state_grid(step); break;
    case SCREEN_LIST:  state_list(s_n, step); break;
    }
    esp_err_t err = lumilang_render(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"update\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

static lv_obj_t *find_by_id(lv_obj_t *o, const char *id)
{
    const char *name = (const char *) lv_obj_get_user_data(o);
    if (name && !strcmp(name, id)) return o;
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *hit = find_by_id(lv_obj_get_child(o, i), id);
        if (hit) return hit;
    }
    return NULL;
}

void arm_scroll(int px)
{
    lv_obj_t *o = find_by_id(lv_screen_active(), "cmp_rows");
    if (!o) { printf("@@SCROLL {\"found\":false}\n"); return; }
    lv_obj_scroll_to_y(o, px, LV_ANIM_OFF);
    /* The virtualised container realises its new window from the scroll
     * callback, which LVGL delivers during the scroll above; nothing else is
     * needed here. This call is the measured scroll step. */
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
    esp_err_t err = lumilang_render(s_doc, state_now(), &s_rep);
    if (err != ESP_OK) {
        printf("@@REFUSED {\"where\":\"swap\",\"err\":%d}\n", (int) err);
        fflush(stdout);
    }
}

void arm_teardown(void)
{
    lv_obj_t *old = lv_screen_active();
    lv_obj_t *blank = lv_obj_create(NULL);
    lv_screen_load(blank);
    if (old && old != blank) lv_obj_delete(old);
}

const char *arm_document(void) { return s_doc; }

int arm_nodes(void) { return s_rep.nodes; }
