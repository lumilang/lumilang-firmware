/*
 * The Samsung TV plugin's decisions about bytes. See samsung_proto.h for
 * why this is a separate file: nothing here needs a device, so all of it
 * is asked on a host by plugin/test/test_samsung_proto.c.
 *
 * JSON is read with json-stream (PLG-59), which compiles on the host too;
 * the hand-scanned SOAP reply is the one place a parser was weighed and left
 * out (two integers inside known elements, see tv_soap_value).
 */
/* @req PLG-19 */
#include "samsung_proto.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "json_stream.h"

/* ------------------------------------------------------------ keys ------ */

/* Names are the TV's own (KEYS.md); the verified ones are marked there,
 * the rest are the standard table every client sends. */
const tv_key_t TV_KEYS[] = {
    { "volup",   "KEY_VOLUP"   }, { "voldown", "KEY_VOLDOWN" },
    { "mute",    "KEY_MUTE"    },
    { "chup",    "KEY_CHUP"    }, { "chdown",  "KEY_CHDOWN"  },
    { "power",   "KEY_POWER"   },
    { "up",      "KEY_UP"      }, { "down",    "KEY_DOWN"    },
    { "left",    "KEY_LEFT"    }, { "right",   "KEY_RIGHT"   },
    { "ok",      "KEY_ENTER"   }, { "back",    "KEY_RETURN"  },
    { "tvhome",  "KEY_HOME"    }, { "tvexit",  "KEY_EXIT"    },
    { "info",    "KEY_INFO"    }, { "guide",   "KEY_GUIDE"   },
    { "source",  "KEY_SOURCE"  }, { "menu",    "KEY_MENU"    },
};
const size_t TV_N_KEYS = sizeof(TV_KEYS) / sizeof(TV_KEYS[0]);

int tv_key_index(const char *verb)
{
    if (!verb) {
        return -1;
    }
    for (size_t i = 0; i < TV_N_KEYS; i++) {
        if (strcmp(TV_KEYS[i].verb, verb) == 0) {
            return (int) i;
        }
    }
    return -1;
}

bool tv_key_guarded(int idx)
{
    if (idx < 0 || idx >= (int) TV_N_KEYS) {
        return false;
    }
    /* By the TV's key name, not the verb: it is KEY_POWER and KEY_SOURCE
     * that the reference warns about, whatever the view calls them. */
    return strcmp(TV_KEYS[idx].key, "KEY_POWER") == 0 ||
           strcmp(TV_KEYS[idx].key, "KEY_SOURCE") == 0;
}

int tv_key_level(int idx)
{
    if (idx < 0 || idx >= (int) TV_N_KEYS) {
        return 0;
    }
    if (strcmp(TV_KEYS[idx].key, "KEY_VOLUP") == 0) {
        return 1;
    }
    if (strcmp(TV_KEYS[idx].key, "KEY_VOLDOWN") == 0) {
        return -1;
    }
    return 0;
}

size_t tv_key_message(const char *key, char *out, size_t n)
{
    /* The reference's `press()` verbatim. "Click" is the only Cmd the TV
     * honours for a remote key; Option and TypeOfRemote are fixed strings
     * it checks for and does nothing with. */
    int w = snprintf(out, n,
                     "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":\"Click\","
                     "\"DataOfCmd\":\"%s\",\"Option\":\"false\","
                     "\"TypeOfRemote\":\"SendRemoteKey\"}}", key);
    return w > 0 && (size_t) w < n ? (size_t) w : 0;
}

/* ------------------------------------------------------------ JSON ------ */

/* One string member read from a message: decoded, and cut at its first NUL like any C string. */
typedef struct {
    char  *out;
    size_t size;
    bool   seen;    /* answered once: a repeated member keeps its first value */
    bool   string;
    bool   fits;    /* the whole value is in `out` */
} message_field_t;

typedef struct {
    json_stream_t   *stream;
    message_field_t *fields;
} message_reader_t;

