/*
 * A Samsung Tizen TV, from the panel: volume, mute, which app is on, and a
 * way to switch the set on.
 *
 * Which protocol, and why
 * -----------------------
 * The reference implementation documents two ways to talk to a 2021 Tizen
 * set, and they are not equal in cost:
 *
 *   * plain request/response - `GET :8001/api/v2/` for identity and power
 *     state, `POST :8001/api/v2/applications/<id>` to put an app on screen,
 *     and UPnP SOAP on :9197 (`RenderingControl`) to read and set volume and
 *     mute. One HTTP exchange each, no session, no secret, no TLS.
 *
 *   * the remote-control WebSocket on :8002 - the only route to the key
 *     table (channel, navigation, KEY_POWER). It needs a hand-rolled
 *     WebSocket client, TLS against a self-signed certificate that the panel
 *     would have to be told to trust, a pairing token granted by a prompt on
 *     the TV screen and kept in NVS, and it is write-only: it never says
 *     whether a key did anything.
 *
 * This plugin is the first one, on purpose. What the reference measured is
 * that the first covers what a display panel is for: `SetVolume` replaces N
 * volume keys with one call that returns the real level; app launch replaces
 * KEY_HOME plus a walk across the home bar; and mute reads back. The keys the
 * WebSocket adds - channels, arrows, OK - are for a set showing broadcast TV,
 * and the reference's own guidance is to prefer launch over navigation. The
 * cost of taking the second route would have been a new capability whose
 * header hands a plugin "connect over TLS but do not verify", which cap_tls
 * refuses to expose for a reason.
 *
 * What the choice gives up, stated so nobody has to discover it: no channel
 * up/down, no arrow keys, and no power OFF - none of those exist outside the
 * paired channel. Power ON is covered by Wake-on-LAN, which is the only thing
 * that works for a TV in standby anyway (KEYS.md: KEY_POWERON over WiFi is a
 * trap; the network stack is down).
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
 * Nothing here runs on the UI task. Every socket lives on one worker; the UI
 * task reads a snapshot under a mutex and redraws when told. A TV that is off,
 * unplugged or moved to another network is a note on the status line, never a
 * crash and never a screen that stops updating.
 */
/* @req PLG-19 */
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
#include "plug.h"

static const char *TAG = "samsung";

extern const char tv_view_start[] asm("_binary_samsung_tv_lumi_json_start");

/* Where the TV's services live. Fixed by Samsung, verified by the reference
 * against a real set and reproduced by its mock. */
#define PORT_INFO   8001
#define PORT_UPNP   9197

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

typedef enum {
    PH_SEARCH,      /* looking: cached address first, then the segment */
    PH_ONLINE,      /* :8001 and :9197 answer; volume is being read back */
    PH_OFFLINE,     /* nothing answers, and the screen says so */
    PH_WAKING,      /* magic packet sent; not "on" until the TV says so */
} phase_t;

typedef enum {
    CMD_VOL_UP, CMD_VOL_DOWN, CMD_MUTE, CMD_WAKE, CMD_SEARCH, CMD_LAUNCH,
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
    char     note[96];       /* the status line: what happened last */
} tv_t;

static tv_t              s_tv;
static SemaphoreHandle_t s_lock;
static QueueHandle_t     s_cmds;
static TaskHandle_t      s_worker;
static volatile bool     s_dirty;     /* the worker changed s_tv */
static volatile bool     s_open;      /* this app owns the screen */
static int64_t           s_wake_started_us;

static char s_state[640];

/* ------------------------------------------------------------- NVS ------- */

/* The pairing, such as it is: no secret, just where the TV was and what it
 * is called. Losing it costs a search, not a prompt on the TV screen - one of
 * the concrete things the protocol choice above buys. */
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
    nvs_close(h);
}

static void nvs_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        /* A panel that cannot remember still works; it searches every boot.
         * Say so once rather than on every save. */
        ESP_LOGW(TAG, "NVS refused; the TV will be searched for on every boot");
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
    nvs_commit(h);
    nvs_close(h);
}

