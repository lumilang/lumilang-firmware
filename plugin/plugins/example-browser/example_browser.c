/*
 * Examples: every lumilang/examples document, by the website's topics, listed from the store and run with their sample state
 * until the person goes back. Nothing a document emits leaves the panel, and nothing is read until the tile opens.
 * The files are tools/examples_site.py's, under <store origin>examples/: the topics, then one topic's examples at a
 * time, so the list held is one topic and never all of them.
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

#define ITEMS_MAX 64          /* examples_site.py's TOPIC_ITEMS_LIMIT, and LumiLang's most rows an `each` holds */
#define TOPICS_MAX 64         /* examples_site.py's TOPICS_LIMIT */
#define TITLE_ROOM 36         /* TITLE_LIMIT plus the NUL */
#define NAME_ROOM 17          /* NAME_DIGITS plus the NUL */
#define CLASS_ROOM 24
#define URL_ROOM 192
#define NOTE_ROOM 96
#define SCRATCH_ROOM 128
#define TRY_PREFIX "try."
#define TOPIC_PREFIX "topic."
#define MARK_ROOM 4
/* item_t.no: why an example opens nothing. 1..3 are examples_site.py's codes; 4 is this panel's own finding. */
#define NO_MEMORY 4

typedef struct {
    char     title[TITLE_ROOM];
    char     doc[NAME_ROOM];     /* "" when the store could not offer it */
    char     state[NAME_ROOM];   /* "" when the example has none */
    uint32_t doc_bytes;
    uint16_t state_bytes;
    uint8_t  no;                 /* why it opens nothing, or 0 */
    uint8_t  unchecked;          /* not checked for this glass */
} item_t;

typedef struct {
    char     title[TITLE_ROOM];
    char     file[NAME_ROOM];
    uint32_t bytes;
    uint16_t count;
} topic_t;

typedef enum { JOB_TOPICS, JOB_ITEMS, JOB_TRY } job_kind_t;
typedef enum { MODE_IDLE, MODE_LISTING, MODE_LISTED, MODE_TRYING, MODE_SHOWING } examples_mode_t;

/* What a job hands back; the topics, a topic's examples, or a document and its state, or a note saying what failed. */
typedef struct {
    unsigned    serial;
    topic_t    *topics;
    item_t     *items;
    unsigned    count;
    int         bit;       /* this glass's bit in the examples' masks, or -1: none is checked for it */
    plug_doc_t *doc, *state;
    bool        retry;     /* the failure may pass: offer Retry */
    bool        unfit;     /* it failed for want of memory */
    char        note[NOTE_ROOM];
} result_t;

typedef struct {
    unsigned   serial;
    job_kind_t kind;
    item_t     chosen;
    topic_t    topic;
    int        bit;
    char       glass[CLASS_ROOM];
} job_t;

static examples_mode_t s_mode;
static unsigned   s_serial;     /* a result of another serial is for a screen that has gone */
static topic_t   *s_topics;
static item_t    *s_items;      /* the open topic's examples: held one topic at a time */
static unsigned   s_topic_count, s_count;
static int        s_topic = -1, s_asked = -1, s_again = -1, s_chosen, s_bit = -1;   /* open topic; the one being read; the one Retry reads; the example tried */
static char       s_glass[CLASS_ROOM];
static char       s_note[NOTE_ROOM];
static bool       s_retry;
static plug_doc_t *s_doc, *s_state;
static bool       s_check_render;

/* ------------------------------------------------------------------ the glass */

/* "320x240-colour", "240x240r-colour": the class examples_site.py files examples under; false before the panel answers. */
static bool read_glass(char *out, size_t room)
{
    char display[256];
    int width = 0, height = 0;
    char color[16] = "";
    if (!cap_control_display(display, sizeof display)) return false;
    const char *shape = strstr(display, "\"shape\":\"");
    const char *kind = strstr(display, "\"color\":\"");
    if (sscanf(display, "{\"w\":%d,\"h\":%d", &width, &height) != 2 || !shape || !kind) return false;
    sscanf(kind, "\"color\":\"%15[a-z0-9]", color);
    bool round = !strncmp(shape + 9, "round", 5);
    bool colour = !strcmp(color, "rgb565") || !strcmp(color, "other");
    const char *name = colour ? "colour" : !strcmp(color, "mono") ? "mono" : "grey";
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
    topic_t *topics;
    item_t  *items;
    unsigned room, count;
    int      bit;
    bool     bad;
    size_t   file_bytes;
    unsigned topic_count;
    char     file[NAME_ROOM];
} listing_t;

