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
 * The token is a credential (BIZ-4). It lives in NVS under this plugin's
 * namespace and nowhere else: not in a log line, not in the @@ console
 * output, not in the state handed to the renderer. Nothing in this firmware
 * prints it. It is readable by code running on this device with NVS access,
 * and by anyone who can read the flash chip - NVS is plaintext unless flash
 * encryption is on, which is the panel's decision, not this plugin's.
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
 * Nothing here runs on the UI task. Every socket lives on one worker; the UI
 * task reads a snapshot under a mutex and redraws when told. A TV that is off,
 * unplugged or moved to another network is a note on the status line, never a
 * crash and never a screen that stops updating.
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
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "cJSON.h"
#include "cap_https.h"
#include "cap_ssdp.h"
#include "cap_tcp.h"
#include "cap_wol.h"
#include "cap_ws.h"
#include "plug.h"

static const char *TAG = "samsung";

extern const char tv_view_start[] asm("_binary_samsung_tv_lumi_json_start");

/* Where the TV's services live. Fixed by Samsung, verified by the reference
 * against a real set and reproduced by its mock. */
#define PORT_INFO   8001
#define PORT_WS     8001    /* the remote channel in the clear, older sets */
#define PORT_WSS    8002    /* the remote channel over TLS, 2018+ */
#define PORT_UPNP   9197

#define CHAN_PATH   "/api/v2/channels/samsung.remote.control"
/* What the TV lists this device as: base64("LumiLang panel"). */
#define CHAN_NAME   "ZGlzcGxheS1mbGVldCBwYW5lbA=="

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

/* The keys the view offers, by the verb its buttons emit. Names are the
 * TV's own (KEYS.md); the verified ones are marked there, the rest are the
 * standard table every client sends. The first two are the level keys and
 * event() relies on that order for its local feedback. */
typedef struct { const char *verb; const char *key; } tvkey_t;
static const tvkey_t KEYS[] = {
    { "volup",   "KEY_VOLUP"   }, { "voldown", "KEY_VOLDOWN" },
    { "mute",    "KEY_MUTE"    },
    { "chup",    "KEY_CHUP"    }, { "chdown",  "KEY_CHDOWN"  },
    { "power",   "KEY_POWER"   },
    { "up",      "KEY_UP"      }, { "down",    "KEY_DOWN"    },
    { "left",    "KEY_LEFT"    }, { "right",   "KEY_RIGHT"   },
    { "ok",      "KEY_ENTER"   }, { "back",    "KEY_RETURN"  },
    { "tvhome",  "KEY_HOME"    }, { "exit",    "KEY_EXIT"    },
    { "info",    "KEY_INFO"    }, { "guide",   "KEY_GUIDE"   },
    { "source",  "KEY_SOURCE"  }, { "menu",    "KEY_MENU"    },
};
#define N_KEYS (sizeof(KEYS) / sizeof(KEYS[0]))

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

/* Everything the screen shows, owned by the worker and copied out under the
 * lock by tick(). Kept small because plug_refresh() takes a static buffer. */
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

static tv_t              s_tv;
static SemaphoreHandle_t s_lock;
static QueueHandle_t     s_cmds;
static TaskHandle_t      s_worker;
static volatile bool     s_dirty;     /* the worker changed s_tv */
static volatile bool     s_open;      /* this app owns the screen */
static int64_t           s_wake_started_us;
static bool              s_expect_off;    /* KEY_POWER went out; silence is success */

/* Worker-only: the credential and the open channel. Deliberately outside
 * tv_t so that the snapshot the UI copies never carries them. */
static char       s_token[32];
static uint8_t    s_pin[32];
static bool       s_has_pin;
static cap_ws_t  *s_ws;

/* UI-only: which of the three pages of keys is showing, and which key, if
 * any, is waiting for its second tap. KEYS.md: Power and Source "ruin
 * someone's evening if a rotary encoder brushes them", so on a 7 mm key
 * they take two taps within ARM_MS - the first turns the key into a
 * question, the second answers it. Anything else on the grid is harmless. */
static int      s_page;
static int      s_armed = -1;
static int64_t  s_armed_us;
#define ARM_MS 4000

static char s_state[1024];

/* ------------------------------------------------------------- NVS ------- */

/* Where the TV was, what it is called, which apps it has, and the pairing:
 * the token the owner granted and the certificate that was on the wire when
 * they did. The token is written here and read here, and nowhere else. */
#define NVS_NS "samsung"

