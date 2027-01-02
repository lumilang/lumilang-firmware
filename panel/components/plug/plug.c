/*
 * Starting the plugins in an image, and routing events to them.
 *
 * The interesting property of this file is what it does not contain. There is
 * no list of plugins here, no #ifdef naming one, and no switch on an id. It
 * walks a table the composer generated from the manifests, so adding a plugin
 * changes zero files in the core — which is the claim plugin/DESIGN.md makes
 * and plugin/test/test_boundaries.py checks.
 *
 * Reporting is loud on purpose. A plugin whose init() fails is dropped from
 * the running set and named; it is never left half-started, because a panel
 * that shows two thirds of a plugin is worse than one that shows none and
 * says why.
 */
/* @req PLG-2 */
/* @req PLG-5 */
#include "plug.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "plug";

/* Which plugin owns the view currently on screen. Set by plug_first_app()
 * because that is what main.c renders; a second screen would set it here too
 * rather than growing the contract. */
static const plug_entry_t *s_active;

/* Defined below with the rendering hook it uses; declared here because the
 * cycling path above is written before it. */
static const plug_entry_t *enter(const plug_entry_t *next);

/* Whose call the runtime is currently inside, on the UI task. @req PLG-31
 *
 * It is the active app for view(), event(), stop() and tick(), and it is the
 * plugin being started for init() - which is the one moment there is no active
 * app and a plugin may still submit work. plug_conc.c asks this instead of
 * taking an id, which is why nothing in plug.h names a plugin. */
static const plug_entry_t *s_starting;

static const plug_entry_t *current_entry(void)
{
    return s_starting ? s_starting : s_active;
}

/* ---------------------------------------------------------------- lifecycle
 *
 * Which plugins the runtime is calling, and what it does when it is told to
 * stop calling one. @req PLG-37
 *
 * PLUG_RUNNING is zero, and that is load-bearing rather than tidy: a set
 * nobody has touched is running, and so is a set larger than this array, so
 * every gap in the tracking degrades to the behaviour every image had before
 * this existed rather than to a plugin nobody can start.
 *
 * No allocation and no flash. The state is one boot's worth of RAM, which is
 * what makes "a reboot restores the composed set" true by construction instead
 * of by a routine somebody has to remember to write - and it is why none of
 * this can be spent against a write budget.
 */
static uint8_t s_state[PLUG_SET_MAX];

/* Which entries are running bytes handed to them at runtime, and the first
 * 4 digest bytes offered for each - a display value only, never compared.
 * @req PLG-41
 *
 * One bit per entry (PLUG_SET_MAX is 32, the same bound tracked() already
 * enforces). Same shape as s_state; its own array rather than a third
 * plug_state_t value, because origin and run state are independent. */
static uint32_t s_pushed_mask;
static uint8_t s_pushed_digest[PLUG_SET_MAX][4];

static bool tracked(const plug_entry_t *p, size_t *idx)
{
    if (!p) {
        return false;
    }
    size_t i = (size_t) (p - g_plug_set);
    if (i >= g_plug_count || i >= PLUG_SET_MAX) {
        return false;
    }
    *idx = i;
    return true;
}

plug_state_t plug_state(const plug_entry_t *p)
{
    size_t i;
    return tracked(p, &i) ? (plug_state_t) s_state[i] : PLUG_RUNNING;
}

const char *plug_state_name(plug_state_t s)
{
    switch (s) {
    case PLUG_STOPPED: return "stopped";
    case PLUG_FAILED:  return "failed";
    default:           return "running";
    }
}

const char *plug_origin(const plug_entry_t *p)
{
    /* Every row of the generated table was placed by a linker, because that is
     * what composing a set is - unless plug_mark_pushed() has recorded that
     * this particular row is running something else. @req PLG-41 */
    size_t i;
    if (tracked(p, &i) && (s_pushed_mask & (1u << i))) {
        return "pushed";
    }
    return "image";
}

void plug_mark_pushed(const plug_entry_t *p, const uint8_t *digest,
                      size_t digest_len)
{
    size_t i;
    if (!tracked(p, &i)) {
        return;
    }
    s_pushed_mask |= (1u << i);
    /* `digest` is only trusted for the first `digest_len` bytes, capped at
     * the 4 we keep; a caller that passes a length with no buffer (or the
     * other way around) gets a zero digest rather than a read off a NULL or
     * short pointer. */
    size_t copy = digest ? (digest_len < 4 ? digest_len : 4) : 0;
    memset(s_pushed_digest[i], 0, sizeof(s_pushed_digest[i]));
    if (copy) {
        memcpy(s_pushed_digest[i], digest, copy);
    }
}

void plug_override_summary(char *buf, size_t buf_len)
{
    if (buf_len) {
        buf[0] = '\0';
    }
    if (!buf || !buf_len) {
        return;
    }
    size_t pos = 0;
    for (size_t i = 0; i < g_plug_count && i < PLUG_SET_MAX; i++) {
        if (!(s_pushed_mask & (1u << i))) {
            continue;
        }
        /* Truncate rather than overrun: a partial override list still
         * closes as valid JSON, the same "report, don't refuse to fit"
         * call ctrl_health()'s watermark fields already make. */
        int n = snprintf(buf + pos, buf_len - pos, "%s%s:%02x%02x%02x%02x",
                         pos ? ";" : "", g_plug_set[i].id,
                         s_pushed_digest[i][0], s_pushed_digest[i][1],
                         s_pushed_digest[i][2], s_pushed_digest[i][3]);
        if (n < 0 || (size_t) n >= buf_len - pos) {
            break;
        }
        pos += (size_t) n;
    }
}

static void set_state(const plug_entry_t *p, plug_state_t st)
{
    size_t i;
    if (tracked(p, &i)) {
        s_state[i] = (uint8_t) st;
    }
}

static bool running(const plug_entry_t *p)
{
    return plug_state(p) == PLUG_RUNNING;
}

/* An app the runtime may put on screen. Three conditions in one place because
 * they were written out in four, and the third of them is new: this file has
 * always announced that a plugin whose init() failed is dropped from the
 * running set, and until there was somewhere to record that, every path that
 * opens an app opened it anyway. */
static bool openable(const plug_entry_t *p)
{
    return p->kind == PLUG_APP && p->api->view && running(p);
}

const plug_entry_t *plug_find(const char *id)
{
    if (!id) {
        return NULL;
    }
    for (size_t i = 0; i < g_plug_count; i++) {
        if (!strcmp(g_plug_set[i].id, id)) {
            return &g_plug_set[i];
        }
    }
    return NULL;
}

const plug_entry_t *plug_active(void)
{
    return s_active;
}

/* The concurrency runtime at the foot of this file, reached from the two
 * places the lifecycle touches it. @req PLG-31 */
