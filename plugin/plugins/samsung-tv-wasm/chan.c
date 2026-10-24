/*
 * samsung-tv's remote channel, as a WebAssembly module.
 *
 * This is samsung_tv.c's chan_open(), chan_hello() and send_key(), transcribed
 * rather than improved - calc.c's relationship to calculator.c and clockmod.c's
 * to clock_face.c, for the same reason: a port is evidence only while the
 * module and the plugin it replaces answer the same.
 *
 * It is the three call sites research/samsung-tv-async-audit.md puts in its
 * third bucket - the ones that cannot be delegated to a coarser verb because
 * what happens between them is Samsung's policy rather than transport
 * behaviour - and nothing else. The rest of the plugin is not here, and
 * samsung_tv_wasm.c's provenance note says what stops it.
 *
 * Nothing below mentions asyncify. The waiting is written the way a plugin
 * author writes waiting: a loop, a helper a frame down, locals held across
 * the wait, and calls to imports that do not answer straight away. Which of
 * those imports wait is declared on the verb, in cap_ws_wasm.h, and the build
 * derives the rest (PLG-64).
 *
 * -nostdlib for wasm32, so there is no libc here: the four helpers under "the
 * missing libc" are what this file actually used, under clockmod.c's names
 * where they are the same function.
 */
/* @req PLG-64 */
/* @req PLG-62 */

/* ------------------------------------------------------------- the imports */

/* `websocket`, in the shapes cap_wasm.h's table can carry. Two of these six
 * wait; nothing here says which, and nothing here has to. */
__attribute__((import_module("env"), import_name("cap_ws_open")))
extern int ws_open(const char *args);

__attribute__((import_module("env"), import_name("cap_ws_seen")))
extern int ws_seen(char *buf, int cap);

__attribute__((import_module("env"), import_name("cap_ws_send")))
extern int ws_send(const char *text);

__attribute__((import_module("env"), import_name("cap_ws_recv")))
extern int ws_recv(const char *timeout_ms);

__attribute__((import_module("env"), import_name("cap_ws_msg")))
extern int ws_msg(char *buf, int cap);

__attribute__((import_module("env"), import_name("cap_ws_close")))
extern int ws_close(void);

/* `keep`, in the shapes cap_wasm.h's table can carry - select a key's value
 * (ordinary or secret) and then read its bytes, the same two-verb split
 * cap_ws_open/cap_ws_seen use for a thing one call cannot both take an
 * argument for and answer. Only what samsung-tv-wasm's own ip+token slice
 * needs: erase has no caller here, because nothing in this file's scope ever
 * decides a credential should be forgotten. */
__attribute__((import_module("env"), import_name("cap_keep_select")))
extern int keep_select(const char *key);

__attribute__((import_module("env"), import_name("cap_keep_select_secret")))
extern int keep_select_secret(const char *key);

__attribute__((import_module("env"), import_name("cap_keep_read")))
extern int keep_read(char *buf, int cap);

__attribute__((import_module("env"), import_name("cap_keep_set")))
extern int keep_set(const char *args);

__attribute__((import_module("env"), import_name("cap_keep_set_secret")))
extern int keep_set_secret(const char *args);

/* `https`, in the shapes cap_wasm.h's table can carry - the request verbs and
 * the read-out that follows them, cap_https_wasm.h's own four. Both get and
 * post wait, the same way cap_ws_open and cap_ws_recv do, and for the same
 * reason: a TLS handshake and a TV's own answer have no fixed bound. What
 * this file does NOT reach through them is native's tv_info(): its
 * /api/v2/ reply was measured at 1276 bytes on a real set (PLG-19, #459)
 * and cap_https refuses rather than truncates, so device info needs the
 * streaming `https.json` path native moved to and this module has no bridge
 * for. The two calls here are the two whose replies are bounded by the TV's
 * own format: an app probe's is a status object, a SOAP reply one element.
 */
__attribute__((import_module("env"), import_name("cap_https_get")))
extern int https_get(const char *url);

__attribute__((import_module("env"), import_name("cap_https_post")))
extern int https_post(const char *args);

__attribute__((import_module("env"), import_name("cap_https_body")))
extern int https_body(char *buf, int cap);

__attribute__((import_module("env"), import_name("cap_https_why")))
extern int https_why(char *buf, int cap);

/* cap_https_why is the capability's one diagnostic string - the difference
 * between a screen that says "the TV did not answer" and one that says what
 * stopped it. It is imported because it now fits: #572 made cap_wasm's host
 * table heap-allocated per module open, so CAP_WASM_MAX_HOSTS is a soft
 * warning at 64 rather than a hard sixteen, and this table is seventeen. */

/* The plugin's own two. `tv_hello` is samsung_proto.c's tv_parse_hello, called
 * on the host side because it reads JSON with json-stream, which needs libc's
 * allocator, and a module has none. It is a pure byte reduction either way - what
 * the three outcomes MEAN is decided below, which is the half the audit says
 * cannot leave the module. */
__attribute__((import_module("env"), import_name("tv_hello")))
extern int tv_hello(const char *msg);

