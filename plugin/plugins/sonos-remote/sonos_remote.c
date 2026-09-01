/*
 * Sonos remote — now playing, transport and volume for one Sonos zone.
 *
 * The Sonos half of the `upnp.av` story. Everything about finding a device,
 * fetching its description and speaking SOAP to it is the library's; what is
 * here is what makes a Sonos a Sonos rather than a renderer, learned from the
 * captures in OWNER/reference-implementations (sonos/README.md):
 *
 * — Its search target is ZonePlayer:1, and a playing speaker drops a quarter
 *   of its SSDP replies, so discovery is several short rounds, not one long.
 * — The room is <roomName>/GetZoneAttributes, not friendlyName, which reads
 *   "192.168.1.77 — SYMFONISK ..." on the panel.
 * — A grouped member's transport state is its coordinator's. It says so with
 *   a TrackURI of "x-rincon:<uuid>" and empty metadata; the coordinator is
 *   found through the zone group topology and asked instead. Volume stays
 *   local, because that is what the knob on the speaker does.
 * — Metadata is DIDL-Lite escaped into an element, so it is unescaped once
 *   for the document and once per value.
 * — Volume is adjusted with SetRelativeVolume, which clamps on the device and
 *   answers with the new value. Read-modify-write against a speaker someone
 *   else is also turning is how a remote ends up at 100.
 * — Art is JPEG, and the CDN kinds a Sonos hands out (radio, /getaa) are
 *   progressive, which TJpgDec does not decode. The image is sniffed for its
 *   SOF marker and named, not drawn. The panel has no image node, so no kind
 *   is drawn yet; saying which kind it was is what keeps that honest.
 *
 * Shape: a worker task talks to the speaker; tick(), on the UI task, copies
 * the worker's latest snapshot and redraws when it changed. Nothing on the
 * UI task ever waits on a socket. That is the whole reason there is a task,
 * and the reason the panel keeps drawing while a speaker is unplugged.
 *
 * Failure is a phase, not an exception (PLG-16): a speaker that does not
 * answer leaves the last values on screen with their age; a SOAP fault names
 * its code; a search that finds nothing says so and tries again when asked.
 * None of them blank the screen and none of them reach a restart.
 *
 * Driven against mock_sonos.py and the fixtures. Never against a speaker.
 */
/* @req PLG-2 */
/* @req PLG-3 */
/* @req PLG-16 */
/* @req PLG-18 */
/* @req UI-1 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_https.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "plug.h"
#include "upnp_av.h"

static const char *TAG = "sonos";

extern const char sonos_view_start[] asm("_binary_sonos_lumi_json_start");

#define ZONEPLAYER_ST   "urn:schemas-upnp-org:device:ZonePlayer:1"
#define SEARCH_ROUNDS   3       /* independent losses; three rounds at 25 %
                                 * drop leaves 1.6 % of playing speakers unseen */
#define SEARCH_ROUND_MS 900
#define POLL_MS         2000    /* README: 1-2 s is what the app does */
#define REPLY_CAP       2048    /* GetPositionInfo is 1504 bytes */
#define TOPOLOGY_CAP    8192    /* GetZoneGroupState is 5.9 KB for 5 zones */
#define ART_CAP         4096    /* PLG-15: what a 320x240 panel may hold */

/* What the screen shows. The worker fills one, the UI task reads the other,
 * and the copy between them is the only place both tasks touch memory. Sized
 * for one 320 px line at the fonts used, so the cut happens once here rather
 * than as a wrapped line that steals its height from the transport row; the
 * document fixes each text line's height as the second line of defence. */
typedef struct {
    char zone[32];
    char title[28];      /* 26 chars of lg is one 320 px line */
    char artist[64];     /* "artist - album"; the label is one fixed line and
                          * clips the rest, so this only has to fill a wide one */
    char note[112];
    char art[64];        /* what became of the album art */
    int  volume;
    bool muted;
    bool playing;
    bool reachable;
} snap_t;

typedef enum { IDLE, SEARCHING, LIVE, NOSPEAKER, OFFLINE } phase_t;
typedef enum { CMD_NONE, CMD_PLAY, CMD_PAUSE, CMD_TOGGLE, CMD_NEXT, CMD_PREV,
               CMD_VOL_UP, CMD_VOL_DOWN, CMD_RETRY } cmd_t;

