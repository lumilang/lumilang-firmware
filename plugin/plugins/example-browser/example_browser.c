/*
 * Examples: the lumilang/examples documents checked for this glass, listed from the store and run with their sample state
 * until the person goes back. Nothing a document emits leaves the panel, and nothing is read until the tile opens.
 * The files are tools/examples_site.py's, under <store origin>examples/.
 */
/* @req PLG-115 */
/* @req CAP-6 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_control.h"
#include "cap_https.h"
#include "cap_store.h"
#include "json_stream.h"
#include "plug.h"

#define ITEMS_MAX 96          /* examples_site.py's CLASS_ITEMS_LIMIT */
#define PAGE_ITEMS 5
#define TITLE_ROOM 36         /* TITLE_LIMIT plus the NUL */
#define NAME_ROOM 17          /* NAME_DIGITS plus the NUL */
#define CLASS_ROOM 24
#define URL_ROOM 192
#define NOTE_ROOM 96
#define SCRATCH_ROOM 128
#define TRY_PREFIX "try."

typedef struct {
    char     title[TITLE_ROOM];
    char     doc[NAME_ROOM];
    char     state[NAME_ROOM];   /* "" when the example has none */
    uint32_t doc_bytes;
    uint16_t state_bytes;
} item_t;

typedef enum { MODE_IDLE, MODE_LISTING, MODE_LISTED, MODE_TRYING, MODE_SHOWING } examples_mode_t;

/* What a job hands back; a list or a document and its state, or a note saying what failed. */
typedef struct {
    unsigned    serial;
    item_t     *items;
    unsigned    count;
    plug_doc_t *doc, *state;
    bool        retry;     /* the failure may pass: offer Retry */
    char        note[NOTE_ROOM];
} result_t;

typedef struct {
    unsigned serial;
    item_t   chosen;
    char     glass[CLASS_ROOM];
} job_t;

static examples_mode_t s_mode;
static unsigned   s_serial;     /* a result of another serial is for a screen that has gone */
static item_t    *s_items;
static unsigned   s_count, s_page, s_page_items = PAGE_ITEMS;
static char       s_glass[CLASS_ROOM];
static char       s_note[NOTE_ROOM];
static bool       s_retry;
static plug_doc_t *s_doc, *s_state;
static bool       s_check_render;

/* ------------------------------------------------------------------ the glass */

/* Keys a page holds on a glass that cannot scroll (e-paper): what fits under the title, the note and the pager. */
static unsigned page_items_for(int height, int dpi, bool round)
{
    int usable_height = height * 254 / dpi * (round ? 7 : 10) / 10 - 220;   /* tenths of a millimetre: 22 mm of chrome and gaps */
    int fit = usable_height / 140;                                           /* a 12 mm key and its 2 mm gap */
    return fit < 1 ? 1 : fit > PAGE_ITEMS ? PAGE_ITEMS : (unsigned) fit;
}

/* "320x240-colour", "240x240r-colour": the class examples_site.py files examples under; false before the panel answers. */
static bool read_glass(char *out, size_t room)
{
    char display[256];
    int width = 0, height = 0, dpi = 0;
    char color[16] = "";
    if (!cap_control_display(display, sizeof display)) return false;
    const char *shape = strstr(display, "\"shape\":\"");
    const char *kind = strstr(display, "\"color\":\"");
    if (sscanf(display, "{\"w\":%d,\"h\":%d", &width, &height) != 2 || !shape || !kind) return false;
    sscanf(kind, "\"color\":\"%15[a-z0-9]", color);
    const char *density = strstr(display, "\"dpi\":");
    if (density) sscanf(density, "\"dpi\":%d", &dpi);
    bool round = !strncmp(shape + 9, "round", 5);
    bool colour = !strcmp(color, "rgb565") || !strcmp(color, "other");
    const char *name = colour ? "colour" : !strcmp(color, "mono") ? "mono" : "grey";
    s_page_items = colour || dpi <= 0 ? PAGE_ITEMS : page_items_for(height, dpi, round);
    return snprintf(out, room, "%dx%d%s-%s", width, height, round ? "r" : "", name) < (int) room;
}

/* ------------------------------------------------------------------- fetching */

typedef struct {
    json_stream_t     *json;
    plug_doc_reader_t *reader;
    size_t             seen, expect;
    bool               over, stopped;   /* stopped: the parser refused the body, which is not a short one */
} body_t;

typedef enum { FETCH_OK, FETCH_FAILED, FETCH_FINAL } fetch_t;   /* FINAL: asking again changes nothing */

