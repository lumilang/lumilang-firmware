/*
 * The native half of samsung-tv's channel: the import table, the credential,
 * and the loop that drives a suspended module back in.
 *
 * There is no websocket in this file and no pairing policy. What is here is
 * the translation between plug_api_t and the module's exports, the two verbs
 * the module imports that are this plugin's own rather than a capability's,
 * and the four-call cycle PLG-64 asks a host to run: read the module's unwind
 * descriptor once at open; let the verb suspend; when its answer lands,
 * asyncify_start_rewind; call the export again.
 *
 * The six `websocket` entries come from the capability itself (cap_ws_wasm.h),
 * and two of them carry CAP_WASM_BLOCKS. This is the first plugin in the tree
 * whose module suspends on a real capability verb rather than on a probe's
 * stand-in, and the whole of what that cost this file is drive() below.
 *
 * An import does not run on the thread that called into the module: cap_wasm
 * marshals every call onto one worker while the calling task waits in a
 * semaphore. So h_note() records the line and tick() puts it on the control
 * channel, the same arrangement clock_face_wasm.c uses for plug_refresh.
 */
/* @req PLG-64 */
/* @req PLG-62 */
/* @req PLG-52 */
/* @req PLG-72 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cap_control.h"
#include "cap_https_wasm.h"
#include "cap_keep_wasm.h"
#include "cap_wasm.h"
#include "cap_ws_wasm.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "plug.h"
#include "samsung_proto.h"

static const char *TAG = "samsung.wasm";

/* Built from chan.c by wasi-sdk and rewritten by wasm-opt; see CMakeLists.txt. */
extern const uint8_t chan_wasm_start[] asm("_binary_chan_wasm_start");
extern const uint8_t chan_wasm_end[]   asm("_binary_chan_wasm_end");

/* The interpreter's own stack in native RAM, not the module's stack inside its
 * linear memory. It holds WAMR's operand stack as well as its frames, so what
 * sizes it is the deepest instrumented call chain and the widest expression
 * in it, not the number of C locals.
 *
 * 2048 covered tv_channel -> chan_hello -> an import. It does NOT cover
 * tv_volume -> soap() -> cap_https_post: soap() is a frame deeper again and
 * builds its SOAP envelope as one long chain of `w += put_str(...)`, every
 * term of which is live on the operand stack at once, with asyncify's own
 * dispatch spilling at each instrumented level on top.
 *
 * At 2048 that overflowed, and the failure is worth naming because nothing
 * below QEMU could see it: the host tier's cap_wasm fake executes no module
 * at all, and the conformance suite's exports check never drives tv_volume
 * with a live `https` bridge behind it. What the panel showed was
 * `cap.wasm: tv_volume trapped: Exception: wasm operand stack overflow`,
 * the module finished, and a screen saying the channel was unavailable.
 *
 * 4096 is measured rather than doubled-and-hoped: with it, tv_volume's two
 * SOAP posts and tv_apps's nine GETs both complete under QEMU. The cost is
 * 2048 more bytes of internal DRAM, held only while this plugin owns the
 * screen (cap_wasm_open to cap_wasm_close), not for the life of the image. */
#define MODULE_STACK 4096
#define MODULE_HEAP  0

/* chan.c hard-codes tv_hello_t's three values: it cannot include the header
 * that defines them. If the enum is ever reordered the module reads a hello
 * as noise for ever and nothing fails; this fails the build instead. */
_Static_assert(TV_HELLO_NOISE == 0 && TV_HELLO_CONNECT == 1 &&
               TV_HELLO_UNAUTHORIZED == 2,
               "chan.c's HELLO_* wire values are tv_hello_t's");

static cap_wasm_app_t *s_app;
static bool     s_broken;
static bool     s_armed;
static uint32_t s_unwind;

/* One command at a time, which is what one connection allows. The three added
 * with `https` are jobs in exactly the same sense - each is one export that
 * suspends one or more times before it settles - so they queue through the
 * same single slot rather than getting a lane of their own. */
typedef enum {
    JOB_NONE, JOB_CHANNEL, JOB_KEY, JOB_APPS, JOB_VOLUME, JOB_LAUNCH
} job_t;
static volatile job_t s_want;
static char s_ip[48];
static char s_key[48];
/* Which APPS slot a queued launch names. Written under cap_control's critical
 * section beside s_want, for the reason s_ip and s_key already are. */
static volatile int s_slot;

/* How many slots the module's catalogue has, read from it at open
 * (tv_apps_count) rather than spelled again here - chan.c's APPS table is the
 * one place its length is decided. Zero until the module has been opened
 * once, which is what makes TVW LAUNCH refuse before there is anything to
 * launch into. */
static int s_n_apps;

/* What is in flight inside the module. Whether a verb is suspended is the
 * suspended bridge's own flag, not a second copy kept here - see waiting()
 * below for why there are now two bridges to ask and still only ever one
 * answer. */