__attribute__((import_module("env"), import_name("tv_note")))
extern void tv_note(const char *line);

/* Added to every table by the runtime; this is how a verb's argument gets in.
 * cap_wasm.h says so and wasmcheck expects it on top of what a table
 * publishes. */
__attribute__((import_module("env"), import_name("cap_wasm_text")))
extern int host_text(char *buf, int cap);

/* ------------------------------------------------------- the missing libc */

/*
 * These are NOT marked `noinline`, and that is the result of trying it.
 *
 * The conformance suite's asyncify ratchet flags this module for having a
 * high share of its code instrumented, and `noinline` on these helpers is
 * the fix it suggests: they carry no import, so keeping their bodies out of
 * the functions on the blocking path cut the module from 17405 to 11099
 * bytes and its open cost from 41144 to 33880.
 *
 * It also broke the module, on QEMU, in a way no host test could see. Once
 * they are real shared functions rather than one inlined copy per call site,
 * the SAME put_int() is reached both from the blocking path (note_secs, and
 * open_args below) and from tv_report(), which never waits for anything. So
 * wasm-opt instruments it - correctly, it is reachable from a suspending
 * caller - and tv_report()'s own calls then run through asyncify's state
 * machine, restoring spilled locals rather than executing. What reached the
 * panel was a report with `"opens":-1003306105`: the first two fields right,
 * the rest replayed out of a stale unwind buffer.
 *
 * So the instrumented share stays high and is re-recorded instead. It is not
 * an inlining accident here: three of this module's jobs are blocking-path
 * code by construction. The general rule the next module will want is that a
 * helper shared between a suspending caller and a plain export is not a free
 * saving - it moves the export onto the instrumented path.
 */

/* Bounded, because the one caller that builds a string out of what the host
 * handed in - chan_path(), with a token whose length is the TV's - would
 * otherwise have written past the end before the length check could say so.
 * `cap` is the room left, terminator included. */
static int put_str(char *out, int cap, const char *s)
{
    int w = 0;
    while (*s && w + 1 < cap) out[w++] = *s++;
    return w;
}

/* Bounded the same way. An int is at most 11 characters and every caller
 * leaves that much, so `cap` here refuses a caller that stopped doing so
 * rather than trusting the arithmetic to stay true. */
static int put_int(char *out, int cap, int v)
{
    char tmp[12];
    int n = 0, w = 0;
    if (v < 0 && w + 1 < cap) { out[w++] = '-'; v = -v; }
    do { tmp[n++] = (char) ('0' + v % 10); v /= 10; } while (v);
    while (n && w + 1 < cap) out[w++] = tmp[--n];
    return w;
}

/* Bounded the same way as put_str/put_int: refuses to write past `cap`
 * rather than trusting a caller's arithmetic to stay true. */
static int put_ch(char *out, int cap, char c)
{
    if (cap > 1) {
        out[0] = c;
        return 1;
    }
    return 0;
}

static const char *field(const char *s, char *out, int n)
{
    int w = 0;
    while (*s && *s != '|') {
        if (w + 1 < n) out[w++] = *s;
        s++;
    }
    out[w] = 0;
    return *s ? s + 1 : s;
}

/* strstr, which -nostdlib does not bring either. Returns the first character
 * AFTER the match, because both callers here want what follows the needle
 * rather than where it began - the app probe wants only whether it matched at
 * all, and the SOAP scan wants the number behind `<CurrentVolume>`. Null for
 * no match, so "matched at the very end" and "did not match" stay distinct. */
static const char *after(const char *hay, const char *needle)
{
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*n && *h == *n) { h++; n++; }
        if (!*n) return h;
    }
    return 0;
}

/* strtol's one use here: the number inside a SOAP element. Stops at the first
 * character that is not a decimal one, and reports emptiness through `ok`
 * rather than by returning a sentinel a real volume could equally be -
 * samsung_proto.c's tv_soap_value() draws the same distinction with
 * strtol's `end == p`. */
static int get_int(const char *s, int *ok)
{
    int v = 0, any = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; any = 1; }
    *ok = any;
    return v;
}

/* ------------------------------------------------------------- the unwind */

/*
 * Asyncify spills unwound frames into the module's OWN linear memory, because
 * the host never allocates inside a module. 512 bytes is what asyncify-probe
 * carries and eight times what research/asyncify-cost.md measured a realistic
 * handshake peaking at; tv_unwind_used() below reports what this one actually
 * reached, so the figure is measured on the device rather than assumed.
 */
static struct { unsigned begin, end; } g_unwind;
static char g_unwind_buf[512];

__attribute__((export_name("tv_unwind_data")))
int tv_unwind_data(void)
{
    g_unwind.begin = (unsigned) (unsigned long) g_unwind_buf;
    g_unwind.end = g_unwind.begin + sizeof g_unwind_buf;
    return (int) (unsigned long) &g_unwind;
}

__attribute__((export_name("tv_unwind_used")))
int tv_unwind_used(void)
{
    return (int) (g_unwind.begin - (unsigned) (unsigned long) g_unwind_buf);
}

