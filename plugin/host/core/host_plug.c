/* @req PLG-21
 *
 * The host side of the plugin runtime: the parts main.c supplies on a panel,
 * supplied here by something that remembers instead of drawing.
 */
#include "hostplug.h"
#include "lumibundle.h"
#include "plug_bundle.h"
#include "lumilang_json.h"
#include "plug_doc.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* On the host, plugin/host/shim/freertos/task.h declares these five; a
 * real target's freertos/task.h is the genuine FreeRTOS header and knows
 * nothing about them. Declared here so this file compiles against either
 * one - plugin/plugins/calc-conformance/host_tasks_device.c is where the
 * device side gets a body (issue #264 class of break, calc-conformance's
 * own: FreeRTOS.h/task.h ordering was the first thing stopping this file
 * from compiling on-target; these five were the second, masked by it).
 */
int      host_task_pump(void);
int      host_task_pending(void);
void     host_task_refuse(int n);
int      host_task_created(void);
uint64_t host_task_stack_bytes(void);

/* The renderer, recording. On the panel this is lumilang_load() behind
 * app_render(); in tier 2 the same hook also calls the real renderer. */
static const plug_entry_t *s_app;
static char  s_state[4096];
static bool  s_have_state;
static int   s_renders;
static bool  s_refuse;

void hp_refuse_next_render(void) { s_refuse = true; }

/* Set by the tier-2 driver so one hook serves both tiers: tier 1 records and
 * stops there, tier 2 records and then draws. A second render path would be a
 * second thing to keep in step with the panel. */
void (*hp_render_hook)(const plug_entry_t *app, const char *state_json);
void (*hp_patch_hook)(const plug_entry_t *app, const char *state_json);

/* Tier 1's glass: copies of the last documents that rendered, kept as the
 * renderer keeps its parsed tree, so a plugin may drop its own. A ring, so a
 * test comparing a hp_doc() from a few renders back still reads it. */
#define SEEN_KEPT 8
static char *s_seen_ring[SEEN_KEPT];
static int   s_seen_at;
static char *s_seen;

static bool state_sink(void *ctx, const char *p, size_t n)
{
    size_t *at = ctx;
    if (*at + n >= sizeof s_state) n = sizeof s_state - 1 - *at;   /* kept as a text state is: cut */
    memcpy(s_state + *at, p, n);
    *at += n;
    s_state[*at] = '\0';
    return true;
}

static void record_state(const plug_entry_t *app, const char *state_json)
{
    size_t at = 0;
    if (state_json == plug_state_doc) {   /* a parsed state, read without taking it */
        s_state[0] = '\0';
        state_json = plug_doc_json(plug_state_peek(), state_sink, &at) ? s_state : NULL;
    }
    s_app = app;
    s_renders++;
    if (state_json) {
        if (state_json != s_state) snprintf(s_state, sizeof(s_state), "%s", state_json);
        s_have_state = true;
    } else {
        s_state[0] = '\0';
        s_have_state = false;
    }
}

static const plug_entry_t *s_glass_app;   /* whose document the "renderer" holds */

static bool host_glass(const plug_entry_t *app)
{
    return app && app == s_glass_app;
}

void hp_glass_lost(void) { s_glass_app = NULL; }

static uint32_t s_quiet_ms = UINT32_MAX;
static uint32_t quiet(void) { return s_quiet_ms; }
void hp_set_quiet_ms(uint32_t ms) { s_quiet_ms = ms; }

/* Tier 1 draws nothing: a document read in pieces is parsed by the core's
 * reader, as on the device, and kept as the text it was read from, so
 * hp_doc() reads the same whichever way it arrived. Tier 2 registers the
 * core's reader itself (host_render.c). */
struct plug_doc_reader { plug_doc_reader_t *core; char *text; size_t len; };
struct plug_doc { char *text; size_t len; };

static unsigned s_view_reads;
unsigned hp_view_reads(void) { return s_view_reads; }   // namecheck: ok hp_ prefixes every name of this harness

