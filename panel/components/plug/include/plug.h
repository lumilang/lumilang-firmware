#pragma once
/*
 * The plugin contract: the only core header a plugin includes. What is not here is asked for as a capability, by name
 * and version, which the composer satisfies at build time or refuses the build.
 *
 * Nine entry points, deliberately (`reload` @req PLG-50, `event_value` @req PLG-92, `event_text` @req UI-106, `offers`
 * @req PLG-196 came later): plugin/test/test_boundaries.py holds PLUG_API_ENTRY_POINTS to the struct, so another one
 * costs an edit there. The same test fails if the core names a plugin; an image's table comes from plugin/plugc.py.
 */
/* @req PLG-2 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_system.h"

#define PLUG_API_ENTRY_POINTS 10

typedef struct {
    /* Once, at boot, after every capability the manifest asked for has been
     * linked in — which the composer guarantees, so this never has to check.
     * Anything but ESP_OK leaves the plugin out of the running set and says
     * so on the console, rather than half-starting it. */
    esp_err_t (*init)(void);

    /* The LumiLang document this plugin puts on screen, or NULL for a library
     * plugin that only publishes a capability: a compiled-in text the core
     * never frees and never keeps, or plug_view_doc for a tree the plugin
     * wrote or read straight into the parser (plug_view_written(),
     * plug_view_read()). Either way no copy of the text is
     * made. The pointer is good until the next call into this plugin. */
    const char *(*view)(void);

    /* A LumiLang `emit` from this plugin's own view, carrying the verb the
     * document chose. Actions are a closed vocabulary (lumilang/SPEC.md §7), so
     * this is the only way a document reaches code. */
    void (*event)(const char *verb);

    /* `event`, plus the number a value-bearing control carried when its
     * `on.change` fired - a slider's own position at that moment. Optional:
     * NULL for a plugin that composes no such control, which is every plugin
     * today (designated initializers, so none needed a source change). A
     * plugin defines what a drag drives - which sibling, what geometry, how
     * it moves - through the document it composes. `from` names what
     * moved: the node's id, or the state key a drag wrote. @req PLG-92 */
    void (*event_value)(const char *verb, const char *from, double value);

    /* `event`, plus the text a field submitted (UTF-8, at most 64 characters); `secret` for a password or
     * PIN: the plugin sends it where the document's verb says and never logs, keeps or echoes it. Optional:
     * without it the verb arrives alone and the text is dropped, said on the console. @req UI-106 */
    void (*event_text)(const char *verb, const char *from, const char *text, bool secret);

    /* Teardown, when the plugin's view is replaced. Present so a plugin that
     * holds a socket has somewhere to close it. */
    void (*stop)(void);

    /* Called on the UI task while this plugin owns the screen, once per LVGL
     * pass. Optional, and most plugins leave it NULL.
     *
     * Or, for a library plugin, when a wakeup it armed with plug_every() /
     * plug_after() is due, or when a job it submitted has published something.
     * A library never owns the screen and is never ticked unless it asks to
     * be - and asking is how one does work that blocks without owning a task,
     * which PLG-31 does not allow it to do.
     *
     * It is here because the alternative was worse. LVGL is single-threaded
     * and a plugin that fetches something cannot render the answer from the
     * task it fetched on; without a point where the UI task calls back into
     * the plugin, every such plugin would have to reach for lv_timer_create()
     * and hold a widget pointer of its own - which is the private arrangement
     * with the renderer this contract exists to prevent. One entry point, or
     * a rendering back door in every plugin that talks to a network.
     *
     * Cheap by obligation: it runs in the draw loop, so a tick that blocks is
     * a panel that stops. Poll a flag, do not do work here. */
    void (*tick)(void);

    /* Swap this plugin's running bytes, or NULL if this plugin has none to
     * swap - which is every plugin except the one whose bytes are an
     * argument rather than a symbol (PLG-12's module host). @req PLG-50
     *
     * This is the seam a receiver that writes plugin bytes to persistent
     * storage (PLG-46) uses to hand a freshly-installed module to whichever
     * plugin claims its id, without that receiver - core, so per this
     * file's own header, naming no plugin - ever calling a plugin-specific
     * function. The module host's own implementation of this field is the
     * one function PLG-12 built for exactly this signature and ownership
     * rule, not a wrapper written to fit it.
     *
     * `bytes`/`len` NULL/0 asks for whatever this plugin was linked with;
     * otherwise the same ownership contract that function documents -
     * on ESP_OK the callee now owns `bytes` and it must outlive the
     * override, on any other return the caller still does and may free it.
     * Nothing here copies.
     *
     * A caller may free a superseded `bytes` the instant a later call to
     * this same function returns - so an implementation that defers its
     * own consumption of `bytes` to another task, rather than reading it
     * before returning here, must itself wait out whatever of that
     * deferred consumption is still touching the buffer it is about to
     * supersede. Not a convention this signature otherwise enforces. */
    esp_err_t (*reload)(const uint8_t *bytes, size_t len);

    /* Data, not an entry point: the verbs of this plugin's own screen that delete, install or change what the panel follows
     * (a NULL-terminated list, or NULL; a name ending in a dot is a prefix). The core completes them only for a press by hand (control_hand.h). @req SEC-63 */
    const char *const *hand_verbs;

    /* Data too: true while the view this plugin shows is its own, shipped with the firmware (a question or a page of its own), and
     * false while it shows a document that arrived (an app's, the server's, one on loan). Only a view that is its own may
     * complete a verb of `hand_verbs`; NULL: never. @req SEC-63 */
    const bool *own_view;

    /* Whether the home screen shows the tile of this plugin numbered `tile` from 0; NULL: always. @req PLG-196 */
    bool (*offers)(int tile);

    /* Whether the document this plugin shows now may run no script; NULL: it may. @req SEC-72 @req PLG-198 */
    bool (*script_barred)(void);
} plug_api_t;