static void plug_conc_stopped(const plug_entry_t *p);
static bool plug_conc_due(const plug_entry_t *p);
static bool plug_conc_wanted(const plug_entry_t *p);
static bool plug_conc_any_library_armed(void);

/* init() with `p` current; its state recorded, not only announced, and what a refused init() opened closed.
 * @req PLG-37 */
static esp_err_t start_one(const plug_entry_t *plugin)
{
    s_starting = plugin;
    esp_err_t outcome = plugin->api->init ? plugin->api->init() : ESP_OK;
    s_starting = NULL;
    set_state(plugin, outcome == ESP_OK ? PLUG_RUNNING : PLUG_FAILED);
    if (outcome != ESP_OK) {
        plug_release_owner(plugin->id);
    }
    return outcome;
}

void plug_start_all(void)
{
    /* One machine-readable line per plugin, so the emulator harness can assert
     * on the composition of an image instead of eyeballing a log. */
    printf("@@SET {\"id\":\"%s\",\"count\":%u,\"canon\":\"%s\"}\n",
           g_plug_set_id, (unsigned) g_plug_count, g_plug_set_canon);

    for (size_t entry_index = 0; entry_index < g_plug_count; entry_index++) {
        const plug_entry_t *plugin = &g_plug_set[entry_index];
        esp_err_t outcome = start_one(plugin);
        printf("@@PLUG {\"id\":\"%s\",\"version\":\"%s\",\"kind\":\"%s\","
               "\"started\":%s,\"err\":\"%s\"}\n",
               plugin->id, plugin->version, plugin->kind == PLUG_LIBRARY ? "library" : "app",
               outcome == ESP_OK ? "true" : "false", esp_err_to_name(outcome));
        if (outcome != ESP_OK) {
            ESP_LOGE(TAG, "%s did not start (%s) — dropped from the running set",
                     plugin->id, esp_err_to_name(outcome));
        }
    }
    fflush(stdout);
}

const plug_entry_t *plug_first_app(void)
{
    for (size_t i = 0; i < g_plug_count; i++) {
        if (openable(&g_plug_set[i])) {
            s_active = &g_plug_set[i];
            return s_active;
        }
    }
    return NULL;
}

/* Cycle to the next app. This is the harness's way around a set - it is what
 * `espsim` drives to walk every app in an image - and not how a person moves
 * between them, which is the home screen. It routes through enter() so a
 * cycled app is rendered by the same path a launched one is; two ways to put a
 * view on screen is two ways for it to be wrong. */
const plug_entry_t *plug_next_app(void)
{
    size_t start = s_active ? (size_t) (s_active - g_plug_set) + 1 : 0;
    for (size_t n = 0; n < g_plug_count; n++) {
        const plug_entry_t *p = &g_plug_set[(start + n) % g_plug_count];
        if (openable(p)) {
            return enter(p);
        }
    }
    return NULL;
}

void plug_dispatch(const char *verb)
{
    if (s_active && running(s_active) && s_active->api->event) {
        s_active->api->event(verb);
    }
}

void plug_dispatch_value(const char *verb, const char *from, double value)
{
    if (!s_active || !running(s_active)) return;
    if (s_active->api->event_value) s_active->api->event_value(verb, from, value);
    else if (s_active->api->event) s_active->api->event(verb);
}

void plug_dispatch_text(const char *verb, const char *from, const char *text, bool secret)
{
    if (!s_active || !running(s_active)) return;
    if (s_active->api->event_text) {
        s_active->api->event_text(verb, from, text, secret);
        return;
    }
    ESP_LOGW(TAG, "%s takes no text: '%s' from %s arrives without it", s_active->id, verb, from);
    if (s_active->api->event) s_active->api->event(verb);
}

/* ---------------------------------------------------------------- rendering
 *
 * plug.c has never heard of LumiLang and still has not: the application hands it
 * a function that puts a view on screen, and everything below calls that. It
 * is the same separation main.c already had - the renderer ignorant of
 * plugins, the plugin ignorant of the renderer - moved down one level so a
 * plugin can ask for a redraw without reaching the application directly.
 */
static plug_render_fn s_render;
static void (*s_front)(const char *id);

void plug_set_render(plug_render_fn fn)
{
    s_render = fn;
}

/* A stored app on loan to a host app in the set. @req PLG-49 */
static const plug_store_t *s_store;
#define PLUG_STORED_ID_BYTES 16   /* PluginFS's id bound (PLUGINFS_PLUGIN_ID_LEN), its NUL included */
static const plug_entry_t *s_lent;
static bool s_loan_open;   /* false while give() runs: a store may call reload() there under its own lock */
static bool s_passing;     /* a loan for a while comes up: for the front hook nothing moved. @req PLG-198 */

void plug_set_store(const plug_store_t *store)
{
    s_store = store;
}

bool plug_loan_allowed(void) { return s_loan_open && s_store->allowed && s_store->allowed(); }
bool plug_loan_allow(void) { return s_loan_open && s_store->allow && s_store->allow(); }

static char s_loan_id[PLUG_STORED_ID_BYTES];   /* the id the store holds the app on loan under: the key of its kept yes */
const char *plug_loan_id(void) { return s_loan_open ? s_loan_id : ""; }

static void end_loan(void)
{
    if (s_lent) {
        const plug_entry_t *host = s_lent;
        s_lent = NULL;
        s_loan_open = false;
        s_store->give(host);
    }
}

/* The jobs are cancelled after stop(), which still sees plug_working() and takes back what it lent them. @req PLG-31 */
static void close_app(const plug_entry_t *app)
{
    if (app->api->stop) {
        app->api->stop();
    }
    plug_conc_stopped(app);
}

/* Swap the screen from whatever holds it to `next`, and announce it.
 *
 * The outgoing app's stop() runs before the incoming view is asked for, which
 * is the invariant plug.h states: apps are opened and closed, never both
 * resident, so exactly one owns the screen. */
static const plug_entry_t *enter(const plug_entry_t *next)
{
    if (!next) {
        return NULL;
    }
    if (s_active && s_active != next) {
        close_app(s_active);
    }
    /* After stop(), so the host has let go of the loaned bytes. */
    end_loan();
    s_active = next;
    if (s_front && !s_passing) {
        s_front(plug_at_home() ? NULL : next->id);
    }
    printf("@@OPEN {\"id\":\"%s\"}\n", next->id);
    fflush(stdout);
    if (s_render) {
        s_render(next, NULL);
    }
    return next;
}

/* Where you came from. @req UI-3
 *
 * Pushed by plug_open() and popped by plug_back(). It holds table entries
 * rather than ids because the entries are static for the life of the image -
 * they are the composer's generated table - so there is nothing here to
 * dangle and nothing to copy. */