static bool body_sink(const void *data, size_t length, void *context)
{
    body_t *body = context;
    body->seen += length;
    if (body->expect && body->seen > body->expect) {
        body->over = true;
        return false;
    }
    bool taken = body->json ? json_stream_feed(body->json, data, length) : plug_doc_read(body->reader, data, length);
    body->stopped = body->stopped || !taken;
    return taken;
}

static fetch_t said(char *note, fetch_t outcome, const char *words)
{
    snprintf(note, NOTE_ROOM, "%s", words);
    return outcome;
}

/* One GET of examples/<tail> into `body`; on a failure `note` says what went wrong. */
static fetch_t get(const char *tail, body_t *body, char *note)
{
    char url[URL_ROOM];
    const char *origin = cap_store_origin();
    if (!origin[0]) return said(note, FETCH_FINAL, "This image has no store to read examples from.");
    if (snprintf(url, sizeof url, "%sexamples/%s", origin, tail) >= (int) sizeof url) {
        return said(note, FETCH_FINAL, "The store address is too long.");
    }
    cap_https_meta_t meta = { 0 };
    esp_err_t fault = cap_https_get_stream_meta(url, &meta, body_sink, body);
    if (meta.status == 404) return said(note, FETCH_FINAL, "Update this panel to see current examples.");
    if (body->over) return said(note, FETCH_FAILED, "The store sent more than it said.");
    if (fault != ESP_OK || meta.status != 200) {
        snprintf(note, NOTE_ROOM, "The store did not answer (%s).", cap_https_why());
        return FETCH_FAILED;
    }
    if (body->expect && !body->stopped && body->seen != body->expect) return said(note, FETCH_FAILED, "The store sent less than it said.");
    return FETCH_OK;
}

typedef struct {
    item_t  *items;
    unsigned count;
    bool     bad;
    size_t   file_bytes;
    char     file[NAME_ROOM];
} listing_t;

static void copy_cut(char *out, size_t room, const char *data, size_t length)
{
    size_t keep = length < room ? length : room - 1;
    while (keep && length > keep && ((unsigned char) data[keep] & 0xC0) == 0x80) keep--;   /* never cut a character */
    memcpy(out, data, keep);
    out[keep] = '\0';
}

static uint32_t number_of(const char *data, size_t length)
{
    char text[NAME_ROOM];
    copy_cut(text, sizeof text, data, length);
    return (uint32_t) strtoul(text, NULL, 10);
}

/* index.json's file and bytes for this glass: paths 0 and 1. */
static void on_root(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    listing_t *listing = context;
    if (truncated || (path == 0 && length >= NAME_ROOM)) listing->bad = true;
    else if (path == 0) copy_cut(listing->file, NAME_ROOM, data, length);
    else listing->file_bytes = number_of(data, length);
}

/* A class file's members in the order examples_site.py writes them: the title opens an item. */
static void on_item(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    listing_t *listing = context;
    if (truncated || listing->bad || (path == 0 && listing->count >= ITEMS_MAX) || (path && !listing->count)) {
        listing->bad = true;
        return;
    }
    if (path == 0) {
        copy_cut(listing->items[listing->count++].title, TITLE_ROOM, data, length);
        return;
    }
    item_t *item = &listing->items[listing->count - 1];
    if (path == 2) item->doc_bytes = number_of(data, length);
    else if (path == 4) item->state_bytes = (uint16_t) number_of(data, length);
    else if (length >= NAME_ROOM || (path == 1 && length != NAME_ROOM - 1)) listing->bad = true;
    else copy_cut(path == 1 ? item->doc : item->state, NAME_ROOM, data, length);
}

/* One of the two reads of a listing: pass 0 the index's entry for this glass, pass 1 the class file it names. */
static fetch_t read_pass(int pass, const char *glass, listing_t *listing, char *note)
{
    char scratch[SCRATCH_ROOM], file_path[64], bytes_path[64], tail[NAME_ROOM + 8];
    snprintf(file_path, sizeof file_path, "/classes/%s/file", glass);
    snprintf(bytes_path, sizeof bytes_path, "/classes/%s/bytes", glass);
    const char *root_paths[] = { file_path, bytes_path };
    const char *item_paths[] = { "/items/^/title", "/items/^/doc", "/items/^/bytes", "/items/^/state", "/items/^/state_bytes" };
    body_t body = { .expect = pass ? listing->file_bytes : 0 };
    body.json = pass ? json_stream_open(item_paths, 5, scratch, sizeof scratch, on_item, listing)
                     : json_stream_open(root_paths, 2, scratch, sizeof scratch, on_root, listing);
    if (!body.json) return said(note, FETCH_FAILED, "No memory to read the examples.");
    snprintf(tail, sizeof tail, "%s.json", listing->file);
    fetch_t outcome = get(pass ? tail : "index.json", &body, note);
    bool whole = outcome == FETCH_OK && json_stream_end(body.json);
    json_stream_close(body.json);
    if (outcome != FETCH_OK) return outcome;
    return whole && !listing->bad ? FETCH_OK : said(note, FETCH_FINAL, "The list of examples is not readable.");
}