/* Everything the worker needs, allocated when it starts and freed when it
 * exits. Two device records and a reply buffer are 5 KB; PLG-15 caps a
 * plugin's statics at 4 KB, and there is no reason for them to exist while
 * the calculator is on screen. */
typedef struct {
    upnp_av_device_t dev;     /* the zone this remote controls */
    upnp_av_device_t coord;   /* its group coordinator, when it has one */
    char reply[REPLY_CAP];
    char meta[1024];          /* the DIDL document out of a reply */
    char last_art[192];       /* art URL already sniffed, so once per track */
    snap_t snap;
} ctx_t;

static const char *const k_services[] = { "AVTransport", "RenderingControl",
                                          "ZoneGroupTopology",
                                          "DeviceProperties", NULL };
static const char *const k_coord_services[] = { "AVTransport", NULL };

/* Where a Sonos keeps its services, on every model since the ZP100. The
 * description lists them too, and the library reads it when it does; but
 * the reference mock's description carries no service list at all, and a
 * speaker whose description could not be parsed is still a speaker whose
 * URLs are known. Fixed paths are Sonos knowledge, so they live here and
 * not in the library. */
static const struct { const char *type, *path; } k_sonos_paths[] = {
    { "AVTransport",       "/MediaRenderer/AVTransport/Control" },
    { "RenderingControl",  "/MediaRenderer/RenderingControl/Control" },
    { "ZoneGroupTopology", "/ZoneGroupTopology/Control" },
    { "DeviceProperties",  "/DeviceProperties/Control" },
};

/* Fill in any wanted service the description did not name. */
static void complete_services(upnp_av_device_t *d, const char *const *wanted)
{
    for (int i = 0; wanted[i]; i++) {
        bool have = false;
        for (int k = 0; k < d->nsvc; k++) {
            have |= strcmp(d->svc[k].type, wanted[i]) == 0;
        }
        if (have || d->nsvc >= UPNP_AV_MAX_SERVICES) {
            continue;
        }
        for (size_t p = 0; p < sizeof(k_sonos_paths) / sizeof(k_sonos_paths[0]); p++) {
            if (strcmp(k_sonos_paths[p].type, wanted[i]) == 0) {
                upnp_av_service_t *s = &d->svc[d->nsvc++];
                snprintf(s->type, sizeof(s->type), "%s", wanted[i]);
                snprintf(s->control, sizeof(s->control), "%s%s", d->base,
                         k_sonos_paths[p].path);
                d->found = true;
            }
        }
    }
}

/* Shared between the worker and the UI task. `s_front` is written under
 * the critical section only; everything else is a single word with one
 * writer. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static snap_t s_front;
static volatile bool s_dirty;
static volatile phase_t s_phase;
static volatile cmd_t s_cmd;            /* one slot; a remote is not a queue */
static volatile bool s_run;             /* the worker keeps going while true */
static volatile bool s_alive;           /* the worker task exists */
static SemaphoreHandle_t s_kick;        /* wakes the worker before its poll */
static int64_t s_last_ok_us;            /* when the speaker last answered */
static char s_state[960];               /* the state document for redraw(): every
                                         * field at its escaped worst still fits */

/* ------------------------------------------------------------ small tools */

static void publish(const snap_t *s)
{
    taskENTER_CRITICAL(&s_mux);
    s_front = *s;
    taskEXIT_CRITICAL(&s_mux);
    s_dirty = true;
}

static void note(ctx_t *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->snap.note, sizeof(c->snap.note), fmt, ap);
    va_end(ap);
}

/* The structured half of a failure (PLG-16): the screen gets the note, the
 * serial log gets a line an agent with no panel in front of it can act on,
 * naming what failed and what would have to change. `what` and `change` are
 * short fixed strings, never speaker-supplied text, so the line stays JSON. */
static void report(const char *what, const char *change, int code)
{
    printf("@@FAIL {\"id\":\"sonos-remote\",\"what\":\"%s\","
           "\"change\":\"%s\",\"code\":%d}\n", what, change, code);
}

/* Put `s` into a JSON string, escaping what JSON requires and cutting at a
 * UTF-8 boundary. The renderer builds the document from this; a title with a
 * quote in it must not be able to break the whole screen. */