static const plug_entry_t *s_nav[PLUG_NAV_MAX];
static int s_nav_depth;

static void nav_push(const plug_entry_t *p)
{
    /* A loan is not a place to come back to: its bytes are given back. */
    if (!p || p == s_lent) {
        return;
    }
    if (s_nav_depth == PLUG_NAV_MAX) {
        /* Full. Drop the oldest and keep going: a history that stops
         * recording once it is full would silently make back stop working
         * after the eighth open, which is a far stranger failure than
         * forgetting where you were nine screens ago. */
        memmove(&s_nav[0], &s_nav[1], sizeof(s_nav[0]) * (PLUG_NAV_MAX - 1));
        s_nav_depth--;
    }
    s_nav[s_nav_depth++] = p;
}

static const plug_entry_t *refuse_open(const char *id, const char *why)
{
    printf("@@OPEN {\"id\":\"%s\",\"refused\":\"%s\"}\n", id, why);
    fflush(stdout);
    return NULL;
}

/* @req PLG-49. A refusal leaves the screen, and any loan on it, as it was. */
static const plug_entry_t *open_stored(const char *id)
{
    if (plug_find(id)) {
        return refuse_open(id, "it is in this set but not running");
    }
    if (!s_store) {
        return refuse_open(id, "no app in this set carries it");
    }
    if (s_lent) {
        return refuse_open(id, "a stored app is already open");
    }
    char why[96] = "";
    size_t length = 0;
    const uint8_t *bytes = s_store->take(id, &length, why, sizeof(why));
    if (!bytes) {
        return refuse_open(id, why);
    }
    char opened[PLUG_STORED_ID_BYTES];   /* enter() stops the caller, which may own `id` */
    snprintf(opened, sizeof opened, "%s", id);
    snprintf(s_loan_id, sizeof s_loan_id, "%s", opened);
    s_loan_open = true;
    for (size_t entry_index = 0; entry_index < g_plug_count; entry_index++) {
        const plug_entry_t *host = &g_plug_set[entry_index];
        if (!openable(host) || !host->api->reload || host->api->reload(bytes, length) != ESP_OK) {
            continue;
        }
        if (s_active && s_active != host) {
            nav_push(s_active);
        }
        s_passing = opened[0] == '.';
        enter(host);
        s_lent = host;
        if (s_front && !s_passing) {
            s_front(NULL);
        }
        s_passing = false;
        printf("@@OPEN {\"id\":\"%s\",\"stored\":true,\"host\":\"%s\"}\n", opened, host->id);
        fflush(stdout);
        return host;
    }
    s_loan_open = false;
    s_store->give(NULL);
    return refuse_open(id, "no app in this image runs its bytes");
}

static int s_tile;   /* the number of the tile that opened the active app */

int plug_opened_tile(void) { return s_tile; }

/* The tile of `p` that `id` names, `<app>` or `<app>_<digit>`; 0 for its one tile, -1 for another's id. */
static int tile_named(const plug_entry_t *p, const char *id)
{
    size_t length = strlen(p->id);
    if (strncmp(id, p->id, length)) return -1;
    id += length;
    if (!*id) return 0;
    return p->tiles && id[0] == '_' && id[1] >= '0' && id[1] <= '9' && !id[2] ? id[1] - '0' : -1;
}

bool plug_is_built_in(const char *id)
{
    for (size_t index = 0; index < g_plug_count; index++)
        if (tile_named(&g_plug_set[index], id) >= 0) return true;
    return false;
}

bool plug_script_barred(void) { return s_active && s_active->api->script_barred && s_active->api->script_barred(); }

const plug_entry_t *plug_open(const char *id)
{
    if (!id) {
        return NULL;
    }
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        int tile = openable(p) ? tile_named(p, id) : -1;
        if (tile >= 0) {
            if (s_active && s_active != p) {
                nav_push(s_active);
            }
            s_tile = tile;
            return enter(p);
        }
    }
    return open_stored(id);
}

/* The home app, without entering it. Split out because three callers need to
 * know which entry it is and only one of them wants to go there. */
static const plug_entry_t *find_home(void)
{
    const plug_entry_t *first = NULL;
    for (size_t i = 0; i < g_plug_count; i++) {
        const plug_entry_t *p = &g_plug_set[i];
        if (!openable(p)) {
            continue;
        }
        if (p->home) {
            return p;
        }
        if (!first) {
            first = p;
        }
    }
    /* No declared home. A single-app set is the common case and must still
     * boot, so the first app stands in - which is what the old behaviour was
     * for every set, and the accident PLG-9 named. */
    return first;
}

const plug_entry_t *plug_home(void)
{
    /* Home is a destination, not a step back, so it empties the history rather
     * than adding to it. Otherwise back from home would walk into the trail
     * that led there, which is the behaviour every phone got wrong once. */
    s_nav_depth = 0;
    return enter(find_home());
}

/* @req DEV-49 */
void plug_leave_front(void)
{
    const plug_entry_t *left = s_active, *caller = s_starting;
    if (!left) {
        return;
    }
    nav_push(left);    /* before end_loan(): a lent host is not pushed */
    s_active = NULL;   /* before stop(): a refresh it asks for draws nothing */
    s_starting = left;
    close_app(left);
    s_starting = caller;
    end_loan();
}

void plug_set_front(void (*fn)(const char *id)) { s_front = fn; }

/* @req PLG-101 */
const plug_entry_t *plug_resume(const char *saved, esp_reset_reason_t reason)
{
    bool fault = reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
    bool own_reset = reason == ESP_RST_SW || reason == ESP_RST_DEEPSLEEP;   /* a wake outlasts less than the 20 s hold */
    bool dirty = saved && *saved == '!';
    const plug_entry_t *opened = saved && !fault && (!dirty || own_reset) ? plug_open(saved + dirty) : NULL;
    return opened ? opened : plug_home();
}

bool plug_at_home(void)
{
    const plug_entry_t *h = find_home();
    return h != NULL && s_active == h;
}

/* @req PLG-94 */
static plug_quiet_fn s_quiet;
#define PLUG_WATCH_MAX 2
static struct { const plug_entry_t *owner; void (*fn)(void); } s_watch[PLUG_WATCH_MAX];

void plug_set_quiet(plug_quiet_fn fn) { s_quiet = fn; }

bool plug_watch(void (*fn)(void))
{
    const plug_entry_t *self = current_entry();
    for (size_t i = 0; fn && self && i < PLUG_WATCH_MAX; i++) {
        if (!s_watch[i].fn) {
            s_watch[i].owner = self;
            s_watch[i].fn = fn;
            return true;
        }
    }
    return false;
}

static const plug_entry_t *s_front_holder;

void plug_hold_front(bool hold)
{
    const plug_entry_t *self = current_entry();
    if (hold || s_front_holder == self) {
        s_front_holder = hold ? self : NULL;
    }
}