static fetch_t list_examples(const char *glass, listing_t *listing, char *note)
{
    fetch_t outcome = read_pass(0, glass, listing, note);
    if (outcome == FETCH_OK && !listing->file[0]) {
        snprintf(note, NOTE_ROOM, "No example is checked for %s yet.", glass);
        return FETCH_FINAL;
    }
    if (outcome == FETCH_OK) outcome = read_pass(1, glass, listing, note);
    for (unsigned index = 0; index < listing->count && outcome == FETCH_OK; index++) {
        if (!listing->items[index].doc_bytes) listing->bad = true;
    }
    if (outcome == FETCH_OK && (listing->bad || !listing->count)) return said(note, FETCH_FINAL, "The list of examples is not readable.");
    return outcome;
}

/* A document or state `name` of `bytes`, read into the parser as it arrives; NULL with `note` saying why. */
static plug_doc_t *read_file(const char *name, size_t bytes, bool view, char *note)
{
    char tail[NAME_ROOM + 8];
    snprintf(tail, sizeof tail, "%s.json", name);
    body_t body = { .reader = view ? plug_view_read_begin() : plug_doc_read_begin(), .expect = bytes };
    if (!body.reader) {
        snprintf(note, NOTE_ROOM, "No memory to read the example.");
        return NULL;
    }
    fetch_t outcome = get(tail, &body, note);
    plug_doc_err_t refusal = { 0 };
    plug_doc_t *doc = plug_doc_read_end(body.reader, &refusal);   /* frees the reader whatever came */
    if (outcome != FETCH_OK) {
        plug_doc_free(doc);
        return NULL;
    }
    if (!doc) snprintf(note, NOTE_ROOM, "This panel cannot read that example (%s).", refusal.why ? refusal.why : "parse");
    return doc;
}

static void job_end(job_t *job, result_t *result)
{
    result->serial = job->serial;
    free(job);
    if (!plug_publish(result, sizeof *result)) {   /* the screen has gone: nobody takes what was read */
        free(result->items);
        plug_doc_free(result->doc);
        plug_doc_free(result->state);
    }
}

static void list_job(void *argument)
{
    result_t result = { 0 };
    listing_t listing = { .items = plug_heap_room(ITEMS_MAX * sizeof(item_t)) ? calloc(ITEMS_MAX, sizeof(item_t)) : NULL };
    fetch_t outcome = FETCH_FAILED;
    if (listing.items) outcome = list_examples(((job_t *) argument)->glass, &listing, result.note);
    else snprintf(result.note, NOTE_ROOM, "No memory to read the examples.");
    result.retry = outcome == FETCH_FAILED;
    if (outcome == FETCH_OK) {
        result.items = listing.items;
        result.count = listing.count;
    } else {
        free(listing.items);
    }
    job_end(argument, &result);
}

static void try_job(void *argument)
{
    job_t *job = argument;
    result_t result = { .retry = true };
    result.doc = read_file(job->chosen.doc, job->chosen.doc_bytes, true, result.note);
    if (result.doc && job->chosen.state[0]) {
        result.state = read_file(job->chosen.state, job->chosen.state_bytes, false, result.note);
        if (!result.state) {
            plug_doc_free(result.doc);
            result.doc = NULL;
        }
    }
    job_end(job, &result);
}

/* ------------------------------------------------------------------- the screen */

/* `text` as the inside of a JSON string. */
static void put(plug_doc_writer_t *writer, const char *text)
{
    char piece[2] = { 0, 0 };
    for (; *text; text++) {
        unsigned char character = (unsigned char) *text;
        if (character == '"' || character == '\\') plug_doc_writef(writer, "\\%c", character);
        else if (character < 0x20) plug_doc_writef(writer, "\\u%04x", character);
        else {
            piece[0] = (char) character;
            plug_doc_write(writer, piece);
        }
    }
}

static void write_label(plug_doc_writer_t *writer, const char *id, const char *class_name, const char *text)
{
    plug_doc_writef(writer, "{\"type\":\"label\",\"id\":\"%s\",\"class\":\"%s\",\"width\":\"fill\",\"max-lines\":3,"
                    "\"text-align\":\"center\",\"text\":\"", id, class_name);
    put(writer, text);
    plug_doc_write(writer, "\"},");
}