static int jstr(char *out, size_t cap, const char *s)
{
    size_t n = 0;
    for (; *s && n + 6 < cap; s++) {
        unsigned char ch = (unsigned char) *s;
        if (ch == '"' || ch == '\\') {
            out[n++] = '\\';
            out[n++] = (char) ch;
        } else if (ch < 0x20) {
            n += (size_t) snprintf(out + n, cap - n, "\\u%04x", ch);
        } else {
            out[n++] = (char) ch;
        }
    }
    out[n] = '\0';
    return (int) n;
}

/* Copy at most `cap` bytes of `s` and never split a multibyte character; a
 * cut UTF-8 sequence renders as a box, or worse, as the next glyph. */
static void ucpy(char *out, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char) s[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, s, n);
    out[n] = '\0';
}

/* ---------------------------------------------------------- the speaker */

static void mark_reachable(ctx_t *c, bool ok)
{
    if (ok) {
        s_last_ok_us = esp_timer_get_time();
    }
    c->snap.reachable = ok;
}

/* A transport-level failure — no answer, connection refused, too big. A
 * fault is not one of these: the speaker answered, it just said no. */
static bool transport_failed(esp_err_t err)
{
    return err != ESP_OK && err != ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t call(ctx_t *c, const upnp_av_device_t *dev, const char *svc,
                      const char *action, const char *args, int *code)
{
    esp_err_t err = upnp_av_action(dev, svc, action, args, c->reply,
                                   REPLY_CAP, code);
    if (transport_failed(err)) {
        mark_reachable(c, false);
    } else {
        mark_reachable(c, true);
    }
    return err;
}

/* Find the coordinator `uuid` in the zone group topology and describe it.
 * The topology is 6 KB of escaped XML, read into a buffer that lives for
 * this call. Failure leaves `coord` as it was: the remote then shows the
 * member's own (empty) state and says why, rather than nothing. */
static bool follow_coordinator(ctx_t *c, const char *uuid)
{
    if (c->coord.found && strcmp(c->coord.udn, uuid) == 0) {
        return true;
    }
    char *topo = malloc(TOPOLOGY_CAP);
    if (!topo) {
        note(c, "no memory for the zone topology");
        return false;
    }
    int code = 0;
    esp_err_t err = upnp_av_action(&c->dev, "ZoneGroupTopology",
                                   "GetZoneGroupState", NULL, topo,
                                   TOPOLOGY_CAP, &code);
    bool ok = false;
    if (err == ESP_OK) {
        upnp_av_unescape(topo);
        char needle[64];
        snprintf(needle, sizeof(needle), "UUID=\"%s\"", uuid);
        char *m = strstr(topo, needle);
        char *loc = m ? strstr(m, "Location=\"") : NULL;
        char *end = loc ? strchr(loc + 10, '"') : NULL;
        if (end) {
            *end = '\0';
            esp_err_t derr = upnp_av_describe(loc + 10, k_coord_services,
                                              &c->coord);
            if (derr == ESP_ERR_NOT_FOUND) {
                complete_services(&c->coord, k_coord_services);
                derr = c->coord.found ? ESP_OK : derr;
            }
            ok = derr == ESP_OK;
            if (ok) {
                /* The member's own name comes from GetZoneAttributes; the
                 * coordinator's is right here in the topology. */
                char *zn = strstr(end + 1, "ZoneName=\"");
                char *ze = zn ? strchr(zn + 10, '"') : NULL;
                if (ze) {
                    *ze = '\0';
                    snprintf(c->coord.name, sizeof(c->coord.name), "%s", zn + 10);
                }
            }
        }
    } else if (transport_failed(err)) {
        mark_reachable(c, false);
    }
    free(topo);
    if (!ok) {
        ESP_LOGW(TAG, "coordinator %s not followed (%s)", uuid,
                 esp_err_to_name(err));
    }
    return ok;
}

/* The art is not drawn — the panel has no image node — but what would happen
 * if it were is decided here rather than discovered on a bench later: the
 * kind is sniffed from the SOF marker and the budget is enforced by
 * cap_https refusing anything over ART_CAP. Either way the screen says what
 * it has and why it is not showing it. */
static void sniff_art(ctx_t *c, const char *uri)
{
    if (!uri[0]) {
        snprintf(c->snap.art, sizeof(c->snap.art), "no art for this track");
        return;
    }
    char url[300];       /* base (80) plus the longest URI kept (192) */
    if (uri[0] == '/') {
        snprintf(url, sizeof(url), "%s%s", c->dev.base, uri);
    } else {
        snprintf(url, sizeof(url), "%s", uri);
    }
    if (strcmp(url, c->last_art) == 0) {
        return;
    }
    snprintf(c->last_art, sizeof(c->last_art), "%.*s",
             (int) sizeof(c->last_art) - 1, url);

    unsigned char *img = malloc(ART_CAP);
    if (!img) {
        snprintf(c->snap.art, sizeof(c->snap.art), "art skipped: no memory");
        return;
    }
    size_t len = 0;
    esp_err_t err = cap_https_get(url, (char *) img, ART_CAP, &len);
    if (err == ESP_ERR_INVALID_SIZE) {
        snprintf(c->snap.art, sizeof(c->snap.art),
                 "art over the %d KB budget, not fetched", ART_CAP / 1024);
    } else if (err != ESP_OK) {
        snprintf(c->snap.art, sizeof(c->snap.art), "art unreachable (%s)",
                 esp_err_to_name(err));
    } else if (len < 4 || img[0] != 0xFF || img[1] != 0xD8) {
        snprintf(c->snap.art, sizeof(c->snap.art), "art is not a JPEG");
    } else {
        /* Walk the marker chain to the first SOF. C0/C1 are baseline and
         * extended sequential, which TJpgDec decodes; C2 is progressive,
         * which it does not, and which is what Sonos radio and /getaa
         * serve. Everything else is exotic enough to name by number. */
        const char *kind = "JPEG of unknown kind, not drawn";
        for (size_t i = 2; i + 4 <= len && img[i] == 0xFF;) {
            unsigned char m = img[i + 1];
            if (m == 0xFF) {
                i++;
                continue;
            }
            if (m == 0xC0 || m == 0xC1) {
                kind = "baseline JPEG, not drawn";
                break;
            }
            if (m == 0xC2) {
                kind = "progressive JPEG, no decoder";
                break;
            }
            if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) {
                i += 2;
                continue;
            }
            i += 2 + (((size_t) img[i + 2] << 8) | img[i + 3]);
        }
        snprintf(c->snap.art, sizeof(c->snap.art), "%s, %u B", kind,
                 (unsigned) len);
    }
    free(img);
    ESP_LOGI(TAG, "art: %s", c->snap.art);
}

