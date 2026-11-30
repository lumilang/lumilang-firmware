/*
 * A Samsung Tizen TV, from the panel: the keys a remote is for, the apps
 * people actually open, a live volume, and a way to switch the set on and off.
 *
 * Which channel does what, and why
 * --------------------------------
 * The reference implementation measured four services on a 2021 set, and this
 * plugin uses each one for the thing it is good at rather than forcing
 * everything through one:
 *
 *   :8001 plain HTTP   `GET /api/v2/` for identity, power state and the Wi-Fi
 *                      MAC; `POST /api/v2/applications/<id>` to put an app on
 *                      screen. No session, no secret. The socket's own
 *                      `ed.apps.launch` is dead on 2021+ firmware, so launch
 *                      stays here even though the socket exists.
 *
 *   :9197 UPnP SOAP    `GetVolume` / `GetMute`, read back after every key.
 *                      The remote channel is write-only - it never says
 *                      whether a key did anything - and a display that
 *                      dead-reckons volume from what it sent drifts the moment
 *                      anyone touches the real remote.
 *
 *   :8002 wss          The remote-control channel: every key, including
 *                      KEY_POWER. This is the only route to channel up/down,
 *                      the arrows, OK, back and power off, which is why it is
 *                      here at all. It needs a pairing token that the owner
 *                      grants once by accepting a prompt on the TV, and TLS
 *                      against a certificate the TV made for itself; see
 *                      "Trusting the TV" below. Older sets offer the same
 *                      channel in the clear on :8001; that is used only for a
 *                      set that has never once answered on :8002.
 *
 *   Wake-on-LAN        Power ON. A TV in standby has its network stack down,
 *                      so there is no socket to send KEY_POWERON over
 *                      (KEYS.md: it is a trap). The asymmetry is the whole
 *                      design: a magic packet to wake, the paired channel for
 *                      everything else including off.
 *
 * Trusting the TV
 * ---------------
 * The TV's certificate is self-signed, so the root store cannot vouch for it
 * and cap_tls, correctly, has no knob to skip that. What identifies the TV is
 * the owner: they accept this panel on the TV screen, and the TV then issues
 * a token. So the plugin pins at that moment - it stores, next to the token,
 * the SHA-256 of the certificate the TV presented on the connection that got
 * the token - and every later connection must present the same certificate or
 * is refused before the token is sent. The first connection trusts the network
 * once; every one after trusts only the TV that was paired with. A TV whose
 * certificate changed is a message on screen and a "pair again" button, never
 * a silent reconnect. Once a set has answered on :8002, the plaintext channel
 * is never tried for it again, so nothing on the segment can downgrade it.
 *
 * The token is a credential (BIZ-4). It goes through the `keep` capability
 * as a secret and nowhere else: not in a log line, not in the @@ console
 * output, not in the state handed to the renderer, and not through
 * cap_keep_get, which refuses it. Nothing in this firmware prints it. The one
 * call that can read it back is cap_keep_get_secret, which is why the list of
 * places a credential is read in this project is a grep for one name and is
 * printed by test_boundaries.py on every run.
 *
 * It is still readable by code running on this device - under PLG-1 the set
 * is one image with one address space, and this capability makes the reach
 * refusable at compose time, not impossible at run time - and by anyone who
 * can read the flash chip, because NVS is plaintext unless flash encryption
 * is on, which is the panel's decision and is currently off.
 *
 * Pairing is a flow, not a call
 * -----------------------------
 * Somebody has to be standing at the TV. The screen says what it is waiting
 * for and how long it will wait, counts down, and ends in one of: paired,
 * refused (with the TV's reason), no answer, or the TV closed the connection.
 * Nothing here ends in "nothing happened" (DEV-9).
 *
 * Waking, honestly
 * ----------------
 * A magic packet has no reply. So sending one moves the screen to "waking",
 * not to "on", and the worker then asks :8001 every two seconds until the TV
 * answers or forty-five seconds pass. The MAC comes from the TV itself
 * (`wifiMac` in the device info) the first time it is reached, and is kept in
 * NVS next to the address and name, because the moment it is needed is
 * precisely the moment the TV cannot be asked. A panel that has never met the
 * TV while it was on has no MAC and says so, in words, on screen.
 *
 * What the bench cannot show: the mock's certificate is not a Samsung one,
 * its handshake is instant where a TV's takes a second or two over WiFi, it
 * never refuses a pairing (it has no "Deny"), and it drops KEY_POWER on the
 * floor where a TV goes dark. Each of those is on the first-contact list.
 *
 * Nothing here runs on the UI task. Every socket lives inside a job the
 * runtime runs on its own worker (PLG-31); the UI task takes a published
 * snapshot and redraws. A TV that is off, unplugged or moved to another
 * network is a note on the status line, never a crash and never a screen that
 * stops updating.
 *
 * This plugin used to own the most operating system of the five: a task, a
 * mutex, an eight-deep command queue and a dirty flag. None of them are here.
 * The mutex went because s_tv is written only inside a job and read only from
 * a published copy, so there are two owners and no sharing. The queue went to
 * the UI task, where it needs no lock at all - it was never a cross-thread
 * queue by necessity, it was a list of taps waiting their turn, and that is
 * what it still is. The task went to the runtime.
 *
 * One behaviour did change and is worth stating rather than discovering. The
 * worker used to keep polling while this app was off screen, so a TV somebody
 * switched on with its own remote was already known about by the time you came
 * back. Wakeups now reach the app that owns the screen, so polling stops when
 * you leave and the first tick after you return asks again. What that costs is
 * one poll cycle of staleness on re-entry, against a radio that is quiet while
 * nobody is looking; the screen says how old a reading is either way (PLG-16),
 * which is why the trade is affordable.
 */
/* @req PLG-19 */
/* @req PLG-21 */
/* @req PLG-16 */
/* @req PLG-2 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "cap_control.h"
#include "cap_https.h"
#include "cap_keep.h"
#include "cap_ssdp.h"
#include "cap_tcp.h"
#include "cap_wol.h"
#include "cap_ws.h"
#include "https_json.h"
#include "plug.h"
#include "samsung_proto.h"

static const char *TAG = "samsung";

/* One document per state, and which_page() picks. They used to be one file
 * carrying all five pages with four of them `hidden`, which built every page
 * on every render: 83 widgets against a ceiling of 76, and the remote could
 * not be opened at all (#46). The names are the ones CMakeLists.txt embeds -
 * IDF's EMBED_TXTFILES and the host harness's .incbin stub derive these
 * symbols from the file names, so the three move together. */
extern const char tv_keys_start[]    asm("_binary_samsung_tv_keys_lumi_json_start");
extern const char tv_pairing_start[] asm("_binary_samsung_tv_pairing_lumi_json_start");
extern const char tv_offline_start[] asm("_binary_samsung_tv_offline_lumi_json_start");

/* Where the TV's services live. Fixed by Samsung, verified by the reference
 * against a real set and reproduced by its mock. */
#define PORT_INFO   8001
#define PORT_WS     8001    /* the remote channel in the clear, older sets */
#define PORT_WSS    8002    /* the remote channel over TLS, 2018+ */
#define PORT_UPNP   9197

/* The channel's path, this panel's name in the TV's prompt and the key
 * message itself are in samsung_proto.c, where a host test can see them. */

/* How long a probe of :8001 may take. The reference missed a real TV at
 * 350 ms and found it at 400 ms; WiFi deserves the margin. */
#define PROBE_MS    600

/* The worker's cadence: how often it reads volume back while the TV answers,
 * how often it asks whether a woken TV has come up, and how long it keeps
 * asking before it gives up and says so. */
#define POLL_MS         3000
#define WAKE_POLL_MS    2000
#define WAKE_GIVEUP_MS  45000
#define RESEARCH_MS     30000

/* Pairing: how long the owner has to reach the TV remote and choose Allow,
 * and how long a TV that already knows the token gets to say hello. */
#define PAIR_WAIT_MS    30000
#define HELLO_WAIT_MS   5000
#define CHAN_OPEN_MS    5000