/* ------------------------------------------------------------ what it knows */

/* samsung_tv.c's PAIR_WAIT_MS, HELLO_WAIT_MS, CHAN_OPEN_MS and the two ports,
 * under their own names. The thirty seconds is the number #486 sized the whole
 * port on and it is unchanged here. */
#define PAIR_WAIT_MS  30000
#define HELLO_WAIT_MS  5000
#define CHAN_OPEN_MS   5000
#define PORT_WS        8001
#define PORT_WSS       8002
/* samsung_tv.c's PORT_INFO and PORT_UPNP, under their own names: the plain
 * HTTP surface an app launch and the catalogue probe use, and the UPnP
 * endpoint the volume is read back from. PORT_INFO is 8001 as well - the
 * same port carries the plaintext channel and the REST surface, which is
 * why both spellings exist there rather than one. */
#define PORT_INFO      8001
#define PORT_UPNP      9197

/* samsung_tv.c's chan_t, as the wire carries it. */
#define CHAN_UNKNOWN 0
#define CHAN_TLS     1
#define CHAN_PLAIN   2

/* cap_ws_mode_t, as the open string's mode digit carries it. */
#define WS_PLAIN  '0'
#define WS_PINNED '2'
#define WS_TOFU   '3'

/* What tv_channel() answers. Every one of these is a line samsung_tv.c already
 * puts on the panel; the shim turns them back into those lines. */
#define R_PAIRED        0
#define R_CERT_CHANGED  1
#define R_REFUSED       2
#define R_NO_TLS        3
#define R_UNREACHABLE   4
#define R_CLOSED        5
#define R_UNAUTHORIZED  6
#define R_TIMEOUT       7
#define R_PATH          8

/* tv_hello's three answers, which are samsung_proto.h's tv_hello_t. */
#define HELLO_NOISE        0
#define HELLO_CONNECT      1
#define HELLO_UNAUTHORIZED 2

/* samsung_tv.c's APPS, ids and all: there is no "list apps" endpoint on this
 * firmware, so the panel probes a fixed catalogue and keeps the ones that
 * answer. The ids are what the probe and the launch spell at the TV; the
 * labels are what a note and, later, a launcher key call them - kept here
 * beside the ids rather than on the shim so that the one file deciding which
 * slot is which is also the one that names it. Nine, and the bitmask below
 * is one bit per entry in this order, which is what `keep`'s `apps` value
 * means on both sides. */
typedef struct { const char *id; const char *label; } app_t;
static const app_t APPS[] = {
    { "3201907018807", "Netflix"  },
    { "111299001912",  "YouTube"  },
    { "3201910019365", "Prime"    },
    { "3201901017640", "Disney+"  },
    { "3201606009684", "Spotify"  },
    { "3201807016597", "Apple TV" },
    { "3201512006963", "Plex"     },
    { "3201709017875", "DAZN"     },
    { "3202203026841", "Twitch"   },
};
#define N_APPS ((int) (sizeof APPS / sizeof APPS[0]))

/* How many slots a caller may name, read by the shim once at open rather than
 * spelled a second time on that side. The table above is the one place the
 * catalogue's length is decided, and a second copy of the number in
 * samsung_tv_wasm.c would be a number to keep in step for no gain - the same
 * argument tv_unwind_data() already makes for the unwind buffer's address. */
__attribute__((export_name("tv_apps_count")))
int tv_apps_count(void)
{
    return N_APPS;
}

static char g_ip[48];
static char g_token[40];
static char g_pin[80];
static int  g_chan;
static int  g_pairing;

/* Live across a suspension, which is the whole point of them being ordinary
 * static data and not a state machine: g_suspends counts what the module can
 * see of its own waiting, and the host counts the same events independently. */
static char g_path[224];
static char g_args[320];
static char g_msg[1024];
static char g_line[96];
/* 32 bytes as 64 hex characters plus the terminator ws_seen() writes. */
static char g_seen[65];
static char g_key[40];
static char g_msgout[256];

/* The `https` half's own storage. `g_url` is sized over the longest this file
 * builds ("http://<ip>:8001/api/v2/applications/<13-digit id>"); g_body is
 * cap_https_wasm.h's own CAP_HTTPS_WASM_BODY_MAX, because a read-out that
 * asked for less than the host holds would truncate a SOAP reply into a
 * missing element rather than a short one. g_post is the envelope plus the
 * three fields cap_https_wasm_post splits off the front of it. */
static char g_url[128];
static char g_body[1024];
static char g_post[1024];
/* One bit per APPS entry, and whether the probe has ever run. samsung_tv.c
 * keeps exactly this pair (installed/apps_known) and for the same reason:
 * a mask of zero means "probed, none installed", which is a different screen
 * from "never probed". */
static int  g_apps;
static int  g_apps_known;
/* The last volume read back, and whether it was. samsung_tv.c's volume/muted:
 * the channel is write-only, so what a key did is only ever known by asking. */