/* One poll: transport state and track from whoever is playing, volume from
 * this zone. Each read that fails is noted and the rest still happen. */
static void poll(ctx_t *c)
{
    int code = 0;
    esp_err_t err;
    const upnp_av_device_t *tr = &c->dev;
    char v[64];

    /* GetPositionInfo first: it is what tells us whether to ask elsewhere. */
    err = call(c, tr, "AVTransport", "GetPositionInfo", NULL, &code);
    if (err == ESP_OK && upnp_av_tag(c->reply, "TrackURI", v, sizeof(v)) &&
        strncmp(v, "x-rincon:", 9) == 0) {
        if (follow_coordinator(c, v + 9)) {
            tr = &c->coord;
            err = call(c, tr, "AVTransport", "GetPositionInfo", NULL, &code);
        } else {
            note(c, "grouped, coordinator not reachable");
        }
    } else if (c->coord.found) {
        /* Standalone again: forget the group. */
        memset(&c->coord, 0, sizeof(c->coord));
    }
    if (err == ESP_OK) {
        c->snap.title[0] = c->snap.artist[0] = '\0';
        char art[192] = "";
        if (upnp_av_tag(c->reply, "TrackMetaData", c->meta, sizeof(c->meta))) {
            upnp_av_unescape(c->meta);
            char artist[48] = "", album[48] = "";
            if (upnp_av_tag(c->meta, "dc:title", v, sizeof(v))) {
                upnp_av_unescape(v);
                ucpy(c->snap.title, sizeof(c->snap.title), v);
            }
            if (upnp_av_tag(c->meta, "dc:creator", artist, sizeof(artist))) {
                upnp_av_unescape(artist);
            }
            if (upnp_av_tag(c->meta, "upnp:album", album, sizeof(album))) {
                upnp_av_unescape(album);
            }
            char line[100];
            snprintf(line, sizeof(line), "%s%s%s", artist,
                     artist[0] && album[0] ? " - " : "", album);
            ucpy(c->snap.artist, sizeof(c->snap.artist), line);
            if (upnp_av_tag(c->meta, "upnp:albumArtURI", art, sizeof(art))) {
                upnp_av_unescape(art);
            }
        }
        if (!c->snap.title[0]) {
            snprintf(c->snap.title, sizeof(c->snap.title), "nothing queued");
        }
        sniff_art(c, art);
    } else if (err == ESP_ERR_INVALID_RESPONSE) {
        note(c, "position refused (UPnP %d)", code);
    }

    err = call(c, tr, "AVTransport", "GetTransportInfo", NULL, &code);
    if (err == ESP_OK &&
        upnp_av_tag(c->reply, "CurrentTransportState", v, sizeof(v))) {
        c->snap.playing = strcmp(v, "PLAYING") == 0 ||
                          strcmp(v, "TRANSITIONING") == 0;
    }

    err = call(c, &c->dev, "RenderingControl", "GetVolume",
               "<Channel>Master</Channel>", &code);
    if (err == ESP_OK && upnp_av_tag(c->reply, "CurrentVolume", v, sizeof(v))) {
        c->snap.volume = atoi(v);
    }
    err = call(c, &c->dev, "RenderingControl", "GetMute",
               "<Channel>Master</Channel>", &code);
    if (err == ESP_OK && upnp_av_tag(c->reply, "CurrentMute", v, sizeof(v))) {
        c->snap.muted = atoi(v) != 0;
    }
}