static job_t    s_running;
static int      s_suspensions;
static int      s_alive_ok, s_alive_tries;
static int      s_peak;
static int64_t  s_started_us, s_in_module_us;

/* The credential, in RAM for the length of this session. tv_pairing_apply()
 * still runs here rather than in the module: it is samsung_proto.c's policy
 * of what a hello outcome MEANS, and the module cannot even see the freshly
 * issued token (h_hello parses it with json-stream, on this side). What changed
 * with cap_keep_wasm.h is what happens to s_cred.token afterwards - it is
 * synced into the module (tv_token_set) and persisted through `keep` by the
 * module itself (tv_keep_persist), not read or written here directly. */
static tv_pairing_t s_cred;

/* Which channel this set has answered on, samsung_tv.c's chan_t as chan.c
 * spells it: 0 never asked, 1 TLS, 2 plain. It is what makes the downgrade
 * sticky - a set that has answered on :8002 is never tried on :8001 again. */
static int s_chan;

/* chan.c's note buffer is 96, so a line arriving from the module is at most
 * 95 characters; cap_control_json_safe() may double one escaping it and
 * truncates to whatever room it is given. */
static char s_note[128];
static bool s_want_note;

/* Two documents share this buffer - never both at once, so it is sized to
 * the larger. DOC_FMT is 402 characters with its five %s empty. The status
 * call adds "tvwasm_status" once and "tvwasm" twice (25) plus its longest
 * state word ("Channel unavailable", 19) and a note that is either a fixed
 * sentence (74 at most) or a settled job's s_note, escaped through
 * assemble()'s 128-byte `safe[]` (127 plus the terminator) - 402 + 25 + 19
 * + 127 = 573. The busy call adds "tvwasm_busy" three times (33) plus its
 * state (20, "Connecting to the TV") and its note, always the same escaped
 * s_note, for 402 + 33 + 20 + 127 = 582, the taller of the two. 640 leaves
 * headroom above that true ceiling without being a guess: a document
 * snprintf truncated is not a shorter screen, it is a parse error. */
static char s_view[640];

/* ------------------------------------------------------------ the imports */

/* samsung_proto.c's tv_parse_hello, on this side of the boundary because it
 * reads JSON with json-stream and a -nostdlib module has no libc for it to
 * build against. The issued token is kept here for the same reason the parse is. */
static char s_issued[TV_TOKEN_LEN];

static int32_t h_hello(const char *msg)
{
    return (int32_t) tv_parse_hello(msg ? msg : "", s_issued, sizeof s_issued);
}

static void h_note(const char *line)
{
    snprintf(s_note, sizeof s_note, "%s", line ? line : "");
    s_want_note = true;
}

/* The whole of this module's reach: `websocket`, five of `keep`'s six
 * entries, all four of `https`, and this plugin's own two. Not
 * CAP_KEEP_WASM_HOSTS whole - chan.c never imports cap_keep_erase (nothing in
 * this slice ever decides a credential should be forgotten), and wasmcheck.py
 * refuses a table that grants an entry the module does not import: the table
 * is the permission model, so an unused grant is reach nobody meant to renew.
 * `https` IS taken whole, because the module imports all four: get and post
 * for the catalogue, the volume and a launch, body for each of their
 * replies, and why for the reason a probe that reached nothing puts on the
 * panel. Seventeen entries, which #572 made an ordinary number rather than
 * one over a ceiling. */
static const cap_wasm_host_t HOSTS[] = {
    { "tv_hello", CAP_WASM_HOST_SI, (void *) h_hello },
    { "tv_note",  CAP_WASM_HOST_S,  (void *) h_note  },
    CAP_WS_WASM_HOSTS,
    { "cap_keep_select",        CAP_WASM_HOST_SI,
      (void *) cap_keep_wasm_select },
    { "cap_keep_select_secret", CAP_WASM_HOST_SI,
      (void *) cap_keep_wasm_select_secret },
    { "cap_keep_read",          CAP_WASM_HOST_BUF,
      (void *) cap_keep_wasm_read },
    { "cap_keep_set",           CAP_WASM_HOST_SI,
      (void *) cap_keep_wasm_set },
    { "cap_keep_set_secret",    CAP_WASM_HOST_SI,
      (void *) cap_keep_wasm_set_secret },
    CAP_HTTPS_WASM_HOSTS,
};

/* ------------------------------------------------------------- the screen
 *
 * Two documents, not one status line: `draw_status()` for whenever nothing
 * is running - idle, a settled result, or the channel gone for good - and
 * `draw_busy()` for whenever a job is in flight and the TV may be waiting on
 * a person rather than on this panel. The old single template said the same
 * thing whichever it was ("module stopped" and "allow this panel on the TV
 * screen" read identically, one centred label each), which is the actual gap
 * PLG-64 left for this PR to close - not a missing button, since neither
 * screen has anything to wire up yet (samsung_tv_wasm.c's own provenance
 * note: no wol/ssdp/https caps reach this module). "hosted under WAMR" is
 * gone too - true, and of no use to whoever is looking at the panel.
 */