static int  g_volume = -1;
static int  g_muted;
/* Whether the channel is open, which send_key() reads off s_ws in the plugin
 * this transcribes. A module holds no handle - the capability does - so it
 * keeps the one bit it needs to make the same decisions. */
static int  g_open;
static int  g_result = -1;
static int  g_recvs;
static int  g_opens;

/* ------------------------------------------------------------- the channel */

/* samsung_proto.c's tv_channel_path(), which is one snprintf there. */
static int chan_path(void)
{
    const char *base = "/api/v2/channels/samsung.remote.control";
    const char *name = "ZGlzcGxheS1mbGVldCBwYW5lbA==";
    int n = (int) sizeof g_path;
    int w = put_str(g_path, n, base);
    w += put_str(g_path + w, n - w, "?name=");
    w += put_str(g_path + w, n - w, name);
    if (g_token[0]) {
        /* No token parameter at all rather than an empty one: samsung_proto.c
         * carries why. */
        w += put_str(g_path + w, n - w, "&token=");
        w += put_str(g_path + w, n - w, g_token);
    }
    g_path[w] = 0;
    /* A path that had to be truncated is not a shorter path, it is a
     * different endpoint or a wrong token, so it is refused rather than
     * sent - which is tv_channel_path()'s own answer. */
    return w > 0 && w + 1 < n;
}

static int open_args(int port, char mode, const char *pin)
{
    int n = (int) sizeof g_args;
    int w = put_str(g_args, n, g_ip);
    w += put_ch(g_args + w, n - w, '|');
    w += put_int(g_args + w, n - w, port);
    w += put_ch(g_args + w, n - w, '|');
    w += put_ch(g_args + w, n - w, mode);
    w += put_ch(g_args + w, n - w, '|');
    w += put_str(g_args + w, n - w, pin);
    w += put_ch(g_args + w, n - w, '|');
    w += put_int(g_args + w, n - w, CHAN_OPEN_MS);
    w += put_ch(g_args + w, n - w, '|');
    w += put_str(g_args + w, n - w, g_path);
    g_args[w] = 0;
    return w;
}

static void note_secs(const char *before, int secs, const char *after)
{
    int n = (int) sizeof g_line;
    int w = put_str(g_line, n, before);
    w += put_int(g_line + w, n - w, secs);
    w += put_str(g_line + w, n - w, after);
    g_line[w] = 0;
    tv_note(g_line);
}

/*
 * chan_hello(), one frame below chan_open(), with `waited_ms` live across
 * every one of up to thirty waits.
 *
 * samsung_tv.c's loop, unchanged in shape. The one thing that is not here is
 * what it does to the stored credential on each outcome: keep is not reachable
 * from a module yet, so the outcome goes back to the shim and tv_pairing_apply
 * runs there. Which outcome each message IS - the decision the audit says
 * cannot move into cap_ws - is decided here.
 */
static int chan_hello(void)
{
    int waited_ms = 0;
    while (waited_ms < PAIR_WAIT_MS) {
        int left_s = (PAIR_WAIT_MS - waited_ms + 999) / 1000;
        if (g_pairing) {
            note_secs("allow this panel on the TV screen - ", left_s, "s left");
        } else if (waited_ms >= HELLO_WAIT_MS) {
            note_secs("the TV is asking again - choose Allow on its screen, ",
                      left_s, "s left");
        }
        int n = ws_recv("1000");
        g_recvs++;
        if (n < 0) {
            tv_note("the TV closed the connection before answering - pair again");
            return R_CLOSED;
        }
        if (n == 0) {
            waited_ms += 1000;
            continue;
        }
        ws_msg(g_msg, (int) sizeof g_msg);
        int what = tv_hello(g_msg);
        if (what == HELLO_CONNECT) {
            return R_PAIRED;
        }
        if (what == HELLO_UNAUTHORIZED) {
            tv_note("the TV refused this panel - choose Allow on its screen "
                    "and pair again");
            return R_UNAUTHORIZED;
        }
        /* Timeouts, client lists: noise while waiting. */
    }
    tv_note("no answer from the TV in 30 s - was the prompt accepted?");
    return R_TIMEOUT;
}

/*
 * chan_open(). :8002 first, always; :8001 only for a set that has never
 * answered on :8002 - a pinned TV whose :8002 is silent is reported, not
 * downgraded. That policy is TLS-sticky per device and it is why this call
 * site cannot be a coarser verb inside `websocket`.
 */
