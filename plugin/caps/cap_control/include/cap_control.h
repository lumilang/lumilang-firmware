#pragma once
/*
 * The control channel, as something a plugin may answer.
 *
 * The core's four entry points are what the core calls on a plugin. This is
 * the other direction: a plugin calls out to a capability it declared, which
 * is the ordinary way a plugin reaches machinery, and registration happens in
 * its `init()`. Nothing about answering a control verb needs a fifth entry
 * point - a conclusion this project reached the long way round, having first
 * built the network verbs into the core because the contract looked closed.
 *
 * The core asks this registry after its own verbs and before answering
 * "unknown command". An image without this capability does not link it, and
 * the core's weak default answers false, so the channel is exactly as small as
 * the set that was composed.
 */
/* @req PLG-13 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* Answers one line, or returns false to say it is not one of ours. */
typedef bool (*cap_control_fn)(const char *line);

/* Claim a verb prefix. Called from a plugin's init(). The prefix is matched
 * against the start of the line, so "NET" claims NET and NETSTAT alike -
 * plugins are composed by someone who can see both manifests, so a collision
 * is a composition mistake and is reported at registration rather than
 * silently letting the first registrant win. */
bool cap_control_register(const char *prefix, cap_control_fn fn);

/* Offer a line to whoever claimed it. The core calls this; plugins do not. */
bool cap_control_dispatch(const char *line);

/* ------------------------------------------------------ another way in
 *
 * Everything above is a plugin answering a line the core read off the console
 * UART. These two are a plugin *supplying* the line, which is what a transport
 * plugin does: it owns the wire, and the channel it carries is still the
 * core's.
 *
 * The pair is what makes it work without a second protocol. A verb's answer is
 * a printf, in the core and in every plugin that has ever claimed a verb, and
 * none of them will be rewritten to return a string. So the transport says
 * "replies from this task are mine" once, then feeds lines, and the same code
 * that answers a console answers a broker without knowing it did.
 * @req DEV-11
 */

/* Hand one line to the channel's parser, as if it had arrived on the console.
 * Answers nothing: the replies come back through the sink below, because a
 * verb may print several lines - or a hundred, streaming - and a return value
 * could only carry the first. */
void cap_control_feed(const char *line);

/* One line the device said, and whatever the sink was registered with. */
typedef void (*cap_control_reply_fn)(const char *line, void *ctx);

/* Send this task's replies to `fn` as well as to the console, which keeps
 * everything (NET-3); other tasks' output reaches only the console. The same
 * fn and ctx again (a restarted transport) reuse the sink.
 *
 * `fn` runs inside the printf, on this task, until cap_control_replies_release():
 * bind only where this task already holds every lock fn takes, and release
 * before it prints anywhere else. False if no sink: fatal to the transport.
 *
 * `ctx` outlives the release: give_back() on another task may still call `fn`. */
bool cap_control_replies_to(cap_control_reply_fn fn, void *ctx);

/* The sink the calling task prints towards (bound or borrowed), or NULL.
 *
 * A verb that defers its work to another task (TREE, SCROLLTO and LUMILANG all
 * hand themselves to the LVGL task) takes this on the task the line arrived
 * on and lends it to the task that answers, below. A real stream: written to
 * directly, its lines queue like any other. */
FILE *cap_control_sink(void);

/* Lend `sink` to the calling task until it gives it back: what it prints in
 * between is the sink's too, queued until give-back or a flush. False,
 * and nothing lent, for a NULL or unknown sink or no memory. Borrows nest. */
bool cap_control_replies_borrow(FILE *sink);
void cap_control_replies_give_back(void);   /* and hands the queued lines over, on this task */

/* This task's output stops reaching its sink until cap_control_replies_to() again. */
void cap_control_replies_release(void);

/* Hand the lines queued in `sink` to its fn, on the calling task, in order,
 * until the sink is held; a queue over its bound is reported as an @@ERR line,
 * never silently. Call with no stdio lock held. */
void cap_control_replies_flush(FILE *sink);

/* A transport that cannot take more yet holds its sink, fn included: the bound
 * task's lines queue too, in order, until it lets go and flushes. */
void cap_control_replies_hold(FILE *sink, bool hold);