typedef enum { PLUG_APP, PLUG_LIBRARY } plug_kind_t;

/* One of the several tiles an app has on the home screen, from the manifest's `tiles`: the title and icon a person sees.
 * @req PLG-196 */
typedef struct {
    const char *title, *icon;   /* a glyph, or an image's `mdi:` name */
} plug_tile_t;

/* One row of the generated table. id, version and title come from the
 * manifest rather than being typed a second time in C, because two sources of
 * truth for a version is how a fleet ends up unable to say what it is
 * running. */
typedef struct {
    const char       *id;
    const char       *version;
    const char       *title;
    /* A glyph for a home screen to draw beside the title, from the manifest's
     * `icon`. Empty for a plugin that does not name one, which a home screen
     * renders as a title on its own rather than as a gap.
     *
     * It is a string rather than an enum because the core must not hold a list
     * of known apps and their pictures - that is exactly the registry PLG-1
     * forbids. What ships is whatever the plugin asked for, and an LVGL
     * built-in symbol is simply the UTF-8 the manifest wrote down. */
    const char       *icon;
    /* The panel shape this app was drawn for: "rect", "round", or "any".
     *
     * Advisory, never a gate. A document laid out for a rectangle still runs
     * on a round panel - scaled into the inscribed square, with its targets
     * shrinking below the size floor, which is a knowing trade because the
     * alternative is a round panel with almost no plugins. What this field
     * buys is the ability to say so: a home screen can mark a plugin as drawn
     * for a different shape instead of presenting every plugin as equally at
     * home everywhere. See lumilang/TOUCH.md rules 12 and 13. */
    const char       *shape;
    plug_kind_t       kind;
    /* Whether this app is the set's home screen, in the sets that carry
     * one. From the manifest's `home` field, so choosing a home is
     * a statement in the plugin that is one, not a rule in the core about
     * which id wins. PLG-9 asked for the app at boot to be chosen rather than
     * sorted; this is the choice. */
    bool              home;
    const plug_api_t *api;
    const plug_tile_t *tiles;   /* in place of one tile with the title and icon above; ends at a NULL title. NULL: that one */
} plug_entry_t;

/* Defined by the generated plugin_set component. Libraries sort before apps,
 * so table order is a valid start order. */
extern const plug_entry_t g_plug_set[];
extern const size_t       g_plug_count;

/* Which set this image is. g_plug_set_id is the short hash that appears in the
 * app version string, so the OTA path panel/ already has can compare sets the
 * same way it compares versions. */
extern const char g_plug_set_id[];
extern const char g_plug_set_canon[];

/* Every I2C or UART handle, BLE scan or connection `owner` holds, closed: generated, so the runtime names no
 * capability. Called when a plugin is stopped or its init() refuses. @req PLG-37 */
void plug_release_owner(const char *owner);

/* Start every plugin in the set and report each one. */
void plug_start_all(void);

/* The first app plugin in the set, or NULL if the set is only libraries. */
const plug_entry_t *plug_first_app(void);

/* Hand the screen to the next app in the set, tearing down the one that had
 * it. Apps are opened and closed rather than all resident at once, so exactly
 * one owns the screen and the others are not merely hidden — the outgoing
 * app's stop() runs before the incoming one's view is asked for. */
const plug_entry_t *plug_next_app(void);

/* Route a LumiLang emit to the plugin whose view is on screen. */
void plug_dispatch(const char *verb);
/* The same routing, to `event_value`, else to `event` with the verb alone:
 * the renderer reports a valued gesture only here. @req PLG-92 */
void plug_dispatch_value(const char *verb, const char *from, double value);
/* The same routing, to `event_text`, else to `event` with the verb alone. @req UI-106 */
void plug_dispatch_text(const char *verb, const char *from, const char *text, bool secret);

/* ---------------------------------------------------------------- rendering
 *
 * The four entry points above are what the core calls on a plugin. What
 * follows is the other direction: an app that hands the screen to another one,
 * and an app that redraws its own view, are both plugins calling out to the
 * core - the same shape as a capability. cap_control.h reached this conclusion
 * first and the reasoning is written out there.
 */

/* How a view reaches the screen. The core owns the renderer - plug.c has never
 * heard of LumiLang and must not - so the application registers this once at boot
 * and plug.c calls it whenever the active app changes or asks to redraw.
 * `state_json` may be NULL, in which case bound properties fall back to the
 * document's declared defaults. */
typedef void (*plug_render_fn)(const plug_entry_t *app, const char *state_json);
void plug_set_render(plug_render_fn fn);

/* Hand the screen to a named app, tearing down the one that had it. Returns
 * NULL - and changes nothing - if neither this set nor the store below carries
 * that id, which is the honest answer for a home screen offering a plugin
 * composed out of the image it is running in.
 *
 * This is how PLG-9 gets answered without a plugin id appearing in core code:
 * the id travels in from whichever app offered it, having been read out of
 * g_plug_set, and the core matches it against that same table. */