static int chan_open_seq(void)
{
    ws_close();
    g_open = 0;
    if (!chan_path()) {
        tv_note("the TV's token does not fit the channel path");
        return R_PATH;
    }

    int try_plain = g_chan != CHAN_TLS;

    open_args(PORT_WSS, g_pin[0] ? WS_PINNED : WS_TOFU, g_pin);
    int why = ws_open(g_args);
    g_opens++;
    if (why > 0) {
        g_chan = CHAN_TLS;
        /* Repeated below on purpose: a shared helper costs 1.5% more asyncify instrumentation. */
        int r = chan_hello();
        if (r != R_PAIRED) {
            ws_close();
        } else {
            g_open = 1;
        }
        return r;
    }
    /* The negated cap_ws_err_t: 2 is PIN_MISMATCH, 1 is UNREACHABLE. */
    if (why == -2) {
        tv_note("certificate changed - pair again to trust it");
        return R_CERT_CHANGED;
    }
    if (why != -1) {
        tv_note(why == -3 ? "the TV's secure channel would not handshake"
                          : "the TV refused the remote channel");
        return R_REFUSED;
    }
    if (!try_plain) {
        tv_note("the TV's secure channel is not answering");
        return R_NO_TLS;
    }

    open_args(PORT_WS, WS_PLAIN, "");
    why = ws_open(g_args);
    g_opens++;
    if (why <= 0) {
        tv_note(why == -1 ? "the TV's remote channel is not answering"
                          : "the TV refused the remote channel");
        return R_UNREACHABLE;
    }
    g_chan = CHAN_PLAIN;
    int r = chan_hello();
    if (r != R_PAIRED) {
        ws_close();
    } else {
        g_open = 1;
    }
    return r;
}

__attribute__((export_name("tv_channel")))
int tv_channel(int a, int b)
{
    (void) a;
    (void) b;
    g_result = chan_open_seq();
    return g_result;
}

/*
 * send_key(). The message is samsung_proto.c's tv_key_message() verbatim; the
 * channel is opened if it is not already, and a send that fails gets one more
 * try on a fresh connection, because a channel the TV dropped while nobody was
 * pressing anything is routine. The drain afterwards is the 30 ms read that
 * keeps a quiet connection alive between keys. The pairing check send_key()
 * makes first is the shim's here: the token lives on that side.
 */
/* The key name, handed in with cap_wasm_call_with_text before tv_key is
 * called: the pending text is available for the length of THAT call, so it is
 * read here and held rather than read inside tv_key. */
__attribute__((export_name("tv_key_name")))
void tv_key_name(void)
{
    host_text(g_key, (int) sizeof g_key);
}

__attribute__((export_name("tv_key")))
int tv_key(int a, int b)
{
    (void) a;
    (void) b;
    const char *key = g_key;
    if (!key[0]) {
        return -1;
    }
    /* Its own buffer, not g_args: chan_open_seq() below writes g_args, and a
     * retry would otherwise send the open's arguments to the TV. */
    int n = (int) sizeof g_msgout;
    int w = put_str(g_msgout, n,
                    "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":"
                    "\"Click\",\"DataOfCmd\":\"");
    w += put_str(g_msgout + w, n - w, key);
    w += put_str(g_msgout + w, n - w,
                 "\",\"Option\":\"false\",\"TypeOfRemote\":\"SendRemoteKey\"}}");
    g_msgout[w] = 0;
    if (!g_open && chan_open_seq() != R_PAIRED) {
        return -1;
    }
    if (ws_send(g_msgout) < 0) {
        if (chan_open_seq() != R_PAIRED || ws_send(g_msgout) < 0) {
            ws_close();
            g_open = 0;
            tv_note("the remote channel dropped - key not sent");
            return -1;
        }
    }
    if (ws_recv("30") < 0) {
        ws_close();
        g_open = 0;
    }
    g_recvs++;
    return 0;
}

/* ----------------------------------------------------- the plain HTTP half */

/*
 * samsung_tv.c's probe_apps(), soap()/poll_state() and CMD_LAUNCH, transcribed
 * the way the channel above was. Each of the three is one or more calls to a
 * verb that waits, with everything between them decided here - which is the
 * same reason the channel is in a module at all: what a 404 body means, which
 * element carries the volume, and which of nine ids answered are Samsung's
 * policy rather than transport behaviour.
 *
 * These do NOT keep the connection the channel does. cap_https opens and
 * closes its own inside each call, so there is no g_open equivalent here and
 * nothing to reopen on a failure - a call that did not land is reported and
 * the next one starts clean.
 */

/* "http://<ip>:<port><path>" into g_url. One place, because the three callers
 * below differ only in the port and the tail, and a URL that had to be
 * truncated is a different endpoint rather than a shorter one - so it is
 * refused here the way chan_path() refuses a truncated channel path. */
static int url_of(int port, const char *path, const char *tail)
{
    int n = (int) sizeof g_url;
    int w = put_str(g_url, n, "http://");
    w += put_str(g_url + w, n - w, g_ip);
    w += put_ch(g_url + w, n - w, ':');
    w += put_int(g_url + w, n - w, port);
    w += put_str(g_url + w, n - w, path);
    if (tail) {
        w += put_str(g_url + w, n - w, tail);
    }
    g_url[w] = 0;
    return w > 0 && w + 1 < n;
}

/* Which of the catalogue this TV has: nine GETs, once, then remembered.
 * samsung_tv.c's own comment carries why it is a fixed list and why it is
 * probed at setup and never again. A 404 body carries `"status":404`; an
 * installed app's carries its `"version"`, which is the one this scans for -
 * a body that is neither (an empty reply from a set that closed the socket)
 * counts as not installed rather than as an error, the same as native.
 *
 * Nine suspensions, not one. The shim's drive() loop is what makes that
 * ordinary rather than nine stalls: the module unwinds at each GET and the
 * panel goes on rendering between them. @req PLG-64 */