/* Transport goes to the coordinator, volume stays here (README finding 8). */
static void command(ctx_t *c, cmd_t cmd)
{
    const upnp_av_device_t *tr = c->coord.found ? &c->coord : &c->dev;
    const char *action = NULL, *svc = "AVTransport", *args = "<Speed>1</Speed>";
    char adj[64];
    switch (cmd) {
    case CMD_PLAY:   action = "Play"; break;
    case CMD_PAUSE:  action = "Pause"; args = NULL; break;
    case CMD_TOGGLE: action = c->snap.playing ? "Pause" : "Play";
                     args = c->snap.playing ? NULL : args; break;
    case CMD_NEXT:   action = "Next"; args = NULL; break;
    case CMD_PREV:   action = "Previous"; args = NULL; break;
    case CMD_VOL_UP:
    case CMD_VOL_DOWN:
        tr = &c->dev;
        svc = "RenderingControl";
        action = "SetRelativeVolume";
        snprintf(adj, sizeof(adj), "<Channel>Master</Channel><Adjustment>%d</Adjustment>",
                 cmd == CMD_VOL_UP ? 4 : -4);
        args = adj;
        break;
    default:
        return;
    }
    int code = 0;
    esp_err_t err = call(c, tr, svc, action, args, &code);
    if (err == ESP_OK) {
        note(c, "%s: ok", action);
        char v[16];
        if (upnp_av_tag(c->reply, "NewVolume", v, sizeof(v))) {
            c->snap.volume = atoi(v);
        }
        if (cmd == CMD_PLAY || (cmd == CMD_TOGGLE && !c->snap.playing)) {
            c->snap.playing = true;
        } else if (cmd == CMD_PAUSE || cmd == CMD_TOGGLE) {
            c->snap.playing = false;
        }
    } else if (err == ESP_ERR_INVALID_RESPONSE) {
        report("action refused by the speaker", action, code);
        /* The codes a Sonos actually sends, in the words the README gives
         * them; anything else is shown by number so it can be looked up. */
        note(c, "%s refused: %s (UPnP %d)", action,
             code == 402 ? "invalid argument"
             : code == 401 ? "no such action"
             : code == 701 ? "not available now" : "fault", code);
    } else {
        note(c, "%s failed: %s", action, esp_err_to_name(err));
    }
}