/* The catalogue the reference verified. There is no "list apps" endpoint on
 * this firmware, so the panel probes these and keeps the ones that answer
 * 200. Ids are stable across sets of a generation. The name is the panel's
 * word for it, not the TV's - the TV calls Spotify "Spotify – Musik und
 * Podcasts", which does not fit a 7 mm key. */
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
#define N_APPS (sizeof(APPS) / sizeof(APPS[0]))
/* The view has nine app keys; the two states line up by construction. */
#define N_SLOTS 9

/* The keys the view offers are TV_KEYS in samsung_proto.c, next to the
 * message they become; the verb-to-key decision is one the host test asks. */

typedef enum {
    PH_SEARCH,      /* looking: cached address first, then the segment */
    PH_ONLINE,      /* :8001 and :9197 answer; volume is being read back */
    PH_OFFLINE,     /* nothing answers, and the screen says so */
    PH_WAKING,      /* magic packet sent; not "on" until the TV says so */
} phase_t;

/* Which remote channel this TV has been seen to offer. TLS is sticky: a set
 * that answered on :8002 once is never asked in the clear again. */
typedef enum { CHAN_UNKNOWN = 0, CHAN_TLS = 1, CHAN_PLAIN = 2 } chan_t;

typedef enum {
    PAIR_NONE,          /* no token: keys need the owner's say-so first */
    PAIR_WAITING,       /* prompt is (should be) on the TV; counting down */
    PAIR_OK,            /* token held */
    PAIR_REFUSED,       /* the TV said no, or closed without answering */
    PAIR_CERT_CHANGED,  /* the pinned certificate is not what the TV shows now */
} pair_t;

typedef enum {
    CMD_KEY, CMD_WAKE, CMD_SEARCH, CMD_LAUNCH, CMD_PAIR,
} cmd_kind_t;
typedef struct { cmd_kind_t kind; int arg; } cmd_t;

/* Everything the screen shows. There are two of these and they are not a
 * lock: s_tv is written only inside a job, s_ui only on the UI task, and the
 * only thing that crosses is one plug_publish() the runtime copies. Kept small
 * because plug_refresh() takes a static buffer - and because it is now copied
 * across a boundary rather than read through a mutex. */
typedef struct {
    phase_t  phase;
    char     name[32];
    char     ip[16];
    uint8_t  mac[6];
    bool     has_mac;
    int      volume;
    bool     muted;
    int64_t  seen_us;        /* when the TV last answered; 0 for never */
    uint16_t installed;      /* bitmask over APPS */
    bool     apps_known;     /* the catalogue has been probed once */
    chan_t   chan;
    pair_t   pair;
    char     note[96];       /* the status line: what happened last */
} tv_t;

static tv_t     s_tv;                 /* the job's */
static tv_t     s_ui;                 /* the UI task's */
static bool     s_open;               /* this app owns the screen */
static int64_t  s_wake_started_us;
static bool     s_expect_off;         /* KEY_POWER went out; silence is success */

/* Taps waiting their turn, on the UI task and touched by nothing else.
 * This is the old eight-deep command queue, in the one place that needs no
 * lock to hold it. A tap is submitted when the worker is free and lands here
 * when it is not; the tick that a published result brings offers the next one.
 * Eight, as before, and a ninth is dropped and said out loud - a remote whose
 * buttons silently queue for a minute is worse than one that says it is
 * behind. */
#define PEND_MAX 8
static void *s_pend[PEND_MAX];
static int   s_pend_n;

/* Worker-only: the credential and the open channel. Deliberately outside
 * tv_t so that the snapshot the UI copies never carries them. */
static tv_pairing_t s_cred;
static cap_ws_t    *s_ws;

/* UI-only: which key, if any, is waiting for its second tap. KEYS.md: Power
 * and Source "ruin someone's evening if a rotary encoder brushes them", so on
 * a 7 mm key they take two taps within ARM_MS - the first turns the key into a
 * question, the second answers it. Anything else on the grid is harmless.
 *
 * There is no s_page any more. The three key pages were one grid of
 * twenty-seven keys cut into screenfuls because the screen is small, and they
 * are now one wrapped, scrolling flow that fills whatever glass it is on. What
 * is left is two genuine states - pairing and offline - and which_page()
 * decides between them from the TV, not from a button somebody tapped. */
static int      s_armed = -1;
static int64_t  s_armed_us;
#define ARM_MS 4000

/* The control channel's mailbox to the UI task. @req PLG-52
 *
 * A verb's handler (tv_ctrl_handle() below) runs on whichever task fed the
 * line - the console reader, a transport plugin's own task, and a panel
 * composing more than one transport (this plugin's whole reason to exist:
 * "MQTT, a console ... can drive a paired TV") makes those genuinely two
 * different tasks that can both reach here - never the UI task. post() and
 * plug_submit() are documented as UI-task-only (plug.h): post() pushes
 * s_pend[] with no lock, and plug_submit() resolves this plugin's job slot
 * from whichever app plug.c currently has on screen. A second, uncoordinated
 * caller of either would race the UI task's own queue or submit a job under
 * a different app's slot. So a verb writes a command here instead, and
 * tick() - already the UI task, already running every pass while this
 * plugin is open - is what calls post().
 *
 * A small bounded queue, not one slot: PLG-52 originally kept one slot,
 * last-write-wins, the same trade ctrl_channel.c's g_board_pointer makes for
 * MOVE. That held for a pointer where only the newest value is ever
 * meaningful; it does not hold here, where two distinct commands (KEY
 * VOLUP then KEY VOLDOWN, say) arriving in the same LVGL pass (~30 ms) - a
 * plausible scripted burst over a control-channel transport, not only a
 * hypothetical - silently dropped the first one. CTRL_MBOX_MAX gives it the
 * same shape s_pend[] already has for locally-generated taps: bounded, and
 * a command that would overflow it is refused loudly (@@ERR) rather than
 * overwriting one still waiting to be drained, the same "say it is behind"
 * choice post() already makes for s_pend[].
 *
 * The queue is still written and read as whole slots inside one critical
 * section, for the reason the single-slot version needed one: two feeding
 * tasks each mid-write could otherwise interleave a kind from one call with
 * the arg from another, which is corruption, not a queueing trade.
 * cap_control_critical_enter()/_exit() close that window; a plugin may not
 * reach freertos/ directly to do this itself (PLG-31, test_boundaries.py),
 * so cap_control - already this file's dependency for PLG-52's verbs -
 * exposes it the same way it exposes everything else a plugin needs from
 * the core. */
#define CTRL_MBOX_MAX 4
static volatile cmd_kind_t s_ctrl_kind[CTRL_MBOX_MAX];
static volatile int        s_ctrl_arg[CTRL_MBOX_MAX];
static volatile uint8_t    s_ctrl_head;   /* next slot tick() drains */
static volatile uint8_t    s_ctrl_n;      /* how many are waiting */

#define STATE_MAX 1024

/* ----------------------------------------------------------- keeping ----- */

/* Where the TV was, what it is called, which apps it has, and the pairing:
 * the token the owner granted and the certificate that was on the wire when
 * they did.
 *
 * This block used to include nvs.h and call ESP-IDF's key/value API with a
 * namespace of its own choosing. That was not untidiness, it was a hole:
 * nvs_open checks nothing it is handed, so the same three lines that keep a
 * pairing token would have read the panel's Wi-Fi password out of the `wifi`
 * namespace (panel/main/panel_wifi.c keeps it there, in the clear). The
 * capability `keep` is the sanctioned version of what this needed all along -
 * a namespace assigned from this plugin's id rather than named by it, a
 * quota, and a marker that stops an ordinary read ever returning the token.
 * PLG-25.
 *
 * `keep` stores text, so the two byte arrays are hex here. That is what a
 * six-function surface asks for and it is the right way round: six bytes of
 * MAC and thirty-two of digest cost a printf each, and a capability with a
 * type system in it would have been a second NVS under a better name.
 */

/* The value buffer every conversion below borrows. The longest thing that
 * goes through it is the pinned digest as hex, at sixty-four characters. */