/* One template for both documents: the document id and the widget-id prefix
 * are as much a parameter as the state word and the note, so a status
 * document and a busy document are two callers rather than two near-
 * identical strings to keep in step. */
#define DOC_FMT \
    "{\"lumilang\":1,\"id\":\"%s\"," \
    "\"classes\":{\"state\":{\"font\":\"title\",\"color\":\"fg\"}," \
    "\"note\":{\"font\":\"label\",\"color\":\"muted\"}}," \
    "\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\"," \
    "\"padding\":\"4mm\",\"gap\":\"3mm\"," \
    "\"justify\":\"center\",\"align\":\"center\"," \
    "\"children\":[" \
    "{\"type\":\"label\",\"id\":\"%s_state\",\"class\":\"state\"," \
    "\"text\":\"%s\"}," \
    "{\"type\":\"label\",\"id\":\"%s_note\",\"class\":\"note\"," \
    "\"width\":\"fill\",\"max-lines\":3,\"text-align\":\"center\"," \
    "\"text\":\"%s\"}]}}"

/* `note` is a C literal this file wrote in most call sites and s_note - a
 * line chan.c built out of its own literal fragments and a digit count (see
 * chan_hello()), never TV-supplied text - in the rest. Escaped either way,
 * the same defensive habit the single-template draw() this replaces already
 * had: a fixed string escapes harmlessly, and the day chan.c's note stops
 * being all-literal this does not have to be found first. */
static void assemble(const char *doc_id, const char *prefix,
                     const char *state, const char *note)
{
    char safe[128];
    cap_control_json_safe(safe, sizeof safe, note);
    snprintf(s_view, sizeof s_view, DOC_FMT, doc_id, prefix, state, prefix,
             safe);
}

static void draw_status(const char *state, const char *note)
{
    assemble("tvwasm_status", "tvwasm", state, note);
}

static void draw_busy(const char *state, const char *note)
{
    assemble("tvwasm_busy", "tvwasm_busy", state, note);
}

static const char *busy_state(job_t job)
{
    switch (job) {
    case JOB_KEY:    return "Sending a key";
    case JOB_APPS:   return "Reading the apps";
    case JOB_VOLUME: return "Reading the volume";
    case JOB_LAUNCH: return "Starting the app";
    default:         return "Connecting to the TV";
    }
}

/* The line that goes under busy_state() before the job has produced one of
 * its own. A catalogue probe is the one worth naming a duration for: it is
 * nine requests where every other job is one or two, so a panel that said
 * only "Reading the apps" would look stalled for the whole of it. */
static const char *busy_note(job_t job)
{
    switch (job) {
    case JOB_KEY:    return "Sending...";
    case JOB_APPS:   return "Asking the TV about each app in turn...";
    case JOB_VOLUME: return "Asking the TV what it is set to...";
    case JOB_LAUNCH: return "Asking the TV to open it...";
    default:         return "Opening the channel...";
    }
}

/* ------------------------------------------------------------- the module */

/* Exactly one verb can be suspended at a time - cap_wasm allows one call in
 * flight per app - so "which bridge is waiting" has one answer and these three
 * ask the bridges rather than keeping a second copy of it that could disagree.
 * `websocket` is asked first only because it has to be asked first somewhere;
 * neither order changes the answer while the invariant above holds. */
static bool waiting(void)
{
    return cap_ws_wasm_waiting() || cap_https_wasm_waiting();
}

static bool answered(void)
{
    return cap_ws_wasm_waiting() ? cap_ws_wasm_answered()
                                 : cap_https_wasm_answered();
}

static void resume(void)
{
    if (cap_ws_wasm_waiting()) {
        cap_ws_wasm_resume();
    } else {
        cap_https_wasm_resume();
    }
}

/* One place decides this plugin is finished, because a trap has to be handled
 * identically wherever it is noticed: cap_wasm's own fault() has already
 * released the job and the connection by the time the trapping call returns,
 * so this drops the dangling pointers (both bridges'), gives the instance
 * back, and stops. Closing a faulted app is what returns its linear memory;
 * leaving it open, which an earlier draft of this file did, held the instance
 * and its socket for the rest of the boot. Both bridges are told, not only the
 * one that happened to be waiting: a trap during a `websocket` verb still
 * leaves whatever `https` job an earlier command abandoned to be dropped, and
 * forget() on a bridge with nothing in flight is a no-op. */
static void finished(const char *why)
{
    ESP_LOGE(TAG, "%s - the module is finished, the panel is not", why);
    cap_ws_wasm_forget();
    cap_https_wasm_forget();
    if (s_app) {
        cap_wasm_close(s_app);
        s_app = NULL;
    }
    s_broken = true;
    s_running = JOB_NONE;
    draw_status("Channel unavailable",
                "The channel is not available. Reopening or restarting "
                "the panel may help.");
    plug_refresh(s_view);
}