const plug_entry_t *plug_open(const char *id);

/* `id` may be `<app>_<tile>`: then this is that tile's number, else 0. @req PLG-196 */
int plug_opened_tile(void);
/* Whether the document on the glass may run no script, as its app says; weak in who asks. @req SEC-72 */
bool plug_script_barred(void);
/* Whether the glass has its inks and nothing between, as e-paper: an image's soft edge cannot be drawn there. Weak in who asks. @req UI-96 */
bool plug_inks_only(void);

/* Where plug_open() looks when the set has no app by that id. @req PLG-49
 *
 * take() returns the stored bytes for `id` (or NULL with a sentence in `why`)
 * and pins them. The runtime lends them to the first running app whose
 * reload() accepts them and opens that app. give() ends the loan once that app
 * has left the screen: it hands `host` its own bytes back and unpins what
 * take() pinned. `host` is NULL when no app accepted the bytes. A refused open
 * prints `@@OPEN {"id":...,"refused":...}`. Nothing here names a runtime. */
typedef struct {
    const uint8_t *(*take)(const char *id, size_t *len, char *why, size_t whyn);
    void (*give)(const plug_entry_t *host);
    bool (*allowed)(void);   /* whether a person allowed what the taken copy asks for; NULL: never */
    bool (*allow)(void);     /* keeps that they did; NULL or false: not kept */
} plug_store_t;
void plug_set_store(const plug_store_t *store);

/* The store's allowed() and allow() while an app is on loan, from its host's reload() on; false otherwise. @req PLG-150 */
bool plug_loan_allowed(void);
bool plug_loan_allow(void);

/* The id the store holds the app on loan under (what its yes is kept by), "" with no loan: not a name the app's own bytes give. */
const char *plug_loan_id(void);

/* --------------------------------------------------------------- navigation
 *
 * Back, as a thing the runtime does to itself. @req UI-3
 *
 * The system gestures are core (panel/main/panel_gesture.c) and they do not
 * send anybody a message: `home` calls plug_home(), `back` calls plug_back().
 * Nothing subscribes, so nothing can fail to subscribe, and an app that has
 * never heard of gestures gets correct behaviour without doing anything. That
 * is the difference between a guarantee and a convention.
 */

/* How deep the runtime remembers where you came from. A fixed array, no
 * allocation, and the same shape as every other bound in this tree. Eight is
 * more levels than a composed set has apps; a ninth open drops the oldest,
 * because a bounded history that refuses to move is worse than one that
 * forgets its beginning. */
#define PLUG_NAV_MAX 8

/* The verb the runtime delivers to the focused app before it acts on `back`.
 * Reserved: `sys.` belongs to the runtime everywhere, a plugin document may
 * not emit one, and plugin/test/test_boundaries.py fails a plugin that does. */
#define PLUG_VERB_BACK "sys.back"

typedef enum {
    PLUG_BACK_APP,       /* the focused app consumed it and changed something */
    PLUG_BACK_POPPED,    /* went back to where the current app was opened from */
    PLUG_BACK_HOME,      /* nothing to pop; went to the home screen */
    PLUG_BACK_NOWHERE,   /* already home with nothing behind it. Say so. */
} plug_back_t;

/* Go back one.
 *
 * The focused app is asked first, the way Android asks onBackPressed: it gets
 * PLUG_VERB_BACK through its existing event() entry point, and consumes it by
 * calling plug_back_consumed() from inside that call. An app with a half-finished entry to
 * clear, or a sub-page to go up from, is the case this exists for. An app that does nothing gets the
 * right default, which is why this needed no change to the contract and no
 * sixth entry point.
 *
 * `force` skips asking. It is how the caller implements the escape that makes
 * the guarantee real - a second back gesture in quick succession reaches the
 * runtime whatever the app said the first time - because an app that consumes
 * back in a loop must not be able to trap somebody in front of a wall panel. */
plug_back_t plug_back(bool force);

/* Consume the back the runtime is currently delivering. Ignored at any other
 * time, so a plugin cannot arm it in advance or hold it. */
void plug_back_consumed(void);

/* Whether the app on screen is the home app. */
bool plug_at_home(void);

/* The home app, and where closing an app returns to (PLG-9).
 *
 * Home is chosen rather than sorted: it is the app whose manifest declares
 * `"home": true`. A set with none - a single-app image, which is most of them
 * - falls back to the first app, so a set does not have to carry a home screen
 * in order to boot. */
const plug_entry_t *plug_home(void);

/* A document no app drew has the screen: no app is in front until a navigation, and BACK returns. @req DEV-49 */
void plug_leave_front(void);

/* Boot: open the app `saved` names, or home. @req PLG-101
 * `reason` is why the chip reset: a panic or watchdog opens home. A leading
 * '!' on `saved` marks an app that never proved itself, which only our own
 * reset (esp_restart(), a deep-sleep wake) excuses. An id this image lacks
 * falls through to home. */
const plug_entry_t *plug_resume(const char *saved, esp_reset_reason_t reason);

/* Called with the id of the app in front, or NULL when home or a loan is; not for a loan whose name begins with '.', which is
 * there for a while: after a restart it is the app before it that comes back. @req PLG-198 */
void plug_set_front(void (*fn)(const char *id));

