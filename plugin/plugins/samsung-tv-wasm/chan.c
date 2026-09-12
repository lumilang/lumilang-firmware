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

/* The plugin's own two. `tv_hello` is samsung_proto.c's tv_parse_hello, called
 * on the host side because it parses JSON with cJSON and a module has no libc
 * for cJSON to be built against. It is a pure byte reduction either way - what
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

/* samsung_tv.c's chan_t, as the wire carries it. */
#define CHAN_UNKNOWN 0
#define CHAN_TLS     1
#define CHAN_PLAIN   2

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

static int open_args(int port, int tls, const char *pin)
{
    int n = (int) sizeof g_args;
    int w = put_str(g_args, n, g_ip);
    w += put_ch(g_args + w, n - w, '|');
    w += put_int(g_args + w, n - w, port);
    w += put_ch(g_args + w, n - w, '|');
    w += put_ch(g_args + w, n - w, tls ? '1' : '0');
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
static int chan_hello(int tls)
{
    int waited_ms = 0;
    (void) tls;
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

    open_args(PORT_WSS, 1, g_pin);
    int why = ws_open(g_args);
    g_opens++;
    if (why > 0) {
        g_chan = CHAN_TLS;
        int r = chan_hello(1);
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

    open_args(PORT_WS, 0, "");
    why = ws_open(g_args);
    g_opens++;
    if (why <= 0) {
        tv_note(why == -1 ? "the TV's remote channel is not answering"
                          : "the TV refused the remote channel");
        return R_UNREACHABLE;
    }
    g_chan = CHAN_PLAIN;
    int r = chan_hello(0);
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

/* ------------------------------------------------------------ in and out */

/* "ip|token|pin-hex|chan|pairing", handed in by the shim with
 * cap_wasm_call_with_text and read back through the one import every module
 * has. */
__attribute__((export_name("tv_begin")))
void tv_begin(void)
{
    char cfg[400];
    char flag[8];
    host_text(cfg, (int) sizeof cfg);
    const char *p = cfg;
    p = field(p, g_ip, (int) sizeof g_ip);
    p = field(p, g_token, (int) sizeof g_token);
    p = field(p, g_pin, (int) sizeof g_pin);
    p = field(p, flag, (int) sizeof flag);
    g_chan = flag[0] - '0';
    field(p, flag, (int) sizeof flag);
    g_pairing = flag[0] == '1';
}

/* What the shim reads back: the outcome, which channel answered, and the two
 * counts the module kept of its own waiting. Returned the way plug_view
 * returns a document - offset in the high half, length in the low. */
__attribute__((export_name("tv_report")))
unsigned long long tv_report(void)
{
    int n = (int) sizeof g_line;
    int w = put_str(g_line, n, "{\"result\":");
    w += put_int(g_line + w, n - w, g_result);
    w += put_str(g_line + w, n - w, ",\"chan\":");
    w += put_int(g_line + w, n - w, g_chan);
    w += put_str(g_line + w, n - w, ",\"opens\":");
    w += put_int(g_line + w, n - w, g_opens);
    w += put_str(g_line + w, n - w, ",\"recvs\":");
    w += put_int(g_line + w, n - w, g_recvs);
    w += put_str(g_line + w, n - w, "}");
    g_line[w] = 0;
    unsigned int off = (unsigned int) (unsigned long) g_line;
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