static bool ensure(void)
{
    if (s_broken) {
        return false;
    }
    if (s_app) {
        if (!cap_wasm_faulted(s_app)) {
            return true;
        }
        finished("the module faulted mid-cycle");
        return false;
    }
    size_t len = (size_t) (chan_wasm_end - chan_wasm_start);
    size_t before = esp_get_free_heap_size();
    s_app = cap_wasm_open(chan_wasm_start, len, MODULE_STACK, MODULE_HEAP);
    size_t after = esp_get_free_heap_size();
    /* PLG-60: what the WASM-hosted delivery mode costs in RAM, read either
     * side of the open rather than estimated. The asyncified module is what is
     * measured, because it is what ships. */
    printf("@@TVWASMMEM {\"module\":%u,\"open\":%s,\"cost\":%d,\"free\":%u}\n",
           (unsigned) len, s_app ? "true" : "false",
           (int) before - (int) after, (unsigned) after);
    if (!s_app) {
        ESP_LOGE(TAG, "the module would not open (%u bytes)", (unsigned) len);
        s_broken = true;
        return false;
    }
    bool ok = false;
    s_unwind = (uint32_t) cap_wasm_call_int(s_app, "tv_unwind_data", &ok);
    if (!ok || !s_unwind) {
        finished("the module published no unwind buffer");
        return false;
    }
    /* Both bridges unwind into the module's one buffer, which is correct
     * because only one of them is ever suspended at a time - the same
     * invariant waiting() above rests on. */
    cap_ws_wasm_unwind_at(s_unwind);
    cap_https_wasm_unwind_at(s_unwind);
    bool cok = false;
    int32_t n_apps = cap_wasm_call_int(s_app, "tv_apps_count", &cok);
    s_n_apps = (cok && n_apps > 0) ? (int) n_apps : 0;
    /* `keep` restored before anything else reaches the module: the ip and
     * token a previous session paired with, if any. Module state does not
     * survive cap_wasm_close(), so this runs on every open, not only the
     * first ever one. */
    cap_wasm_call_void(s_app, "tv_keep_restore");
    return true;
}

static void hex_of(const uint8_t *b, size_t n, char *out)
{
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = HEX[b[i] >> 4];
        out[i * 2 + 1] = HEX[b[i] & 15];
    }
    out[n * 2] = 0;
}

/* An IPv4 dotted quad or an RFC 1123 hostname, nothing else: the ip is
 * packed into tv_begin's '|'-separated cfg and spliced into URLs, so any
 * other byte would be read there as syntax. */
static bool host_ok(const char *h)
{
    static const char LABEL[] = "abcdefghijklmnopqrstuvwxyz"
                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-";
    bool digits = true, octet_bad = false;
    for (int labels = 1;; labels++) {
        size_t n = strspn(h, LABEL);
        if (n == 0 || n > 63 || h[0] == '-' || h[n - 1] == '-') {
            return false;
        }
        digits = digits && strspn(h, "0123456789") == n;
        octet_bad = octet_bad || n > 3 || (n == 3 && strncmp(h, "255", 3) > 0);
        if (h[n] != '.') {
            return !h[n] && (!digits || (labels == 4 && !octet_bad));
        }
        h += n + 1;
    }
}

/* "ip|token|pin-hex|chan|pairing" - what the module needs to know before it
 * opens anything. `ip` is a copy the caller took under cap_control's critical
 * section, not s_ip: a verb landing on the console task mid-format would
 * otherwise splice two addresses together. The token goes in because it rides in the channel path; the
 * path is what cap_ws never logs, and neither does this. */
static void begin(const char *ip)
{
    char pin[65] = "";
    if (s_cred.has_pin) {
        hex_of(s_cred.pin, sizeof s_cred.pin, pin);
    }
    char cfg[400];
    snprintf(cfg, sizeof cfg, "%s|%s|%s|%d|%d", ip, s_cred.token, pin,
             s_chan, s_cred.token[0] ? 0 : 1);
    cap_wasm_call_with_text(s_app, "tv_begin", cfg);
}

/* chan.c's R_* codes, 5/6/7, as the three failure outcomes tv_pairing_apply
 * knows; the caller has already checked result is one of them. */
static tv_outcome_t outcome_for_result(int32_t result)
{
    if (result == 5) {
        return TV_OUTCOME_CLOSED;
    }
    if (result == 6) {
        return TV_OUTCOME_UNAUTHORIZED;
    }
    return TV_OUTCOME_TIMEOUT;
}

/* The status headline: which job was running, and whether its result
 * (chan.c's R_* values, 0 is success) says it landed. */
static const char *status_word(job_t job, int32_t result)
{
    switch (job) {
    case JOB_KEY:
        return result == 0 ? "Key sent" : "Key not sent";
    case JOB_APPS:
        /* tv_apps answers the mask, which is 0 for a TV with none of the
         * nine installed - a real answer, not a failure. Only a negative is
         * "nothing on :8001 answered". */
        return result >= 0 ? "Apps read" : "Apps not read";
    case JOB_VOLUME:
        return result >= 0 ? "Volume read" : "Volume not read";
    case JOB_LAUNCH:
        return result == 0 ? "App launched" : "App not launched";
    default:
        return result == 0 ? "Paired" : "Not paired";
    }
}

