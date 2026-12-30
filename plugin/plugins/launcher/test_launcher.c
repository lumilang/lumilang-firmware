/* @req PLG-9
 * @req PLG-49
 * @req CAP-6
 * @req UI-125
 * @req UI-183
 *
 * The home screen's tiles, and what it offers from the board's storage.
 *
 *     python3 plugin/host/harness.py test launcher [--with python-host]
 *
 * Alone, nothing here can run stored bytes; with python-host a stored app has its tile.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"

#include "fakes.h"
#include "hostplug.h"

/* The descriptor of an image CI published for commit e7faa9d (esp32s3-dev), its date the commit's, as plugc stamps it. */
static esp_app_desc_t s_desc = {.version = "0.1.3+bbe7f741.e7faa9d", .date = "Nov 24 2026", .time = "17:20:03"};

const esp_app_desc_t *esp_app_get_description(void)
{
    return &s_desc;
}

static bool has(const char *needle)
{
    const char *d = hp_doc();
    return d && strstr(d, needle);
}

/* The writer the home screen is built with (CAP-6): pieces straight into the
 * parser, a comma before a close dropped, a piece longer than the writer's
 * stack buffer taken whole, a refusal said with where it broke. */
static void writer(void)
{
    plug_doc_writer_t *w = plug_doc_write_begin();
    char big[600];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    plug_doc_write(w, "{\"lumilang\":1,\"a\":[1,2,");
    plug_doc_writef(w, "\"%s\",", big);
    plug_doc_write(w, "]}");
    plug_doc_err_t err;
    plug_doc_t *doc = plug_doc_write_end(w, &err);
    hp_check(doc != NULL && plug_doc_bytes(doc) == 23 + (sizeof big - 1) + 2 + 2,
             "written pieces, a long one and a comma before a close, parse whole");
    plug_doc_free(doc);
    w = plug_doc_write_begin();
    plug_doc_write(w, "{\"lumilang\":1,\n\"a\":[1 2]}");
    doc = plug_doc_write_end(w, &err);
    hp_check(!doc && err.line == 2 && err.col == 8, "a broken one is refused where it broke (%u:%u)",
             err.line, err.col);
    /* A long piece with no room above the reserve is not skipped - a row
     * silently missing - but refuses the whole document. */
    w = plug_doc_write_begin();
    plug_doc_write(w, "{\"lumilang\":1,\"a\":[1,");
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 100;
    plug_doc_writef(w, "\"%s\",", big);
    fake_heap_internal_free = SIZE_MAX;
    plug_doc_write(w, "2]}");
    doc = plug_doc_write_end(w, &err);
    hp_check(!doc && !strcmp(err.why, "no_memory"), "a piece that could not be written refuses the document (%s)",
             err.why);
}

/* The home screen while an app is installed, by any path; needs an app that runs stored bytes, so `--with python-host`. @req PLG-49 */
static void home_shows_a_new_app(void)
{
    hp_home();
    hp_tick();
    hp_check(!has("open_late"), "an app not installed has no tile");
    unsigned views = hp_view_reads();
    hp_advance_ms(2100);
    hp_tick();
    hp_check(hp_view_reads() == views, "and nothing is drawn anew while nothing changed");
    fake_plugins_hold("late", "1", 512);
    hp_advance_ms(2100);
    hp_tick();
    hp_check(has("open_late"), "one installed while home is up has its tile");
}

int main(void)
{
    hp_boot();
    writer();

    unsigned views = hp_view_reads();
    hp_home();
    hp_check(has("\"id\":\"home_title\""), "home screen drawn");
    hp_check(has("\"id\":\"home_title\",\"text\":\"e7faa9d 24 Nov\""), "the title names the image's commit and that commit's date");
    snprintf(s_desc.version, sizeof s_desc.version, "0.1.0+uncomposed.dev");
    hp_home();
    hp_check(has("\"text\":\"dev 24 Nov\""), "a hand build says dev, not a stale sha");
    snprintf(s_desc.version, sizeof s_desc.version, "0.1.3+bbe7f741.e7faa9d");
    hp_home();
    hp_check(!has("open_launcher"), "home is not a tile on itself");
    hp_check(has("\"globals\":{\"g.batt.present\":0,") && has("\"hidden\":\"{g.batt.present == 0}\""),
             "the battery is declared and hidden until the panel reads a cell");

    hp_check(hp_view_reads() > views, "the home screen is read as a view: a state's braces stay text, so its hidden would never hide");

    fake_plugins_provide_defaults();
    if (plug_find("python-host")) {
        home_shows_a_new_app();
        return hp_done("launcher");
    }
    fake_plugins_hold("probe", "1", 512);
    hp_home();
    hp_check(!has("open_probe"),
             "no stored tile when no app in the set can run stored bytes");

    return hp_done("launcher");
}