bool plug_front(const char **held_by)
{
    const plug_entry_t *self = current_entry();
    if (!self || s_active == self) {
        return self != NULL;
    }
    if (s_active && (s_active == s_front_holder || (!plug_at_home() && (!s_quiet || s_quiet() < PLUG_FRONT_QUIET_MS)))) {
        if (held_by) {
            *held_by = s_active->id;
        }
        return false;
    }
    const plug_entry_t *was = s_starting;
    s_starting = NULL;                 /* the open is the runtime's, not the watcher's */
    bool ok = plug_open(self->id) != NULL;
    s_starting = was;
    return ok;
}

/* ------------------------------------------------------- stopping and starting
 *
 * The guard, stated once so that what may not be stopped and what reports what
 * may not be stopped cannot disagree. @req PLG-37
 *
 * Structural rather than declared: it is the same find_home() every other path
 * in this file falls back to, so the floor is derived from the set that was
 * composed rather than from a plugin's opinion of its own importance. Because
 * find_home() skips what is not running, stopping apps one at a time walks the
 * floor forward and always leaves one standing; a set with no app at all has
 * no home and nothing to protect.
 */
bool plug_stoppable(const plug_entry_t *p)
{
    const plug_entry_t *h = find_home();
    return p != NULL && (h == NULL || p != h);
}

/* Home is a picture of the set, so it is redrawn when the set changes; any other app would lose its state to it. */
static void refresh_if_home(void)
{
    if (plug_at_home()) {
        plug_refresh(NULL);
    }
}

esp_err_t plug_stop(const plug_entry_t *p)
{
    if (!p) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!running(p)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!plug_stoppable(p)) {
        return ESP_ERR_NOT_ALLOWED;
    }

    /* The history first. Nothing may navigate back into a view whose plugin
     * has been torn down, and a back gesture is the one route that reaches an
     * app without going through plug_open(). */
    int keep = 0;
    for (int i = 0; i < s_nav_depth; i++) {
        if (s_nav[i] != p) {
            s_nav[keep++] = s_nav[i];
        }
    }
    s_nav_depth = keep;

    /* Marked before the screen moves, so the enter() below cannot choose it
     * again: find_home() and openable() both read this. */
    set_state(p, PLUG_STOPPED);

    if (s_active == p) {
        /* enter() runs its stop() and cancels its jobs on the way out, which
         * is exactly the teardown an ordinary app switch does. One path, so a
         * plugin cannot be torn down two different ways. */
        plug_home();
    } else {
        s_starting = p;          /* whose call the runtime is inside */
        close_app(p);
        s_starting = NULL;
        refresh_if_home();
    }
    /* After its stop(), which may still close its own; a job still in flight can open one after this. */
    plug_release_owner(p->id);

    printf("@@PLUGSTATE {\"id\":\"%s\",\"state\":\"stopped\"}\n", p->id);
    fflush(stdout);
    return ESP_OK;
}