/* ----------------------------------------------------------- helpers ----- */

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* Set the status line and ask the UI task to redraw. Called on the worker. */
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
static bool soap(const char *action, const char *args, const char *want,
                 int *out)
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
             "<InstanceID>0</InstanceID><Channel>Master</Channel>%s</u:%s>"
             "</s:Body></s:Envelope>", action, args, action);
    size_t len = 0;
    if (cap_https_post(url, "text/xml; charset=\"utf-8\"", hdr, body,
                       reply, sizeof(reply), &len) != ESP_OK) {
        return false;
    }
    if (strstr(reply, "<errorCode>")) {
        return false;
    }
    if (want) {
        char open[32];
        snprintf(open, sizeof(open), "<%s>", want);
        const char *p = strstr(reply, open);
        if (!p) {
            return false;
        }
        *out = atoi(p + strlen(open));
    }
    return true;
}

/* Read volume and mute back. The reference is blunt about why this exists:
 * a display that dead-reckons volume from what it sent drifts the moment
 * anyone touches the real remote. */
static bool poll_state(void)
{
    int vol = 0, mute = 0;
    if (!soap("GetVolume", "", "CurrentVolume", &vol)) {
        return false;
    }
    if (!soap("GetMute", "", "CurrentMute", &mute)) {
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

static void handle(const cmd_t *c)
{
    switch (c->kind) {
    case CMD_VOL_UP:
    case CMD_VOL_DOWN: {
        if (s_tv.phase != PH_ONLINE) {
            note("the TV is not answering");
            return;
        }
        /* From the TV's number, not the panel's: the screen was bumped
         * locally for feedback, and two taps in a row must not compound. */
        int have = 0;
        if (!soap("GetVolume", "", "CurrentVolume", &have)) {
            go_offline("the TV stopped answering");
            return;
        }
        int want = have + (c->kind == CMD_VOL_UP ? 1 : -1);
        if (want < 0) want = 0;
        if (want > 100) want = 100;
        char args[48];
        snprintf(args, sizeof(args), "<DesiredVolume>%d</DesiredVolume>", want);
        if (!soap("SetVolume", args, NULL, NULL) || !poll_state()) {
            go_offline("the TV stopped answering");
        }
        return;
    }
    case CMD_MUTE: {
        if (s_tv.phase != PH_ONLINE) {
            note("the TV is not answering");
            return;
        }
        const char *args = s_tv.muted ? "<DesiredMute>0</DesiredMute>"
                                      : "<DesiredMute>1</DesiredMute>";
        if (!soap("SetMute", args, NULL, NULL) || !poll_state()) {
            go_offline("the TV stopped answering");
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
            go_offline("the TV stopped answering");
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

static void redraw(void)
{
    tv_t t;
    lock();
    t = s_tv;
    unlock();

    /* The header shows a level only while it is live. Once the TV stops
     * answering the number moves down into the note with its age (PLG-16:
     * never present a stale value as live), which also gives the status
     * line back the width it needs to say what happened. */
    char vol[32] = "";
    if (t.phase == PH_ONLINE) {
        snprintf(vol, sizeof(vol), t.muted ? "muted (%d)" : "vol %d", t.volume);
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

    int n = snprintf(s_state, sizeof(s_state),
                     "{\"vol\":\"%s\",\"status\":\"%s\","
                     "\"online\":%d,\"canwake\":%d,\"why\":\"%s\"",
                     vol, t.note,
                     t.phase == PH_ONLINE ? 1 : 0, t.has_mac ? 1 : 0, why);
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
    } else if (!strcmp(verb, "vol.up")) {
        /* Immediate local feedback (TOUCH.md rule 6): show the level the tap
         * asked for now; the read-back corrects it within a poll. */
        lock(); if (s_tv.volume < 100) s_tv.volume++; unlock();
        s_dirty = true;
        post(CMD_VOL_UP, 0);
    } else if (!strcmp(verb, "vol.down")) {
        lock(); if (s_tv.volume > 0) s_tv.volume--; unlock();
        s_dirty = true;
        post(CMD_VOL_DOWN, 0);
    } else if (!strcmp(verb, "mute")) {
        post(CMD_MUTE, 0);
    } else if (!strcmp(verb, "wake")) {
        post(CMD_WAKE, 0);
    } else if (!strcmp(verb, "search")) {
        post(CMD_SEARCH, 0);
    } else if (!strncmp(verb, "launch.", 7)) {
        int app = slot_to_app(atoi(verb + 7));
        if (app >= 0) {
            post(CMD_LAUNCH, app);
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
         * init() so a set that never opens this app never runs its search. */
        s_open = true;
        if (!s_worker) {
            xTaskCreate(worker, "samsung", 6144, NULL, 4, &s_worker);
        }
        redraw();
        return;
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