/* ------------------------------------------------ what the device has left
 *
 * One line of JSON: uptime and reset reason, the heap with its monotonic
 * low-water mark and its largest free block, and the LVGL pool - which is a
 * different arena and leaks differently. True if it fitted; 256 bytes is
 * comfortable.
 *
 * Here rather than in a plugin because the numbers are the core's. A transport
 * that wants to publish them on a timer asks for them; it does not learn what
 * a heap is. The `HEALTH` verb prints the same string from the same function,
 * so a value read off a broker and one read off the console cannot disagree.
 * @req DEV-12 */
bool cap_control_health(char *out, size_t n);

/* cap_control_health() for the transport's periodic up/health (1.20): its `cpu` covers the time since the previous call
 * of this, apart from HEALTH and the console's health log. @req DEV-56 */
bool cap_control_health_published(char *out, size_t size);

/* Calls `watcher` on the UI task whenever the display goes active, dim or off, the backlight level moves, or an up/env reading
 * sent on change moves, so a transport can publish at once; one watcher, NULL stops it (do so in stop()). Nothing on an image
 * with no panel. @req DEV-18 @req DEV-47 @req DEV-68 */
void cap_control_watch_present(void (*watcher)(void));

/* How far the glass trails a drag, and how evenly the finger is sampled: one
 * line of JSON, recomputed by the panel every 30 s; 320 bytes always fit.
 * False on an image with no panel. Windows rather than watermarks, so not on
 * the health line, whose fields only grow. The keys are in ctrl_channel.c.
 * @req UI-90 */
bool cap_control_input(char *out, size_t n);

/* up/env: every reading of the panel's list (panel/components/reading), {"temp_c":21.50,"moved":false,...}, `{}` once the last is
 * gone; false before the first, and on an image with no panel. 256 bytes fit. @req DEV-32 @req DEV-67 @req PLG-184 */
bool cap_control_env(char *out, size_t n);

/* The backlight level a person chose, 1-100, or -1 where the board cannot dim (1.16). `backlight_set` asks for one from any
 * task and the UI task applies it; false for a level outside 1-100 and on a board that cannot dim. @req DEV-47 */
int  cap_control_backlight(void);
bool cap_control_backlight_set(int level);

/* The owner's word that the running image works (1.21): ends its probation. `reply` gets "confirmed <version>" or
 * "already confirmed"; false on an image with no core to ask. A transport calls it only from a topic the broker's ACL
 * keeps to the owner's account, never from the shared control channel. @req OTA-20 */
bool cap_control_confirm(char *reply, size_t size);

/* A server's offer of the signed update manifest at http(s) `url`: NULL once a check of it started, else why not.
 * `progress` hears each step, "checking" to "installed - restarting" or why it stopped, on the OTA task. Any other word
 * says the server manages the panel, which then asks no store; an empty one that it no longer does. @req OTA-24 */
const char *cap_control_update(const char *url, void (*progress)(int percent, const char *state));

/* {"w","h","dpi","shape","touch","color"}; UI task only, reads LVGL. @req DEV-18 */
bool cap_control_display(char *out, size_t n);

/* The board id the probe stored; false on the compiled-in fallback. @req DEV-18 */
bool cap_control_board(char *out, size_t n);

/* What the panel is made of, for the retained up/device (panel/main/
 * device_info.h); UI task only. False when it does not fit or there is no
 * panel; device_info.h's DEVICE_INFO_MAX always fits. @req DEV-28 */
bool cap_control_device(char *out, size_t n);

/* The image's LumiLang features as a JSON array (tools/lumilangcaps.py), with `i2c`/`uart` where the board lends one
 * (HW-58); NULL: none known. @req DEV-18 */
#if PANEL_PYTHON
#define CAP_CONTROL_CAPS_MAX 467   /* and `python`, `python-net`, `bundle` (PLG-102, PLG-124, PLG-126), only in an image that carries it */
#else
#define CAP_CONTROL_CAPS_MAX 445   /* PLG-126: bundle; @req HW-183 @req HW-186: setup_bsense, setup_chg; DEV-69: setup_light; DEV-70: setup_colink; HW-191: setup_tswap_xy, setup_tmirror_x, setup_tmirror_y; UI-134: fill_ramp, fill_pattern; UI-137: shadow; FMT-29: inline_values; FMT-34: doc_bundle */
#endif
const char *cap_control_caps(void);