#define KEEPBUF 80

static void hex_of(const uint8_t *b, size_t n, char *out)
{
    static const char D[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2]     = D[b[i] >> 4];
        out[i * 2 + 1] = D[b[i] & 0x0f];
    }
    out[n * 2] = '\0';
}

/* True only for exactly `n` bytes of hex. A short or corrupted entry is
 * absent rather than a MAC with rubbish in the last two octets. */
static bool un_hex(const char *s, uint8_t *b, size_t n)
{
    if (!s || strlen(s) != n * 2) {
        return false;
    }
    for (size_t i = 0; i < n * 2; i++) {
        char c = s[i];
        int v = (c >= '0' && c <= '9') ? c - '0'
              : (c >= 'a' && c <= 'f') ? c - 'a' + 10
              : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) {
            return false;
        }
        if (i % 2 == 0) {
            b[i / 2] = (uint8_t) (v << 4);
        } else {
            b[i / 2] |= (uint8_t) v;
        }
    }
    return true;
}

static void keep_load(void)
{
    char v[KEEPBUF];

    if (cap_keep_get(CAP_KEEP_ID, "ip", s_tv.ip, sizeof(s_tv.ip)) != ESP_OK) {
        s_tv.ip[0] = '\0';        /* first boot: nothing kept is not a failure */
    }
    if (cap_keep_get(CAP_KEEP_ID, "name", s_tv.name, sizeof(s_tv.name)) != ESP_OK) {
        s_tv.name[0] = '\0';
    }
    if (cap_keep_get(CAP_KEEP_ID, "mac", v, sizeof(v)) == ESP_OK) {
        s_tv.has_mac = un_hex(v, s_tv.mac, sizeof(s_tv.mac));
    }
    if (cap_keep_get(CAP_KEEP_ID, "apps", v, sizeof(v)) == ESP_OK) {
        s_tv.installed = (uint16_t) strtoul(v, NULL, 10);
        s_tv.apps_known = true;
    }
    if (cap_keep_get(CAP_KEEP_ID, "chan", v, sizeof(v)) == ESP_OK) {
        s_tv.chan = (chan_t) strtoul(v, NULL, 10);
    }

    /* The token is the credential, and this is the one call in the project
     * that can produce one. Any failure at all - never written, refused, too
     * long for the buffer - leaves this panel unpaired and asking the owner,
     * which is the only safe reading of "I could not get the token".
     *
     * The pinned digest beside it is deliberately not a secret. It is the
     * hash of a certificate the TV shows to anybody who connects, so keeping
     * it write-only would buy nothing and would blunt the distinction in the
     * one plugin that demonstrates it. */
    if (cap_keep_get_secret(CAP_KEEP_ID, "token", s_cred.token,
                            sizeof(s_cred.token)) == ESP_OK && s_cred.token[0]) {
        s_tv.pair = PAIR_OK;
    } else {
        s_cred.token[0] = '\0';
    }
    if (cap_keep_get(CAP_KEEP_ID, "pin", v, sizeof(v)) == ESP_OK) {
        s_cred.has_pin = un_hex(v, s_cred.pin, sizeof(s_cred.pin));
    }
}

static void keep_save(void)
{
    char v[KEEPBUF];
    esp_err_t err = ESP_OK, e;

    e = cap_keep_set(CAP_KEEP_ID, "ip", s_tv.ip);
    if (e != ESP_OK) { err = e; }
    e = cap_keep_set(CAP_KEEP_ID, "name", s_tv.name);
    if (e != ESP_OK) { err = e; }

    if (s_tv.has_mac) {
        hex_of(s_tv.mac, sizeof(s_tv.mac), v);
        e = cap_keep_set(CAP_KEEP_ID, "mac", v);
        if (e != ESP_OK) { err = e; }
    }
    if (s_tv.apps_known) {
        snprintf(v, sizeof(v), "%u", (unsigned) s_tv.installed);
        e = cap_keep_set(CAP_KEEP_ID, "apps", v);
        if (e != ESP_OK) { err = e; }
    }
    snprintf(v, sizeof(v), "%u", (unsigned) s_tv.chan);
    e = cap_keep_set(CAP_KEEP_ID, "chan", v);
    if (e != ESP_OK) { err = e; }

    e = s_cred.token[0] ? cap_keep_set_secret(CAP_KEEP_ID, "token", s_cred.token)
                        : cap_keep_erase(CAP_KEEP_ID, "token");
    if (e != ESP_OK) { err = e; }

    if (s_cred.has_pin) {
        hex_of(s_cred.pin, sizeof(s_cred.pin), v);
        e = cap_keep_set(CAP_KEEP_ID, "pin", v);
    } else {
        e = cap_keep_erase(CAP_KEEP_ID, "pin");
    }
    if (e != ESP_OK) { err = e; }

    if (err != ESP_OK) {
        /* A panel that cannot remember still works; it searches every boot
         * and asks the owner to pair every boot. Say so, with the error's
         * name and never a value - the token does not reach a log line. */
        ESP_LOGW(TAG, "keep refused (%s); the TV and the pairing will not "
                      "survive a reboot", esp_err_to_name(err));
    }
}

/* ----------------------------------------------------------- helpers ----- */

/* Hand the snapshot over. Called from inside a job and from nowhere else; the
 * runtime copies it, and drops it if this app has left the screen since the
 * job was submitted. What used to be `s_dirty = true` under a mutex.
 *
 * s_cred and s_ws are deliberately outside tv_t, so the token cannot reach the
 * UI task, a log line or the renderer by travelling in a snapshot. */
static void tell(void)
{
    plug_publish(&s_tv, sizeof(s_tv));
}

/* Set the status line and hand it over. Called on the worker.
 * Nothing that reaches this function may carry the token. */
