/*
 * The stamp rule for a document's `shared` keys (PRO-7): the newest change wins per key, a late or repeated
 * message is dropped whole, a remote change replaces a local value even when the server's value is the same,
 * and nothing here ever emits.
 * @req PRO-7
 *
 *     python3 panel/test/test_lumilang_stamp.py
 */
#include <stdlib.h>

#include "lumilang_test_util.h"
#include "luminode.h"

#define DOC(id) \
    "{\"lumilang\":1,\"id\":\"" id "\",\"shared\":[\"page\"],\"root\":{\"type\":\"col\",\"children\":[" \
    "{\"type\":\"label\",\"id\":\"pg\",\"text\":{\"$\":\"page\"}}," \
    "{\"type\":\"label\",\"id\":\"vol\",\"text\":{\"$\":\"vol\"}}," \
    "{\"type\":\"button\",\"id\":\"next\",\"text\":\"n\",\"on\":{\"tap\":{\"set\":{\"page\":2},\"emit\":\"page.next\"}}}]}}"

static char got[256];
static int emits;
static char last_from[32];

static void on_value(const char *verb, const char *from, double value)
{
    (void) verb;
    (void) value;
    emits++;
    snprintf(last_from, sizeof last_from, "%s", from);
}

static const char *text(const char *id)
{
    lv_obj_t *o = by_id(lv_screen_active(), id);
    return o ? lv_label_get_text(o) : "(none)";
}

static bool admit(const char *json)
{
    luminode_doc_t *d = luminode_parse(json, strlen(json), NULL);
    bool ok = lumilang_stamp_admit(d);
    luminode_free(d);
    return ok;
}

/* The state the way the plugin hands it on after admitting a message; whether the screen was built again. */
static bool apply(const char *state)
{
    lumilang_report_t rep;
    render_t was = { .screen_before = lvmock_serial(lv_screen_active()) };
    lvmock_trace_reset();
    lumilang_patch_state(state, &rep);
    lvmock_run_async();
    was.created = lvmock_created();
    was.screen_after = lvmock_serial(lv_screen_active());
    return rebuilt(&was);
}

static void tap(void)
{
    lvmock_fire(by_id(lv_screen_active(), "next"), LV_EVENT_CLICKED);
    lvmock_run_async();
}

/* A fresh document: records empty, page 0 from the server. */
static void fresh(const char *doc)
{
    lumilang_report_t rep;
    world();
    lvmock_defer_async(true);
    lumilang_set_value_cb(on_value);
    render(doc, "{\"page\":0,\"vol\":5}", &rep);
    emits = 0;
}

static void a_tap_wins_over_an_older_patch_and_loses_to_a_newer_one(void)
{
    fresh(DOC("a"));
    tap();
    char o = 0;
    unsigned mine = lumilang_stamp_emit("page", &o);   /* what the plugin stamps the tap's emit with */
    snprintf(got, sizeof got, "page \"%s\", counter %u origin '%c', emits %d from \"%s\"", text("pg"), mine, o, emits,
             last_from);
    expect("a tap writes the local page and reports it; its emit carries a counter and origin 'p'",
           !strcmp(text("pg"), "2") && mine && o == 'p' && emits == 1 && !strcmp(last_from, "page"));
    char old[96];
    snprintf(old, sizeof old, "{\"page\":1,\"~o\":\"h\",\"~n\":%u}", mine - 1);
    bool dropped = !admit(old);
    snprintf(got, sizeof got, "older patch dropped %d, page \"%s\"", dropped, text("pg"));
    expect("a patch older than the tap's stamp is dropped whole and the tap stays", dropped && !strcmp(text("pg"), "2"));
    char newer[96];
    snprintf(newer, sizeof newer, "{\"page\":0,\"~o\":\"h\",\"~n\":%u}", mine + 1);
    bool took = admit(newer);
    bool built = apply("{\"page\":0,\"vol\":5}");
    snprintf(got, sizeof got, "newer admitted %d, page \"%s\", emits %d, built again %d", took, text("pg"), emits,
             built);
    expect("a newer patch replaces the tap although the server's value for the key did not change, in place, and sends nothing",
           took && !strcmp(text("pg"), "0") && emits == 1 && !built);
}