esp_err_t plug_start(const plug_entry_t *p)
{
    if (!p) {
        return ESP_ERR_INVALID_ARG;
    }
    if (running(p)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t outcome = start_one(p);
    refresh_if_home();

    printf("@@PLUGSTATE {\"id\":\"%s\",\"state\":\"%s\",\"err\":\"%s\"}\n",
           p->id, outcome == ESP_OK ? "running" : "failed", esp_err_to_name(outcome));
    fflush(stdout);
    return outcome;
}

/* Set only while a back is being delivered, so a plugin cannot arm it early
 * or leave it armed. @req UI-3 */
static bool s_back_armed, s_back_taken;

void plug_back_consumed(void)
{
    if (s_back_armed) {
        s_back_taken = true;
    }
}

plug_back_t plug_back(bool force)
{
    /* Ask the app first, unless the caller is overriding it. */
    if (!force && s_active && s_active->api->event) {
        s_back_armed = true;
        s_back_taken = false;
        s_active->api->event(PLUG_VERB_BACK);
        s_back_armed = false;
        if (s_back_taken) {
            return PLUG_BACK_APP;
        }
    }
    if (s_nav_depth > 0) {
        enter(s_nav[--s_nav_depth]);
        return PLUG_BACK_POPPED;
    }
    const plug_entry_t *h = find_home();
    if (h && s_active != h) {
        enter(h);
        return PLUG_BACK_HOME;
    }
    /* Already home, with nothing behind it. The caller says so on the glass:
     * DEV-9, and a gesture that silently does nothing is read as a gesture
     * the panel missed. */
    return PLUG_BACK_NOWHERE;
}

void plug_refresh(const char *state_json)
{
    if (s_active && s_render) {
        s_render(s_active, state_json);
    }
}

static plug_patch_fn s_patch;

void plug_set_patch(plug_patch_fn fn)
{
    s_patch = fn;
}

void plug_patch(const char *state_json)
{
    if (s_active && s_patch) {
        s_patch(s_active, state_json);
    } else {
        plug_refresh(state_json);
    }
}

static plug_theme_fn s_theme;

void plug_set_theme(plug_theme_fn fn)
{
    s_theme = fn;
}

bool plug_theme(plug_doc_t *msg, char *report, size_t n)
{
    if (s_theme) return s_theme(msg, report, n);
    plug_doc_free(msg);
    return false;
}

const char plug_view_keep[] = "";
const char plug_view_boot[] = "";   /* @req UI-210 */
static bool s_boot_ended;
void plug_boot_end(void) { s_boot_ended = true; }
bool plug_boot_ended(void) { return s_boot_ended; }
static plug_glass_fn s_glass;

void plug_set_glass(plug_glass_fn fn)
{
    s_glass = fn;
}

static bool (*s_builtin)(const char *name, plug_sink_fn sink, void *context);

void plug_set_builtin(bool (*read)(const char *name, plug_sink_fn sink, void *context)) { s_builtin = read; }

bool plug_builtin(const char *name, plug_sink_fn sink, void *context) { return s_builtin && s_builtin(name, sink, context); }

static plug_over_function s_over;
static const plug_entry_t *s_over_owner;

void plug_set_over(plug_over_function function) { s_over = function; }

bool plug_over(const char *name, const char *state_json)
{
    s_over_owner = state_json ? current_entry() : NULL;
    return s_over && s_over(name, state_json);
}

bool plug_over_verb(const char *verb)
{
    const plug_entry_t *owner = s_over_owner, *was = s_starting;
    if (!owner || !running(owner) || !owner->api->event) return false;
    s_starting = owner;
    owner->api->event(verb);
    s_starting = was;
    return true;
}

static bool (*s_screen_rows)(plug_sink_fn sink, void *context);
void plug_set_screen_rows(bool (*rows)(plug_sink_fn sink, void *context)) { s_screen_rows = rows; }
bool plug_screen_rows(plug_sink_fn sink, void *context) { return s_screen_rows && s_screen_rows(sink, context); }

static bool (*s_stored)(const uint8_t *bytes, size_t length, plug_sink_fn sink, void *context);
void plug_set_stored(bool (*read)(const uint8_t *bytes, size_t length, plug_sink_fn sink, void *context)) { s_stored = read; }
bool plug_stored(const uint8_t *bytes, size_t length, plug_sink_fn sink, void *context)
{
    return s_stored ? s_stored(bytes, length, sink, context) : sink(context, (const char *) bytes, length);
}

bool plug_view_on_glass(void)
{
    return s_active && s_glass && s_glass(s_active);
}

bool plug_heap_room(size_t n)
{
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return free_int >= n && free_int - n >= PLUG_HEAP_RESERVE;
}

/* Parsed documents: plug.c holds the ops the application registered and the
 * one document a view() handed over, and knows nothing of either. @req CAP-6 */
static const plug_image_ops_t *s_image_ops;   /* @req PLG-95 */

void plug_set_image_ops(const plug_image_ops_t *ops)
{
    s_image_ops = ops;
}

bool plug_image_want(size_t i, plug_image_want_t *out)
{
    return s_image_ops && s_image_ops->want(i, out);
}

void *plug_image_begin(size_t bytes)
{
    return s_image_ops ? s_image_ops->begin(bytes) : NULL;
}

void *plug_image_lend(uint32_t slot, size_t *bytes)
{
    return s_image_ops && s_image_ops->lend ? s_image_ops->lend(slot, bytes) : NULL;
}

bool plug_image_put(uint32_t slot, void *image, size_t bytes)
{
    return s_image_ops && s_image_ops->put(slot, image, bytes);
}

void plug_image_abandon(void *image)
{
    if (s_image_ops && image) s_image_ops->abandon(image);
}

void plug_image_unchanged(uint32_t slot)
{
    if (s_image_ops && s_image_ops->unchanged) s_image_ops->unchanged(slot);
}

static const plug_doc_ops_t *s_doc_ops;

size_t plug_escape(char *out, size_t room, const char *text) { return s_doc_ops->escape(out, room, text); }
static plug_doc_t *s_handed;
const char plug_view_doc[] = "";

void plug_set_doc_ops(const plug_doc_ops_t *ops)
{
    s_doc_ops = ops;
}

bool plug_doc_admit(const plug_doc_t *msg)
{
    return !s_doc_ops || !s_doc_ops->admit || s_doc_ops->admit(msg);
}

unsigned plug_stamp_emit(const char *from, char *origin)
{
    return s_doc_ops && s_doc_ops->stamp_emit ? s_doc_ops->stamp_emit(from, origin) : 0;
}

plug_doc_reader_t *plug_doc_read_begin(void)
{
    return s_doc_ops ? s_doc_ops->begin(false) : NULL;
}

plug_doc_reader_t *plug_view_read_begin(void)
{
    return s_doc_ops ? s_doc_ops->begin(true) : NULL;
}

bool plug_doc_read(plug_doc_reader_t *r, const char *p, size_t n)
{
    return r && s_doc_ops->feed(r, p, n);
}

/* `err`, or `spare` for a caller that does not ask, reset to no_memory. */
static plug_doc_err_t *err_or(plug_doc_err_t *err, plug_doc_err_t *spare)
{
    if (!err) err = spare;
    *err = (plug_doc_err_t) { "no_memory", 0, 0 };
    return err;
}

plug_doc_t *plug_doc_read_end(plug_doc_reader_t *r, plug_doc_err_t *err)
{
    plug_doc_err_t spare;
    err = err_or(err, &spare);
    return r ? s_doc_ops->end(r, err) : NULL;
}

void plug_doc_free(plug_doc_t *doc)
{
    if (doc) s_doc_ops->free_doc(doc);
}

bool plug_doc_name(const plug_doc_t *doc, char *buf, size_t n)
{
    return doc && s_doc_ops->name(doc, buf, n);
}

size_t plug_doc_bytes(const plug_doc_t *doc)
{
    return doc ? s_doc_ops->bytes(doc) : 0;
}

struct plug_doc_writer {
    plug_doc_reader_t *r;
    bool               comma;   /* one held back until the next byte says it may stand */
    bool               lost;    /* a piece could not be formatted: the document is refused */
    bool               view;    /* a string holding a brace is read as a value */
};

static plug_doc_writer_t *writer_begin(bool view)
{
    plug_doc_writer_t *w = calloc(1, sizeof *w);
    if (w && !(w->r = view ? plug_view_read_begin() : plug_doc_read_begin())) {
        free(w);
        return NULL;
    }
    if (w) w->view = view;
    return w;
}

plug_doc_writer_t *plug_doc_write_begin(void)
{
    return writer_begin(false);
}

plug_doc_writer_t *plug_view_write_begin(void)
{
    return writer_begin(true);
}

bool plug_doc_write(plug_doc_writer_t *w, const char *s)
{
    size_t n = strlen(s);
    if (!w || w->lost) return false;
    if (w->comma && n && s[0] != ']' && s[0] != '}' && !plug_doc_read(w->r, ",", 1)) return false;
    if (n) w->comma = s[n - 1] == ',';
    return plug_doc_read(w->r, s, n - (n && w->comma));
}

bool plug_doc_writef(plug_doc_writer_t *w, const char *fmt, ...)
{
    char small[192];
    va_list ap;
    if (!w || w->lost) return false;
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n >= 0 && (size_t) n < sizeof small) return plug_doc_write(w, small);
    /* A lost piece would leave a valid document with a row missing, so it
     * fails the whole one instead. */
    char *big = n > 0 && plug_heap_room((size_t) n + 1) ? malloc((size_t) n + 1) : NULL;
    if (!big) {
        w->lost = true;
        return false;
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t) n + 1, fmt, ap);
    va_end(ap);
    bool ok = plug_doc_write(w, big);
    free(big);
    return ok;
}

/* `text` as a value string's letters (FMT-29): a backslash before each brace and backslash. NULL when there is no room. */
static char *as_letters(const char *text)
{
    char *letters = malloc(2 * strlen(text) + 1), *end = letters;
    if (!letters) return NULL;
    for (; *text; text++) {
        if (strchr("{}\\", *text)) *end++ = '\\';
        *end++ = *text;
    }
    *end = '\0';
    return letters;
}