/* The "only write what changed" half both a connect and a failure share:
 * tv_pairing_apply()'s return says whether s_cred.token actually moved, and
 * only then is it worth telling the module (tv_token_set) or `keep`
 * (tv_keep_persist_token) - the same discipline native samsung_tv.c's own
 * keep_save() applies on every outcome. One place for it, called from both
 * branches below, so a later change to the sequence cannot land in only
 * one of them the way this one, briefly, did. */
static void sync_token_if_changed(bool changed)
{
    if (!changed) {
        return;
    }
    cap_wasm_call_with_text(s_app, "tv_token_set", s_cred.token);
    cap_wasm_call_void(s_app, "tv_keep_persist_token");
}

/* The settled note: a channel fails only after chan_hello or
 * chan_open_seq already called tv_note with the specific reason (chan.c:
 * "the TV refused this panel...", "certificate changed...", "no answer
 * from the TV in 30 s...") on every one of its non-R_PAIRED returns, so
 * `s_note` is reliably about THIS failure and is the more useful line to
 * show. A key is different: tv_key()'s empty-key-name return leaves with
 * no tv_note call at all, so s_note there could still be an unrelated
 * channel job's reason from earlier - a fixed line replaces it rather than
 * risk showing a misleading one, the same as the success case already has
 * to (a clean send calls no tv_note either). Written out of settled()
 * itself to keep that function's own branching under complexcheck's gate. */
static void settled_note(char *out, size_t cap, job_t job, int32_t result)
{
    /* Which jobs leave a usable reason in s_note, and which have to be given
     * one. A channel failure always does: chan_hello and chan_open_seq call
     * tv_note with the specific reason on every non-R_PAIRED return. So do
     * the launch (both outcomes) and a catalogue read that reached nothing.
     * A key that sends cleanly, a key refused for an empty name, and a
     * volume read call tv_note on none of those paths, so s_note there could
     * still be an unrelated earlier job's reason - a fixed line replaces it
     * rather than risk showing a misleading one. */
    switch (job) {
    case JOB_KEY:
        snprintf(out, cap, "%s",
                 result == 0 ? "Delivered to the TV."
                             : "The channel to the TV is not open.");
        return;
    case JOB_APPS:
        if (result >= 0) {
            /* The mask's own population, which is the useful half: how many
             * of the catalogue this TV actually has. */
            int n = 0;
            for (int32_t m = result; m; m >>= 1) {
                n += (int) (m & 1);
            }
            snprintf(out, cap, "%d of %d apps are installed on this TV.",
                     n, s_n_apps);
        } else {
            snprintf(out, cap, "%s", s_note);
        }
        return;
    case JOB_VOLUME:
        if (result >= 0) {
            snprintf(out, cap, "The TV is at volume %d.", (int) result);
        } else {
            /* tv_volume() calls tv_note on its one failure path, so s_note
             * is this failure's own reason. A second sentence here was a
             * second wording of the same fact, and the two had already
             * drifted apart. */
            snprintf(out, cap, "%s", s_note);
        }
        return;
    case JOB_LAUNCH:
        /* tv_launch names the app in its own note on both outcomes. */
        snprintf(out, cap, "%s", s_note);
        return;
    default:
        snprintf(out, cap, "%s",
                 result == 0 ? "This panel can now send keys to the TV."
                             : s_note);
        return;
    }
}

/* What the module answered, turned back into the credential change and the
 * line samsung_tv.c would have shown. chan.c's R_* values. */
/* chan.c's R_* codes are tv_channel's. tv_key answers 0 delivered / -1 not,
 * which is samsung_tv.c's send_key() contract, so the credential state machine
 * is driven by a channel job and never by a key: a key scored as R_PAIRED
 * would re-apply TV_OUTCOME_CONNECT with whatever token the last hello left
 * behind, and a key that failed because the TV dropped the channel would
 * invalidate nothing. */