static void copy_cut(char *out, size_t room, const char *data, size_t length)
{
    size_t keep = length < room ? length : room - 1;
    while (keep && length > keep && ((unsigned char) data[keep] & 0xC0) == 0x80) keep--;   /* never cut a character */
    memcpy(out, data, keep);
    out[keep] = '\0';
}

static uint32_t number_of(const char *data, size_t length, int base)
{
    char text[NAME_ROOM];
    copy_cut(text, sizeof text, data, length);
    return (uint32_t) strtoul(text, NULL, base);
}

/* index.json: the topics file, its bytes and count, and this glass's bit (absent: -1): paths 0 to 3. */
static void on_root(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    listing_t *listing = context;
    if (truncated || (path == 0 && length >= NAME_ROOM)) listing->bad = true;
    else if (path == 0) copy_cut(listing->file, NAME_ROOM, data, length);
    else if (path == 1) listing->file_bytes = number_of(data, length, 10);
    else if (path == 2) listing->topic_count = number_of(data, length, 10);
    else listing->bit = (int) number_of(data, length, 10);
}

/* What both lists check of a member: a cut value, a member of nothing opened or more entries than there is room for is bad. */
static bool entry_ok(listing_t *listing, size_t path, bool truncated)
{
    if (truncated || (path == 0 && listing->count >= listing->room) || (path && !listing->count)) listing->bad = true;
    return !listing->bad;
}

/* The topics file's members in the order examples_site.py writes them: the title opens a topic. */
static void on_topic(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    listing_t *listing = context;
    if (!entry_ok(listing, path, truncated)) return;
    if (path == 0) {
        copy_cut(listing->topics[listing->count++].title, TITLE_ROOM, data, length);
        return;
    }
    topic_t *topic = &listing->topics[listing->count - 1];
    if (path == 2) topic->bytes = number_of(data, length, 10);
    else if (path == 3) topic->count = (uint16_t) number_of(data, length, 10);
    else if (length != NAME_ROOM - 1) listing->bad = true;
    else copy_cut(topic->file, NAME_ROOM, data, length);
}

/* One member of an example after its title. */
static void set_member(listing_t *listing, item_t *item, size_t path, const char *data, size_t length)
{
    if (path == 2) item->doc_bytes = number_of(data, length, 10);
    else if (path == 4) item->state_bytes = (uint16_t) number_of(data, length, 10);
    else if (path == 5) item->unchecked = listing->bit < 0 || listing->bit > 31 || !((number_of(data, length, 16) >> listing->bit) & 1);
    else if (path == 6) item->no = (uint8_t) number_of(data, length, 10);
    else if (length >= NAME_ROOM || (path == 1 && length && length != NAME_ROOM - 1)) listing->bad = true;
    else copy_cut(path == 1 ? item->doc : item->state, NAME_ROOM, data, length);
}

/* A topic file's examples, in the order examples_site.py writes them: the title opens an example. */
static void on_item(void *context, size_t path, const char *data, size_t length, bool truncated)
{
    listing_t *listing = context;
    if (!entry_ok(listing, path, truncated)) return;
    if (path) {
        set_member(listing, &listing->items[listing->count - 1], path, data, length);
        return;
    }
    item_t *added = &listing->items[listing->count++];
    copy_cut(added->title, TITLE_ROOM, data, length);
    added->unchecked = 1;   /* until its mask says otherwise */
}

typedef enum { PASS_INDEX, PASS_TOPICS, PASS_ITEMS } pass_t;