static bool discover(ctx_t *c)
{
    char location[192];
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (int round = 0; round < SEARCH_ROUNDS && s_run; round++) {
        note(c, "looking for a Sonos, round %d of %d", round + 1, SEARCH_ROUNDS);
        publish(&c->snap);
        err = upnp_av_search(ZONEPLAYER_ST, SEARCH_ROUND_MS, location,
                             sizeof(location));
        if (err == ESP_OK) {
            break;
        }
    }
    if (err != ESP_OK) {
        note(c, "no Sonos in %d rounds - tap to retry", SEARCH_ROUNDS);
        report("no ZonePlayer answered SSDP",
               "a Sonos on this segment, or SSDP_TARGET at compose time", 0);
        return false;
    }
    err = upnp_av_describe(location, k_services, &c->dev);
    if (err == ESP_ERR_NOT_FOUND) {
        complete_services(&c->dev, k_services);
        err = c->dev.found ? ESP_OK : err;
    }
    if (err != ESP_OK) {
        note(c, "description: %s - tap to retry", esp_err_to_name(err));
        report("device description unreadable", esp_err_to_name(err), (int) err);
        return false;
    }
    int code = 0;
    if (call(c, &c->dev, "DeviceProperties", "GetZoneAttributes", NULL,
             &code) == ESP_OK &&
        upnp_av_tag(c->reply, "CurrentZoneName", c->snap.zone,
                    sizeof(c->snap.zone))) {
        upnp_av_unescape(c->snap.zone);
    } else {
        ucpy(c->snap.zone, sizeof(c->snap.zone), c->dev.name);
    }
    return true;
}