static void settled(int32_t result)
{
    /* cap_wasm_call_text's answer is good only until the next call into this
     * app, and there is one below, so it is copied first. */
    /* Sized to chan.c's own g_rep (160), not under it: this used to be 96,
     * which was enough while tv_report() carried four fields and silently
     * cut the JSON mid-key once `apps`, `volume` and `muted` joined them -
     * producing a @@TVWASM line that no longer parsed, which is worse than
     * a missing field because every reader of it is a regex. */
    char rep[192] = "null";
    const char *got_rep = cap_wasm_call_text(s_app, "tv_report");
    if (got_rep) {
        snprintf(rep, sizeof rep, "%s", got_rep);
    }
    /* g_chan itself, not picked back out of the JSON `rep` was just built
     * from - tv_report() serializes it for the log line below; this reads
     * the int directly. */
    bool ok_chan = false;
    int32_t chan = cap_wasm_call_i32(s_app, "tv_chan", 0, 0, &ok_chan);
    bool tls = ok_chan && chan == 1;
    if (ok_chan && (chan == 1 || chan == 2)) {
        s_chan = (int) chan;
    }
    uint8_t seen[32] = { 0 };
    if (s_running == JOB_APPS) {
        /* The catalogue is worth keeping the moment it is known, and only
         * then: tv_keep_persist_apps() refuses to write a mask no probe has
         * produced, so a failed probe leaves whatever a previous session
         * found rather than replacing it with a zero. */
        if (result >= 0) {
            cap_wasm_call_void(s_app, "tv_keep_persist_apps");
        }
    } else if (s_running != JOB_CHANNEL) {
        /* nothing to decide: a key, a volume read and a launch each either
         * land or do not, and none of them moves the credential */
    } else if (result == 0) {
        const char *hex = cap_wasm_call_text(s_app, "tv_seen");
        if (hex) {
            cap_ws_wasm_unhex(hex, seen, sizeof seen);
        }
        /* The ip is worth keeping on every pairing, whether or not the
         * credential itself moved - a reconnect to a new address on an
         * already-known token still needs the new address to survive a
         * reboot. sync_token_if_changed() is the token half, since chan.c
         * never itself sees the issued bytes (tv_hello() parsed them on
         * this side). */
        cap_wasm_call_void(s_app, "tv_keep_persist_ip");
        sync_token_if_changed(
            tv_pairing_apply(&s_cred, TV_OUTCOME_CONNECT, s_issued, tls, seen));
    } else if (result == 5 || result == 6 || result == 7) {
        /* The failure side of the same discipline, in the direction it
         * matters most: a token the TV just revoked has to stop being
         * resent and stop coming back after a reboot. */
        sync_token_if_changed(
            tv_pairing_apply(&s_cred, outcome_for_result(result), NULL, tls,
                             NULL));
    }
    int64_t waited = esp_timer_get_time() - s_started_us;
    printf("@@TVWASM {\"job\":%d,\"result\":%d,\"report\":%s,"
           "\"suspensions\":%d,\"answered_while_suspended\":%d,\"of\":%d,"
           "\"in_module_ms\":%d,\"elapsed_ms\":%d,\"unwind_buffer_peak\":%d,"
           "\"paired\":%s,\"module_bytes\":%u}\n",
           (int) s_running, (int) result, rep,
           s_suspensions, s_alive_ok, s_alive_tries,
           (int) (s_in_module_us / 1000), (int) (waited / 1000), s_peak,
           s_cred.token[0] ? "true" : "false",
           (unsigned) (chan_wasm_end - chan_wasm_start));
    fflush(stdout);
    /* The suspension count stays in the log line above; it is a fact about
     * how this ran, not one a person looking at the panel needs. */
    char note[128];
    settled_note(note, sizeof note, s_running, result);
    draw_status(status_word(s_running, result), note);
    plug_refresh(s_view);
    s_running = JOB_NONE;
}

/* One entry into the module: either the first, or the one asyncify replays
 * down to the call site that was waiting. Returns with the module either
 * finished or unwound. */
/* Which export a job is, and the one integer argument any of them takes. A
 * launch's slot rides in as that argument rather than through a second call
 * the way a key name does, because it is an int and cap_wasm_call_i32 already
 * carries two of them; on a rewind asyncify replays from the buffer and the
 * arguments are not read again, so passing the same ones is harmless. */
static const char *export_of(job_t job)
{
    switch (job) {
    case JOB_KEY:    return "tv_key";
    case JOB_APPS:   return "tv_apps";
    case JOB_VOLUME: return "tv_volume";
    case JOB_LAUNCH: return "tv_launch";
    default:         return "tv_channel";
    }
}

/* The slot the launch currently running names. tick() copies it out of the
 * volatile s_slot under cap_control's critical section, for the reason it
 * already copies s_ip and s_key. */
static int s_running_slot;

static void enter(void)
{
    const char *fn = export_of(s_running);
    int64_t t0 = esp_timer_get_time();
    bool ok = false;
    int32_t arg = s_running == JOB_LAUNCH ? (int32_t) s_running_slot : 0;
    int32_t got = cap_wasm_call_i32(s_app, fn, arg, 0, &ok);
    s_in_module_us += esp_timer_get_time() - t0;
    if (!ok) {
        finished(fn);
        return;
    }
    bool sok = false;
    int32_t state = cap_wasm_call_int(s_app, "asyncify_get_state", &sok);
    if (sok && state == 1) {
        /* Unwound. The module is not usable again until this is called, and
         * the buffer's high-water mark is only readable while it is. */
        cap_wasm_call_void(s_app, "asyncify_stop_unwind");
        bool uok = false;
        int32_t used = cap_wasm_call_int(s_app, "tv_unwind_used", &uok);
        if (uok && used > s_peak) {
            s_peak = used;
        }
        s_suspensions++;
        return;
    }
    settled(got);
}