__attribute__((export_name("tv_apps")))
int tv_apps(int a, int b)
{
    (void) a;
    (void) b;
    if (!g_ip[0]) {
        tv_note("no address for the TV yet - open the channel first");
        return -1;
    }
    int mask = 0, answered = 0;
    for (int i = 0; i < N_APPS; i++) {
        if (!url_of(PORT_INFO, "/api/v2/applications/", APPS[i].id)) {
            return -1;
        }
        int n = https_get(g_url);
        if (n < 0) {
            continue;       /* this one did not answer; the rest still might */
        }
        answered++;
        https_body(g_body, (int) sizeof g_body);
        if (after(g_body, "\"version\"")) {
            mask |= 1 << i;
        }
    }
    /* Nothing answered at all is not "no apps installed" - it is a TV that is
     * not reachable on :8001, and writing a zero mask into `keep` for it would
     * make an offline probe look like a permanent answer. */
    if (!answered) {
        /* The capability's own reason, not a guess at one: "unreachable"
         * with no mechanism is the failure cap_https_why() exists to
         * prevent. Falls back to a plain sentence if it has nothing. */
        https_why(g_line, (int) sizeof g_line);
        tv_note(g_line[0] ? g_line : "the TV did not answer on :8001");
        return -1;
    }
    g_apps = mask;
    g_apps_known = 1;
    return mask;
}

/* One SOAP call on :9197, the envelope samsung_tv.c's soap() builds, and
 * tv_soap_value()'s scan for the answer. `want` is the element the reading is
 * inside. Returns the value through `out`, 1 on success. */
static int soap(const char *action, const char *want, int *out)
{
    if (!url_of(PORT_UPNP, "/upnp/control/RenderingControl1", 0)) {
        return 0;
    }
    /* cap_https_wasm_post's own "url|content_type|extra_header|body", body
     * last and unsplit because a SOAP envelope is free to hold a '|'. */
    int n = (int) sizeof g_post;
    int w = put_str(g_post, n, g_url);
    w += put_str(g_post + w, n - w, "|text/xml; charset=\"utf-8\"|SOAPACTION:\"");
    w += put_str(g_post + w, n - w,
                 "urn:schemas-upnp-org:service:RenderingControl:1#");
    w += put_str(g_post + w, n - w, action);
    w += put_str(g_post + w, n - w, "\"|<?xml version=\"1.0\"?>"
                 "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                 "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                 "<s:Body><u:");
    w += put_str(g_post + w, n - w, action);
    w += put_str(g_post + w, n - w,
                 " xmlns:u=\"urn:schemas-upnp-org:service:RenderingControl:1\">"
                 "<InstanceID>0</InstanceID><Channel>Master</Channel></u:");
    w += put_str(g_post + w, n - w, action);
    w += put_str(g_post + w, n - w, "></s:Body></s:Envelope>");
    g_post[w] = 0;
    if (w + 1 >= n) {
        return 0;       /* a truncated envelope is not a shorter one */
    }
    if (https_post(g_post) < 0) {
        return 0;
    }
    https_body(g_body, (int) sizeof g_body);
    /* tv_soap_value()'s own two steps: a fault carries <errorCode> and no
     * reading, and is refused before the scan so that a fault's own numbers
     * (401, 402) can never be read as a volume. */
    if (after(g_body, "<errorCode>")) {
        return 0;
    }
    int m = (int) sizeof g_line;
    int k = put_ch(g_line, m, '<');
    k += put_str(g_line + k, m - k, want);
    k += put_ch(g_line + k, m - k, '>');
    g_line[k] = 0;
    const char *p = after(g_body, g_line);
    if (!p) {
        return 0;
    }
    int ok = 0;
    int v = get_int(p, &ok);
    if (!ok) {
        return 0;       /* an element with no number in it is no reading */
    }
    *out = v;
    return 1;
}

/* poll_state(): volume and mute, read back because the remote channel never
 * says what a key did and a display that dead-reckons drifts the moment
 * anyone touches the real remote. Two suspensions. */
__attribute__((export_name("tv_volume")))
int tv_volume(int a, int b)
{
    (void) a;
    (void) b;
    int vol = 0, mute = 0;
    if (!g_ip[0] || !soap("GetVolume", "CurrentVolume", &vol) ||
        !soap("GetMute", "CurrentMute", &mute)) {
        tv_note("the TV did not answer the volume read");
        return -1;
    }
    g_volume = vol;
    g_muted = mute != 0;
    return vol;
}

/* CMD_LAUNCH: put an app on screen. `slot` is an index into APPS, handed in
 * as the export's own argument rather than through a second call the way the
 * key name is - it is one integer, and cap_wasm_call_i32 already carries two.
 * The socket's own ed.apps.launch is dead on 2021+ firmware (this plugin's
 * header), so this stays on :8001 even though the channel exists. */