static void nvs_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;               /* first boot: nothing to load is not a failure */
    }
    size_t n = sizeof(s_tv.ip);
    nvs_get_str(h, "ip", s_tv.ip, &n);
    n = sizeof(s_tv.name);
    nvs_get_str(h, "name", s_tv.name, &n);
    n = sizeof(s_tv.mac);
    if (nvs_get_blob(h, "mac", s_tv.mac, &n) == ESP_OK && n == 6) {
        s_tv.has_mac = true;
    }
    uint16_t apps;
    if (nvs_get_u16(h, "apps", &apps) == ESP_OK) {
        s_tv.installed = apps;
        s_tv.apps_known = true;
    }
    uint8_t chan;
    if (nvs_get_u8(h, "chan", &chan) == ESP_OK) {
        s_tv.chan = (chan_t) chan;
    }
    n = sizeof(s_token);
    if (nvs_get_str(h, "token", s_token, &n) == ESP_OK && s_token[0]) {
        s_tv.pair = PAIR_OK;
    }
    n = sizeof(s_pin);
    if (nvs_get_blob(h, "pin", s_pin, &n) == ESP_OK && n == sizeof(s_pin)) {
        s_has_pin = true;
    }
    nvs_close(h);
}

static void nvs_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        /* A panel that cannot remember still works; it searches every boot
         * and asks the owner to pair every boot. Say so once. */
        ESP_LOGW(TAG, "NVS refused; the TV and the pairing will not survive a reboot");
        return;
    }
    nvs_set_str(h, "ip", s_tv.ip);
    nvs_set_str(h, "name", s_tv.name);
    if (s_tv.has_mac) {
        nvs_set_blob(h, "mac", s_tv.mac, 6);
    }
    if (s_tv.apps_known) {
        nvs_set_u16(h, "apps", s_tv.installed);
    }
    nvs_set_u8(h, "chan", (uint8_t) s_tv.chan);
    if (s_token[0]) {
        nvs_set_str(h, "token", s_token);
    } else {
        nvs_erase_key(h, "token");
    }
    if (s_has_pin) {
        nvs_set_blob(h, "pin", s_pin, sizeof(s_pin));
    } else {
        nvs_erase_key(h, "pin");
    }
    nvs_commit(h);
    nvs_close(h);
}

/* ----------------------------------------------------------- helpers ----- */

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* Set the status line and ask the UI task to redraw. Called on the worker.
 * Nothing that reaches this function may carry the token. */
static void note(const char *fmt, ...)
{
    char buf[sizeof(s_tv.note)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    lock();
    memcpy(s_tv.note, buf, sizeof(buf));
    unlock();
    s_dirty = true;
}

static void set_pair(pair_t p)
{
    lock();
    s_tv.pair = p;
    unlock();
    s_dirty = true;
}

static void set_chan(chan_t c)
{
    if (s_tv.chan == c) {
        return;
    }
    lock();
    s_tv.chan = c;
    unlock();
    nvs_save();
}

static bool parse_mac(const char *s, uint8_t out[6])
{
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (v[i] > 255) return false;
        out[i] = (uint8_t) v[i];
    }
    return true;
}

/* ----------------------------------------------------------- the TV ------ */

/* GET :8001/api/v2/ and take what the screen needs from it. This is also the
 * "is it a Samsung TV at all" test discovery applies to each candidate: a
 * device that answers on 8001 with a JSON `device` carrying a `modelName` is
 * one; anything else is not. Returns true when the TV answered and is on. */
static bool tv_info(const char *ip)
{
    char url[64], body[1024];
    size_t len = 0;
    snprintf(url, sizeof(url), "http://%s:%d/api/v2/", ip, PORT_INFO);
    if (cap_https_get(url, body, sizeof(body), &len) != ESP_OK) {
        return false;
    }
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        return false;
    }
    bool ok = false;
    const cJSON *dev = cJSON_GetObjectItem(root, "device");
    const cJSON *model = dev ? cJSON_GetObjectItem(dev, "modelName") : NULL;
    if (cJSON_IsString(model)) {
        const cJSON *name  = cJSON_GetObjectItem(dev, "name");
        const cJSON *mac   = cJSON_GetObjectItem(dev, "wifiMac");
        const cJSON *power = cJSON_GetObjectItem(dev, "PowerState");
        lock();
        snprintf(s_tv.name, sizeof(s_tv.name), "%s",
                 cJSON_IsString(name) ? name->valuestring : model->valuestring);
        if (cJSON_IsString(mac) && parse_mac(mac->valuestring, s_tv.mac)) {
            s_tv.has_mac = true;
        }
        /* A set in standby may keep 8001 open and still refuse everything
         * else (reference finding 6), so "answered" is not "on". */
        ok = !cJSON_IsString(power) || strcmp(power->valuestring, "on") == 0;
        if (ok) {
            s_tv.seen_us = esp_timer_get_time();
        }
        unlock();
    }
    cJSON_Delete(root);
    return ok;
}