bool plug_doc_write_text(plug_doc_writer_t *writer, const char *text)
{
    if (!writer || writer->lost) return false;
    char *letters = NULL;
    if (writer->view && strchr(text, '{')) {
        if (!(letters = as_letters(text))) {
            writer->lost = true;
            return false;
        }
        text = letters;
    }
    bool ok = !writer->comma || plug_doc_read(writer->r, ",", 1);
    writer->comma = false;
    while (ok && *text) {   /* not plug_doc_write(): a comma that is part of the text is never held back or dropped */
        char piece[64];
        text += s_doc_ops->escape(piece, sizeof piece, text);
        ok = plug_doc_read(writer->r, piece, strlen(piece));
    }
    free(letters);
    return ok;
}

plug_doc_t *plug_doc_write_end(plug_doc_writer_t *w, plug_doc_err_t *err)
{
    plug_doc_t *doc = plug_doc_read_end(w ? w->r : NULL, err);
    if (w && w->lost) {
        plug_doc_free(doc);
        doc = NULL;
        if (err) *err = (plug_doc_err_t) { "no_memory", 0, 0 };
    }
    free(w);
    return doc;
}

/* A finished view handed over, or its refusal said and NULL. */
static const char *view_of(plug_doc_t *doc, const plug_doc_err_t *err)
{
    if (!doc) ESP_LOGE(TAG, "a view was refused (%s) at line %u, column %u",
                       err->why, err->line, err->col);
    return doc ? plug_view_parsed(doc) : NULL;
}

const char *plug_view_written(plug_doc_writer_t *w)
{
    plug_doc_err_t err;
    plug_doc_t *doc = plug_doc_write_end(w, &err);
    return view_of(doc, &err);
}

const char *plug_view_read(plug_doc_reader_t *r)
{
    plug_doc_err_t err;
    plug_doc_t *doc = plug_doc_read_end(r, &err);
    return view_of(doc, &err);
}

bool plug_doc_sink(void *reader, const char *p, size_t n)
{
    return plug_doc_read(reader, p, n);
}

const char *plug_view_parsed(plug_doc_t *doc)
{
    plug_doc_free(s_handed);
    s_handed = doc;
    return plug_view_doc;
}

const plug_doc_t *plug_view_waiting(void)
{
    return s_handed;
}

plug_doc_t *plug_view_take(void)
{
    plug_doc_t *doc = s_handed;
    s_handed = NULL;
    return doc;
}

plug_doc_t *plug_doc_merge(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls,
                           plug_doc_err_t *err)
{
    plug_doc_err_t spare;
    err = err_or(err, &spare);
    return s_doc_ops ? s_doc_ops->merge(base, over, keep_nulls, err) : NULL;
}

plug_doc_t *plug_doc_prefixed(const plug_doc_t *doc, const char *name, plug_doc_err_t *error)
{
    plug_doc_err_t spare;
    error = err_or(error, &spare);
    return doc && s_doc_ops ? s_doc_ops->prefixed(doc, name, error) : NULL;
}

bool plug_doc_state_fits(const plug_doc_t *doc)
{
    return !doc || !s_doc_ops || s_doc_ops->state_fits(doc);
}

/* A state handed over parsed: held for the one render it is for. */
static plug_doc_t *s_given_state;
const char plug_state_doc[] = "";

const plug_doc_t *plug_state_peek(void)
{
    return s_given_state;
}

bool plug_doc_json(const plug_doc_t *doc, plug_sink_fn sink, void *ctx)
{
    return doc && s_doc_ops && s_doc_ops->json(doc, sink, ctx);
}

plug_doc_t *plug_state_take(void)
{
    plug_doc_t *doc = s_given_state;
    s_given_state = NULL;
    return doc;
}

static void with_state(plug_doc_t *state, void (*redraw)(const char *))
{
    plug_doc_free(s_given_state);
    s_given_state = state;
    redraw(state ? plug_state_doc : NULL);
    plug_doc_free(plug_state_take());   /* a render that never read it */
}

void plug_refresh_doc(plug_doc_t *state) { with_state(state, plug_refresh); }
void plug_patch_doc(plug_doc_t *state)   { with_state(state, plug_patch); }

/* @req PLG-94 */
static esp_err_t s_render_err = ESP_OK;
static char s_render_report[128];

void plug_set_render_result(esp_err_t err, const char *report)
{
    s_render_err = err;
    snprintf(s_render_report, sizeof(s_render_report), "%s", report ? report : "");
}

esp_err_t plug_render_result(const char **report)
{
    if (report) {
        *report = s_render_report;
    }
    return s_render_err;
}

void plug_tick(void)
{
    /* A library plugin never owns the screen and so is never s_active - but it
     * may still have work that blocks, and PLG-31 says it may not own a task
     * to do that work on. So a wakeup a library armed is delivered here too,
     * on the same UI task and through the same entry point, and it is the only
     * reason a library is ticked at all: an unarmed one is never called.
     *
     * The loop is skipped entirely unless some library has armed something,
     * which no set in this tree does until one starts streaming. @req PLG-31 */
    if (plug_conc_any_library_armed()) {
        for (size_t i = 0; i < g_plug_count; i++) {
            const plug_entry_t *p = &g_plug_set[i];
            if (p->kind != PLUG_LIBRARY || !p->api->tick || !running(p)) {
                continue;
            }
            if (plug_conc_wanted(p)) {
                s_starting = p;          /* whose call we are inside */
                p->api->tick();
                s_starting = NULL;
            }
        }
    }

    /* A plugin that armed no wakeup is ticked every pass, exactly as before.
     * One that armed a plug_every()/plug_after() is ticked when it is due, or
     * when a job it submitted has published something it has not taken - so a
     * two-second poll is not a two-second delay on the screen. @req PLG-31 */
    if (s_active && running(s_active) && s_active->api->tick &&
        plug_conc_due(s_active)) {
        s_active->api->tick();
    }

    for (size_t i = 0; i < PLUG_WATCH_MAX; i++) {
        if (s_watch[i].fn && s_watch[i].owner != s_active && running(s_watch[i].owner)) {
            s_starting = s_watch[i].owner;
            s_watch[i].fn();
            s_starting = NULL;
        }
    }
}