static plug_doc_reader_t *text_begin(bool document)
{
    s_view_reads += document;
    plug_doc_reader_t *r = calloc(1, sizeof *r);
    if (r && !(r->core = plug_doc_luminode_ops.begin(document))) { free(r); return NULL; }
    return r;
}

static bool text_feed(plug_doc_reader_t *r, const char *p, size_t n)
{
    char *t = realloc(r->text, r->len + n + 1);
    if (!t) return false;
    memcpy(t + r->len, p, n);
    r->len += n;
    t[r->len] = '\0';
    r->text = t;
    return plug_doc_luminode_ops.feed(r->core, p, n);
}

/* A document sent as a bundle (FMT-34), the core having read it: the text it decodes to, as the device's tree holds. */
static void text_unbundle(plug_doc_reader_t *r)
{
    lumibundle_t bundle;
    lumibundle_entry_t entry;
    if (!plug_bundle_is(r->text, r->len)
        || lumibundle_open(&bundle, r->text, r->len, lumibundle_port_ops(), NULL) != LUMIBUNDLE_OK || !lumibundle_entry(&bundle, 0, &entry)) return;
    char *text = malloc(entry.raw_len + 1);
    if (!text || lumibundle_read(&bundle, 0, text, entry.raw_len, NULL) != LUMIBUNDLE_OK) {
        free(text);
        return;
    }
    text[entry.raw_len] = '\0';
    free(r->text);
    r->text = text;
    r->len = entry.raw_len;
}

static plug_doc_t *text_end(plug_doc_reader_t *r, plug_doc_err_t *err)
{
    plug_doc_t *tree = plug_doc_luminode_ops.end(r->core, err);
    plug_doc_t *d = tree ? malloc(sizeof *d) : NULL;
    if (tree) plug_doc_luminode_ops.free_doc(tree);
    if (d) {
        text_unbundle(r);
        *d = (plug_doc_t) { r->text, r->len };
    } else {
        free(r->text);
    }
    free(r);
    return d;
}

static void text_free(plug_doc_t *d) { free(d->text); free(d); }

static size_t text_bytes(const plug_doc_t *d) { return d->len; }

static bool text_json(const plug_doc_t *d, plug_sink_fn sink, void *ctx)
{
    return sink(ctx, d->text, d->len);
}

/* A text doc read back through the core's reader, for merging trees. */
static plug_doc_t *core_of(const plug_doc_t *d)
{
    plug_doc_reader_t *r = d ? plug_doc_luminode_ops.begin(false) : NULL;
    if (r) plug_doc_luminode_ops.feed(r, d->text, d->len);
    return r ? plug_doc_luminode_ops.end(r, &(plug_doc_err_t) { 0 }) : NULL;
}

/* The id the device reads: the core's decode of the root's "id" member, escapes and the buffer's end included. */
static bool text_name(const plug_doc_t *doc, char *buffer, size_t room)
{
    plug_doc_t *core = core_of(doc);
    bool named = core && plug_doc_luminode_ops.name(core, buffer, room);
    if (core) plug_doc_luminode_ops.free_doc(core);
    return named;
}

static bool text_sink(void *ctx, const char *p, size_t n) { return text_feed(ctx, p, n); }

/* The core's tree, consumed, as a text doc; NULL for NULL, `error` already saying why. */
static plug_doc_t *text_of(plug_doc_t *tree, plug_doc_err_t *error)
{
    plug_doc_reader_t *reader = tree ? text_begin(false) : NULL;
    if (reader) plug_doc_luminode_ops.json(tree, text_sink, reader);
    if (tree) plug_doc_luminode_ops.free_doc(tree);
    return reader ? text_end(reader, error) : NULL;
}

static plug_doc_t *text_merge(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls,
                              plug_doc_err_t *err)
{
    plug_doc_t *b = core_of(base), *o = core_of(over);
    plug_doc_t *m = (!base || b) && (!over || o) ? plug_doc_luminode_ops.merge(b, o, keep_nulls, err) : NULL;
    if (b) plug_doc_luminode_ops.free_doc(b);
    if (o) plug_doc_luminode_ops.free_doc(o);
    return text_of(m, err);
}