static void a_shared_key_does_not_give_way_to_a_server_value_that_merely_changed(void)
{
    fresh(DOC("b"));
    tap();
    apply("{\"page\":1,\"vol\":5}");   /* a state that never went through the stamp check */
    snprintf(got, sizeof got, "page \"%s\"", text("pg"));
    expect("a late copy of the state cannot undo a tap: a shared key gives way to a newer stamp only",
           !strcmp(text("pg"), "2"));
    apply("{\"page\":1,\"vol\":9}");
    snprintf(got, sizeof got, "vol \"%s\"", text("vol"));
    expect("the other keys of that state still land", !strcmp(text("vol"), "9"));
}

static void a_state_names_each_keys_stamp_and_an_older_one_is_dropped(void)
{
    fresh(DOC("c"));
    tap();
    char o;
    unsigned mine = lumilang_stamp_emit("page", &o);
    char st[160];
    snprintf(st, sizeof st, "{\"page\":0,\"vol\":1,\"~o\":\"h\",\"~n\":%u,\"~s\":{\"page\":\"h%u\"}}", mine + 40,
             mine - 1);
    bool stale = !admit(st);
    snprintf(st, sizeof st, "{\"page\":2,\"vol\":1,\"~o\":\"h\",\"~n\":%u,\"~s\":{\"page\":\"p%u\"}}", mine + 41, mine);
    bool same = admit(st);
    snprintf(got, sizeof got, "stale dropped %d, the panel's own stamp coming back %d", stale, same);
    expect("a state whose page is older than the record is dropped, one carrying the record's own stamp is not",
           stale && same);
}

static void a_tie_goes_to_the_gesture_and_a_wrap_is_safe(void)
{
    fresh(DOC("d"));
    bool a = admit("{\"page\":1,\"~o\":\"h\",\"~n\":65535}");
    bool b = admit("{\"page\":2,\"~o\":\"h\",\"~n\":2}");       /* three later, across the wrap */
    bool c = !admit("{\"page\":0,\"~o\":\"h\",\"~n\":65535}");  /* a reorder of the first */
    bool d = admit("{\"page\":0,\"~o\":\"e\",\"~n\":2}");       /* same counter, the editor: a gesture beats an automation */
    bool e = !admit("{\"page\":0,\"~o\":\"h\",\"~n\":2}");      /* and not the other way */
    snprintf(got, sizeof got, "%d %d %d %d %d", a, b, c, d, e);
    expect("counters compare modulo 2^16 and a tie goes editor, panel, mcp, ha", a && b && c && d && e);
}

static void an_unstamped_or_unrelated_message_is_applied_as_before(void)
{
    fresh(DOC("e"));
    tap();
    bool vol = admit("{\"vol\":7}");
    bool plain = admit("{\"page\":1}");   /* no stamp: first, as of now */
    apply("{\"page\":1}");
    snprintf(got, sizeof got, "vol %d, unstamped %d, page \"%s\"", vol, plain, text("pg"));
    expect("a message naming no shared key is admitted, and an unstamped one naming one counts as the newest",
           vol && plain && !strcmp(text("pg"), "1"));
    char o = 0;
    unsigned n = lumilang_stamp_emit("vol", &o);
    snprintf(got, sizeof got, "emit for vol %u", n);
    expect("a key the document did not list as shared is never stamped", n == 0);
}

static void the_counter_passes_every_stamp_it_sees_and_a_new_document_starts_the_records_over(void)
{
    fresh(DOC("f"));
    admit("{\"page\":1,\"~o\":\"h\",\"~n\":500}");
    char o;
    unsigned n = lumilang_stamp_emit("page", &o);
    snprintf(got, sizeof got, "counter after 500: %u", n);
    expect("a panel's counter goes past the largest stamp it has seen", n > 500 && n < 520);
    lumilang_report_t rep;
    lumilang_render(DOC("g"), "{\"page\":0}", &rep);   /* another document */
    bool again = admit("{\"page\":1,\"~o\":\"h\",\"~n\":3}");
    snprintf(got, sizeof got, "a stamp older than the old document's record: %d", again);
    expect("a new document drops the records with its local keys", again);
}

RUN_ALL(a_tap_wins_over_an_older_patch_and_loses_to_a_newer_one,
        a_shared_key_does_not_give_way_to_a_server_value_that_merely_changed,
        a_state_names_each_keys_stamp_and_an_older_one_is_dropped, a_tie_goes_to_the_gesture_and_a_wrap_is_safe,
        an_unstamped_or_unrelated_message_is_applied_as_before,
        the_counter_passes_every_stamp_it_sees_and_a_new_document_starts_the_records_over)