/* ------------------------------------------------------- concurrency
 *
 * The runtime's concurrency: one shared worker, wakeups, and a snapshot
 * handoff. @req PLG-31
 *
 * This file is the answer to five plugins having written the same four things
 * five slightly different ways. It is allowed to include freertos/ precisely
 * because it is the runtime: the rule PLG-31 states is that a *plugin* never
 * creates a task and never blocks the UI thread, and the only way to keep that
 * rule affordable is for the thing underneath the plugins to do it once, well,
 * and in one place a reader can check.
 *
 * Three decisions worth stating, because each replaces something that used to
 * be a per-plugin judgement call:
 *
 * The pool is one worker, created on the first submit and never before. A set
 * whose apps are never opened pays nothing; a set that opens one pays one
 * stack instead of one per plugin. Sizing it to the largest job rather than
 * summing the plugins is the whole RAM argument, and PLUG_WORKER_STACK is the
 * single number to argue with. Growing the pool is a constant and a second
 * handle, not a redesign - what bounds it today is that a plugin may have only
 * one job in flight, so a set of N plugins can have at most N queued.
 *
 * Refusal, not queueing per plugin. plug_submit() answers false while this
 * plugin already has a job, and every caller in the tree treats that the way
 * they used to treat a full command queue: the tap is remembered on the UI
 * side and offered again on the next tick. That keeps "one plugin cannot
 * starve another" a property of the runtime rather than of everyone's manners.
 *
 * The handoff is double-buffered rather than locked. A job fills the back
 * buffer, the swap is one pointer exchange under the runtime's own spinlock,
 * and tick() reads the front. So the pointer plug_take() hands back stays
 * valid while the job carries on into its next publish, and no plugin holds a
 * lock it could get wrong.
 */

/* Sized to the largest job in the tree rather than to the sum of the plugins.
 * The tallest thing anything does on a worker is a TLS handshake with an HTTP
 * client on the same stack, which is the 8 KB the tallest of the task-owning
 * plugins asked for on its own; the rest asked for less and now share this.
 * One number to argue with, in the runtime, instead of one per plugin. */
#define PLUG_WORKER_STACK 8192
#define PLUG_WORKER_PRIO  4

/* At most one job per plugin, so the queue can never need more slots than the
 * set has plugins. Eight is more than any set in this tree composes and the
 * cost of being wrong is a refused submit, not a lost one. */
#define PLUG_JOB_QUEUE 8

typedef struct {
    void  *p;
    size_t cap, len;
} buf_t;

typedef struct {
    /* The job. `fn` non-NULL means queued or running, which is exactly what
     * plug_working() answers and what plug_submit() refuses on. */
    plug_work_fn volatile fn;
    void        *arg;
    volatile bool cancelled;   /* stop() happened while this job was in flight */

    /* The wakeup. period 0 means none armed, which is a plugin that gets a
     * tick every pass. */
    uint32_t period_ms;
    bool     oneshot;
    int64_t  due_us;

    /* The handoff. */
    buf_t  a, b;
    buf_t *front, *back;
    volatile bool fresh;
} slot_t;

static slot_t *s_slot;
static size_t  s_slots;

/* The runtime's own spinlock, held for a pointer swap and a flag and never
 * across anything that can block. A plugin never sees it, which is the
 * difference between this and the four copies it replaces. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static QueueHandle_t s_jobq;
static TaskHandle_t  s_worker;

/* Which slot the worker is inside, so plug_publish() knows whose result it is
 * holding without the plugin having to say. One worker, so one word. */
static slot_t *s_running;

/* ------------------------------------------------------------------ slots */

static slot_t *slots(void)
{
    if (s_slot) {
        return s_slot;
    }
    s_slot = calloc(g_plug_count + 1, sizeof(*s_slot));   /* the last is the firmware's */
    if (!s_slot) {
        ESP_LOGE(TAG, "no memory for the concurrency table; no plugin in this "
                      "image can submit work");
        return NULL;
    }
    s_slots = g_plug_count + 1;
    for (size_t i = 0; i < s_slots; i++) {
        s_slot[i].front = &s_slot[i].a;
        s_slot[i].back  = &s_slot[i].b;
    }
    return s_slot;
}

static slot_t *slot_of(const plug_entry_t *p)
{
    if (!p || !slots()) {
        return NULL;
    }
    size_t i = (size_t) (p - g_plug_set);
    return i < s_slots ? &s_slot[i] : NULL;
}

/* ------------------------------------------------------- the stack watch */

static struct {
    const char *label;
    void       *task;
    uint32_t    size;
} s_stacks[PLUG_STACK_WATCHES];