/* An app out of the front asking for it. @req PLG-94
 * Rule: it gets the front at home or after PLUG_FRONT_QUIET_MS without a
 * touch; an app in use (touched, or a sheet or modal up) is never displaced.
 * plug_watch(): the UI task runs `fn` each pass while the caller is not
 * active. plug_front(), from there: true once the caller has the front, else
 * false with the holder in *held_by. plug_set_quiet(): ms since the last
 * touch, 0 while a sheet or modal is up; unset, only home gives way. */
#define PLUG_FRONT_QUIET_MS 60000
typedef uint32_t (*plug_quiet_fn)(void);
void plug_set_quiet(plug_quiet_fn fn);
bool plug_watch(void (*fn)(void));
bool plug_front(const char **held_by);
/* The caller, while it is the app in front, is in use whatever the quiet time: plug_front() holds off for it until
 * plug_hold_front(false) (its stop() does). */
void plug_hold_front(bool hold);

/* Redraw the active app with fresh state. This is the whole of the
 * runtime's dynamic-value story: LumiLang re-renders a document rather than
 * mutating widgets, so an app that wants a new number on screen supplies new
 * state and says so. */
void plug_refresh(const char *state_json);

/* Redraw the active app with fresh state against the document already on
 * screen: view() is not asked. For an app that keeps no copy of its document
 * text; falls back to plug_refresh() where the renderer holds no document.
 * @req DEV-3 */
void plug_patch(const char *state_json);
typedef void (*plug_patch_fn)(const plug_entry_t *app, const char *state_json);
void plug_set_patch(plug_patch_fn fn);

/* view()'s answer when its document is unchanged and plug_view_on_glass()
 * says the renderer still holds it: the core patches the state instead. */
extern const char plug_view_keep[];
/* view()'s answer while the app has nothing to show yet: the panel's boot screen stays up. @req UI-210 */
extern const char plug_view_boot[];
/* The boot screen has given way for this boot: from here on view() answers with a view of its own. @req UI-210 */
void plug_boot_end(void);
bool plug_boot_ended(void);
/* Whether the renderer still holds the active app's last rendered document. */
bool plug_view_on_glass(void);
typedef bool (*plug_glass_fn)(const plug_entry_t *app);
void plug_set_glass(plug_glass_fn fn);

typedef bool (*plug_sink_fn)(void *ctx, const char *p, size_t n);
/* One of the panel's own screens (panel/main/screens) into `sink` a piece at a time, plug_doc_sink() with a reader; false when
 * it was cut short. @req FMT-31 */
void plug_set_builtin(bool (*read)(const char *name, plug_sink_fn sink, void *context));
bool plug_builtin(const char *name, plug_sink_fn sink, void *context);

/* The text of a stored document as its host was lent it, into `sink` a piece at a time: unpacked when it was stored as gzip,
 * whose window may be 4 KB at most; false when it was cut short. @req PLG-198 */
void plug_set_stored(bool (*read)(const uint8_t *bytes, size_t length, plug_sink_fn sink, void *context));
bool plug_stored(const uint8_t *bytes, size_t length, plug_sink_fn sink, void *context);

/* The panel's own screen `name` (panel/main/screens) in its layer over whatever app is up, for the calling plugin: loaded, or
 * with it up already its state changed; a NULL state takes it away. Its verbs start with PLUG_VERB_OVER and reach that plugin's
 * event() whichever app is in front; from any other document the core refuses them. False when it did not load. UI task. @req PLG-198 */
#define PLUG_VERB_OVER "sys.agent."
bool plug_over(const char *name, const char *state_json);
typedef bool (*plug_over_function)(const char *name, const char *state_json);
void plug_set_over(plug_over_function function);
/* The core's side: one such verb; false when no plugin has a screen over the app. */
bool plug_over_verb(const char *verb);

/* What stays free of internal RAM for WiFi, TLS and LVGL whatever a document
 * or message asks for: mbedtls_ssl_setup()'s internal DRAM, measured at
 * 23,384 B (DEV-14; HW-18), the dip the
 * manifest watch's handshake takes every minute. luminode.h's
 * LUMINODE_HEAP_RESERVE is the same figure. @req CAP-6 */
#define PLUG_HEAP_RESERVE 23384u
/* Whether `n` more bytes of internal RAM can be taken with the reserve left
 * free. For what a plugin is about to hold, before it asks malloc for it. */
bool plug_heap_room(size_t n);

/* A document read as it arrives, piece by piece, with no copy of its text
 * (CAP-6), so of any length: an MQTT message, a writer's buffer. The core
 * parses, within its node and pool budgets; the plugin
 * sees two opaque handles. A reader refuses as early as the bytes allow
 * (plug_doc_read() false); plug_doc_read_end() always frees the reader and
 * returns the document, or NULL with `err` saying why - "too_large",
 * "too_deep", "parse", "no_memory" - and at which 1-based line and byte
 * column (0 when not a place in the text). Safe on any one task at a time.
 * @req CAP-6 */
typedef struct plug_doc plug_doc_t;
typedef struct plug_doc_reader plug_doc_reader_t;
typedef struct { const char *why; unsigned line, col; } plug_doc_err_t;
plug_doc_reader_t *plug_doc_read_begin(void);
/* plug_doc_read_begin() for a view, a document a renderer shows: its inline values are read (FMT-29), and it may come
 * as a bundle of one deflated entry, inflated as it is read (FMT-34). State, a patch or a theme takes
 * plug_doc_read_begin(), so a value from state is never read as one. */
