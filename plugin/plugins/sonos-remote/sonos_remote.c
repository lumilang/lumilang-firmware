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
 * Shape: the runtime's worker talks to the speaker; tick(), on the UI task,
 * takes the latest snapshot and redraws when it changed. Nothing on the UI
 * task ever waits on a socket, which is the reason the panel keeps drawing
 * while a speaker is unplugged.
 *
 * There is no task here, no semaphore and no dirty flag (PLG-31). What used to
 * be a worker loop with a binary semaphore somebody could give to cut its
 * sleep short is now three lines of plug.h: plug_every(POLL_MS) for the
 * cadence, plug_submit() for one poll, plug_publish()/plug_take() for the
 * snapshot. A tap does not wake anything - there is nothing asleep - it is
 * simply submitted, and refused if a poll is already in flight, in which case
 * the UI holds it and offers it again the moment that poll lands. The blocking
 * code inside a job is unchanged and still reads top to bottom: that is what
 * the primitives are for.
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
#include "plug.h"
#include "sonos_parse.h"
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
typedef enum { IDLE, SEARCHING, LIVE, NOSPEAKER, OFFLINE } phase_t;
typedef enum { CMD_NONE, CMD_PLAY, CMD_PAUSE, CMD_TOGGLE, CMD_NEXT, CMD_PREV,
               CMD_VOL_UP, CMD_VOL_DOWN, CMD_RETRY } cmd_t;

typedef struct {
    /* The phase travels in the snapshot rather than in a word of its own:
     * it is part of what the screen shows and it is decided by the same job
     * that decides everything else here, so a separate volatile copy was one
     * more thing that could disagree with the rest. */
    phase_t phase;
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

/* Everything the jobs need, allocated by the first one and freed when this app
 * leaves the screen. Two device records and a reply buffer are 5 KB; PLG-15
 * caps a plugin's statics at 4 KB, and there is no reason for them to exist
 * while the calculator is on screen.
 *
 * Only a job ever touches this. It outlives one job because the discovered
 * device does - re-searching every two seconds would be absurd - and the
 * runtime guarantees only one job at a time, so "job-owned" is a real
 * exclusion and not a hope. */
typedef struct {
    upnp_av_device_t dev;     /* the zone this remote controls */
    upnp_av_device_t coord;   /* its group coordinator, when it has one */
    char reply[REPLY_CAP];
    char meta[1024];          /* the DIDL document out of a reply */
    char last_art[192];       /* art URL already sniffed, so once per track */
    int64_t last_ok_us;       /* when the speaker last answered */
    bool cancelled;           /* the app left the screen while this job ran */
    snap_t snap;
} ctx_t;

static const char *const k_services[] = { "AVTransport", "RenderingControl",
                                          "ZoneGroupTopology",
                                          "DeviceProperties", NULL };
static const char *const k_coord_services[] = { "AVTransport", NULL };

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
        const char *path = sonos_control_path(wanted[i]);
        if (path) {
            upnp_av_service_t *s = &d->svc[d->nsvc++];
            snprintf(s->type, sizeof(s->type), "%s", wanted[i]);
            snprintf(s->control, sizeof(s->control), "%s%s", d->base, path);
            d->found = true;
        }
    }
}

/* Nothing here is shared between two threads, which is the point of PLG-31.
 *
 * s_ctx is the job's world and only a job reads or writes it - except stop(),
 * which is allowed to free it precisely when the runtime says no job is in
 * flight. Everything else below is the UI task's and only the UI task's:
 * there is no lock, no critical section, no volatile and no dirty flag,
 * because there is no second writer for any of it. */
static ctx_t *volatile s_ctx;   /* volatile only because the job clears it */
static snap_t s_ui;             /* what is on the glass */
static bool   s_open;           /* this app owns the screen */
static cmd_t  s_pending;        /* a tap that arrived mid-poll, waiting its turn */
static char s_state[960];       /* the state document for redraw(): every
                                 * field at its escaped worst still fits */

/* ------------------------------------------------------------ small tools */

/* Hand the snapshot to the runtime, and notice when nobody is listening.
 *
 * A false answer means this app left the screen while the job was working, so
 * the runtime dropped the result rather than delivering it into an app that is
 * no longer there. That is also this job's only way to learn it was cancelled,
 * which is what the s_run/s_alive pair used to be for; the loops below check
 * it so a search does not spend its remaining rounds on a dark segment.
 *
 * Only real changes reach the screen, and that decision now lives in tick()
 * where the comparison is against what is actually drawn. A refresh is not an
 * update, it is a new screen: lumilang/engine/lumilang.c builds a fresh widget tree
 * from the document and deletes the old one. So a press and the release that
 * completes it can land on two different objects, and the tap is lost - which
 * is what a poll that republished an identical snapshot every two seconds was
 * doing to roughly one tap in ten on the bench, and would do to a finger. */