void plug_stack_watch(const char *label, void *task, uint32_t size)
{
    portENTER_CRITICAL(&s_mux);
    for (size_t slot = 0; slot < PLUG_STACK_WATCHES; slot++) {
        if (!s_stacks[slot].task || s_stacks[slot].task == task) {
            s_stacks[slot].label = label;
            s_stacks[slot].task = task;
            s_stacks[slot].size = size;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

void plug_stack_unwatch(void *task)
{
    portENTER_CRITICAL(&s_mux);
    for (size_t slot = 0; slot < PLUG_STACK_WATCHES; slot++) {
        if (s_stacks[slot].task == task) {
            s_stacks[slot].task = NULL;
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

void *plug_stack_watch_self(const char *label, uint32_t size)
{
    void *self = xTaskGetCurrentTaskHandle();
    plug_stack_watch(label, self, size);
    return self;
}

bool plug_stack_json(char *out, size_t size)
{
    size_t written = (size_t) snprintf(out, size, "\"stk\":{");
    /* Read under the lock: an unwatch on the task's way out cannot leave a handle that is being freed. */
    portENTER_CRITICAL(&s_mux);
    for (size_t slot = 0; slot < PLUG_STACK_WATCHES && written < size; slot++) {
        if (s_stacks[slot].task) {
            uint32_t left = (uint32_t) uxTaskGetStackHighWaterMark((TaskHandle_t) s_stacks[slot].task);
            uint32_t used = s_stacks[slot].size > left ? s_stacks[slot].size - left : 0;
            written += (size_t) snprintf(out + written, size - written, "%s\"%s\":[%lu,%lu]", out[written - 1] == '{' ? "" : ",", s_stacks[slot].label,
                                   (unsigned long) used, (unsigned long) s_stacks[slot].size);
        }
    }
    portEXIT_CRITICAL(&s_mux);
    if (written < size) {
        written += (size_t) snprintf(out + written, size - written, "}");
    }
    return written < size;
}

/* --------------------------------------------------------------- the pool */

static void worker(void *arg)
{
    (void) arg;
    for (;;) {
        size_t idx = 0;
        /* Parked, not spinning: a worker with nothing to do costs a blocked
         * task and no CPU. The host harness models this as blocked too, which
         * is why an idle pool does not stop a test from settling. */
        if (xQueueReceive(s_jobq, &idx, portMAX_DELAY) != pdTRUE || idx >= s_slots) {
            continue;
        }
        slot_t *s = &s_slot[idx];
        s_running = s;
        if (s->fn) {
            s->fn(s->arg);
        }
        s_running = NULL;
        /* Cleared last, and after the publish the job may have made: a plugin
         * asking plug_working() must not see false while the job is still
         * touching what it owns. */
        s->arg = NULL;
        s->fn = NULL;
    }
}

static bool pool_up(void)
{
    if (!s_jobq) {
        s_jobq = xQueueCreate(PLUG_JOB_QUEUE, sizeof(size_t));
        if (!s_jobq) {
            ESP_LOGE(TAG, "no memory for the job queue");
            return false;
        }
    }
    if (!s_worker) {
        if (xTaskCreate(worker, "plug", PLUG_WORKER_STACK, NULL,
                        PLUG_WORKER_PRIO, &s_worker) != pdPASS) {
            /* Said out loud. A device with no room for the pool runs every
             * plugin's screen and none of their work, and a panel that has
             * quietly stopped fetching is the failure PLG-16 is about. */
            ESP_LOGE(TAG, "could not start the worker; no plugin can do work "
                          "that blocks until there is room for one");
            s_worker = NULL;
            return false;
        }
        plug_stack_watch("plug", s_worker, PLUG_WORKER_STACK);
        printf("@@POOL {\"workers\":1,\"stack\":%d}\n", PLUG_WORKER_STACK);
        fflush(stdout);
    }
    return true;
}

static bool submit_to(slot_t *slot, plug_work_fn work, void *context)
{
    if (!work || !slot || slot->fn) {
        return false;               /* already has one: this is the bound */
    }
    if (!pool_up()) {
        return false;
    }
    slot->fn = work;
    slot->arg = context;
    slot->cancelled = false;
    size_t index = (size_t) (slot - s_slot);
    if (xQueueSend(s_jobq, &index, 0) != pdTRUE) {
        slot->fn = NULL;
        slot->arg = NULL;
        return false;
    }
    return true;
}

bool plug_submit(plug_work_fn fn, void *arg)
{
    return submit_to(slot_of(current_entry()), fn, arg);
}

bool plug_submit_firmware(plug_work_fn work, void *context)
{
    return submit_to(slots() ? &s_slot[g_plug_count] : NULL, work, context);
}

bool plug_working(void)
{
    /* Asked on the UI task, about the plugin whose call we are inside - never
     * about whichever job the worker happens to be running. Those are two
     * different plugins as often as not, and answering the second question
     * when the first was asked is how a stop() frees something a job is still
     * holding. */
    slot_t *s = slot_of(current_entry());
    return s && s->fn != NULL;
}

/* -------------------------------------------------------------- the wakeup */

/* Whether any library plugin is asking to be woken, so plug_tick() can skip
 * the walk entirely in the sets that are not - which is every set until one
 * starts streaming. Recomputed when a wakeup is armed or disarmed, never per
 * pass. */
static bool s_lib_armed;

static void relist_libraries(void)
{
    s_lib_armed = false;
    if (!s_slot) {
        return;
    }
    for (size_t i = 0; i < s_slots && i < g_plug_count; i++) {
        if (g_plug_set[i].kind == PLUG_LIBRARY && s_slot[i].period_ms) {
            s_lib_armed = true;
            return;
        }
    }
}

static bool plug_conc_any_library_armed(void) { return s_lib_armed; }

static void arm(uint32_t ms, bool oneshot)
{
    slot_t *s = slot_of(current_entry());
    if (!s) {
        return;
    }
    s->period_ms = ms;
    s->oneshot = oneshot;
    s->due_us = ms ? esp_timer_get_time() + (int64_t) ms * 1000 : 0;
    relist_libraries();
}

void plug_every(uint32_t ms) { arm(ms, false); }
void plug_after(uint32_t ms) { arm(ms, true); }

/* Is an armed wakeup due, or a result waiting? Unlike plug_conc_due() this
 * answers false for a plugin that armed nothing, which is what a library
 * needs: an app that armed nothing gets every pass, a library that armed
 * nothing gets nothing at all. */
static bool plug_conc_wanted(const plug_entry_t *p)
{
    slot_t *s = slot_of(p);
    return s && s->period_ms != 0 && plug_conc_due(p);
}

static bool plug_conc_due(const plug_entry_t *p)
{
    slot_t *s = slot_of(p);
    if (!s) {
        return true;              /* no table: behave exactly as before */
    }
    if (s->fresh) {
        return true;              /* a result is waiting; do not make it wait */
    }
    if (!s->period_ms) {
        return true;              /* nothing armed: a tick every pass */
    }
    if (esp_timer_get_time() < s->due_us) {
        return false;
    }
    if (s->oneshot) {
        s->period_ms = 0;
        s->due_us = 0;
    } else {
        s->due_us = esp_timer_get_time() + (int64_t) s->period_ms * 1000;
    }
    return true;
}

/* ------------------------------------------------------------- the handoff */

static bool fit(buf_t *b, size_t n)
{
    if (b->cap >= n) {
        return true;
    }
    void *p = realloc(b->p, n);
    if (!p) {
        return false;
    }
    b->p = p;
    b->cap = n;
    return true;
}

bool plug_publish(const void *state, size_t n)
{
    slot_t *s = s_running;
    if (!s || !state || !n) {
        return false;
    }
    if (s->cancelled) {
        /* The app left the screen while this job ran. Dropping the result here
         * rather than delivering it is the whole of what the s_run/s_alive
         * pairs were for, and the false the job gets back is its one chance to
         * let go of anything it was holding for the UI. */
        return false;
    }
    if (!fit(s->back, n)) {
        ESP_LOGW(TAG, "no memory to publish %u bytes", (unsigned) n);
        return false;
    }
    memcpy(s->back->p, state, n);
    s->back->len = n;
    taskENTER_CRITICAL(&s_mux);
    buf_t *t = s->front;
    s->front = s->back;
    s->back = t;
    s->fresh = true;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

const void *plug_take(size_t *n)
{
    slot_t *s = slot_of(current_entry());
    if (!s) {
        return NULL;
    }
    const void *p = NULL;
    size_t len = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s->fresh) {
        s->fresh = false;
        p = s->front->p;
        len = s->front->len;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (n) {
        *n = len;
    }
    return p;
}

/* ------------------------------------------------------------------- stop */

static void plug_conc_stopped(const plug_entry_t *p)
{
    slot_t *s = slot_of(p);
    if (!s) {
        return;
    }
    /* The job is not killed. It is marked, so that its publish - whenever it
     * gets there, possibly four seconds into an HTTP timeout - is dropped
     * instead of landing on an app that is no longer on screen. */
    s->cancelled = true;
    s->period_ms = 0;
    s->oneshot = false;
    s->due_us = 0;
    relist_libraries();
    taskENTER_CRITICAL(&s_mux);
    s->fresh = false;             /* anything published and not taken is gone */
    taskEXIT_CRITICAL(&s_mux);
    if (!s->fn) {
        /* Idle, so nothing can be inside these. A plugin that is opened again
         * publishes again and they come back at the size it needs. */
        free(s->a.p);
        free(s->b.p);
        memset(&s->a, 0, sizeof(s->a));
        memset(&s->b, 0, sizeof(s->b));
        s->front = &s->a;
        s->back = &s->b;
    }
}