plug_doc_reader_t *plug_view_read_begin(void);
bool               plug_doc_read(plug_doc_reader_t *r, const char *p, size_t n);
plug_doc_t        *plug_doc_read_end(plug_doc_reader_t *r, plug_doc_err_t *err);
void               plug_doc_free(plug_doc_t *doc);
/* The document's top-level "id" member into `buf`; false when it has none. */
bool               plug_doc_name(const plug_doc_t *doc, char *buf, size_t n);
/* How many bytes of text it was read from. */
size_t             plug_doc_bytes(const plug_doc_t *doc);

/* `text` as the inside of a JSON string, NUL-terminated, as much as `room` holds; how many bytes of it that was (lumilang_json_escape()). */
size_t plug_escape(char *out, size_t room, const char *text);

/* What is on the screen, a JSON object a line through `sink`: id, type, text, box, the verb a tap sends. False in an image built
 * without the tree dump. UI task. @req PLG-198 */
bool plug_screen_rows(plug_sink_fn sink, void *context);
void plug_set_screen_rows(bool (*rows)(plug_sink_fn sink, void *context));

/* A document a producer writes a piece at a time - printf's format through a
 * small stack buffer, straight into a reader - so its text never exists
 * whole. A comma just before a `]` or `}` is dropped, so a producer may end
 * every element with one. A piece longer than the stack buffer is formatted
 * through the heap for that one call. False once the document is refused;
 * plug_doc_write_end() says why. @req CAP-6 */
typedef struct plug_doc_writer plug_doc_writer_t;
plug_doc_writer_t *plug_doc_write_begin(void);
/* plug_doc_write_begin() for a view: its braces are expressions (plug_view_read_begin()); state, a patch or a theme takes the other. */
plug_doc_writer_t *plug_view_write_begin(void);
bool               plug_doc_writef(plug_doc_writer_t *w, const char *fmt, ...)
                   __attribute__((format(printf, 2, 3)));
bool               plug_doc_write(plug_doc_writer_t *w, const char *s);
/* Text from outside (a device's name, a store's title), between quotes the producer writes: it stays text. In a view the
 * rest of that string must hold no brace, since this text's braces are written as letters (FMT-29). @req SEC-30 */
bool               plug_doc_write_text(plug_doc_writer_t *writer, const char *text);
plug_doc_t        *plug_doc_write_end(plug_doc_writer_t *w, plug_doc_err_t *err);
/* view()'s ending for a written document: plug_view_parsed(), or NULL (and a
 * log line saying where it broke) when it was refused. */
const char        *plug_view_written(plug_doc_writer_t *w);
/* The same for a document read from somewhere else, fed through plug_doc_sink() with the reader as ctx. */
const char        *plug_view_read(plug_doc_reader_t *r);
bool               plug_doc_sink(void *reader, const char *p, size_t n);

/* `base` with `over`'s top-level members over it, as a new document: a key
 * in both takes `over`'s value, a new one is appended, a `null` removes the
 * key unless `keep_nulls` (two patches merged into one). NULL for either is
 * `{}`. Built within the same budgets and reserve as a read, freeing all it
 * took when refused; neither input is changed. @req CAP-6 */
plug_doc_t        *plug_doc_merge(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls,
                                  plug_doc_err_t *err);
/* `doc`'s top-level members as `name.member`, as a new document within the same budgets: a named state source's values.
 * NULL, saying why, when `doc` is no object or a name grows to 64 bytes; `doc` is not changed. @req PLG-151 */
plug_doc_t        *plug_doc_prefixed(const plug_doc_t *doc, const char *name, plug_doc_err_t *error);
/* Whether a render takes `doc` as its state: a larger parsed tree is refused whole. True for NULL. @req SEC-22 */
bool               plug_doc_state_fits(const plug_doc_t *doc);

/* plug_refresh() and plug_patch() with a parsed state: the core takes
 * `state` (NULL: none) and frees it, read or not. The render hook sees
 * `plug_state_doc` as its state_json and takes the document with
 * plug_state_take(). @req CAP-6 */
void plug_refresh_doc(plug_doc_t *state);
void plug_patch_doc(plug_doc_t *state);
extern const char plug_state_doc[];
plug_doc_t *plug_state_take(void);
/* The state being rendered, still the core's; NULL when none or taken. */
const plug_doc_t *plug_state_peek(void);
/* A document as compact JSON, through `sink` a piece at a time. */
bool plug_doc_json(const plug_doc_t *doc, plug_sink_fn sink, void *ctx);

/* view()'s answer for a parsed document: the core takes `doc` and frees it,
 * rendered or refused. */
extern const char plug_view_doc[];
const char *plug_view_parsed(plug_doc_t *doc);
/* The core's side: the document plug_view_parsed() was handed, now the
 * caller's; NULL if none. */
/* The tree plug_view_parsed() handed over, still there (NULL when none waits): plug_view_take() takes it. @req SEC-22 */
const plug_doc_t *plug_view_waiting(void);
plug_doc_t *plug_view_take(void);