static void worker(void *arg)
{
    (void) arg;
    ctx_t *c = calloc(1, sizeof(*c));
    if (!c) {
        /* Stated behaviour (PLG-14): the screen says so and stays. */
        snap_t s = { .note = "no memory for the remote; try again later" };
        publish(&s);
        report("no memory for the remote", "free heap when the app opens", 0);
        s_phase = NOSPEAKER;
        s_alive = false;
        vTaskDelete(NULL);
        return;
    }
    snprintf(c->snap.zone, sizeof(c->snap.zone), "Sonos");
    snprintf(c->snap.title, sizeof(c->snap.title), "...");

    while (s_run) {
        if (!c->dev.found) {
            s_phase = SEARCHING;
            if (discover(c)) {
                s_phase = LIVE;
                note(c, "found %s", c->snap.zone);
            } else {
                s_phase = NOSPEAKER;
                publish(&c->snap);
                /* Wait for a retry tap; a search that never answers is not
                 * worth repeating every two seconds against a dark segment. */
                while (s_run && s_cmd != CMD_RETRY) {
                    xSemaphoreTake(s_kick, pdMS_TO_TICKS(500));
                }
                s_cmd = CMD_NONE;
                continue;
            }
        }

        cmd_t cmd = s_cmd;
        s_cmd = CMD_NONE;
        if (cmd != CMD_NONE && cmd != CMD_RETRY) {
            command(c, cmd);
        }
        poll(c);

        if (c->snap.reachable) {
            s_phase = LIVE;
        } else {
            int age = (int) ((esp_timer_get_time() - s_last_ok_us) / 1000000);
            if (s_phase != OFFLINE) {
                report("speaker stopped answering",
                       "the speaker back on the network; the remote keeps polling",
                       0);
            }
            s_phase = OFFLINE;
            note(c, "unreachable %d s - showing last known", age);
        }
        publish(&c->snap);
        xSemaphoreTake(s_kick, pdMS_TO_TICKS(POLL_MS));
    }
    free(c);
    /* IDLE before not-alive: tick() starts a worker on exactly that pair,
     * and the other order would let it start one while this one still owns
     * the context. */
    s_phase = IDLE;
    s_alive = false;
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------ the plugin */

static void redraw(void)
{
    snap_t s;
    taskENTER_CRITICAL(&s_mux);
    s = s_front;
    taskEXIT_CRITICAL(&s_mux);

    char zone[80], title[112], artist[144], nt[240], art[144];
    jstr(zone, sizeof(zone), s.zone);
    jstr(title, sizeof(title), s.title);
    jstr(artist, sizeof(artist), s.artist);
    jstr(nt, sizeof(nt), s.note);
    jstr(art, sizeof(art), s.art);
    snprintf(s_state, sizeof(s_state),
             "{\"zone\":\"%s\",\"track\":\"%s\",\"artist\":\"%s\","
             "\"note\":\"%s\",\"art\":\"%s\",\"vol\":%d,\"voltxt\":\"%d%s\","
             "\"play\":\"%s\",\"live\":%s}",
             zone, title, artist, nt, art, s.volume, s.volume,
             s.muted ? " muted" : "", s.playing ? "\\uf04c" : "\\uf04b",
             s.reachable ? "true" : "false");
    plug_refresh(s_state);
}

static esp_err_t init(void)
{
    /* The address is the proof of sharing: dlna-renderer prints the same
     * one, and the emulator test compares them. */
    printf("@@USES {\"id\":\"sonos-remote\",\"cap\":\"upnp.av\",\"shared\":\"%p\"}\n",
           upnp_av_shared());
    s_kick = xSemaphoreCreateBinary();
    return s_kick ? ESP_OK : ESP_ERR_NO_MEM;
}

static const char *view(void)
{
    /* sonos.lumi.json is sized in mm per lumilang/TOUCH.md, with two
     * exceptions the renderer forces. `gap` is pixels only, and 13 px is
     * what 2 mm comes to on both rectangles this project owns (167 and
     * 165 dpi); a round panel would get that gap wrong, and the manifest
     * says rect for that reason. And the text lines have fixed pixel
     * heights (22 for lg, 16 for sm) because `wrap` is in the schema but
     * not in the renderer: every label wraps, and a wrapped note once
     * pushed the transport row off the bottom of the bench. A fixed line
     * clips instead, which is the cut a remote can live with. */
    return sonos_view_start;
}

static void tick(void)
{
    if (s_phase == IDLE && !s_alive) {
        s_run = true;
        s_alive = true;
        s_phase = SEARCHING;
        snap_t s = { .zone = "Sonos", .title = "...", .note = "starting" };
        publish(&s);
        /* 6 KB: TLS is not in play against a speaker, but the description
         * fetch and a topology fetch each hold an HTTP client on this stack. */
        if (xTaskCreate(worker, "sonos", 6144, NULL, 4, NULL) != pdPASS) {
            s_alive = false;
            s_phase = NOSPEAKER;
            snprintf(s.note, sizeof(s.note), "could not start the remote");
            publish(&s);
        }
        return;
    }
    if (s_dirty) {
        s_dirty = false;
        redraw();
    }
}

static void event(const char *verb)
{
    if (!verb) {
        return;
    }
    if (!strcmp(verb, "home")) {
        plug_home();
        return;
    }
    cmd_t cmd = CMD_NONE;
    const char *saying = NULL;
    if (!strcmp(verb, "play"))          { cmd = CMD_TOGGLE;   saying = "sending play/pause..."; }
    else if (!strcmp(verb, "next"))     { cmd = CMD_NEXT;     saying = "sending next..."; }
    else if (!strcmp(verb, "prev"))     { cmd = CMD_PREV;     saying = "sending previous..."; }
    else if (!strcmp(verb, "vol_up"))   { cmd = CMD_VOL_UP;   saying = "volume up..."; }
    else if (!strcmp(verb, "vol_down")) { cmd = CMD_VOL_DOWN; saying = "volume down..."; }
    else if (!strcmp(verb, "retry"))    { cmd = CMD_RETRY;    saying = "looking again..."; }
    if (cmd == CMD_NONE) {
        return;
    }
    if (s_phase == NOSPEAKER) {
        /* Any tap on a remote with no speaker is a request to look again. */
        cmd = CMD_RETRY;
        saying = "looking again...";
    }
    /* Feedback before the network answers: the note changes on the tap, the
     * values change when the speaker has spoken. TOUCH.md asks for a visible
     * response to every touch and a socket round trip is not one. */
    taskENTER_CRITICAL(&s_mux);
    snprintf(s_front.note, sizeof(s_front.note), "%s", saying);
    taskEXIT_CRITICAL(&s_mux);
    s_dirty = true;
    s_cmd = cmd;
    if (s_kick) {
        xSemaphoreGive(s_kick);
    }
}

static void stop(void)
{
    /* Tell the worker to leave and do not wait for it: it may be inside a
     * 4 s HTTP timeout, and the UI task must not stand still for that. It
     * frees its own memory on the way out; tick() will not start another
     * until it has (s_alive). */
    s_run = false;
    s_phase = IDLE;
    s_dirty = false;
    if (s_kick) {
        xSemaphoreGive(s_kick);
    }
}

const plug_api_t sonos_remote_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