/* One read of a listing: the index's entry for this glass, the topics file it names, or one topic's file. */
static fetch_t read_pass(pass_t pass, const char *glass, listing_t *listing, char *note)
{
    char scratch[SCRATCH_ROOM], bit_path[64], tail[NAME_ROOM + 8];
    snprintf(bit_path, sizeof bit_path, "/classes/%s/bit", glass);
    const char *root_paths[] = { "/topics/file", "/topics/bytes", "/topics/count", bit_path };
    const char *topic_paths[] = { "/topics/^/title", "/topics/^/file", "/topics/^/bytes", "/topics/^/count" };
    const char *item_paths[] = { "/items/^/title", "/items/^/doc", "/items/^/bytes", "/items/^/state", "/items/^/state_bytes",
                                 "/items/^/c", "/items/^/no" };
    body_t body = { .expect = pass == PASS_INDEX ? 0 : listing->file_bytes };
    body.json = pass == PASS_INDEX ? json_stream_open(root_paths, 4, scratch, sizeof scratch, on_root, listing)
              : pass == PASS_TOPICS ? json_stream_open(topic_paths, 4, scratch, sizeof scratch, on_topic, listing)
                                    : json_stream_open(item_paths, 7, scratch, sizeof scratch, on_item, listing);
    if (!body.json) return said(note, FETCH_FAILED, "No memory to read the examples.");
    snprintf(tail, sizeof tail, "%s.json", listing->file);
    fetch_t outcome = get(pass == PASS_INDEX ? "index.json" : tail, &body, note);
    bool whole = outcome == FETCH_OK && json_stream_end(body.json);
    json_stream_close(body.json);
    if (outcome != FETCH_OK) return outcome;
    return whole && !listing->bad ? FETCH_OK : said(note, FETCH_FINAL, "The list of examples is not readable.");
}

static bool topics_valid(const listing_t *listing)
{
    for (unsigned index = 0; index < listing->count; index++) {
        const topic_t *topic = &listing->topics[index];
        if (!topic->bytes || !topic->count || topic->count > ITEMS_MAX) return false;
    }
    return true;
}

/* The topics of the store, and this glass's bit in the masks of their examples. */
static fetch_t list_topics(const char *glass, listing_t *listing, char *note)
{
    listing->bit = -1;
    fetch_t outcome = read_pass(PASS_INDEX, glass, listing, note);
    if (outcome == FETCH_OK && !listing->file[0]) return said(note, FETCH_FINAL, "The store has no list of topics yet.");
    if (outcome != FETCH_OK) return outcome;
    listing->room = listing->topic_count < TOPICS_MAX ? listing->topic_count : 0;
    listing->topics = listing->room && plug_heap_room(listing->room * sizeof(topic_t)) ? calloc(listing->room, sizeof(topic_t)) : NULL;
    if (!listing->topics) return said(note, listing->room ? FETCH_FAILED : FETCH_FINAL,
                                      listing->room ? "No memory to read the examples." : "The list of examples is not readable.");
    outcome = read_pass(PASS_TOPICS, glass, listing, note);
    if (outcome == FETCH_OK && (listing->bad || !listing->count || !topics_valid(listing))) return said(note, FETCH_FINAL, "The list of examples is not readable.");
    return outcome;
}

/* One topic's examples, checked ones first, then those not checked for this glass, then those that open nothing. */
static unsigned rank_of(const item_t *item)
{
    return item->no ? 2 : item->unchecked;
}

static fetch_t list_items(const topic_t *topic, int bit, listing_t *listing, char *note)
{
    listing->bit = bit;
    listing->room = topic->count;
    listing->file_bytes = topic->bytes;
    memcpy(listing->file, topic->file, sizeof listing->file);
    listing->items = plug_heap_room(topic->count * sizeof(item_t)) ? calloc(topic->count, sizeof(item_t)) : NULL;
    if (!listing->items) return said(note, FETCH_FAILED, "No memory to read the examples.");
    fetch_t outcome = read_pass(PASS_ITEMS, "", listing, note);
    for (unsigned index = 0; index < listing->count && outcome == FETCH_OK; index++) {
        const item_t *item = &listing->items[index];
        if (item->no ? item->doc[0] : !item->doc_bytes) listing->bad = true;
    }
    if (outcome == FETCH_OK && (listing->bad || !listing->count)) return said(note, FETCH_FINAL, "The list of examples is not readable.");
    for (unsigned next = 1; next < listing->count && outcome == FETCH_OK; next++) {   /* a stable insertion sort by rank */
        item_t moved = listing->items[next];
        unsigned place = next;
        for (; place && rank_of(&listing->items[place - 1]) > rank_of(&moved); place--) listing->items[place] = listing->items[place - 1];
        listing->items[place] = moved;
    }
    return outcome;
}