static void on_field(void *context, size_t path_index, const char *data, size_t length, bool truncated)
{
    message_reader_t *reader = context;
    message_field_t *field = &reader->fields[path_index];
    if (field->seen) {
        return;
    }
    field->seen = true;
    field->string = json_stream_value_is_string(reader->stream);
    if (!field->string || !field->size) {
        return;
    }
    size_t text_length = strnlen(data, length);
    size_t copied = text_length < field->size ? text_length : field->size - 1;
    memcpy(field->out, data, copied);
    field->out[copied] = '\0';
    field->fits = copied == text_length && !(truncated && text_length == length);
}

/* `json` read whole for `count` paths into `fields`; false unless it is one well-formed document. */
static bool read_message(const char *json, const char *const paths[], message_field_t fields[], size_t count)
{
    char scratch[192];   /* a raw value: 31 decoded bytes even when every one is a \u escape */
    message_reader_t reader = { .fields = fields };
    reader.stream = json ? json_stream_open(paths, count, scratch, sizeof scratch, on_field, &reader) : NULL;
    if (!reader.stream) {
        return false;
    }
    bool whole = json_stream_feed(reader.stream, json, strlen(json)) && json_stream_end(reader.stream);
    json_stream_close(reader.stream);
    return whole;
}

/* --------------------------------------------------------- channel ------ */

#define CHAN_PATH "/api/v2/channels/samsung.remote.control"
/* base64("LumiLang panel"): the name the TV shows in its prompt and
 * its list of allowed devices. Fixed, so the owner sees the same name on
 * every pairing and the TV keeps one entry rather than one per boot. */
#define CHAN_NAME "ZGlzcGxheS1mbGVldCBwYW5lbA=="

size_t tv_channel_path(const char *token, char *out, size_t n)
{
    int w;
    if (token && token[0]) {
        w = snprintf(out, n, "%s?name=%s&token=%s", CHAN_PATH, CHAN_NAME, token);
    } else {
        /* No token parameter at all, rather than an empty one: the TV
         * treats `token=` as a wrong token and some firmware answers that
         * with unauthorized instead of a prompt. */
        w = snprintf(out, n, "%s?name=%s", CHAN_PATH, CHAN_NAME);
    }
    return w > 0 && (size_t) w < n ? (size_t) w : 0;
}

tv_hello_t tv_parse_hello(const char *msg, char *issued, size_t n)
{
    if (n) {
        issued[0] = 0;
    }
    static const char *const paths[] = { "/event", "/data/token" };
    char event[sizeof("ms.channel.unauthorized")] = "";
    message_field_t fields[] = { { .out = event, .size = sizeof event }, { .out = issued, .size = n } };
    tv_hello_t what = !read_message(msg, paths, fields, 2) || !fields[0].string || !fields[0].fits ? TV_HELLO_NOISE
                    : strcmp(event, "ms.channel.connect") == 0 ? TV_HELLO_CONNECT
                    : strcmp(event, "ms.channel.unauthorized") == 0 ? TV_HELLO_UNAUTHORIZED : TV_HELLO_NOISE;
    if (what != TV_HELLO_CONNECT && n) {
        issued[0] = 0;   /* a token is issued only by a connect */
    }
    return what;
}

/* --------------------------------------------------------- pairing ------ */