/* One SOAP call on :9197, the same envelope the reference's `upnp()` builds.
 * The reply is scanned for `<tag>value</tag>` rather than parsed: the two
 * values this plugin reads are integers inside a known element, and an XML
 * parser for that is weight the image does not need. */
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
    if (strstr(reply, "<errorCode>")) {
        return false;
    }
    char open[32];
    snprintf(open, sizeof(open), "<%s>", want);
    const char *p = strstr(reply, open);
    if (!p) {
        return false;
    }
    *out = atoi(p + strlen(open));
    return true;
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
    lock();
    s_tv.volume = vol;
    s_tv.muted = mute != 0;
    s_tv.seen_us = esp_timer_get_time();
    unlock();
    s_dirty = true;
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
    lock();
    s_tv.installed = mask;
    s_tv.apps_known = true;
    unlock();
    nvs_save();
    s_dirty = true;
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
            note("the TV closed the connection before answering - pair again");
            set_pair(PAIR_REFUSED);
            return false;
        }
        if (n == 0) {
            waited_ms += 1000;
            continue;
        }
        cJSON *root = cJSON_Parse(msg);
        if (!root) {
            continue;
        }
        const cJSON *ev = cJSON_GetObjectItem(root, "event");
        const char *event = cJSON_IsString(ev) ? ev->valuestring : "";
        if (strcmp(event, "ms.channel.connect") == 0) {
            const cJSON *data = cJSON_GetObjectItem(root, "data");
            const cJSON *tok = data ? cJSON_GetObjectItem(data, "token") : NULL;
            if (cJSON_IsString(tok) && tok->valuestring[0]) {
                /* The owner just said yes on the TV. This is the moment the
                 * certificate on the wire becomes the TV's identity. The
                 * token goes to NVS and to nothing else. */
                snprintf(s_token, sizeof(s_token), "%s", tok->valuestring);
                if (tls) {
                    memcpy(s_pin, seen, sizeof(s_pin));
                    s_has_pin = true;
                }
                nvs_save();
                ESP_LOGI(TAG, "paired: the TV issued a token (%s)",
                         tls ? "certificate pinned" : "plaintext channel");
                note("paired with %s", s_tv.name);
            }
            cJSON_Delete(root);
            set_pair(PAIR_OK);
            return true;
        }
        if (strcmp(event, "ms.channel.unauthorized") == 0) {
            cJSON_Delete(root);
            s_token[0] = 0;
            nvs_save();
            set_pair(PAIR_REFUSED);
            note("the TV refused this panel - choose Allow on its screen and pair again");
            return false;
        }
        /* Anything else (timeouts, client lists) is noise while waiting. */
        cJSON_Delete(root);
    }
    /* Thirty seconds of a prompt nobody answered: the token, if there was
     * one, is not going to be honoured, and keeping it would only put the
     * prompt up again on the next key. */
    s_token[0] = 0;
    nvs_save();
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
    if (s_token[0]) {
        snprintf(path, sizeof(path), "%s?name=%s&token=%s", CHAN_PATH, CHAN_NAME, s_token);
    } else {
        snprintf(path, sizeof(path), "%s?name=%s", CHAN_PATH, CHAN_NAME);
    }

    /* :8002 first, always; a refused connect costs nothing on a set without
     * it. :8001 is tried only for a set that has never answered on :8002 -
     * a pinned TV whose :8002 is silent is reported, not downgraded. */
    bool try_plain = s_tv.chan != CHAN_TLS;
    uint8_t seen[32] = { 0 };
    cap_ws_err_t why = CAP_WS_UNREACHABLE;

    {
        s_ws = cap_ws_open(s_tv.ip, PORT_WSS, path, true,
                           s_has_pin ? s_pin : NULL, seen, CHAN_OPEN_MS, &why);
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
            note("the TV's certificate changed since pairing - pair again to trust it");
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
    s_ws = cap_ws_open(s_tv.ip, PORT_WS, path, false, NULL, NULL, CHAN_OPEN_MS, &why);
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
    if (!s_token[0]) {
        note("keys need pairing first");
        return false;
    }
    if (!s_ws && !chan_open(false)) {
        return false;
    }
    char msg[192];
    snprintf(msg, sizeof(msg),
             "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":\"Click\","
             "\"DataOfCmd\":\"%s\",\"Option\":\"false\","
             "\"TypeOfRemote\":\"SendRemoteKey\"}}", key);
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
    lock();
    s_tv.phase = PH_ONLINE;
    unlock();
    s_expect_off = false;
    nvs_save();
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
    lock();
    s_tv.phase = PH_OFFLINE;
    unlock();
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
            lock();
            snprintf(s_tv.ip, sizeof(s_tv.ip), "%s", h.hosts[i]);
            unlock();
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

static void handle(const cmd_t *c)
{
    switch (c->kind) {
    case CMD_KEY: {
        if (s_tv.phase != PH_ONLINE) {
            note("the TV is not answering");
            return;
        }
        const tvkey_t *k = &KEYS[c->arg];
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
    case CMD_PAIR: {
        if (s_tv.phase != PH_ONLINE) {
            note("the TV is not answering");
            return;
        }
        /* Pairing again means forgetting: the old token and the old pin go
         * before the new prompt, so a TV that was reset, or replaced, can
         * be trusted afresh on the owner's say-so. */
        s_token[0] = 0;
        s_has_pin = false;
        nvs_save();
        set_pair(PAIR_WAITING);
        chan_open(true);        /* every outcome is a note of its own */
        return;
    }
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
        lock();
        s_tv.phase = PH_WAKING;
        unlock();
        note("magic packet sent - waiting for the TV to answer");
        return;
    }
    case CMD_SEARCH:
        chan_close();
        lock();
        s_tv.phase = PH_SEARCH;
        unlock();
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

static void worker(void *arg)
{
    (void) arg;
    find_tv();
    for (;;) {
        int wait_ms = s_tv.phase == PH_ONLINE  ? POLL_MS
                    : s_tv.phase == PH_WAKING  ? WAKE_POLL_MS
                    : s_tv.phase == PH_OFFLINE ? (s_tv.ip[0] ? POLL_MS * 3 : RESEARCH_MS)
                    : RESEARCH_MS;
        cmd_t c;
        if (xQueueReceive(s_cmds, &c, pdMS_TO_TICKS(wait_ms))) {
            handle(&c);
        } else {
            periodic();
        }
    }
}

/* ---------------------------------------------------------------- UI ----- */

/* The three pages the header button cycles through; its label names the
 * page a tap goes to, not the one showing. */
enum { PAGE_KEYS, PAGE_NAV, PAGE_APPS, N_PAGES };
static const char *PAGE_NEXT[N_PAGES] = { "Nav", "Apps", "Keys" };

static void redraw(void)
{
    tv_t t;
    lock();
    t = s_tv;
    unlock();

    /* The status line carries the level while it is live. Once the TV stops
     * answering the number moves down into the note with its age (PLG-16:
     * never present a stale value as live). */
    char status[128];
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

    /* Why the keys are not there, when they are not. Apps need no pairing,
     * so that page never shows this. */
    const char *pairwhy =
        t.pair == PAIR_CERT_CHANGED
            ? "The TV's certificate is not the one it had when this panel was paired. If the TV was reset or replaced, pair again; if not, do not."
        : t.pair == PAIR_REFUSED
            ? "Keys need the TV's permission. Tap Pair, then choose Allow on the TV screen within 30 seconds."
        : t.pair == PAIR_WAITING
            ? "Look at the TV: it is asking whether to allow this panel. Choose Allow with the TV remote."
            : "Keys need the TV's permission once. Tap Pair, then choose Allow on the TV screen.";

    bool online = t.phase == PH_ONLINE;
    bool paired = t.pair == PAIR_OK;
    bool keys_page = s_page != PAGE_APPS;
    bool armed = s_armed >= 0 && esp_timer_get_time() - s_armed_us < (int64_t) ARM_MS * 1000;
    const char *pw = armed && !strcmp(KEYS[s_armed].verb, "power")  ? "Off?"    : "Power";
    const char *sw = armed && !strcmp(KEYS[s_armed].verb, "source") ? "Switch?" : "Source";

    int n = snprintf(s_state, sizeof(s_state),
                     "{\"status\":\"%s\",\"next\":\"%s\",\"online\":%d,"
                     "\"pk\":%d,\"pn\":%d,\"pa\":%d,\"pp\":%d,\"pairing\":%d,"
                     "\"pairwhy\":\"%s\",\"canwake\":%d,\"why\":\"%s\","
                     "\"pw\":\"%s\",\"sw\":\"%s\"",
                     status, PAGE_NEXT[s_page], online ? 1 : 0,
                     online && paired && s_page == PAGE_KEYS ? 1 : 0,
                     online && paired && s_page == PAGE_NAV ? 1 : 0,
                     online && s_page == PAGE_APPS ? 1 : 0,
                     online && !paired && keys_page ? 1 : 0,
                     t.pair == PAIR_WAITING ? 1 : 0,
                     pairwhy, t.has_mac ? 1 : 0, why, pw, sw);
    /* Installed apps take the slots in catalogue order, so the first row is
     * the ones people actually open. */
    int slot = 1;
    for (size_t i = 0; i < N_APPS && slot <= N_SLOTS; i++) {
        if (!(t.installed & (1u << i))) continue;
        n += snprintf(s_state + n, sizeof(s_state) - (size_t) n,
                      ",\"app%d\":\"%s\",\"a%d\":1", slot, APPS[i].label, slot);
        slot++;
    }
    for (; slot <= N_SLOTS; slot++) {
        n += snprintf(s_state + n, sizeof(s_state) - (size_t) n,
                      ",\"app%d\":\"\",\"a%d\":0", slot, slot);
    }
    snprintf(s_state + n, sizeof(s_state) - (size_t) n, "}");
    plug_refresh(s_state);
}

/* Which catalogue entry a view slot currently holds. */
static int slot_to_app(int slot)
{
    int seen = 0;
    for (size_t i = 0; i < N_APPS; i++) {
        if (!(s_tv.installed & (1u << i))) continue;
        if (++seen == slot) return (int) i;
    }
    return -1;
}

static void post(cmd_kind_t kind, int arg)
{
    cmd_t c = { .kind = kind, .arg = arg };
    if (xQueueSend(s_cmds, &c, 0) != pdTRUE) {
        /* A full queue means the worker is stuck on a slow TV; dropping the
         * tap is better than blocking the UI task behind it. */
        ESP_LOGW(TAG, "tap dropped: worker busy");
    }
}

static esp_err_t init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_cmds = xQueueCreate(8, sizeof(cmd_t));
    if (!s_lock || !s_cmds) {
        return ESP_ERR_NO_MEM;
    }
    s_tv.phase = PH_SEARCH;
    s_tv.pair = PAIR_NONE;
    nvs_load();
    snprintf(s_tv.note, sizeof(s_tv.note), "looking for the TV");
    return ESP_OK;
}

static const char *view(void)
{
    return tv_view_start;
}

static void event(const char *verb)
{
    if (!strcmp(verb, "home")) {
        plug_home();
    } else if (!strcmp(verb, "page")) {
        s_page = (s_page + 1) % N_PAGES;
        s_dirty = true;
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
        for (size_t i = 0; i < N_KEYS; i++) {
            if (strcmp(KEYS[i].verb, verb + 4) == 0) {
                bool guarded = !strcmp(KEYS[i].verb, "power") || !strcmp(KEYS[i].verb, "source");
                if (guarded) {
                    int64_t now = esp_timer_get_time();
                    if (s_armed != (int) i || now - s_armed_us > (int64_t) ARM_MS * 1000) {
                        s_armed = (int) i;
                        s_armed_us = now;
                        s_dirty = true;     /* the key becomes a question */
                        return;
                    }
                    s_armed = -1;
                }
                /* Immediate local feedback for the level keys (TOUCH.md
                 * rule 6): show what the tap asked for now; the read-back
                 * corrects it within the same command. */
                if (i <= 1) {
                    lock();
                    s_tv.volume += i == 0 ? (s_tv.volume < 100) : -(s_tv.volume > 0);
                    unlock();
                    s_dirty = true;
                }
                post(CMD_KEY, (int) i);
                return;
            }
        }
    }
}

static void stop(void)
{
    /* The worker keeps running: it is the thing that notices the TV coming
     * back, and a stop() that killed it mid-request would leave a socket
     * half-open. It only draws while s_open is set. */
    s_open = false;
}

static void tick(void)
{
    if (!s_open) {
        /* First tick after view(): the worker starts here rather than in
         * init() so a set that never opens this app never runs its search.
         * 8 KiB of stack: the TLS handshake for the channel happens on it. */
        s_open = true;
        if (!s_worker) {
            xTaskCreate(worker, "samsung", 8192, NULL, 4, &s_worker);
        }
        redraw();
        return;
    }
    if (s_armed >= 0 && esp_timer_get_time() - s_armed_us >= (int64_t) ARM_MS * 1000) {
        s_armed = -1;       /* the question expired unanswered */
        s_dirty = true;
    }
    if (s_dirty) {
        s_dirty = false;
        redraw();
    }
}

plug_api_t samsung_tv_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