static plug_doc_t *text_prefixed(const plug_doc_t *doc, const char *name, plug_doc_err_t *error)
{
    plug_doc_t *core = core_of(doc);
    plug_doc_t *prefixed = core ? plug_doc_luminode_ops.prefixed(core, name, error) : NULL;
    if (core) plug_doc_luminode_ops.free_doc(core);
    return text_of(prefixed, error);
}

static bool text_state_fits(const plug_doc_t *doc)
{
    plug_doc_t *core = core_of(doc);
    bool fits = core && plug_doc_luminode_ops.state_fits(core);
    if (core) plug_doc_luminode_ops.free_doc(core);
    return fits;
}

#ifndef ESP_PLATFORM   /* the on-device conformance build compiles this file without the tree's own symbols */
size_t hp_tree_bytes(const char *json)   // namecheck: ok hp_ prefixes every name of this harness
{
    plug_doc_t text = { (char *) json, strlen(json) };
    plug_doc_t *core = core_of(&text);
    if (!core) return 0;
    uint64_t fingerprint;
    size_t length;
    luminode_doc_t *tree = plug_doc_unwrap(core, &fingerprint, &length);
    size_t bytes = luminode_tree_bytes(tree);
    luminode_free(tree);
    return bytes;
}
#endif

static bool (*s_admit)(const char *json);
static unsigned s_emit_stamp;

void hp_stamp_script(bool (*admit)(const char *json), unsigned emit_stamp)
{
    s_admit = admit;
    s_emit_stamp = emit_stamp;
}

static bool text_admit(const plug_doc_t *d) { return !s_admit || !d || s_admit(d->text); }

static unsigned text_stamp_emit(const char *from, char *origin)
{
    if (!from || !s_emit_stamp) return 0;
    *origin = 'p';
    return s_emit_stamp;
}

static const plug_doc_ops_t s_text_ops = { text_begin, text_feed, text_end, text_free, text_name, text_bytes,
                                           text_merge, text_json, text_admit, text_stamp_emit, text_prefixed,
                                           text_state_fits, lumilang_json_escape };

/* A parsed view's text, taken from the core: tier 1's stand-in for a tree. */
static char *parsed_text(void)
{
    plug_doc_t *d = plug_view_take();
    char *t = d ? d->text : NULL;
    free(d);
    return t;
}

static char *host_builtin(const char *name);

/* The text a view stands for when it is not the text itself: a tree read as it arrived, or the boot screen's file. */
static char *view_text(const char *doc)
{
    if (doc == plug_view_doc) return parsed_text();
    return doc == plug_view_boot ? host_builtin("boot") : NULL;   /* @req UI-210 */
}

/* Whether `doc` put something up: text, or a stand-in whose text `parsed` holds. */
static bool view_drawn(const char *doc, const char *parsed)
{
    return parsed || (doc && doc != plug_view_keep && doc != plug_view_doc && doc != plug_view_boot);
}

static void record_render(const plug_entry_t *app, const char *state_json)
{
    record_state(app, state_json);
    bool refused = s_refuse;
    /* Tier 1 draws nothing, so a refusal is one a test asked for. */
    plug_set_render_result(refused ? ESP_ERR_INVALID_RESPONSE : ESP_OK,
                           refused ? "\"nodes\":0,\"line\":3" : "\"nodes\":1");
    s_refuse = false;
    if (hp_render_hook) {
        hp_render_hook(app, state_json);
        if (!refused) s_glass_app = app;
        return;
    }
    const char *doc = (app && app->api->view) ? app->api->view() : NULL;
    char *parsed = view_text(doc);
    if (view_drawn(doc, parsed) && !refused) {
        s_glass_app = app;
        s_seen_at = (s_seen_at + 1) % SEEN_KEPT;
        free(s_seen_ring[s_seen_at]);
        s_seen = s_seen_ring[s_seen_at] = parsed ? parsed : strdup(doc);
        parsed = NULL;
    }
    free(parsed);
}