/* The board's fingerprint record v2 (probe/FINGERPRINT.md §1), at most 1536 bytes, or NULL
 * until the panel collected it a few seconds after boot. @req HW-37 */
const char *cap_control_fingerprint(void);

/* Put a line on the panel's console strip. The strip belongs to the core -
 * an app that could replace it could remove it, and NET-3 exists to stop
 * that - so this is a plugin's way to write to it, not to own it. */
void cap_control_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* True when a control line only reads the panel or only shows on its glass (the core's verb list), so a transport
 * notes it nowhere; false
 * without the core, so every line is still noted. @req NET-3 */
bool cap_control_reads_only(const char *line);

/* ------------------------------------------- where the way in has got to
 *
 * A transport's own link state, as one line a person reads in the settings
 * sheet. Recorded, not painted.
 *
 * Deliberately not cap_control_note(). That strip sits on LVGL's top layer
 * over whatever app is showing, and NET-3 puts it there for what is being
 * done to a network *through* this panel - an operator connected, a scan
 * running - so that being worked through cannot be covert. A transport
 * dialling, retrying and redialling a broker is not that. It says nothing
 * about who is using the device, and on a board that cannot reach its broker
 * it is a permanent four-line panel over the app repeating so. What the
 * transport is *carrying* still belongs on the strip; where its link has got
 * to belongs where a person goes to look. @req NET-3
 *
 * Last writer wins, because a link has one state and this is the latest thing
 * known about it rather than a history - the strip is the thing with a ring
 * in it. The words are the transport's own: it is the half that knows whether
 * "retrying (3/5)" or "no broker configured" is the true thing to say, and
 * the sheet supplies only the label. */
void cap_control_link_set(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* What the last cap_control_link_set() said, or NULL if nothing ever called
 * it. NULL and not "" so the sheet can tell "no transport in this image" from
 * "a transport with nothing to say" and show no row at all for the first,
 * rather than a row with a blank beside it. The string is this capability's
 * and stays valid until the next set. */
const char *cap_control_link_get(void);

/* `in`, reduced to printable ASCII minus the two bytes that end a JSON
 * string ('"', '\\') - the same rule cap_control_link_set() applies to a
 * transport's own line before it reaches the settings sheet, exposed here
 * because a plugin that splices a foreign string (a paired device's own
 * name, say) into its own hand-built JSON/LumiLang document with a bare "%s"
 * needs the identical reduction and this capability is already how it
 * reaches shared control-channel machinery. `out` and `in` may be the same
 * buffer - each byte is only ever read once, at the index it is written. */
void cap_control_json_safe(char *out, size_t n, const char *in);

/* ------------------------------------------------------- a lock to borrow
 *
 * A short critical section around the handful of stores or reads one task
 * cannot let another tear - PLG-31's "a lock ... owned once by the runtime
 * instead of five times by the plugins", for the one shape its own job
 * primitives do not reach. plug_publish()/plug_take() resolve against
 * whichever plugin the runtime's own dispatch has current (init/view/event/
 * stop/tick, or a submitted job); a verb's handler runs on whichever task fed
 * the line, which is none of those, the same reason post()/plug_submit() are
 * unsafe to call from one (cap_control_replies_to() above). A plugin may not
 * reach freertos/ directly to build this itself (PLG-31,
 * test_boundaries.py), so it is exposed here instead of five plugins each
 * hand-rolling a lock around a mailbox only this shape needs.
 *
 * One mutex shared by every caller, not one per plugin: what it protects is a
 * few word-sized stores, held for a handful of instructions, so a plugin
 * queued briefly behind an unrelated one costs nothing worth a table keyed by
 * caller. Nest nothing inside it that can block - it disables interrupts on
 * the core it runs on, the same as ESP-IDF's own portENTER_CRITICAL this
 * wraps. */
void cap_control_critical_enter(void);
void cap_control_critical_exit(void);

/* ------------------------------------------------------ a panel that sleeps
 *
 * A battery panel wakes, reaches the broker, takes what is retained and sleeps again (PWR-2). The transport says how
 * far the wake has got and hands the core a way to say goodbye; the core says whether it will sleep at all, and
 * stores the power settings the broker retains. An image whose core does not sleep answers false and ignores the rest.
 * @req PWR-2 */
typedef enum {
    CAP_CONTROL_LINK_UP,           /* a session was made */
    CAP_CONTROL_LINK_SUBSCRIBED,   /* every subscription of this session was answered */
    CAP_CONTROL_LINK_MESSAGE,      /* a message arrived, a retained one among them */
} cap_control_link_event_t;
void cap_control_link_event(cap_control_link_event_t event);

/* Whether the panel will go to deep sleep, and whether this boot is a wake from one. A sleeper keeps its session across
 * sleeps instead of starting a clean one, and a resumed wake leaves what the broker retains from the last wake alone. */
typedef enum { CAP_CONTROL_SLEEP_NONE, CAP_CONTROL_SLEEP_FIRST, CAP_CONTROL_SLEEP_RESUMED } cap_control_sleep_t;
cap_control_sleep_t cap_control_sleep_kind(void);

/* The retained `dn/config/power` text, `length` bytes: parsed, admitted by its stamps and stored. False when refused. */
bool cap_control_power_config(const char *json, size_t length);

/* Before the core sleeps it hands `power_json` to the function the transport set: publish it and the retained
 * `sleeping` status, wait for the broker to take them (a second or two at most), disconnect cleanly. The core calls
 * cap_control_goodbye(); false when no transport set one. */
typedef void (*cap_control_goodbye_function)(const char *power_json, size_t length);
void cap_control_goodbye_set(cap_control_goodbye_function function);
bool cap_control_goodbye(const char *power_json, size_t length);

/* While the panel stays awake the core hands a due `up/power` report to the function the transport set (1.17): publish
 * it retained at QoS 1 and say whether it went. False when no transport set one or it did not go. @req PWR-8 */
typedef bool (*cap_control_power_reporter)(const char *power_json, size_t length);
void cap_control_power_report_set(cap_control_power_reporter function);
bool cap_control_power_report(const char *power_json, size_t length);

/* The relays and the RGB LED the setup line's `out=` declares (1.15). `outputs`: the retained `up/out` document, false
 * when none is declared or it did not fit (CAP_CONTROL_OUTPUTS_MAX always fits). `watch_outputs`: `watcher` runs on whichever
 * task moved an output, after its pin changed; one watcher, NULL stops it. `output_command`: `json` for the output
 * `name`, `retained` as the broker flagged it; false when nothing was accepted. Never a control verb. @req DEV-42 */
#define CAP_CONTROL_OUTPUTS_MAX 640
bool cap_control_outputs(char *out, size_t size);
void cap_control_watch_outputs(void (*watcher)(void));
bool cap_control_output_command(const char *name, const char *json, bool retained);

/* What the glass is built from, as FNV-1a 64 of the retained `dn/lumilang/doc` and `dn/lumilang/state` bytes (1.14). A timer
 * wake that finds the same two in the retained `dn/lumilang/rev` has nothing to fetch: the plugin that reads them says so
 * and the core draws nothing this wake. Answers false (no hashes, or any other wake) where the plugin must fetch. */
bool cap_control_rev_known(uint64_t *document, uint64_t *state);
/* The revision `r` and the hashes of the document and state this wake took; kept when the wake ends well. */
void cap_control_rev_note(uint32_t revision, uint64_t document, uint64_t state);
/* The hashes matched: the glass is current. */
void cap_control_rev_skip(void);

/* Whether the last press, on the glass or on a key, was made by hand from beginning to end, and how long ago it began (1.22): false after
 * one a control verb put there, and in an image whose set did not ask for the difference (PANEL_HAND_PRESS). UI task. @req SEC-29 */
bool cap_control_hand_press(uint32_t *age_ms);

/* An AI agent's line (1.22), which reads and touches its own screen alone: "@@ERR no_screen" while anything else is in front, "@@ERR
 * unknown command" for a verb no agent has. It starts no recovery (DEV-41). Refused in an image without PANEL_HAND_PRESS. @req SEC-29 */
void cap_control_feed_guest(const char *line);
/* The app in front shows an agent's screen, or no longer: `true` on the UI task, `false` from any. */
void cap_control_guest_screen(bool up);
/* What a guest started and what it did to the panel ends here: its strokes, the plugins it started, the log level it set. Any task. */
typedef enum { CAP_CONTROL_GUEST_INPUT = 1, CAP_CONTROL_GUEST_PLUGINS = 2, CAP_CONTROL_GUEST_LOG = 4 } cap_control_guest_t;
void cap_control_guest_end(unsigned started);