/* A document or state `name` of `bytes`, read into the parser as it arrives; NULL with `note` saying why. */
static plug_doc_t *read_file(const char *name, size_t bytes, bool view, char *note, bool *unfit)
{
    char tail[NAME_ROOM + 8];
    snprintf(tail, sizeof tail, "%s.json", name);
    body_t body = { .reader = view ? plug_view_read_begin() : plug_doc_read_begin(), .expect = bytes };
    if (!body.reader) {
        snprintf(note, NOTE_ROOM, "No memory to read the example.");
        *unfit = true;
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
    if (!doc && refusal.why && (!strcmp(refusal.why, "no_memory") || !strcmp(refusal.why, "too_large"))) *unfit = true;
    return doc;
}

static void job_end(job_t *job, result_t *result)
{
    result->serial = job->serial;
    free(job);
    if (!plug_publish(result, sizeof *result)) {   /* the screen has gone: nobody takes what was read */
        free(result->topics);
        free(result->items);
        plug_doc_free(result->doc);
        plug_doc_free(result->state);
    }
}

static void list_job(void *argument)
{
    const job_t *job = argument;
    result_t result = { 0 };
    listing_t listing = { 0 };
    fetch_t outcome = job->kind == JOB_TOPICS ? list_topics(job->glass, &listing, result.note)
                                              : list_items(&job->topic, job->bit, &listing, result.note);
    result.retry = outcome == FETCH_FAILED;
    result.bit = listing.bit;
    if (outcome == FETCH_OK) {
        result.topics = listing.topics;
        result.items = listing.items;
        result.count = listing.count;
    } else {
        free(listing.topics);
        free(listing.items);
    }
    job_end(argument, &result);
}

static void try_job(void *argument)
{
    job_t *job = argument;
    result_t result = { .retry = true };
    result.doc = read_file(job->chosen.doc, job->chosen.doc_bytes, true, result.note, &result.unfit);
    if (result.doc && job->chosen.state[0]) {
        result.state = read_file(job->chosen.state, job->chosen.state_bytes, false, result.note, &result.unfit);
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

/* Why an example opens nothing, in a sentence. */
static const char *why_not(unsigned no)
{
    return no == 1 ? "That example is too large to send to a panel."
         : no == 2 ? "That example links a picture over http, which a panel does not fetch."
         : no == NO_MEMORY ? "This panel has no memory for that example."
                           : "The store could not prepare that example.";
}

/* The line above a topic's examples when nothing else is to be said: what "?" and "!" on a key mean. */
static void legend(char *out, size_t room)
{
    bool unchecked = false, unfit = false;
    for (unsigned index = 0; index < s_count; index++) {
        unfit = unfit || s_items[index].no;
        unchecked = unchecked || (!s_items[index].no && s_items[index].unchecked);
    }
    out[0] = '\0';
    if (unchecked) snprintf(out, room, "? not checked for %s", s_glass);
    if (unfit) snprintf(out + strlen(out), room - strlen(out), "%s! does not open", unchecked ? ", " : "");
}

static unsigned count_of(void)
{
    return s_topic < 0 ? s_topic_count : s_count;
}

/* The list: one template key, built by the engine only for the rows in view from `rows` in the state. */
static void write_list(plug_doc_writer_t *writer)
{
    plug_doc_writef(writer, "{\"type\":\"col\",\"id\":\"%s\",\"width\":\"fill\",\"height\":\"fill\",\"gap\":\"2mm\",\"scroll\":\"y\","
                    "\"each\":{\"$\":\"rows\",\"limit\":%d},\"children\":[", s_topic < 0 ? "ex_topics" : "ex_items", ITEMS_MAX);
    plug_doc_write(writer,
        "{\"type\":\"button\",\"id\":\"ex_row\",\"width\":\"fill\",\"height\":\"7mm\",\"min-width\":\"12mm\",\"min-height\":\"7mm\","
        "\"when\":{\"round\":{\"min-width\":\"7mm\"},\"regular\":{\"height\":\"12mm\"}},\"class\":\"tile\","
        "\"on\":{\"tap\":{\"emit\":{\"$\":\".v\"}}},\"children\":[{\"type\":\"label\",\"class\":\"name\",\"text\":\"{.t}\"}]}]},");
}

/* The rows the list shows, as the state it is bound to: a label and the verb of each. */
static plug_doc_t *rows_state(void)
{
    plug_doc_writer_t *writer = plug_doc_write_begin();
    if (!writer) return NULL;
    plug_doc_write(writer, "{\"rows\":[");
    for (unsigned index = 0; s_mode == MODE_LISTED && index < count_of(); index++) {
        char label[TITLE_ROOM + MARK_ROOM + 8];
        if (s_topic < 0) {
            snprintf(label, sizeof label, "%u %s", (unsigned) s_topics[index].count, s_topics[index].title);   /* the count first: a short key cuts the end */
        } else {
            const item_t *item = &s_items[index];
            snprintf(label, sizeof label, "%s%s", item->no ? "! " : item->unchecked ? "? " : "", item->title);
        }
        plug_doc_writef(writer, "%s{\"v\":\"%s%u\",\"t\":\"", index ? "," : "", s_topic < 0 ? TOPIC_PREFIX : TRY_PREFIX, index);
        put(writer, label);
        plug_doc_write(writer, "\"}");
    }
    plug_doc_write(writer, "]}");
    plug_doc_err_t refusal = { 0 };
    return plug_doc_write_end(writer, &refusal);
}

/* Draws the screen again; a listed one carries its rows as state. */
static void redraw(void)
{
    plug_doc_t *rows = s_mode == MODE_LISTED ? rows_state() : NULL;
    if (rows) plug_refresh_doc(rows);
    else plug_refresh(NULL);
}

static const char *browser(void)
{
    char line[NOTE_ROOM] = "";
    bool listed = s_mode == MODE_LISTED;
    if (listed && !s_note[0] && s_topic >= 0) legend(line, sizeof line);
    plug_doc_writer_t *writer = plug_view_write_begin();   /* a view: the row's {.t} is an expression, which state's braces are not */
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
    write_label(writer, "ex_title", "title", s_topic >= 0 && listed ? s_topics[s_topic].title : "Examples");
    if (s_note[0] || line[0]) write_label(writer, "ex_note", "note", s_note[0] ? s_note : line);
    if (s_retry && listed) write_key(writer, "ex_retry", "retry", "Retry", true);
    if (listed) write_list(writer);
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

static void forget_topic(void)
{
    free(s_items);
    s_items = NULL;
    s_count = 0;
    s_topic = -1;
}

static void to_browser(const char *note, bool retry)
{
    forget_example();
    s_serial++;
    s_mode = MODE_LISTED;
    snprintf(s_note, sizeof s_note, "%s", note);
    s_retry = retry;
}

static void submit(job_t *job, const char *loading, bool retry)
{
    if (!plug_submit(job->kind == JOB_TRY ? try_job : list_job, job)) {
        free(job);
        s_mode = MODE_LISTED;
        snprintf(s_note, sizeof s_note, "Busy: try again in a moment.");
        s_retry = retry;
        return;
    }
    snprintf(s_note, sizeof s_note, "%s", loading);
}

static void start_listing(void)
{
    job_t *job = calloc(1, sizeof *job);
    if (!job) {
        to_browser("No memory to read the examples.", true);
        return;
    }
    job->serial = ++s_serial;
    job->kind = JOB_TOPICS;
    s_mode = MODE_LISTING;
    forget_topic();
    free(s_topics);
    s_topics = NULL;
    s_topic_count = 0;
    s_asked = s_again = -1;
    if (!read_glass(s_glass, sizeof s_glass)) {
        free(job);
        to_browser("This panel has not told its screen yet.", true);
        return;
    }
    memcpy(job->glass, s_glass, sizeof job->glass);
    submit(job, "Loading the examples...", true);
}

static void start_topic(unsigned index)
{
    job_t *job = calloc(1, sizeof *job);
    if (!job) {
        to_browser("No memory to read the examples.", false);
        return;
    }
    job->serial = ++s_serial;
    job->kind = JOB_ITEMS;
    job->topic = s_topics[index];
    job->bit = s_bit;
    s_asked = (int) index;
    s_mode = MODE_LISTING;
    char loading[NOTE_ROOM];
    snprintf(loading, sizeof loading, "Loading %s...", s_topics[index].title);
    submit(job, loading, false);
}

static void start_try(unsigned index)
{
    job_t *job = calloc(1, sizeof *job);
    if (!job) {
        to_browser("No memory to read the example.", false);
        return;
    }
    job->serial = ++s_serial;
    job->kind = JOB_TRY;
    job->chosen = s_items[index];
    s_chosen = (int) index;
    s_mode = MODE_TRYING;
    char loading[NOTE_ROOM];
    snprintf(loading, sizeof loading, "Loading %s...", s_items[index].title);
    submit(job, loading, false);
}

/* An example this panel found it cannot hold stays listed, marked, and says why when tapped. */
static void mark_unfit(void)
{
    if (s_chosen >= 0 && (unsigned) s_chosen < s_count) s_items[s_chosen].no = NO_MEMORY;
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

static void free_result(result_t *result)
{
    free(result->topics);
    free(result->items);
    plug_doc_free(result->doc);
    plug_doc_free(result->state);
}

/* A listing arrived: the topics, or the examples of the topic asked for. */
static void take_listing(const result_t *result)
{
    if (result->topics) {
        free(s_topics);
        forget_topic();
        s_topics = result->topics;
        s_topic_count = result->count;
        s_bit = result->bit;
    } else if (result->items) {
        forget_topic();
        s_items = result->items;
        s_count = result->count;
        s_topic = s_asked;
    }
    if (!result->topics && !result->items) {
        to_browser(result->note, result->retry);
        s_again = result->retry ? s_asked : -1;
        return;
    }
    s_again = -1;
    to_browser("", false);
    if (result->topics && s_bit < 0) snprintf(s_note, sizeof s_note, "No example is checked for %s yet.", s_glass);
}

/* A document and its state arrived, or the note saying why not. */
static void take_tried(result_t *result)
{
    if (result->note[0] || !result->doc) {
        if (result->unfit) mark_unfit();
        plug_doc_free(result->doc);
        plug_doc_free(result->state);
        to_browser(result->note, false);
        return;
    }
    s_doc = result->doc;
    s_state = result->state;
    s_mode = MODE_SHOWING;
    plug_hold_front(true);
}

static void take_result(void)
{
    size_t length = 0;
    const result_t *taken = plug_take(&length);
    if (!taken || length != sizeof *taken) return;
    result_t result = *taken;
    if (result.serial != s_serial || (s_mode != MODE_LISTING && s_mode != MODE_TRYING)) {   /* its screen has gone */
        free_result(&result);
        return;
    }
    if (s_mode == MODE_LISTING) take_listing(&result);
    else take_tried(&result);
    if (s_mode == MODE_SHOWING) {
        plug_doc_t *state = s_state;
        s_state = NULL;
        plug_refresh_doc(state);   /* the core asks view() for the document, and takes the state */
    } else {
        redraw();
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
            mark_unfit();
            to_browser("This panel cannot draw that example.", false);
            redraw();
        }
    }
}

/* The system's back: out of an example or a load, or from a topic's examples to the topics. */
static void on_back(void)
{
    if (s_mode == MODE_SHOWING || s_mode == MODE_TRYING || (s_mode == MODE_LISTING && s_topic_count)) {
        to_browser("", false);
    } else if (s_mode == MODE_LISTED && s_topic >= 0) {
        forget_topic();
        s_note[0] = '\0';
        s_retry = false;
        if (s_bit < 0) snprintf(s_note, sizeof s_note, "No example is checked for %s yet.", s_glass);
    } else {
        return;
    }
    plug_back_consumed();
    redraw();
}

/* A tap on example `index` of the open topic. */
static void on_tried(unsigned index)
{
    if (index >= s_count) return;
    if (!s_items[index].no && !plug_heap_room(s_items[index].doc_bytes)) s_items[index].no = NO_MEMORY;
    if (s_items[index].no) snprintf(s_note, sizeof s_note, "%s", why_not(s_items[index].no));
    else start_try(index);
    redraw();
}

static bool verb_index(const char *verb, const char *prefix, unsigned *index)
{
    size_t length = strlen(prefix);
    if (strncmp(verb, prefix, length)) return false;
    *index = (unsigned) strtoul(verb + length, NULL, 10);
    return true;
}

static void event(const char *verb)
{
    unsigned index;
    if (!verb) return;
    if (!strcmp(verb, PLUG_VERB_BACK)) {
        on_back();
        return;
    }
    if (s_mode != MODE_LISTED) return;   /* what an example emits goes nowhere */
    if (verb_index(verb, TOPIC_PREFIX, &index) && s_topic < 0 && index < s_topic_count) {
        start_topic(index);
    } else if (verb_index(verb, TRY_PREFIX, &index) && s_topic >= 0) {
        on_tried(index);
        return;
    } else if (!strcmp(verb, "retry")) {
        if (s_again >= 0 && s_topic_count) start_topic((unsigned) s_again);
        else start_listing();
    } else {
        return;
    }
    redraw();
}

static void stop(void)
{
    size_t length = 0;
    const result_t *waiting = plug_take(&length);   /* published and never taken: the runtime would drop it */
    if (waiting && length == sizeof *waiting) {
        free(waiting->topics);
        free(waiting->items);
        plug_doc_free(waiting->doc);
        plug_doc_free(waiting->state);
    }
    forget_example();
    forget_topic();
    free(s_topics);
    s_topics = NULL;
    s_topic_count = 0;
    s_asked = s_again = -1;
    s_bit = -1;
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