bool tv_pairing_apply(tv_pairing_t *p, tv_outcome_t what, const char *issued,
                      bool tls, const uint8_t seen[32])
{
    switch (what) {
    case TV_OUTCOME_CONNECT:
        if (!issued || !issued[0]) {
            /* The TV honoured what it was shown. A connect on a plain
             * channel with a pinned credential does not loosen the pin:
             * the plugin only asks :8001 for sets that never had :8002. */
            return false;
        }
        /* The owner just said yes on the TV. This is the moment the
         * certificate on the wire becomes the TV's identity: the token is
         * good only with that pin, and the pin only earned its place by
         * this token being issued over it. Over a plain channel there is
         * no certificate and the pin, if any, is gone with the old token. */
        snprintf(p->token, sizeof(p->token), "%s", issued);
        if (tls && seen) {
            memcpy(p->pin, seen, sizeof(p->pin));
            p->has_pin = true;
        } else {
            memset(p->pin, 0, sizeof(p->pin));
            p->has_pin = false;
        }
        return true;
    case TV_OUTCOME_UNAUTHORIZED:
    case TV_OUTCOME_CLOSED:
    case TV_OUTCOME_TIMEOUT:
        /* A token the TV would not honour is not going to be honoured on
         * the next key either; keeping it only puts the prompt up again.
         * The pin stays: the TV is still the TV, only the owner's consent
         * is gone, and the next pairing over the same certificate should
         * find it unchanged. */
        if (!p->token[0]) {
            return false;
        }
        memset(p->token, 0, sizeof(p->token));
        return true;
    case TV_OUTCOME_PAIR_AGAIN:
        /* Pairing again means forgetting: the old token and the old pin go
         * before the new prompt, so a TV that was reset, or replaced, can
         * be trusted afresh on the owner's say-so. Anything else would
         * make "pair again" unable to recover from a changed certificate. */
        if (!p->token[0] && !p->has_pin) {
            return false;
        }
        memset(p, 0, sizeof(*p));
        return true;
    }
    return false;
}

/* ----------------------------------------------------- device info ------ */

bool tv_parse_mac(const char *s, uint8_t out[6])
{
    unsigned v[6];
    char tail;
    if (!s || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x%c",
                     &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &tail) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (v[i] > 255) {
            return false;
        }
        out[i] = (uint8_t) v[i];
    }
    return true;
}

bool tv_parse_device(const char *json, tv_device_t *out)
{
    memset(out, 0, sizeof(*out));
    static const char *const paths[] = {
        "/device/modelName", "/device/name", "/device/wifiMac", "/device/PowerState",
    };
    char model[sizeof(out->name)], mac[64], power[sizeof("on")];   /* tv_parse_mac() skips blanks: room for some */
    message_field_t fields[] = { { .out = model, .size = sizeof model }, { .out = out->name, .size = sizeof(out->name) },
                            { .out = mac, .size = sizeof mac }, { .out = power, .size = sizeof power } };
    if (!read_message(json, paths, fields, 4) || !fields[0].string) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    if (!fields[1].string || !out->name[0]) {
        snprintf(out->name, sizeof(out->name), "%s", model);
    }
    out->has_mac = fields[2].string && fields[2].fits && tv_parse_mac(mac, out->mac);
    /* A set in standby may keep 8001 open and still refuse everything
     * else (reference finding 6), so "answered" is not "on"; a set too
     * old to report PowerState answered only because it is on. */
    out->on = !fields[3].string || (fields[3].fits && strcmp(power, "on") == 0);
    return true;
}

/* ------------------------------------------------------------ SOAP ------ */

bool tv_soap_value(const char *reply, const char *want, int *out)
{
    /* Scanned rather than parsed: the two values this plugin reads are
     * integers inside a known element, and an XML parser for that is
     * weight the image does not need. A fault carries <errorCode> and no
     * value, and is refused before the scan so a fault's own numbers
     * (401, 402) can never be mistaken for a volume. */
    if (!reply || strstr(reply, "<errorCode>")) {
        return false;
    }
    char open[32];
    if (snprintf(open, sizeof(open), "<%s>", want) >= (int) sizeof(open)) {
        return false;
    }
    const char *p = strstr(reply, open);
    if (!p) {
        return false;
    }
    p += strlen(open);
    char *end;
    long v = strtol(p, &end, 10);
    if (end == p) {
        return false;      /* an element with no number in it is no reading */
    }
    *out = (int) v;
    return true;
}