__attribute__((export_name("tv_launch")))
int tv_launch(int slot, int b)
{
    (void) b;
    if (slot < 0 || slot >= N_APPS || !g_ip[0]) {
        return -1;
    }
    if (!url_of(PORT_INFO, "/api/v2/applications/", APPS[slot].id)) {
        return -1;
    }
    /* "url|content_type|extra_header|body", with no extra header and an empty
     * body - samsung_tv.c passes NULL for the header, which cap_https.c's own
     * apply_extra_header() treats identically to the empty field here. */
    int n = (int) sizeof g_post;
    int w = put_str(g_post, n, g_url);
    w += put_str(g_post + w, n - w, "|application/json||");
    g_post[w] = 0;
    int r = https_post(g_post);
    int m = (int) sizeof g_line;
    int k;
    if (r < 0) {
        k = put_str(g_line, m, APPS[slot].label);
        k += put_str(g_line + k, m - k, " did not launch");
        g_line[k] = 0;
        tv_note(g_line);
        return -1;
    }
    https_body(g_body, (int) sizeof g_body);
    /* native's own test: a 404 body is the TV saying it has no such app.
     * cap_https cannot report an HTTP status (its own header says so), so
     * the body is what there is to read. */
    int missing = after(g_body, "\"status\":404") != 0;
    k = put_str(g_line, m, APPS[slot].label);
    k += put_str(g_line + k, m - k, missing ? " did not launch" : " launched");
    g_line[k] = 0;
    tv_note(g_line);
    return missing ? -1 : 0;
}

/* ------------------------------------------------------------ in and out */

/* "ip|token|pin-hex|chan|pairing", handed in by the shim with
 * cap_wasm_call_with_text and read back through the one import every module
 * has. The token field arrives empty on every open before a fresh pairing has
 * told the shim otherwise (the shim's own credential is RAM-only and starts
 * at ""), so an empty field leaves g_token as tv_keep_restore() set it rather
 * than erasing a restored token on the first command of every session. */
__attribute__((export_name("tv_begin")))
void tv_begin(void)
{
    char cfg[400];
    char flag[8];
    char token_in[sizeof g_token];
    host_text(cfg, (int) sizeof cfg);
    const char *p = cfg;
    p = field(p, g_ip, (int) sizeof g_ip);
    p = field(p, token_in, (int) sizeof token_in);
    if (token_in[0]) {
        int w = put_str(g_token, (int) sizeof g_token, token_in);
        g_token[w] = 0;
    }
    p = field(p, g_pin, (int) sizeof g_pin);
    p = field(p, flag, (int) sizeof flag);
    g_chan = flag[0] - '0';
    field(p, flag, (int) sizeof flag);
    /* Not the incoming flag: the shim computes it from s_cred.token, which
     * is never itself restored from `keep` (only this module's own g_token
     * is, by tv_keep_restore) - so right after a reboot the shim always
     * believes pairing is still needed even when g_token just came back
     * with a good value. g_token's own presence is the ground truth this
     * module actually has; asking the shim to agree would mean restoring
     * the same value a second time on that side for no reason. */
    g_pairing = !g_token[0];
}

/* The other half of tv_begin's token field: the shim calls this with the
 * credential it just decided is current - s_cred.token, after
 * tv_pairing_apply() has run - because the freshly issued token is parsed by
 * tv_hello() on the shim's side (json-stream has no wasm32 -nostdlib build to
 * link against) and this module never otherwise learns its value. */
__attribute__((export_name("tv_token_set")))
void tv_token_set(void)
{
    host_text(g_token, (int) sizeof g_token);
}

/* Read back whatever `keep` holds for this TV: the ip a previous session
 * paired at, the token that pairing issued, and the app catalogue the probe
 * found. Called once, right after the module opens and before any command
 * reaches it - restoring g_token here is what lets a re-opened channel skip
 * the owner's "Allow" prompt instead of asking for it every session, and
 * restoring `apps` is what stops the nine-GET probe running again every
 * boot, which is the one thing samsung_tv.c's own comment says to do at
 * setup and never again.
 *
 * Three of samsung_tv.c's seven kept keys. `name` and `mac` come from
 * tv_info()'s device-info read, which this module has no bridge for (see the
 * https imports at the top of this file), so neither has a producer here to
 * restore for yet; `chan` is restored through tv_begin's own field, from the
 * shim's s_chan, rather than read twice; `pin` stays the shim's, beside the
 * tv_pairing_apply() that decides it. */
__attribute__((export_name("tv_keep_restore")))
void tv_keep_restore(void)
{
    int n = keep_select("ip");
    if (n >= 0 && n < (int) sizeof g_ip) {
        keep_read(g_ip, (int) sizeof g_ip);
    }
    n = keep_select_secret("token");
    if (n >= 0 && n < (int) sizeof g_token) {
        keep_read(g_token, (int) sizeof g_token);
    }
    n = keep_select("apps");
    if (n > 0 && n < (int) sizeof g_line) {
        keep_read(g_line, (int) sizeof g_line);
        int ok = 0;
        int mask = get_int(g_line, &ok);
        if (ok) {
            g_apps = mask;
            g_apps_known = 1;
        }
    }
}