static void note(const char *fmt, ...)
{
    char buf[sizeof(s_tv.note)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    memcpy(s_tv.note, buf, sizeof(buf));
    tell();
}

static void set_pair(pair_t p)
{
    s_tv.pair = p;
    tell();
}

static void set_chan(chan_t c)
{
    if (s_tv.chan == c) {
        return;
    }
    s_tv.chan = c;
    keep_save();
}

/* ----------------------------------------------------------- the TV ------ */

/* GET :8001/api/v2/ and take what the screen needs from it. This is also the
 * "is it a Samsung TV at all" test discovery applies to each candidate: a
 * device that answers on 8001 with a JSON `device` carrying a `modelName` is
 * one; anything else is not. Returns true when the TV answered and is on.
 *
 * PLG-19's regression here (a real TV's 1276-byte reply refused whole by a
 * 1024-byte buffer, "no TVs found") was fixed once already (#459, growing
 * the buffer to 4096) and closed for real by #456/PLG-58/PLG-59: there is
 * no buffer any more to be the wrong size for the *next* measurement -
 * https_json_get() streams the reply through json-stream's path-query
 * engine and only ever holds the four fields below, regardless of how
 * large a future firmware's answer grows. The static 4096-byte `body[]`
 * this function used to keep off lvgl_task's stack (UI-15's own
 * virtualised-scroll path already spends the rest of its 12288 bytes) is
 * gone with it - https_json_value_t's own buffers are HTTPS_JSON_VALUE_MAX
 * (256 B) each, four of them on this call's own frame. */
static bool tv_info(const char *ip)
{
    char url[64];
    snprintf(url, sizeof(url), "http://%s:%d/api/v2/", ip, PORT_INFO);

    static const char *const paths[] = {
        "/device/modelName", "/device/name", "/device/wifiMac",
        "/device/PowerState",
    };
    https_json_value_t out[4] = {0};
    if (https_json_get(url, paths, out, 4) != ESP_OK) {
        return false;
    }
    /* Same gate tv_parse_device() used to be: no modelName, not a TV. */
    if (!out[0].found) {
        return false;
    }
    const char *name = (out[1].found && out[1].len) ? out[1].buf : out[0].buf;
    /* A bounded copy, not snprintf("%s", name): HTTPS_JSON_VALUE_MAX (256)
     * is genuinely wider than s_tv.name (32) - unlike tv_device_t's own
     * name[32] this replaces, which GCC could prove fit - so this is where
     * that truncation, always possible in principle, actually gets bounded
     * rather than warned about and ignored. */
    size_t name_len = strlen(name);
    if (name_len >= sizeof(s_tv.name)) {
        name_len = sizeof(s_tv.name) - 1;
        while (name_len && (name[name_len] & 0xc0) == 0x80) {
            name_len--;   /* between letters: half a UTF-8 letter refuses the whole state */
        }
    }
    memcpy(s_tv.name, name, name_len);
    s_tv.name[name_len] = '\0';
    if (out[2].found) {
        uint8_t mac[6];
        if (tv_parse_mac(out[2].buf, mac)) {
            memcpy(s_tv.mac, mac, sizeof(s_tv.mac));
            s_tv.has_mac = true;
        }
    }
    /* A set in standby may keep 8001 open and still refuse everything else
     * (reference finding 6), so "answered" is not "on"; a set too old to
     * report PowerState answered only because it is on - the same reading
     * tv_parse_device() gave this. */
    bool on = !out[3].found || strcmp(out[3].buf, "on") == 0;
    if (on) {
        s_tv.seen_us = esp_timer_get_time();
    }
    return on;
}

/* One SOAP call on :9197, the same envelope the reference's `upnp()` builds.
 * The reply is read by tv_soap_value, which says why it scans instead of
 * parsing. */
static bool soap(const char *action, const char *want, int *out)
{
    char url[64], body[512], hdr[128], reply[1024];
    snprintf(url, sizeof(url), "http://%s:%d/upnp/control/RenderingControl1",
             s_tv.ip, PORT_UPNP);
    snprintf(hdr, sizeof(hdr),
             "SOAPACTION:\"urn:schemas-upnp-org:service:RenderingControl:1#%s\"",
             action);
    snprintf(body, sizeof(body),
             "<?xml version=\"1.0\"?>"
             "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
             "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
             "<s:Body><u:%s xmlns:u=\"urn:schemas-upnp-org:service:RenderingControl:1\">"
             "<InstanceID>0</InstanceID><Channel>Master</Channel></u:%s>"
             "</s:Body></s:Envelope>", action, action);
    size_t len = 0;
    if (cap_https_post(url, "text/xml; charset=\"utf-8\"", hdr, body,
                       reply, sizeof(reply), &len) != ESP_OK) {
        return false;
    }
    return tv_soap_value(reply, want, out);
}

/* Read volume and mute back. See the header: the channel never says what a
 * key did, so the TV is asked. */
static bool poll_state(void)
{
    int vol = 0, mute = 0;
    if (!soap("GetVolume", "CurrentVolume", &vol)) {
        return false;
    }
    if (!soap("GetMute", "CurrentMute", &mute)) {
        return false;
    }
    s_tv.volume = vol;
    s_tv.muted = mute != 0;
    s_tv.seen_us = esp_timer_get_time();
    tell();
    return true;
}

/* Which of the catalogue this TV has. Nine GETs, once, then remembered:
 * the reference's advice is to probe at setup and never again. A 404 body
 * carries `"status":404`; an installed app's carries its `"version"`. */
static void probe_apps(void)
{
    uint16_t mask = 0;
    for (size_t i = 0; i < N_APPS; i++) {
        char url[96], body[512];
        size_t len = 0;
        snprintf(url, sizeof(url), "http://%s:%d/api/v2/applications/%s",
                 s_tv.ip, PORT_INFO, APPS[i].id);
        if (cap_https_get(url, body, sizeof(body), &len) == ESP_OK &&
            strstr(body, "\"version\"")) {
            mask |= (uint16_t) (1u << i);
        }
    }
    s_tv.installed = mask;
    s_tv.apps_known = true;
    keep_save();
    tell();
}

/* ------------------------------------------------------ the channel ------ */

static void chan_close(void)
{
    if (s_ws) {
        cap_ws_close(s_ws);
        s_ws = NULL;
    }
}

/* Take the TV's first message. It is `ms.channel.connect` once the TV is
 * happy - carrying a token when it just issued one - or
 * `ms.channel.unauthorized` when the owner said no. A TV that knows the
 * token answers at once; one that does not is showing its prompt, whether
 * or not this side expected one (a TV reset forgets pairings), so silence
 * longer than a hello takes is reported as "choose Allow" and waited out for
 * the same thirty seconds. Returns true on connect. */
static bool chan_hello(bool pairing, bool tls, const uint8_t seen[32])
{
    int waited_ms = 0;
    char msg[1024];
    while (waited_ms < PAIR_WAIT_MS) {
        int left_s = (PAIR_WAIT_MS - waited_ms + 999) / 1000;
        if (pairing) {
            note("allow this panel on the TV screen - %ds left", left_s);
        } else if (waited_ms >= HELLO_WAIT_MS) {
            note("the TV is asking again - choose Allow on its screen, %ds left", left_s);
        }
        int n = cap_ws_recv(s_ws, msg, sizeof(msg), 1000);
        if (n < 0) {
            if (tv_pairing_apply(&s_cred, TV_OUTCOME_CLOSED, NULL, tls, NULL)) {
                keep_save();
            }
            note("the TV closed the connection before answering - pair again");
            set_pair(PAIR_REFUSED);
            return false;
        }
        if (n == 0) {
            waited_ms += 1000;
            continue;
        }
        char issued[TV_TOKEN_LEN];
        switch (tv_parse_hello(msg, issued, sizeof(issued))) {
        case TV_HELLO_CONNECT:
            /* When the TV just issued a token the owner said yes on its
             * screen, the credential changes, and it goes to NVS and to
             * nothing else: what is logged is that it happened, not what
             * it is. */
            if (tv_pairing_apply(&s_cred, TV_OUTCOME_CONNECT, issued, tls, seen)) {
                keep_save();
                ESP_LOGI(TAG, "paired: the TV issued a token (%s)",
                         tls ? "certificate pinned" : "plaintext channel");
                note("paired with %s", s_tv.name);
            }
            set_pair(PAIR_OK);
            return true;
        case TV_HELLO_UNAUTHORIZED:
            if (tv_pairing_apply(&s_cred, TV_OUTCOME_UNAUTHORIZED, NULL, tls, NULL)) {
                keep_save();
            }
            set_pair(PAIR_REFUSED);
            note("the TV refused this panel - choose Allow on its screen and pair again");
            return false;
        case TV_HELLO_NOISE:
            /* Timeouts, client lists: noise while waiting. */
            break;
        }
    }
    /* Thirty seconds of a prompt nobody answered: tv_pairing_apply says
     * what that does to the stored token, and why. */
    if (tv_pairing_apply(&s_cred, TV_OUTCOME_TIMEOUT, NULL, tls, NULL)) {
        keep_save();
    }
    set_pair(PAIR_REFUSED);
    note("no answer from the TV in 30 s - was the prompt accepted?");
    return false;
}

/* Open the remote channel. With a token this is silent; without one the TV
 * puts its prompt up and `pairing` is true. Returns true with s_ws open. */
static bool chan_open(bool pairing)
{
    chan_close();
    /* The token rides in the URL, which is why cap_ws never logs the path. */
    char path[128];
    if (!tv_channel_path(s_cred.token, path, sizeof(path))) {
        note("the TV's token does not fit the channel path");
        return false;
    }

    /* :8002 first, always; a refused connect costs nothing on a set without
     * it. :8001 is tried only for a set that has never answered on :8002 -
     * a pinned TV whose :8002 is silent is reported, not downgraded. */
    bool try_plain = s_tv.chan != CHAN_TLS;
    uint8_t seen[32] = { 0 };
    cap_ws_err_t why = CAP_WS_UNREACHABLE;

    {
        s_ws = cap_ws_open(s_tv.ip, PORT_WSS, path,
                           s_cred.has_pin ? CAP_WS_TLS_PINNED : CAP_WS_TLS_TOFU,
                           s_cred.pin, seen, CHAN_OPEN_MS, &why);
        if (s_ws) {
            set_chan(CHAN_TLS);
            if (!chan_hello(pairing, true, seen)) {
                chan_close();
                return false;
            }
            return true;
        }
        if (why == CAP_WS_PIN_MISMATCH) {
            set_pair(PAIR_CERT_CHANGED);
            /* Short: the header holds three lines on the small panel and
             * the volume is appended; the note under the button explains. */
            note("certificate changed - pair again to trust it");
            return false;
        }
        if (why != CAP_WS_UNREACHABLE) {
            note(why == CAP_WS_TLS_FAILED ? "the TV's secure channel would not handshake"
                                          : "the TV refused the remote channel");
            return false;
        }
        if (!try_plain) {
            note("the TV's secure channel is not answering");
            return false;
        }
    }
    s_ws = cap_ws_open(s_tv.ip, PORT_WS, path, CAP_WS_PLAIN, NULL, NULL, CHAN_OPEN_MS, &why);
    if (!s_ws) {
        note(why == CAP_WS_UNREACHABLE ? "the TV's remote channel is not answering"
                                       : "the TV refused the remote channel");
        return false;
    }
    set_chan(CHAN_PLAIN);
    if (!chan_hello(pairing, false, NULL)) {
        chan_close();
        return false;
    }
    return true;
}

/* One key, as the reference sends it. The TV answers nothing, valid key or
 * not, so success here means "delivered", and the volume poll afterwards is
 * how the screen learns what happened. */
static bool send_key(const char *key)
{
    if (!s_cred.token[0]) {
        note("keys need pairing first");
        return false;
    }
    if (!s_ws && !chan_open(false)) {
        return false;
    }
    char msg[192];
    if (!tv_key_message(key, msg, sizeof(msg))) {
        return false;
    }
    if (cap_ws_send(s_ws, msg) < 0) {
        /* A channel the TV dropped while nobody was pressing anything is
         * routine; one more try with a fresh connection before giving up. */
        if (!chan_open(false) || cap_ws_send(s_ws, msg) < 0) {
            chan_close();
            note("the remote channel dropped - key not sent");
            return false;
        }
    }
    /* Drain whatever the TV volunteers (pings are answered inside recv), so
     * a quiet connection stays alive between keys. */
    char sink[256];
    if (cap_ws_recv(s_ws, sink, sizeof(sink), 30) < 0) {
        chan_close();
    }
    return true;
}

/* --------------------------------------------------------- discovery ----- */

typedef struct { char hosts[6][16]; int n; } hosts_t;

/* Collect distinct hosts from whatever answers `ssdp:all`. The Samsung
 * search target every guide names returns nothing on this firmware; the
 * wildcard does. Filtering happens afterwards, by asking :8001. */
static bool on_hit(const char *location, const char *usn, void *user)
{
    (void) usn;
    hosts_t *h = user;
    const char *p = strstr(location, "://");
    if (!p) {
        return true;
    }
    p += 3;
    size_t n = strcspn(p, ":/");
    if (n == 0 || n >= sizeof(h->hosts[0])) {
        return true;
    }
    for (int i = 0; i < h->n; i++) {
        if (strncmp(h->hosts[i], p, n) == 0 && h->hosts[i][n] == '\0') {
            return true;
        }
    }
    memcpy(h->hosts[h->n], p, n);
    h->hosts[h->n][n] = '\0';
    h->n++;
    return h->n < (int) (sizeof(h->hosts) / sizeof(h->hosts[0]));
}

static void go_online(void)
{
    s_tv.phase = PH_ONLINE;
    s_expect_off = false;
    keep_save();
    if (!s_tv.apps_known) {
        note("%s answered - checking which apps it has", s_tv.name);
        probe_apps();
    }
    poll_state();
    note("%s is on", s_tv.name);
}

static void go_offline(const char *why)
{
    chan_close();
    s_tv.phase = PH_OFFLINE;
    note("%s", why);
}

/* Find the TV: the remembered address first, because it is right nearly
 * every time and costs one probe; the segment only when it is not. */
static void find_tv(void)
{
    note("looking for the TV");
    if (s_tv.ip[0]) {
        if (cap_tcp_probe(s_tv.ip, PORT_INFO, PROBE_MS) >= 0 && tv_info(s_tv.ip)) {
            go_online();
            return;
        }
    }
    hosts_t h = { .n = 0 };
    cap_ssdp_search("ssdp:all", 2500, on_hit, &h);
    for (int i = 0; i < h.n; i++) {
        if (cap_tcp_probe(h.hosts[i], PORT_INFO, PROBE_MS) < 0) {
            continue;
        }
        if (tv_info(h.hosts[i])) {
            snprintf(s_tv.ip, sizeof(s_tv.ip), "%s", h.hosts[i]);
            go_online();
            return;
        }
    }
    if (s_tv.ip[0]) {
        go_offline("the TV is not answering - off, or asleep");
    } else {
        go_offline("no Samsung TV found on this network");
    }
}

/* ------------------------------------------------------------ worker ----- */

/* CMD_PAIR's own body, out of handle()'s switch: complexcheck.py's ratchet
 * on handle() (baselined at the shape the other four cases already give it)
 * has no room for the guard below, and the guard is the fix - splitting the
 * case out, the same way go_online()/go_offline()/find_tv() already stand
 * apart from handle(), costs nothing this file doesn't already spend. */
static void handle_pair(void)
{
    if (s_tv.phase != PH_ONLINE) {
        note("the TV is not answering");
        return;
    }
    /* A tap queued behind one that already paired must not undo it.
     * post()/s_pend[] hold a second "Pair" tap - a plausible impatient
     * double-tap, since nothing on screen changes until the published
     * PAIR_WAITING state round-trips back through tick() and the button
     * hides - and the worker runs queued jobs one at a time, so by the
     * time this one runs, an earlier tap in the same burst has already
     * reached a terminal outcome. TV_OUTCOME_PAIR_AGAIN forgets the
     * token unconditionally (samsung_proto.c); running it here anyway
     * threw away a token an earlier queued tap had just been granted and
     * reopened the channel, putting a fresh prompt on the TV for what
     * the owner experienced as one Pair tap - glass, 2026-09-12: three
     * TV-side prompts, accepted three times, for one pairing. */
    if (s_tv.pair == PAIR_OK) {
        note("already paired with %s", s_tv.name);
        return;
    }
    /* Pairing again means forgetting (tv_pairing_apply says why): the
     * old token and the old pin go before the new prompt. */
    if (tv_pairing_apply(&s_cred, TV_OUTCOME_PAIR_AGAIN, NULL, false, NULL)) {
        keep_save();
    }
    set_pair(PAIR_WAITING);
    chan_open(true);        /* every outcome is a note of its own */
}

static void handle(const cmd_t *c)
{
    switch (c->kind) {
    case CMD_KEY: {
        if (s_tv.phase != PH_ONLINE) {
            note("the TV is not answering");
            return;
        }
        const tv_key_t *k = &TV_KEYS[c->arg];
        if (!send_key(k->key)) {
            return;
        }
        if (strcmp(k->key, "KEY_POWER") == 0) {
            /* The TV goes dark without a word; the poll noticing that it
             * stopped answering is the confirmation, and s_expect_off turns
             * that into "switched off" rather than "stopped answering". */
            s_expect_off = true;
            note("power key sent - the TV takes a few seconds to go dark");
            return;
        }
        if (!poll_state()) {
            go_offline("the TV stopped answering");
            return;
        }
        if (strncmp(k->key, "KEY_VOL", 7) == 0 || strcmp(k->key, "KEY_MUTE") == 0) {
            note("%s is on", s_tv.name);
        } else {
            note("%s sent", k->key + 4);
        }
        return;
    }
    case CMD_LAUNCH: {
        if (s_tv.phase != PH_ONLINE || c->arg < 0 || c->arg >= (int) N_APPS) {
            return;
        }
        char url[96], body[256];
        size_t len = 0;
        snprintf(url, sizeof(url), "http://%s:%d/api/v2/applications/%s",
                 s_tv.ip, PORT_INFO, APPS[c->arg].id);
        if (cap_https_post(url, "application/json", NULL, "", body,
                           sizeof(body), &len) == ESP_OK &&
            !strstr(body, "\"status\":404")) {
            note("%s launched", APPS[c->arg].label);
        } else {
            note("%s did not launch", APPS[c->arg].label);
        }
        return;
    }
    case CMD_PAIR:
        handle_pair();
        return;
    case CMD_WAKE: {
        if (!s_tv.has_mac) {
            /* Legible, not silent: this is the one thing the panel cannot
             * do until it has met the TV awake once. */
            note("no MAC known yet - switch the TV on by hand once");
            return;
        }
        if (cap_wol_wake(s_tv.mac, s_tv.ip[0] ? s_tv.ip : NULL) != ESP_OK) {
            note("the magic packet could not be sent");
            return;
        }
        s_wake_started_us = esp_timer_get_time();
        s_tv.phase = PH_WAKING;
        note("magic packet sent - waiting for the TV to answer");
        return;
    }
    case CMD_SEARCH:
        chan_close();
        s_tv.phase = PH_SEARCH;
        find_tv();
        return;
    }
}

/* What the worker does when no tap arrived within the wait. */
static void periodic(void)
{
    switch (s_tv.phase) {
    case PH_SEARCH:
        find_tv();
        break;
    case PH_ONLINE:
        if (!poll_state()) {
            go_offline(s_expect_off ? "switched off - Wake brings it back"
                                    : "the TV stopped answering");
            break;
        }
        if (s_ws) {
            char sink[256];
            if (cap_ws_recv(s_ws, sink, sizeof(sink), 10) < 0) {
                chan_close();   /* reopened on the next key */
            }
        }
        break;
    case PH_OFFLINE:
        /* Cheap and quiet: one probe of the remembered address. A TV that
         * someone switched on with its own remote shows up here without a
         * tap. Without an address there is nothing to probe, so search. */
        if (s_tv.ip[0]) {
            if (cap_tcp_probe(s_tv.ip, PORT_INFO, PROBE_MS) >= 0 && tv_info(s_tv.ip)) {
                go_online();
            }
        } else {
            find_tv();
        }
        break;
    case PH_WAKING:
        if (cap_tcp_probe(s_tv.ip, PORT_INFO, PROBE_MS) >= 0 && tv_info(s_tv.ip)) {
            go_online();
        } else if (esp_timer_get_time() - s_wake_started_us > (int64_t) WAKE_GIVEUP_MS * 1000) {
            go_offline("woke it, but no answer in 45 s");
        }
        break;
    }
}

/* A command packed into the void* a job carries, so nothing has to be shared
 * to deliver one. Zero is the periodic pass, which is what the worker's
 * `xQueueReceive` timing out used to mean. @req PLG-31 */
#define JOB_PERIODIC ((void *) 0)

static void *packed(cmd_kind_t kind, int arg)
{
    return (void *) (uintptr_t) ((((uintptr_t) kind + 1) << 16)
                                 | ((uintptr_t) arg & 0xffffu));
}

/* One pass, on the runtime's worker. This is the body of what used to be a
 * for(;;) around a queue receive, with the loop and the queue taken out: a
 * tick submits the next one, so the cadence is plug_every()'s and the wakeup
 * is the runtime's. Everything inside still blocks and still reads top to
 * bottom - a TLS handshake, a pairing the owner has thirty seconds to accept,
 * nine HTTP probes of the app catalogue. */
static void job(void *arg)
{
    uintptr_t v = (uintptr_t) arg;
    if (v == 0) {
        periodic();
    } else {
        cmd_t c = { .kind = (cmd_kind_t) ((v >> 16) - 1),
                    .arg  = (int) (v & 0xffffu) };
        handle(&c);
    }
    /* Always, even when nothing changed: it is what brings the UI task a tick
     * promptly, which is where the next queued tap goes out from. */
    tell();
}

/* ---------------------------------------------------------------- UI ----- */

/* Which document is the screen, right now.
 *
 * These are the same three facts redraw() has always turned into state; the
 * difference is that the renderer used to be handed all of them and told to
 * hide four pages out of five. Now it is handed one. view() is called on every
 * render - plug.h says the pointer is good until the next call into this
 * plugin, and main.c's render() asks for it on every open and every refresh -
 * so the choice belongs here, where the facts are, and costs nothing.
 *
 * Read straight off s_ui with no lock: view(), like redraw(), runs on the UI
 * task, and s_ui is the UI task's own copy of what the jobs have published. */
static const char *which_page(void)
{
    /* Nothing to press: keys and apps both need the set to be reachable. */
    if (s_ui.phase != PH_ONLINE) return tv_offline_start;
    /* Keys need the TV's permission; launching an app does not, so the
     * pairing document carries the app slots as well. */
    if (s_ui.pair != PAIR_OK)    return tv_pairing_start;
    return tv_keys_start;
}

/* `text` at state + used as the inside of a JSON string, for at most twice its length; the TV's name is in it. */
static int put_string_inside(char *state, int used, const char *text)
{
    for (; *text; text++) {
        if (*text == '"' || *text == '\\') {
            state[used++] = '\\';
        }
        state[used++] = (unsigned char) *text < 0x20 ? ' ' : *text;
    }
    return used;
}

/* The state text is heap for the one refresh that parses it. */
static void send_state(const tv_t *t, const char *status, const char *pairwhy, const char *why,
                       const char *pw, const char *sw)
{
    char *state = malloc(STATE_MAX);
    if (!state) return;
    int used = put_string_inside(state, snprintf(state, STATE_MAX, "{\"status\":\""), status);
    used += snprintf(state + used, STATE_MAX - (size_t) used,
                     "\",\"pairing\":%d,"
                     "\"pairwhy\":\"%s\",\"canwake\":%d,\"why\":\"%s\","
                     "\"pw\":\"%s\",\"sw\":\"%s\"",
                     t->pair == PAIR_WAITING ? 1 : 0,
                     pairwhy, t->has_mac ? 1 : 0, why, pw, sw);
    /* Installed apps take the slots in catalogue order, so the first row is
     * the ones people actually open. */
    int slot = 1;
    for (size_t i = 0; i < N_APPS && slot <= N_SLOTS; i++) {
        if (!(t->installed & (1u << i))) continue;
        used += snprintf(state + used, STATE_MAX - (size_t) used,
                         ",\"app%d\":\"%s\",\"a%d\":1", slot, APPS[i].label, slot);
        slot++;
    }
    for (; slot <= N_SLOTS; slot++) {
        used += snprintf(state + used, STATE_MAX - (size_t) used,
                         ",\"app%d\":\"\",\"a%d\":0", slot, slot);
    }
    snprintf(state + used, STATE_MAX - (size_t) used, "}");
    plug_refresh(state);
    free(state);
}

static void redraw(void)
{
    const tv_t t = s_ui;

    /* The status line carries the level while it is live. Once the TV stops
     * answering the number moves down into the note with its age (PLG-16:
     * never present a stale value as live). */
    char status[128];
    _Static_assert(2 * sizeof(status) + 16 < STATE_MAX, "put_string_inside() writes up to twice the status");
    if (t.phase == PH_ONLINE) {
        snprintf(status, sizeof(status), t.muted ? "%s - muted (%d)" : "%s - vol %d",
                 t.note, t.volume);
    } else {
        snprintf(status, sizeof(status), "%s", t.note);
    }

    char why[160] = "";
    if (t.phase != PH_ONLINE) {
        int n = 0;
        if (t.seen_us) {
            int age = (int) ((esp_timer_get_time() - t.seen_us) / 1000000);
            n = snprintf(why, sizeof(why), "Last answered %ds ago, at volume %d. ",
                         age, t.volume);
        }
        snprintf(why + n, sizeof(why) - (size_t) n, "%s",
                 !t.has_mac
                 ? "Waking needs the TV's MAC, which it tells this panel the first time it is reached while on."
                 : t.phase == PH_WAKING
                 ? "A magic packet has no reply. The TV counts as on when it answers here."
                 : "Wake sends a magic packet to the TV's MAC; Search asks the network again.");
    }

    /* Why the keys are not there, when they are not. This is the pairing
     * document's own text, so it is read only on the screen it explains. */
    const char *pairwhy =
        t.pair == PAIR_CERT_CHANGED
            ? "The TV's certificate is not the one it had when this panel was paired. If the TV was reset or replaced, pair again; if not, do not."
        : t.pair == PAIR_REFUSED
            ? "Keys need the TV's permission. Tap Pair, then choose Allow on the TV screen within 30 seconds."
        : t.pair == PAIR_WAITING
            ? "Look at the TV: it is asking whether to allow this panel. Choose Allow with the TV remote."
            : "Keys need the TV's permission once. Tap Pair, then choose Allow on the TV screen.";

    bool armed = s_armed >= 0 && esp_timer_get_time() - s_armed_us < (int64_t) ARM_MS * 1000;
    const char *pw = armed && !strcmp(TV_KEYS[s_armed].verb, "power")  ? "Off?"    : "Power";
    const char *sw = armed && !strcmp(TV_KEYS[s_armed].verb, "source") ? "Switch?" : "Source";

    /* `next`, `online`, `pk`, `pn`, `pa` and `pp` are gone. Five of the
     * thirteen keys in this state existed only to tell the renderer which
     * page to show and which four to hide; which_page() answers that in one
     * place now, from the same facts, and the document it returns has no
     * hidden pages to switch between. */
    send_state(&t, status, pairwhy, why, pw, sw);
}

/* Which catalogue entry a view slot currently holds. */
static int slot_to_app(int slot)
{
    int seen = 0;
    for (size_t i = 0; i < N_APPS; i++) {
        if (!(s_ui.installed & (1u << i))) continue;
        if (++seen == slot) return (int) i;
    }
    return -1;
}

/* Which catalogue entry carries this id - what TV LAUNCH takes, because a
 * caller off the panel has no view slot to name (slot_to_app() above is a
 * screen layout fact, not a fact about the TV). Installed or not: the
 * catalogue is what the reference verified exists, not what this set has
 * found installed yet. */
static int app_index_by_id(const char *id)
{
    for (size_t i = 0; i < N_APPS; i++) {
        if (!strcmp(APPS[i].id, id)) {
            return (int) i;
        }
    }
    return -1;
}

static void post(cmd_kind_t kind, int arg)
{
    void *v = packed(kind, arg);
    if (s_pend_n == 0 && plug_submit(job, v)) {
        return;
    }
    if (s_pend_n == PEND_MAX) {
        /* A full list means the worker is stuck on a slow TV; dropping the tap
         * is better than blocking the UI task behind it. */
        ESP_LOGW(TAG, "tap dropped: worker busy");
        return;
    }
    s_pend[s_pend_n++] = v;
}

/* Offer the next waiting tap. Called from tick() when a job has published,
 * which is the moment the worker became free. */
static void drain(void)
{
    if (s_pend_n == 0 || !plug_submit(job, s_pend[0])) {
        return;
    }
    s_pend_n--;
    memmove(&s_pend[0], &s_pend[1], sizeof(s_pend[0]) * (size_t) s_pend_n);
}

/* How often to look, which is the whole of what the worker's wait_ms was.
 * Read off the published phase, so the UI task decides the cadence from what
 * it was last told rather than from a word two threads share. */
static uint32_t cadence(void)
{
    uint32_t ms = s_ui.phase == PH_ONLINE  ? POLL_MS
                : s_ui.phase == PH_WAKING  ? WAKE_POLL_MS
                : s_ui.phase == PH_OFFLINE ? (s_ui.ip[0] ? POLL_MS * 3 : RESEARCH_MS)
                : RESEARCH_MS;
    /* A guarded key that has been turned into a question has to stop being one
     * within ARM_MS even while the TV is being searched for at half-minute
     * intervals, so the wakeup comes forward while one is armed. */
    if (s_armed >= 0 && (uint32_t) ARM_MS < ms) {
        ms = (uint32_t) ARM_MS;
    }
    return ms;
}

/* ------------------------------------------------------ control channel -- */

/* @req PLG-52
 *
 * The same actions the view's keys and app tiles reach, offered as verbs on
 * the shared control channel (cap_control, PLG-13) so another UI - MQTT, a
 * console, another plugin - can drive this TV without opening this plugin's
 * own screen. See the control mailbox above for why a verb hands tick() the
 * command instead of posting it directly, and requirements/PLG-52.md for
 * why that handoff, and therefore a verb's action, only takes effect while
 * this plugin is open.
 */

static const char *phase_name(phase_t p)
{
    switch (p) {
    case PH_SEARCH:  return "search";
    case PH_ONLINE:  return "online";
    case PH_OFFLINE: return "offline";
    case PH_WAKING:  return "waking";
    }
    return "?";
}

static const char *pair_name(pair_t p)
{
    switch (p) {
    case PAIR_NONE:         return "none";
    case PAIR_WAITING:      return "waiting";
    case PAIR_OK:           return "ok";
    case PAIR_REFUSED:      return "refused";
    case PAIR_CERT_CHANGED: return "cert_changed";
    }
    return "?";
}

static void tv_ctrl_status(void)
{
    /* Read straight off s_tv/s_cred with no lock, from whichever task fed
     * the line - not the job that owns them. Every field here is a plain
     * bool/int/enum or a NUL-terminated buffer no writer ever leaves
     * mid-write short of its terminator, so a reader landing mid-update
     * sees a stale-but-consistent value at worst, the same trade
     * cap_control_link_set() documents for a value two tasks genuinely
     * race on. A lock here would be machinery a status line does not earn. */
    /* cap_control_json_safe(), not a local copy - the TV's own name arrives
     * over the wire (tv_parse_device) and is spliced into @@TV with a bare
     * %s below; without this it could hand a caller a reply that does not
     * parse, the same reason cap_control_link_set() reduces a transport's
     * line before it reaches ui_settings.c's LumiLang document. s_tv.ip is the
     * same story: on_hit() takes a host out of another LAN device's own SSDP
     * LOCATION header with no character allow-list beyond stopping at ':'
     * or '/', so a device answering discovery with a crafted header can put
     * a '"' or '\\' into it same as a crafted name could. */
    char name[sizeof(s_tv.name)];
    char ip[sizeof(s_tv.ip)];
    cap_control_json_safe(name, sizeof(name), s_tv.name);
    cap_control_json_safe(ip, sizeof(ip), s_tv.ip);
    printf("@@TV {\"open\":%s,\"phase\":\"%s\",\"pair\":\"%s\",\"paired\":%s,"
          "\"name\":\"%s\",\"ip\":\"%s\",\"volume\":%d,\"muted\":%s}\n",
          s_open ? "true" : "false", phase_name(s_tv.phase),
          pair_name(s_tv.pair), s_cred.token[0] ? "true" : "false",
          name, ip, s_tv.volume, s_tv.muted ? "true" : "false");
}

/* Queue one command for tick() to post(), from whichever task fed a
 * control-channel line. Returns false, having changed nothing, when the
 * mailbox is already full - the caller names the command that was refused,
 * because "dropped for lack of a slot" and "unknown key" want different
 * words on the reply. */
static bool ctrl_mbox_push(cmd_kind_t kind, int arg)
{
    bool ok;
    cap_control_critical_enter();
    ok = s_ctrl_n < CTRL_MBOX_MAX;
    if (ok) {
        uint8_t slot = (uint8_t) ((s_ctrl_head + s_ctrl_n) % CTRL_MBOX_MAX);
        s_ctrl_kind[slot] = kind;
        s_ctrl_arg[slot] = arg;
        s_ctrl_n++;
    }
    cap_control_critical_exit();
    return ok;
}

static void tv_ctrl_key(const char *name)
{
    int idx = tv_key_index(name);
    if (idx < 0) {
        printf("@@ERR TV KEY: unknown key '%s'\n", name);
        return;
    }
    if (!s_open) {
        printf("@@ERR TV KEY %s: the panel is not open - open the Samsung TV "
              "app once so it can reach the TV\n", name);
        return;
    }
    if (!s_cred.token[0]) {
        printf("@@ERR TV KEY %s: keys need pairing first - pair from the "
              "panel\n", name);
        return;
    }
    if (s_tv.phase != PH_ONLINE) {
        printf("@@ERR TV KEY %s: the TV is not answering\n", name);
        return;
    }
    /* KEYS.md's two-tap arm (s_armed, in event()) exists so a rotary
     * encoder brushed by accident cannot switch the TV off or change its
     * input on a 7 mm touch key. A control-channel line is not a finger
     * near that key - it is a command composed on purpose, off the panel -
     * so KEY_POWER and KEY_SOURCE go straight through here, with no arm. */
    if (!ctrl_mbox_push(CMD_KEY, idx)) {
        printf("@@ERR TV KEY %s: control mailbox full, dropped\n", name);
        return;
    }
    cap_control_note("TV KEY %s", name);
    printf("@@OK TV KEY %s\n", name);
}

static void tv_ctrl_launch(const char *id)
{
    int idx = app_index_by_id(id);
    if (idx < 0) {
        printf("@@ERR TV LAUNCH: unknown app id '%s'\n", id);
        return;
    }
    if (!s_open) {
        printf("@@ERR TV LAUNCH %s: the panel is not open - open the "
              "Samsung TV app once so it can reach the TV\n", id);
        return;
    }
    if (s_tv.phase != PH_ONLINE) {
        printf("@@ERR TV LAUNCH %s: the TV is not answering\n", id);
        return;
    }
    if (!ctrl_mbox_push(CMD_LAUNCH, idx)) {
        printf("@@ERR TV LAUNCH %s: control mailbox full, dropped\n", id);
        return;
    }
    cap_control_note("TV LAUNCH %s", APPS[idx].label);
    printf("@@OK TV LAUNCH %s\n", id);
}

static bool tv_ctrl_handle(const char *line)
{
    char arg[64];
    if (!strcmp(line, "TV STATUS")) {
        tv_ctrl_status();
    } else if (sscanf(line, "TV KEY %63s", arg) == 1) {
        tv_ctrl_key(arg);
    } else if (sscanf(line, "TV LAUNCH %63s", arg) == 1) {
        tv_ctrl_launch(arg);
    } else {
        printf("@@ERR samsung-tv: TV STATUS | TV KEY <name> | TV LAUNCH <id>\n");
    }
    return true;
}

static esp_err_t init(void)
{
    s_tv.phase = PH_SEARCH;
    s_tv.pair = PAIR_NONE;
    keep_load();
    snprintf(s_tv.note, sizeof(s_tv.note), "looking for the TV");
    /* Both copies start where keep_load() left this one. init() runs on the UI
     * task before any job exists, so this is the one moment the two may be
     * written from the same place. */
    s_ui = s_tv;
    if (!cap_control_register("TV", tv_ctrl_handle)) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static const char *view(void)
{
    return which_page();
}

static void event(const char *verb)
{
    if (!strcmp(verb, "home")) {
        plug_home();
    } else if (!strcmp(verb, "pair")) {
        post(CMD_PAIR, 0);
    } else if (!strcmp(verb, "wake")) {
        post(CMD_WAKE, 0);
    } else if (!strcmp(verb, "search")) {
        post(CMD_SEARCH, 0);
    } else if (!strncmp(verb, "launch.", 7)) {
        int app = slot_to_app(atoi(verb + 7));
        if (app >= 0) {
            post(CMD_LAUNCH, app);
        }
    } else if (!strncmp(verb, "key.", 4)) {
        int i = tv_key_index(verb + 4);
        if (i < 0) {
            return;
        }
        if (tv_key_guarded(i)) {
            int64_t now = esp_timer_get_time();
            if (s_armed != i || now - s_armed_us > (int64_t) ARM_MS * 1000) {
                s_armed = i;
                s_armed_us = now;
                redraw();           /* the key becomes a question */
                plug_every(cadence());  /* and stops being one on time */
                return;
            }
            s_armed = -1;
        }
        /* Immediate local feedback for the level keys (TOUCH.md rule 6):
         * show what the tap asked for now; the read-back corrects it
         * within the same command. */
        int level = tv_key_level(i);
        if (level) {
            /* The UI task's own copy, drawn immediately; the read-back
             * corrects it within the same command. */
            if (level > 0 && s_ui.volume < 100) s_ui.volume++;
            if (level < 0 && s_ui.volume > 0)   s_ui.volume--;
            redraw();
        }
        post(CMD_KEY, i);
    }
}

static void stop(void)
{
    /* A job in flight is left to finish - killing one mid-request would leave
     * a socket half-open - and the runtime drops what it publishes, so nothing
     * lands on the app that took the screen. The taps nobody will send now go
     * with it: a queue of keys for a TV you have walked away from is not a
     * queue anybody wants played back when you return. */
    s_open = false;
    s_pend_n = 0;

    /* The same policy for the control mailbox, which it was missing: a
     * command fed before this app closed has no "when you return" to land
     * in, and draining it on the next open would fire a KEY/LAUNCH against
     * whatever the TV is doing by then. Inside the lock because every other
     * write to s_ctrl_n is - a bare reset can interleave with a feeding
     * task's push(). @req PLG-52 */
    cap_control_critical_enter();
    s_ctrl_n = 0;
    cap_control_critical_exit();
}

static void tick(void)
{
    if (!s_open) {
        /* First tick after view(): the work starts here rather than in init()
         * so a set that never opens this app never runs its search, and the
         * runtime's worker is not created for an app nobody looked at. */
        s_open = true;
        s_pend_n = 0;
        plug_every(cadence());
        redraw();
        plug_submit(job, JOB_PERIODIC);
        return;
    }
    if (s_armed >= 0 && esp_timer_get_time() - s_armed_us >= (int64_t) ARM_MS * 1000) {
        s_armed = -1;       /* the question expired unanswered */
        redraw();
    }

    /* The control channel's mailbox: drained here, on the UI task, which is
     * the only place post()/plug_submit() may safely be called from. Every
     * entry waiting is posted this pass, not just the newest one - see the
     * mailbox's own comment for why one slot stopped being enough. A plain
     * `if (s_ctrl_n)` costs nothing outside the lock and only ever says
     * "maybe", the same fast-path shape net_console_service() uses for its
     * own dirty flag; the lock is what turns "maybe" into a kind+arg pair
     * that actually belongs together.
     *
     * This pass is not every LVGL frame once plug_every() is armed (it is,
     * from this plugin's first tick onward): plug_tick() (plug.c, PLG-31)
     * only calls s_active->api->tick() when plug_conc_due() says so, which
     * for this plugin online is at most every POLL_MS (3 s), not ~30 ms.
     * So a command can sit in the mailbox for up to a poll period, not one
     * frame - found writing this fix's own test. The bound is still real
     * (the mailbox holds it, doesn't drop it), just longer than PLG-52's
     * original text said; see requirements/PLG-52.md's note. */
    while (s_ctrl_n) {
        cap_control_critical_enter();
        cmd_kind_t kind = s_ctrl_kind[s_ctrl_head];
        int arg = s_ctrl_arg[s_ctrl_head];
        s_ctrl_head = (uint8_t) ((s_ctrl_head + 1) % CTRL_MBOX_MAX);
        s_ctrl_n--;
        cap_control_critical_exit();
        post(kind, arg);
    }

    size_t n = 0;
    const tv_t *got = plug_take(&n);
    if (got && n == sizeof(*got)) {
        s_ui = *got;
        plug_every(cadence());   /* the phase may have changed the cadence */
        redraw();
        drain();                 /* the worker is free: send the next tap */
        return;
    }

    /* A wakeup, and nothing waiting to be drawn: time to look again. */
    if (s_pend_n) {
        drain();
    } else {
        plug_submit(job, JOB_PERIODIC);
    }
}

plug_api_t samsung_tv_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