static void write_key(plug_doc_writer_t *writer, const char *id, const char *verb, const char *text, bool wide)
{
    plug_doc_writef(writer,
        "{\"type\":\"button\",\"id\":\"%s\",\"width\":\"%s\",\"height\":\"7mm\",\"min-width\":\"12mm\",\"min-height\":\"7mm\","
        "\"when\":{\"round\":{\"min-width\":\"7mm\"},\"regular\":{\"height\":\"12mm\"}},\"class\":\"tile\","
        "\"on\":{\"tap\":{\"emit\":\"%s\"}},\"children\":[{\"type\":\"label\",\"class\":\"name\",\"text\":\"",
        id, wide ? "fill" : "hug", verb);
    put(writer, text);
    plug_doc_write(writer, "\"}]},");
}

static const char *browser(void)
{
    plug_doc_writer_t *writer = plug_doc_write_begin();
    plug_doc_write(writer,
        "{\"lumilang\":1,\"id\":\"examples\",\"classes\":{"
        "\"title\":{\"font\":\"label\",\"color\":\"muted\"},"
        "\"tile\":{\"background-color\":\"surface-1\",\"border-radius\":\"1.5mm\",\"color\":\"fg\",\"padding\":\"1mm\"},"
        "\"name\":{\"font\":\"body\",\"color\":\"fg\",\"width\":\"fill\",\"text-align\":\"center\",\"max-lines\":1,"
        "\"when\":{\"regular\":{\"max-lines\":2}}},"
        "\"note\":{\"font\":\"body\",\"color\":\"muted\"}},"
        "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\",\"padding\":\"2mm\",\"justify\":\"center\","
        "\"align\":\"center\",\"children\":[{\"type\":\"col\",\"id\":\"ex_body\",\"width\":\"fill\",\"height\":\"fill\","
        "\"gap\":\"2mm\",\"when\":{\"round\":{\"width\":\"70%\",\"height\":\"70%\"}},\"children\":[");
    write_label(writer, "ex_title", "title", "Examples");
    if (s_note[0]) write_label(writer, "ex_note", "note", s_note);
    if (s_retry && s_mode == MODE_LISTED) write_key(writer, "ex_retry", "retry", "Retry", true);
    plug_doc_write(writer, "{\"type\":\"col\",\"id\":\"ex_list\",\"width\":\"fill\",\"height\":\"fill\",\"gap\":\"2mm\","
                           "\"scroll\":\"y\",\"children\":[");
    unsigned first = s_page * s_page_items;
    for (unsigned index = first; s_mode == MODE_LISTED && index < s_count && index < first + s_page_items; index++) {
        char id[16], verb[16];
        snprintf(id, sizeof id, "ex_%u", index);
        snprintf(verb, sizeof verb, TRY_PREFIX "%u", index);
        write_key(writer, id, verb, s_items[index].title, true);
    }
    plug_doc_write(writer, "]},");
    unsigned pages = (s_count + s_page_items - 1) / s_page_items;
    if (s_mode == MODE_LISTED && pages > 1) {
        char label[16];
        snprintf(label, sizeof label, "%u/%u", s_page + 1, pages);
        plug_doc_write(writer, "{\"type\":\"row\",\"id\":\"ex_pager\",\"width\":\"fill\",\"justify\":\"center\","
                               "\"align\":\"center\",\"gap\":\"2mm\",\"children\":[");
        write_key(writer, "ex_prev", "page.prev", "<", false);
        write_label(writer, "ex_page", "note", label);
        write_key(writer, "ex_next", "page.next", ">", false);
        plug_doc_write(writer, "]},");
    }
    plug_doc_write(writer, "]}]}}");
    return plug_view_written(writer);
}

/* ------------------------------------------------------------------- life */

static void forget_example(void)
{
    plug_doc_free(s_doc);
    plug_doc_free(s_state);
    s_doc = s_state = NULL;
    s_check_render = false;
    plug_hold_front(false);
}

static void to_browser(const char *note, bool retry)
{
    forget_example();
    s_serial++;
    s_mode = MODE_LISTED;
    snprintf(s_note, sizeof s_note, "%s", note);
    s_retry = retry;
}

static void start_listing(void)
{
    job_t *job = calloc(1, sizeof *job);
    if (!job) {
        to_browser("No memory to read the examples.", true);
        return;
    }
    job->serial = ++s_serial;
    s_mode = MODE_LISTING;
    snprintf(s_note, sizeof s_note, "Loading the examples...");
    if (!read_glass(s_glass, sizeof s_glass)) {
        free(job);
        to_browser("This panel has not told its screen yet.", true);
        return;
    }
    memcpy(job->glass, s_glass, sizeof job->glass);
    if (!plug_submit(list_job, job)) {
        free(job);
        to_browser("Busy: try again in a moment.", true);
    }
}