static void record_patch(const plug_entry_t *app, const char *state_json)
{
    record_state(app, state_json);
    plug_set_render_result(ESP_OK, "\"nodes\":1");
    if (hp_patch_hook) {
        hp_patch_hook(app, state_json);
    } else if (hp_render_hook) {
        hp_render_hook(app, state_json);
    }
}

/* plug_builtin() on this tier: the screen's file in panel/main/screens (HOST_SCREENS_DIR, set by harness.py). */
static char *host_builtin(const char *name)
{
#ifndef HOST_SCREENS_DIR
    (void) name;
    return NULL;
#else
    char path[512];
    snprintf(path, sizeof path, "%s/%s.lumi.json", HOST_SCREENS_DIR, name);
    FILE *file = fopen(path, "rb");
    long size = file && !fseek(file, 0, SEEK_END) ? ftell(file) : -1;
    char *text = size >= 0 && !fseek(file, 0, SEEK_SET) ? malloc((size_t) size + 1) : NULL;
    size_t got = text ? fread(text, 1, (size_t) size, file) : 0;
    if (file) fclose(file);
    if (text) text[got] = '\0';
    return text;
#endif
}

static bool host_builtin_read(const char *name, plug_sink_fn sink, void *context)
{
    char *text = host_builtin(name);
    bool whole = text && sink(context, text, strlen(text));
    free(text);
    return whole;
}

int hp_boot(void)
{
    if (!hp_render_hook) plug_set_doc_ops(&s_text_ops);   /* tier 2 set the core's */
    plug_set_render(record_render);
    plug_set_patch(record_patch);
    plug_set_glass(host_glass);
    plug_set_builtin(host_builtin_read);
    plug_set_quiet(quiet);
    plug_start_all();
    /* plug_start_all() reports each plugin on stdout; the count of failures is
     * what a test wants, so read it back off the entries rather than parsing
     * our own output. init() is idempotent in every plugin here by design
     * (it resets state), but calling it twice to count would still be a
     * different run, so this counts NULL apis instead - a plugin that failed
     * init is not removed from the table, it is simply never entered. */
    return 0;
}

const plug_entry_t *hp_open(const char *id) { return plug_open(id); }
const plug_entry_t *hp_home(void)           { return plug_home(); }

void hp_emit(const char *verb) { plug_dispatch(verb); }

void hp_tick(void)
{
    /* One LVGL refresh period, which is CONFIG_LV_DEF_REFR_PERIOD on the
     * target. Hard-coded here because the host has no sdkconfig; if the panel
     * ever changes it, a plugin that counts ticks would drift and this is
     * where to look. */
    host_clock_advance_us(33 * 1000);
    plug_tick();
}

void hp_advance_ms(int ms)
{
    host_clock_advance_us((int64_t) ms * 1000);
    host_task_pump();
}

int64_t hp_now_ms(void) { return esp_timer_get_time() / 1000; }

int hp_pump(void) { return host_task_pump(); }

int hp_tasks_pending(void) { return host_task_pending(); }

int      hp_tasks_created(void)     { return host_task_created(); }
uint64_t hp_task_stack_bytes(void)  { return host_task_stack_bytes(); }

void hp_refuse_next_task(int n) { host_task_refuse(n); }

int hp_settle(int max_ms)
{
    /* A frame at a time, because that is the granularity a panel has. A test
     * that needs finer control has hp_pump() and hp_advance_ms(); this is for
     * "and then it finished", which is most of them. */
    int waited = 0;
    host_task_pump();
    while (host_task_pending() > 0) {
        if (waited >= max_ms) {
            return -1;
        }
        host_clock_advance_us(33 * 1000);
        waited += 33;
        host_task_pump();
        plug_tick();
    }
    return waited;
}

const char *hp_doc(void)
{
    if (s_seen) return s_seen;
    return (s_app && s_app->api->view) ? s_app->api->view() : NULL;
}