/* What the core parses with, registered once at boot like plug_set_render(). */
typedef struct {
    plug_doc_reader_t *(*begin)(bool document);
    bool               (*feed)(plug_doc_reader_t *r, const char *p, size_t n);
    plug_doc_t        *(*end)(plug_doc_reader_t *r, plug_doc_err_t *err);
    void               (*free_doc)(plug_doc_t *doc);
    bool               (*name)(const plug_doc_t *doc, char *buf, size_t n);
    size_t             (*bytes)(const plug_doc_t *doc);
    plug_doc_t        *(*merge)(const plug_doc_t *base, const plug_doc_t *over, bool keep_nulls,
                                plug_doc_err_t *err);
    bool               (*json)(const plug_doc_t *doc, plug_sink_fn sink, void *ctx);
    bool               (*admit)(const plug_doc_t *msg);                  /* NULL: everything is applied */
    unsigned           (*stamp_emit)(const char *from, char *origin);    /* NULL: nothing is stamped */
    plug_doc_t        *(*prefixed)(const plug_doc_t *doc, const char *name, plug_doc_err_t *error);
    bool               (*state_fits)(const plug_doc_t *doc);
    size_t             (*escape)(char *output, size_t room, const char *text);   /* lumilang_json_escape() */
} plug_doc_ops_t;
/* PRO-7, the stamp rule for a document's `shared` keys. Whether a received state or patch is to be applied (false: it
 * names a shared key older than this panel holds; drop it); and the counter and origin an emit reporting `from`
 * carries, 0 when `from` is no shared key. */
bool     plug_doc_admit(const plug_doc_t *msg);
unsigned plug_stamp_emit(const char *from, char *origin);
void plug_set_doc_ops(const plug_doc_ops_t *ops);

/* The panel's theme as a server sets it (lumilang/SPEC.md section 5): `msg`,
 * taken, is {"seed","mode","colors"}, or NULL to put the panel's own back.
 * The glass redraws; `report` gets what was walked, refused or ignored, as
 * JSON of at most `n` bytes. False when this image draws no theme. @req UI-61 */
bool plug_theme(plug_doc_t *msg, char *report, size_t n);
typedef bool (*plug_theme_fn)(plug_doc_t *msg, char *report, size_t n);
void plug_set_theme(plug_theme_fn fn);


/* What the last render made of the active app's view: ESP_OK or the
 * renderer's refusal, with `*report` the renderer's counts as JSON members
 * (never NULL). The application sets it from its render function; an app
 * reads it after plug_refresh(). @req PLG-94 */
void plug_set_render_result(esp_err_t err, const char *report);
esp_err_t plug_render_result(const char **report);

/* Pictures a document names by link, fetched by a plugin (PLG-95). The
 * renderer answers through these and plug.c only passes the calls on; with
 * no renderer registered every one refuses. UI task, except
 * plug_image_begin() and plug_image_abandon(), which any task may call. */
typedef struct {
    uint32_t    slot;   /* the image node, the same while it lives */
    const char *src;    /* the link it names now; valid until the next call into the renderer */
    uint16_t    w, h;   /* its box */
} plug_image_want_t;
typedef struct {
    bool  (*want)(size_t i, plug_image_want_t *out);
    void *(*begin)(size_t bytes);
    void *(*lend)(uint32_t slot, size_t *bytes);
    bool  (*put)(uint32_t slot, void *image, size_t bytes);
    void  (*abandon)(void *image);
    void  (*unchanged)(uint32_t slot);
} plug_image_ops_t;
void plug_set_image_ops(const plug_image_ops_t *ops);
/* The `i`th slot on the glass; false past the last. */
bool  plug_image_want(size_t i, plug_image_want_t *out);
/* Room for one LVGL binary image of `bytes`, header first, or NULL when the
 * memory it would take is not there above the reserve. */
void *plug_image_begin(size_t bytes);
/* The frame `slot` shows, to fetch the next one into when begin() finds no
 * room for a second: written in place and drawn once put(). Given back by
 * put() or abandon(), never kept; `*bytes` is its size. UI task. */
void *plug_image_lend(uint32_t slot, size_t *bytes);
/* The image begin() gave, filled: drawn in `slot`, or refused. Owned by the
 * renderer either way. */
bool  plug_image_put(uint32_t slot, void *image, size_t bytes);
void  plug_image_abandon(void *image);
/* The link `slot` names now answered that its picture is still the one shown (HTTP 304): its age starts again. */
void  plug_image_unchanged(uint32_t slot);

/* Give the active app its tick, if it asked for one. Called by the application
 * from the UI loop; plugins do not call this. */
void plug_tick(void);

/* ---------------------------------------------------------------- lifecycle
 *
 * Which plugins in this image are running, and turning one off and on again
 * without reflashing the board. @req PLG-37
 *
 * This is not a sixth entry point and the contract above is unchanged. It is
 * the runtime deciding whether to make the five calls it already makes: a
 * stopped plugin is not opened, not ticked, not dispatched to, not offered as
 * home and not listed by a home screen, and a stopped app that held the glass
 * hands it back first, so no view is left on screen whose plugin has been torn
 * down.
 *
 * Three things it deliberately is not, each of which a verb could have been
 * written to imply.
 *
 * It is not installation. Under PLG-1 a set is resolved and linked at build
 * time, so nothing here can put code on a panel that the image did not already
 * carry. PLG-12 is the architecture where a plugin arrives without a build,
 * and it is a gap; until it is not, "install a plugin" means a different
 * composed set delivered down the update path this project already has.
 *
 * It is not removal, for the same reason from the other side. A stopped
 * plugin's code is still in flash and its footprint is unchanged; what changed
 * is whether the runtime calls it.
 *
 * It is not persistent, and that is the guard rather than an omission. Nothing
 * here writes to flash, so a reboot restores the composed set exactly as the
 * image defines it and no sequence of remote commands leaves a panel
 * permanently altered - which also means none of it can be spent against the
 * write budget PLG-36 governs, on a path an operator can drive in a loop.
 */