/* The half of PLG-64 a plugin owns: while a verb is waiting, ask the same
 * instance something else, and when the answer lands, rewind. */
static void drive(void)
{
    s_alive_tries++;
    bool ok = false;
    int64_t t0 = esp_timer_get_time();
    int32_t live = cap_wasm_call_i32(s_app, "tv_alive", 0, 0, &ok);
    s_in_module_us += esp_timer_get_time() - t0;
    if (!ok) {
        /* Asking the suspended instance something else is exactly what this
         * loop is for, and it is also a call that can trap - at which point
         * cap_wasm has freed the very job the next line would poll. Nothing
         * below this may run. */
        finished("tv_alive");
        return;
    }
    if (live == 7301) {
        s_alive_ok++;
    }
    if (!answered()) {
        return;
    }
    resume();
    bool rok = false;
    cap_wasm_call_i32(s_app, "asyncify_start_rewind", (int32_t) s_unwind, 0,
                      &rok);
    if (!rok) {
        finished("asyncify_start_rewind");
        return;
    }
    enter();
}

/* ------------------------------------------------------ control channel -- */

/* Take the one command slot, or refuse. One command at a time, and tick() has
 * not necessarily drained the last one yet: overwriting s_want would silently
 * lose a command this plugin had already said @@OK to. `into` (s_ip, s_key) is
 * written inside the same critical section tick() reads it under. */
static bool claim_text(job_t job, int slot, const char *text, char *into,
                       size_t cap)
{
    cap_control_critical_enter();
    bool busy = s_running != JOB_NONE || s_want != JOB_NONE;
    if (!busy) {
        if (into) {
            snprintf(into, cap, "%s", text);
        }
        s_slot = slot;
        s_want = job;
    }
    cap_control_critical_exit();
    return !busy;
}

static bool claim(job_t job, int slot)
{
    return claim_text(job, slot, NULL, NULL, 0);
}

/* @req PLG-52 */
static void open_verb(const char *rest)
{
    char extra, host[sizeof s_ip];
    if (sscanf(rest, "%47s %c", host, &extra) != 1 || !host_ok(host)) {
        printf("@@ERR samsung-tv-wasm: TVW OPEN takes one IPv4 address or "
               "hostname\n");
        return;
    }
    printf(claim_text(JOB_CHANNEL, 0, host, s_ip, sizeof s_ip)
           ? "@@OK samsung-tv-wasm: opening the channel\n"
           : "@@ERR samsung-tv-wasm: busy - one command at a time\n");
}

/* The three verbs `https` added, out of on_verb()'s chain: with them inline
 * that function was CCN 21 against complexcheck's gate of 15, and this is the
 * same split native samsung_tv.c already makes for handle_pair() - a group of
 * cases that share nothing with the ones around them except the chain they
 * sit in. True when the line was one of these three. */
static bool on_https_verb(const char *line)
{
    int slot = 0;
    if (!strcmp(line, "TVW APPS")) {
        printf(claim(JOB_APPS, 0)
               ? "@@OK samsung-tv-wasm: reading the app catalogue\n"
               : "@@ERR samsung-tv-wasm: busy - one command at a time\n");
        return true;
    }
    if (!strcmp(line, "TVW VOLUME")) {
        printf(claim(JOB_VOLUME, 0)
               ? "@@OK samsung-tv-wasm: reading the volume back\n"
               : "@@ERR samsung-tv-wasm: busy - one command at a time\n");
        return true;
    }
    if (sscanf(line, "TVW LAUNCH %d", &slot) != 1) {
        return false;
    }
    /* Bounds-checked here as well as in the module, because a slot the
     * module would refuse is one this plugin can answer at once and @@ERR on
     * the console is more use than a job that runs and settles as "App not
     * launched".
     *
     * Only what is KNOWN to be out of range, though. s_n_apps is read from
     * the module at open, and a verb can arrive before this plugin's first
     * tick has opened one - the control channel is live from init(), which
     * registered it. Refusing on s_n_apps == 0 there would reject every
     * slot, with "must be 0..-1" for a reason. So an unknown length defers
     * to tv_launch()'s own check, which is the authority either way. */
    if (slot < 0) {
        printf("@@ERR samsung-tv-wasm: slot must not be negative\n");
    } else if (s_n_apps > 0 && slot >= s_n_apps) {
        printf("@@ERR samsung-tv-wasm: slot must be 0..%d\n", s_n_apps - 1);
    } else {
        printf(claim(JOB_LAUNCH, slot)
               ? "@@OK samsung-tv-wasm: launching\n"
               : "@@ERR samsung-tv-wasm: busy - one command at a time\n");
    }
    return true;
}

/* PLG-52: the actions are control verbs, so this can be driven without the
 * screen. A verb arrives on the console task, so it leaves a command behind
 * and tick() picks it up - a module may only be entered from one task, and
 * this is not it. */