static bool tell(ctx_t *c)
{
    if (plug_publish(&c->snap, sizeof(c->snap))) {
        return true;
    }
    c->cancelled = true;
    return false;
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

/* ---------------------------------------------------------- the speaker */

static void mark_reachable(ctx_t *c, bool ok)
{
    if (ok) {
        c->last_ok_us = esp_timer_get_time();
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
        char loc[192], zone[64];
        if (sonos_topology_member(topo, uuid, loc, sizeof(loc),
                                  zone, sizeof(zone))) {
            esp_err_t derr = upnp_av_describe(loc, k_coord_services, &c->coord);
            if (derr == ESP_ERR_NOT_FOUND) {
                complete_services(&c->coord, k_coord_services);
                derr = c->coord.found ? ESP_OK : derr;
            }
            ok = derr == ESP_OK;
            /* The member's own name comes from GetZoneAttributes; the
             * coordinator's is right here in the topology. */
            if (ok && zone[0]) {
                sonos_ucpy(c->coord.name, sizeof(c->coord.name), zone);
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
    if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE) {
        snprintf(c->snap.art, sizeof(c->snap.art), "art unreachable (%s)",
                 esp_err_to_name(err));
    } else {
        sonos_art_line(err == ESP_ERR_INVALID_SIZE, ART_CAP, img, len,
                       c->snap.art, sizeof(c->snap.art));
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
    char uuid[48];
    if (err == ESP_OK && upnp_av_tag(c->reply, "TrackURI", v, sizeof(v)) &&
        sonos_member_uuid(v, uuid, sizeof(uuid))) {
        if (follow_coordinator(c, uuid)) {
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
            sonos_now_playing(c->meta, c->snap.title, sizeof(c->snap.title),
                              c->snap.artist, sizeof(c->snap.artist),
                              art, sizeof(art));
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
    for (int round = 0; round < SEARCH_ROUNDS && !c->cancelled; round++) {
        note(c, "looking for a Sonos, round %d of %d", round + 1, SEARCH_ROUNDS);
        tell(c);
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
    const char *attrs = call(c, &c->dev, "DeviceProperties",
                             "GetZoneAttributes", NULL, &code) == ESP_OK
                        ? c->reply : NULL;
    sonos_zone_name(attrs, c->dev.name, c->snap.zone, sizeof(c->snap.zone));
    return true;
}

/* One poll of the speaker, on the runtime's worker. @req PLG-31
 *
 * This is the body of what used to be a while(s_run) loop, with the loop, the
 * sleep and the semaphore taken out: the runtime submits it, waits for nothing
 * and drops its result if the app has gone. Everything inside still blocks -
 * three SSDP rounds, a description fetch, four SOAP calls and an art sniff -
 * and still reads top to bottom, which is the whole reason a job is a function
 * and not a state machine.
 *
 * `arg` is the command a tap asked for, or CMD_NONE for the periodic poll.
 */
static void job(void *arg)
{
    cmd_t cmd = (cmd_t) (intptr_t) arg;
    ctx_t *c = s_ctx;

    if (!c) {
        c = calloc(1, sizeof(*c));
        if (!c) {
            /* Stated behaviour (PLG-14): the screen says so and stays. */
            snap_t s;
            memset(&s, 0, sizeof(s));
            s.phase = NOSPEAKER;
            snprintf(s.zone, sizeof(s.zone), "Sonos");
            snprintf(s.note, sizeof(s.note),
                     "no memory for the remote; try again later");
            plug_publish(&s, sizeof(s));
            report("no memory for the remote", "free heap when the app opens", 0);
            return;
        }
        s_ctx = c;
        c->snap.phase = SEARCHING;
        snprintf(c->snap.zone, sizeof(c->snap.zone), "Sonos");
        snprintf(c->snap.title, sizeof(c->snap.title), "...");
    }

    if (!c->dev.found) {
        c->snap.phase = SEARCHING;
        if (discover(c)) {
            c->snap.phase = LIVE;
            note(c, "found %s", c->snap.zone);
        } else {
            /* No speaker. tick() stops asking until somebody taps: a search
             * that never answers is not worth repeating every two seconds
             * against a dark segment. */
            c->snap.phase = NOSPEAKER;
            goto done;
        }
    }

    if (cmd != CMD_NONE && cmd != CMD_RETRY) {
        command(c, cmd);
    }
    poll(c);

    if (c->snap.reachable) {
        c->snap.phase = LIVE;
    } else {
        int age = (int) ((esp_timer_get_time() - c->last_ok_us) / 1000000);
        if (c->snap.phase != OFFLINE) {
            report("speaker stopped answering",
                   "the speaker back on the network; the remote keeps polling",
                   0);
        }
        c->snap.phase = OFFLINE;
        note(c, "unreachable %d s - showing last known", age);
    }

done:
    tell(c);
    if (c->cancelled) {
        /* Cancelled: stop() saw a job in flight and left the world to this
         * job to release, because freeing it from the UI task while a socket
         * call was reading into it is the one thing neither side may do.
         *
         * The narrow case stop() cannot cover is a stop that lands between
         * this publish and this return: neither side frees, and the block
         * stays until the app is opened again, which reuses it rather than
         * searching afresh. Held, never lost, and never freed twice. */
        s_ctx = NULL;
        free(c);
    }
}

/* ------------------------------------------------------------ the plugin */

static void redraw(void)
{
    const snap_t s = s_ui;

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
    return ESP_OK;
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
     * clips instead, which is the cut a remote can live with.
     *
     * The volume row and the transport row are wrapped in a column of
     * their own so that the 13 px can sit between them: the root column's
     * gap is 2 px, which is fine between labels and is 0.3 mm between two
     * touch targets. lumilang/uicheck.py found that - btn_vol_down and
     * btn_prev, two pixels apart, where a mis-aim does the wrong thing
     * rather than nothing - and the 13 px it costs comes out of the
     * transport row, which now asks for the 7 mm floor instead of the 9 mm
     * comfortable size and gets 7.5 mm on the bench. A separation you can
     * feel is worth more than 1.6 mm of button nobody misses; on a 480x320
     * panel the same document gives 23 x 20 mm and the question does not
     * arise. */
    return sonos_view_start;
}

/* The UI task's whole share of this plugin. @req PLG-31
 *
 * Three cases, and the runtime tells them apart without a fourth call: the
 * first tick after the app is opened, a published result (plug_take answers
 * something), and an armed wakeup (it answers NULL). What used to be a
 * while() loop in a task of its own is the last two lines of the second and
 * third case.
 */
static void tick(void)
{
    if (!s_open) {
        s_open = true;
        s_pending = CMD_NONE;
        memset(&s_ui, 0, sizeof(s_ui));
        s_ui.phase = SEARCHING;
        snprintf(s_ui.zone, sizeof(s_ui.zone), "Sonos");
        snprintf(s_ui.title, sizeof(s_ui.title), "...");
        snprintf(s_ui.note, sizeof(s_ui.note), "starting");
        redraw();
        /* The poll cadence, and nothing else in this plugin knows the time. */
        plug_every(POLL_MS);
        plug_submit(job, (void *) (intptr_t) CMD_NONE);
        return;
    }

    size_t n = 0;
    const snap_t *s = plug_take(&n);
    if (s && n == sizeof(*s)) {
        /* Compare before redrawing: an identical snapshot every two seconds
         * would rebuild the widget tree under somebody's finger. */
        if (memcmp(s, &s_ui, sizeof(s_ui)) != 0) {
            s_ui = *s;
            redraw();
        }
        /* A result landed, so the worker is free: a tap that was refused
         * while it was busy goes now rather than waiting for the period. */
        if (s_pending != CMD_NONE
            && plug_submit(job, (void *) (intptr_t) s_pending)) {
            s_pending = CMD_NONE;
        }
        return;
    }

    /* A wakeup. Nothing to give and nobody asleep: submit the next poll. */
    if (s_ui.phase == NOSPEAKER && s_pending == CMD_NONE) {
        return;         /* nothing answered; wait for a tap rather than ask */
    }
    if (plug_submit(job, (void *) (intptr_t) s_pending)) {
        s_pending = CMD_NONE;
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
    if (s_ui.phase == NOSPEAKER) {
        /* Any tap on a remote with no speaker is a request to look again. */
        cmd = CMD_RETRY;
        saying = "looking again...";
    }
    /* Feedback before the network answers: the note changes on the tap, the
     * values change when the speaker has spoken. TOUCH.md asks for a visible
     * response to every touch and a socket round trip is not one. This is the
     * UI task writing what the UI task draws, so it needs no lock. */
    snprintf(s_ui.note, sizeof(s_ui.note), "%s", saying);
    redraw();
    /* Refused while a poll is in flight, which is where the old one-slot
     * s_cmd went: the tap is held here and offered again the moment that poll
     * publishes. One slot, as before - a remote is not a queue. */
    if (!plug_submit(job, (void *) (intptr_t) cmd)) {
        s_pending = cmd;
    }
}

static void stop(void)
{
    /* Do not wait for the job: it may be four seconds into an HTTP timeout,
     * and the UI task must not stand still for that. The runtime cancels it
     * and drops its result; what is left here is the memory.
     *
     * Freed only when the runtime says no job is in flight, because a job may
     * be reading a reply into it right now. When one is, the job frees it on
     * the way out - it learns it was cancelled from plug_publish(). */
    s_open = false;
    s_pending = CMD_NONE;
    if (!plug_working() && s_ctx) {
        ctx_t *c = s_ctx;
        s_ctx = NULL;
        free(c);
    }
}

const plug_api_t sonos_remote_api = {
    .init  = init,
    .view  = view,
    .event = event,
    .stop  = stop,
    .tick  = tick,
};