/* The largest set this runtime tracks lifecycle for. A fixed array rather than
 * an allocation, the same shape as PLUG_NAV_MAX and PLUG_JOB_QUEUE, and more
 * than twice the largest set anything in this tree composes. A plugin past the
 * end reads as running and refuses to be stopped: erring towards the image as
 * composed is the safe direction, and how many plugins a set has is a fact the
 * composer can see long before a panel does. */
#define PLUG_SET_MAX 32

typedef enum {
    PLUG_RUNNING,    /* init() answered ESP_OK and nothing has stopped it */
    PLUG_STOPPED,    /* stopped after it ran; plug_start() puts it back */
    PLUG_FAILED,     /* init() refused, so it never joined the running set */
} plug_state_t;

/* What the runtime is doing about this plugin, and that state as a word.
 *
 * One producer for the word, because a state read off a console and one read
 * off a broker have to be the same word - the same argument ctrl_health() is
 * built on. */
plug_state_t plug_state(const plug_entry_t *p);
const char  *plug_state_name(plug_state_t s);

/* Where this plugin came from, as one word. "image" for everything today: a
 * set is resolved by the composer and linked, so every entry in the table was
 * placed by a linker. It is asked rather than assumed so that the day a plugin
 * is something the panel fetched (PLG-12) the answer changes in one function
 * instead of in every caller that had hard-coded it.
 *
 * That day is here for one entry at a time: plug_mark_pushed() below is how
 * one becomes "pushed" rather than "image". @req PLG-41 */
const char *plug_origin(const plug_entry_t *p);

/* Record that this entry is now running bytes handed to it at runtime,
 * rather than the module the composer linked in - pushed over MQTT today,
 * whatever transport does it tomorrow; plug.c takes no transport-specific
 * argument, so it stays free of its first caller (panel_plug_mqtt.c). @req
 * PLG-41
 *
 * `digest` is truncated to its first 4 bytes (0 if NULL or digest_len 0),
 * formatted "%02x%02x%02x%02x" like panel_ota_mqtt.c's own digest print - a
 * display value, not compared for anything. Tracked like PLG-37's state: an
 * index into g_plug_set, no allocation, dropped on reboot. See
 * requirements/PLG-41.md for the full rationale. */
void plug_mark_pushed(const plug_entry_t *p, const uint8_t *digest,
                      size_t digest_len);

/* Format every currently-overridden entry into `buf` as "<id>:<digest>"
 * pairs joined by ';' (empty string if none), NUL-terminated within
 * buf_len; safe with buf_len 0. Read by ctrl_health() for the
 * `plug_override` field. @req PLG-41 */
void plug_override_summary(char *buf, size_t buf_len);

/* The entry carrying this id, of either kind, or NULL.
 *
 * By identity rather than by position, deliberately. An index into the
 * generated table is a fact about one build - it moves when a set gains a
 * plugin - so a vocabulary built on one would have to be replaced rather than
 * extended the day a plugin is loaded rather than linked. An id survives that.
 */
const plug_entry_t *plug_find(const char *id);
/* Whether plug_open(id) opens an app of this image, so nothing stored under `id` ever would. */
bool plug_is_built_in(const char *id);

/* The plugin whose view is on screen, or NULL. */
const plug_entry_t *plug_active(void);

/* Whether plug_stop() would refuse this one on the guard below. Asked by
 * anything that wants to report what is possible before attempting it, so the
 * guard is stated once and read from one place. */
bool plug_stoppable(const plug_entry_t *p);

/* Take a plugin out of the running set until the next boot.
 *
 * The screen first, then the plugin's own stop(), then its jobs - an app that
 * holds the glass gives it back to home through the same enter() an ordinary
 * app switch uses, so a plugin cannot be torn down two different ways. It is
 * purged from the back stack, because nothing may navigate into a view whose
 * plugin has stopped.
 *
 * ESP_ERR_NOT_ALLOWED for the set's home app. Home is the floor the runtime
 * falls back to: plug_back() ends there and plug_open() of an app this set
 * does not carry leaves you there, so a set whose home is stopped is a panel
 * with nowhere to be. It is refused structurally, from the same find_home()
 * every other path uses, rather than from any plugin's own claim about itself
 * - a plugin that could declare itself unstoppable is a flag that can be set
 * to the flattering value by whoever would rather carry it, which is the
 * failure plugin/plugin.schema.json refuses `untrusted` for.
 *
 * ESP_ERR_INVALID_STATE if it is not running; ESP_ERR_INVALID_ARG for NULL. */
esp_err_t plug_stop(const plug_entry_t *p);

/* Put one back. init() runs again, on the UI task, with this plugin current -
 * the same call plug_start_all() makes at boot, so a plugin cannot tell being
 * started late from being started early. Whatever init() answers becomes the
 * plugin's state, so one that refuses twice reads as failed twice rather than
 * as running.
 *
 * ESP_ERR_INVALID_STATE if it is already running. */