static void start_try(unsigned index)
{
    job_t *job = calloc(1, sizeof *job);
    if (!job) {
        to_browser("No memory to read the example.", true);
        return;
    }
    job->serial = ++s_serial;
    job->chosen = s_items[index];
    s_mode = MODE_TRYING;
    snprintf(s_note, sizeof s_note, "Loading %s...", s_items[index].title);
    if (!plug_submit(try_job, job)) {
        free(job);
        s_mode = MODE_LISTED;
        snprintf(s_note, sizeof s_note, "Busy: try again in a moment.");
        s_retry = false;
    }
}

static const char *view(void)
{
    if (s_mode == MODE_IDLE) start_listing();
    if (s_mode == MODE_SHOWING && !s_doc) {
        if (plug_view_on_glass()) return plug_view_keep;
        to_browser("", false);   /* the example is no longer on the glass */
    }
    if (s_mode == MODE_SHOWING) {
        plug_doc_t *doc = s_doc;
        s_doc = NULL;
        s_check_render = true;
        return plug_view_parsed(doc);
    }
    return browser();
}

static void take_result(void)
{
    size_t length = 0;
    const result_t *taken = plug_take(&length);
    if (!taken || length != sizeof *taken) return;
    result_t result = *taken;
    if (result.serial != s_serial || (s_mode != MODE_LISTING && s_mode != MODE_TRYING)) {   /* its screen has gone */
        free(result.items);
        plug_doc_free(result.doc);
        plug_doc_free(result.state);
        return;
    }
    if (s_mode == MODE_LISTING) {
        free(s_items);
        s_items = result.items;
        s_count = result.count;
        s_page = 0;
        to_browser(result.note, result.retry);
    } else if (result.note[0] || !result.doc) {
        plug_doc_free(result.doc);
        plug_doc_free(result.state);
        to_browser(result.note, false);
    } else {
        s_doc = result.doc;
        s_state = result.state;
        s_mode = MODE_SHOWING;
        plug_hold_front(true);
    }
    if (s_mode == MODE_SHOWING) {
        plug_doc_t *state = s_state;
        s_state = NULL;
        plug_refresh_doc(state);   /* the core asks view() for the document, and takes the state */
    } else {
        plug_refresh(NULL);
    }
}

static void tick(void)
{
    take_result();
    if (s_check_render && s_mode == MODE_SHOWING) {
        const char *counts = "";
        esp_err_t drawn = plug_render_result(&counts);
        s_check_render = false;
        if (drawn != ESP_OK) {
            to_browser("This panel cannot draw that example.", false);
            plug_refresh(NULL);
        }
    }
}

static void event(const char *verb)
{
    if (!verb) return;
    if (!strcmp(verb, PLUG_VERB_BACK)) {
        if (s_mode == MODE_SHOWING || s_mode == MODE_TRYING) {
            to_browser("", false);
            plug_back_consumed();
            plug_refresh(NULL);
        }
        return;
    }
    if (s_mode != MODE_LISTED) return;   /* what an example emits goes nowhere */
    if (!strncmp(verb, TRY_PREFIX, strlen(TRY_PREFIX))) {
        unsigned index = (unsigned) strtoul(verb + strlen(TRY_PREFIX), NULL, 10);
        if (index < s_count) {
            start_try(index);
            plug_refresh(NULL);
        }
    } else if (!strcmp(verb, "page.next") && (s_page + 1) * s_page_items < s_count) {
        s_page++;
        plug_refresh(NULL);
    } else if (!strcmp(verb, "page.prev") && s_page > 0) {
        s_page--;
        plug_refresh(NULL);
    } else if (!strcmp(verb, "retry")) {
        start_listing();
        plug_refresh(NULL);
    }
}

static void stop(void)
{
    size_t length = 0;
    const result_t *waiting = plug_take(&length);   /* published and never taken: the runtime would drop it */
    if (waiting && length == sizeof *waiting) {
        free(waiting->items);
        plug_doc_free(waiting->doc);
        plug_doc_free(waiting->state);
    }
    forget_example();
    free(s_items);
    s_items = NULL;
    s_count = s_page = 0;
    s_serial++;
    s_mode = MODE_IDLE;
}

static esp_err_t init(void)
{
    return ESP_OK;
}

const plug_api_t example_browser_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