static bool on_verb(const char *line)
{
    char arg[48];
    if (!strcmp(line, "TVW STATUS")) {
        char ip[sizeof s_ip], safe[sizeof s_ip];
        cap_control_critical_enter();
        snprintf(ip, sizeof ip, "%s", s_ip);
        cap_control_critical_exit();
        cap_control_json_safe(safe, sizeof safe, ip);
        printf("@@TVW {\"ip\":\"%s\",\"paired\":%s,\"chan\":%d,"
               "\"busy\":%s}\n",
               safe, s_cred.token[0] ? "true" : "false", s_chan,
               s_running != JOB_NONE ? "true" : "false");
    } else if (!strncmp(line, "TVW OPEN ", 9)) {
        open_verb(line + 9);
    } else if (sscanf(line, "TVW KEY %47s", arg) == 1) {
        printf(claim_text(JOB_KEY, 0, arg, s_key, sizeof s_key)
               ? "@@OK samsung-tv-wasm: sending the key\n"
               : "@@ERR samsung-tv-wasm: busy - one command at a time\n");
    } else if (on_https_verb(line)) {
        /* handled there; see its own comment for why it is not inline */
    } else {
        printf("@@ERR samsung-tv-wasm: TVW STATUS | TVW OPEN <ip> "
               "| TVW KEY <KEY_NAME> | TVW APPS | TVW VOLUME "
               "| TVW LAUNCH <slot>\n");
    }
    return true;
}

/* ----------------------------------------------------------- the contract */

static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(100);
    }
    if (!ensure()) {
        return;
    }
    if (s_want_note) {
        s_want_note = false;
        cap_control_note("%s", s_note);
        /* A note only ever fires while a job is running (chan.c calls
         * tv_note only from inside tv_channel/tv_key), but the note that
         * decided a job's *outcome* fires moments before settled() runs in
         * the same call - so by the time this flag is next seen, the job it
         * was about may already have settled and drawn its own result
         * screen. Redrawing busy here regardless would replace that result
         * with a stale "connecting" a moment after it appeared. */
        if (s_running != JOB_NONE) {
            draw_busy(busy_state(s_running), s_note);
            plug_refresh(s_view);
        }
    }
    if (waiting()) {
        drive();
        return;
    }
    if (s_running != JOB_NONE) {
        return;
    }
    /* Read and clear together: a verb arriving between the two would be a tap
     * this plugin acknowledged and never ran. cap_control's own critical
     * section is what the verb takes, so it is what this takes. */
    char ip[sizeof s_ip];
    char key[sizeof s_key];
    cap_control_critical_enter();
    job_t want = s_want;
    s_want = JOB_NONE;
    s_running_slot = s_slot;
    snprintf(ip, sizeof ip, "%s", s_ip);
    snprintf(key, sizeof key, "%s", s_key);
    cap_control_critical_exit();
    if (want == JOB_NONE) {
        return;
    }
    s_running = want;
    s_suspensions = 0;
    s_alive_ok = 0;
    s_alive_tries = 0;
    s_peak = 0;
    s_in_module_us = 0;
    s_started_us = esp_timer_get_time();
    /* Shown immediately, not left to the first note: a channel job almost
     * always gets one within this same call (chan_hello's very first
     * iteration, before it ever waits), but a key that sends cleanly never
     * calls tv_note at all, and a person watching the panel is owed
     * something within this tick either way (TOUCH.md rule 6). settled(),
     * moments below if this job does not suspend, draws over it with the
     * real result before this ever reaches the glass. */
    draw_busy(busy_state(want), busy_note(want));
    plug_refresh(s_view);
    if (want == JOB_CHANNEL) {
        begin(ip);
    } else if (want == JOB_KEY) {
        /* The key name rides in on the one import every module has; tv_key_name
         * is the export that reads it back while it is pending. */
        cap_wasm_call_with_text(s_app, "tv_key_name", key);
    }
    /* The three `https` jobs need nothing handed in first: a launch's slot is
     * an argument to the export itself (enter()), and the other two read the
     * address the module already holds. */
    enter();
}

static const char *view(void)
{
    return s_view;
}

static esp_err_t init(void)
{
    draw_status("Not connected", "Waiting to be told which TV to connect to.");
    cap_control_register("TVW", on_verb);
    return cap_wasm_host(HOSTS, sizeof HOSTS / sizeof HOSTS[0]);
}

/* The screen changes hands: the instance goes, and with it the connection the
 * capability opened on its behalf. Every flag describing a call IN FLIGHT is
 * cleared for asyncify_probe.c's reason - coming back with one set would
 * rewind a module that never unwound. */
static void stop(void)
{
    cap_ws_wasm_reset(s_app);
    cap_https_wasm_reset(s_app);
    if (s_app) {
        cap_wasm_close(s_app);
        s_app = NULL;
    }
    s_armed = false;
    s_running = JOB_NONE;
    s_want = JOB_NONE;
}

const plug_api_t samsung_tv_wasm_api = {
    .init = init,
    .view = view,
    .stop = stop,
    .tick = tick,
};