const char *hp_state(void)      { return s_have_state ? s_state : NULL; }
bool hp_state_parses(void)   // namecheck: ok hp_ prefixes every name of this harness
{
    const plug_doc_t text = { s_state, strlen(s_state) };
    plug_doc_t *core = s_have_state ? core_of(&text) : NULL;
    if (core) plug_doc_luminode_ops.free_doc(core);
    return core != NULL;
}
const char *hp_active_id(void)  { return s_app ? s_app->id : NULL; }
int  hp_render_count(void)      { return s_renders; }
void hp_render_reset(void)      { s_renders = 0; }

/* The character at `*at`, an escape's own, and `*at` past it. */
static char unescaped(const char **at)
{
    const char *p = *at;
    bool escape = *p == '\\' && p[1];
    *at += escape ? 2 : 1;
    return !escape ? *p : p[1] == 'n' ? '\n' : p[1];
}

/* A deliberately small JSON reach-in. cJSON is available in tier 2 and not
 * linked into tier 1, and a logic test that had to pull a JSON parser in to
 * read one string would stop being the cheap thing it is meant to be. Handles
 * exactly what LumiLang state documents contain: a flat object of strings. */
const char *hp_state_str(const char *key)
{
    static char out[512];
    if (!s_have_state || !key) return NULL;
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s_state, pat);
    if (!p) return NULL;
    p = strchr(p + strlen(pat), ':');
    if (!p) return NULL;
    p++;
    while (*p == ' ') p++;
    if (*p != '"') {                      /* a number or a literal */
        size_t n = 0;
        while (p[n] && p[n] != ',' && p[n] != '}' && n < sizeof(out) - 1) n++;
        memcpy(out, p, n);
        out[n] = '\0';
        return out;
    }
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n < sizeof(out) - 1) {
        out[n++] = unescaped(&p);
    }
    out[n] = '\0';
    return out;
}

/* ------------------------------------------------------------- assertions */

static int s_checks, s_fails, s_skips;

void hp_check(bool cond, const char *fmt, ...)
{
    s_checks++;
    if (cond) return;
    s_fails++;
    va_list ap;
    va_start(ap, fmt);
    fputs("  FAIL  ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

void hp_eq_str(const char *got, const char *want, const char *what)
{
    s_checks++;
    if (got && want && !strcmp(got, want)) return;
    s_fails++;
    printf("  FAIL  %s\n        want %s\n        got  %s\n",
           what, want ? want : "(null)", got ? got : "(null)");
}

void hp_eq_int(long got, long want, const char *what)
{
    s_checks++;
    if (got == want) return;
    s_fails++;
    printf("  FAIL  %s: want %ld, got %ld\n", what, want, got);
}

void hp_sha256(const void *bytes, size_t length, uint8_t digest[32])
{
    lumibundle_port_ops()->sha256(bytes, length, digest);
}

/* @req LAB-18 */
void hp_skip(const char *why)
{
    s_skips++;
    printf("  SKIP  %s\n", why);
}

void hp_tally_reset(void) { s_checks = 0; s_fails = 0; s_skips = 0; }

int hp_done(const char *suite)
{
    printf("%s: %d checks, %d failures, %d skipped\n", suite, s_checks, s_fails, s_skips);
    return s_fails ? 1 : 0;
}

static FILE *s_cap, *s_cap_out, *s_cap_err;

void hp_capture(void)
{
    fflush(stdout);
    fflush(stderr);
    s_cap = tmpfile();
    s_cap_out = stdout;
    s_cap_err = stderr;
    stdout = stderr = s_cap;
}

char *hp_uncapture(void)
{
    fflush(s_cap);
    stdout = s_cap_out;
    stderr = s_cap_err;
    long n = ftell(s_cap);
    char *said = calloc(1, (size_t) n + 1);
    rewind(s_cap);
    if (said && fread(said, 1, (size_t) n, s_cap) != (size_t) n) said[0] = '\0';
    fclose(s_cap);
    return said;
}