/* "key|value" into `buf`, then the ordinary or secret write - the one shape
 * both writes below share, differing only in which key, which value and
 * which of keep_set/keep_set_secret answers for it. */
static void keep_persist_one(char *buf, int cap, const char *key,
                             const char *value, int secret)
{
    int w = put_str(buf, cap, key);
    w += put_ch(buf + w, cap - w, '|');
    w += put_str(buf + w, cap - w, value);
    buf[w] = 0;
    if (secret) {
        keep_set_secret(buf);
    } else {
        keep_set(buf);
    }
}

/* Two exports, not one: the shim calls this whenever a channel job pairs at
 * all (a fresh ip is worth keeping even on an already-known token), but
 * calls tv_keep_persist_token() only when tv_pairing_apply() says the
 * credential itself changed - the same discipline native samsung_tv.c's own
 * keep_save() already applies, so a TV that answers "still you" on every
 * routine reconnect does not rewrite the same secret into NVS every time. */
__attribute__((export_name("tv_keep_persist_ip")))
void tv_keep_persist_ip(void)
{
    char args[8 + sizeof g_ip];
    keep_persist_one(args, (int) sizeof args, "ip", g_ip, 0);
}

/* Called only once tv_token_set() has synced the token the shim decided on -
 * calling it any earlier would persist whatever g_token held before that
 * sync, which on a first pairing is nothing. */
__attribute__((export_name("tv_keep_persist_token")))
void tv_keep_persist_token(void)
{
    char sargs[8 + sizeof g_token];
    keep_persist_one(sargs, (int) sizeof sargs, "token", g_token, 1);
}

/* The catalogue, written only once the probe has actually run: samsung_tv.c's
 * keep_save() guards the same key on apps_known for the same reason, since a
 * zero written before any probe is indistinguishable on the way back in from
 * a TV with none of the nine installed. */
__attribute__((export_name("tv_keep_persist_apps")))
void tv_keep_persist_apps(void)
{
    if (!g_apps_known) {
        return;
    }
    char args[24];
    char v[12];
    int w = put_int(v, (int) sizeof v, g_apps);
    v[w] = 0;
    keep_persist_one(args, (int) sizeof args, "apps", v, 0);
}

/* What the shim reads back: the outcome, which channel answered, the two
 * counts the module kept of its own waiting, and what the `https` half found -
 * the catalogue mask (-1 for never probed, so a real mask of 0 is still
 * distinguishable) and the last volume read back. Returned the way plug_view
 * returns a document - offset in the high half, length in the low.
 *
 * Its own buffer now, not g_line: soap() builds the element it scans for in
 * g_line, and this is called right after a volume job settles. */
static char g_rep[160];

__attribute__((export_name("tv_report")))
unsigned long long tv_report(void)
{
    int n = (int) sizeof g_rep;
    int w = put_str(g_rep, n, "{\"result\":");
    w += put_int(g_rep + w, n - w, g_result);
    w += put_str(g_rep + w, n - w, ",\"chan\":");
    w += put_int(g_rep + w, n - w, g_chan);
    w += put_str(g_rep + w, n - w, ",\"opens\":");
    w += put_int(g_rep + w, n - w, g_opens);
    w += put_str(g_rep + w, n - w, ",\"recvs\":");
    w += put_int(g_rep + w, n - w, g_recvs);
    w += put_str(g_rep + w, n - w, ",\"apps\":");
    w += put_int(g_rep + w, n - w, g_apps_known ? g_apps : -1);
    w += put_str(g_rep + w, n - w, ",\"volume\":");
    w += put_int(g_rep + w, n - w, g_volume);
    w += put_str(g_rep + w, n - w, ",\"muted\":");
    w += put_int(g_rep + w, n - w, g_muted);
    w += put_str(g_rep + w, n - w, "}");
    g_rep[w] = 0;
    unsigned int off = (unsigned int) (unsigned long) g_rep;
    return ((unsigned long long) off << 32) | (unsigned long long) (unsigned) w;
}

/* Something else to ask this instance while it is logically blocked, and the
 * fingerprint read-out that proves the second half of an `open` came back.
 * tv_alive calls no import, so asyncify does not instrument it - and it
 * answering while chan_hello sits unwound is the difference between a
 * suspended module and a stalled panel. */
__attribute__((export_name("tv_alive")))
int tv_alive(int a, int b)
{
    (void) a;
    (void) b;
    return 7301;
}

__attribute__((export_name("tv_seen")))
unsigned long long tv_seen(void)
{
    int w = ws_seen(g_seen, (int) sizeof g_seen);
    unsigned int off = (unsigned int) (unsigned long) g_seen;
    return ((unsigned long long) off << 32) | (unsigned long long) (unsigned) w;
}

/* g_chan as a plain int, for the shim to read directly rather than pick back
 * out of tv_report()'s JSON - the value it was serialized from in the first
 * place. */
__attribute__((export_name("tv_chan")))
int tv_chan(int a, int b)
{
    (void) a;
    (void) b;
    return g_chan;
}