esp_err_t plug_start(const plug_entry_t *p);

/* -------------------------------------------------------------- concurrency
 *
 * Work that may block, wakeups, and handing a result back. @req PLG-31
 *
 * A plugin never blocks the UI thread and never creates a task. That is a
 * design rule rather than a guideline, and these six calls are what makes it
 * a rule somebody can follow: everything the five task-owning plugins used to
 * hand-roll - a worker, a way to be woken early, a lock around a snapshot, and
 * a dirty flag tick() reads - is here, once, owned by the runtime.
 *
 * The reasoning the manifests used to carry ("there is no capability for the
 * scheduler and there should not be") was right about the first half and wrong
 * about the conclusion. A plugin must not block the UI thread; it does not
 * follow that each plugin should own a scheduler-shaped piece of the operating
 * system. The runtime already owns the screen, the navigation stack, the
 * capability table and the app lifecycle. Concurrency belongs in the same
 * place, and once it is there a `freertos` header leaves every plugin's `uses` list -
 * which is what plugin/test/test_boundaries.py can then hold them to.
 *
 * Whose call is this? The runtime knows which plugin it is inside: init(),
 * view(), event(), stop() and tick() all run on the UI task with exactly one
 * plugin current, and a job runs with the plugin that submitted it current.
 * So none of these take an id, and a plugin cannot name another one.
 */

/* Work that may block. The runtime owns the worker; the plugin owns the work.
 *
 * Straight-line blocking code stays straight-line blocking code inside `fn`:
 * that is the point. A four-second HTTP timeout, a TLS handshake and three
 * rounds of SSDP are written the way they read, and no plugin is rewritten
 * into a callback state machine.
 *
 * Refused - returning false, changing nothing - if this plugin already has a
 * job in flight. That is what bounds the pool, and it is what makes "one
 * plugin cannot starve another" a checkable claim rather than an intention.
 * `arg` is passed through untouched and is not copied, so it must outlive the
 * job; a small value cast to void* is the usual answer.
 *
 * A job runs to completion. stop() does not kill it - killing a task inside a
 * TLS handshake is how a socket is leaked - it marks it cancelled, and the
 * runtime then drops its result rather than delivering it into an app that has
 * left the screen. That is the bug class the s_run/s_alive pairs existed for.
 *
 * Called on the UI task, from init(), view(), event(), stop() or tick(). */
typedef void (*plug_work_fn)(void *arg);
bool plug_submit(plug_work_fn fn, void *arg);
/* The firmware's own job (the update check) on the same worker, in a slot past the plugins'. @req DEV-54 */
bool plug_submit_firmware(plug_work_fn work, void *context);

/* A task whose stack up/input reports as `stk.<label>: [used, size]`; at most PLUG_STACK_WATCHES, a label kept as given
 * (a literal). Unwatch before the task ends: the handle is read until then. @req DEV-54 */
#define PLUG_STACK_WATCHES 8
void plug_stack_watch(const char *label, void *task, uint32_t size);
void plug_stack_unwatch(void *task);
/* The calling task, watched under `label`; its handle, for plug_stack_unwatch(). */
void *plug_stack_watch_self(const char *label, uint32_t size);
/* `"stk":{...}` into out, or false when it does not fit (nothing watched writes `"stk":{}`). */
bool plug_stack_json(char *out, size_t size);

/* Whether this plugin has a job queued or running. The answer plug_submit()
 * would give, without submitting anything. */
bool plug_working(void);

/* Wakeups, delivered as tick() on the UI thread. No sleeping, no semaphores,
 * nothing to give: `plug_every(2000)` is the whole of a poll loop.
 *
 * Arming a wakeup changes *when* tick() is delivered to this plugin, and
 * nothing else. A plugin that arms nothing is ticked once per LVGL pass,
 * exactly as before. A plugin that arms one is ticked when
 *
 *   - the wakeup is due, or
 *   - a job it submitted has published a result it has not taken yet.
 *
 * Those two are worth being able to tell apart and cost no third call to do
 * it: on a wakeup plug_take() answers NULL, and on a published result it does
 * not. A poll loop is then "take a result, or submit the next poll", which is
 * the whole of what a worker's while() loop was doing.
 *
 * A published result is delivered promptly rather than at the next period, so
 * a two-second poll does not become a two-second delay on the screen. Armed
 * wakeups are dropped when the plugin's view is replaced; a plugin arms its
 * own on the first tick after it is opened. */
void plug_every(uint32_t ms);   /* periodic; 0 stops it and restores per-pass */
void plug_after(uint32_t ms);   /* one-shot */

/* Handing a result back across the boundary. The runtime owns the handoff, so
 * no plugin needs a lock and no plugin invents a dirty flag.
 *
 * plug_publish() copies `n` bytes and is called from a job. It answers false
 * when the result was dropped - the plugin was stopped while the job ran -
 * which is also a job's only way to learn that nobody is waiting for it.
 *
 * plug_take() is called from tick(), on the UI task, and answers NULL when
 * nothing new has been published since the last take. The pointer is the
 * runtime's, is valid until the next call into this plugin, and a job may not
 * write through it: copy what you need out of it, the way view()'s document is
 * handed over. Publishing twice before a take keeps the later one; a snapshot
 * is a snapshot, not a queue. */
bool        plug_publish(const void *state, size_t n);
const void *plug_take(size_t *n);
