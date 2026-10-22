/* @req PLG-19
 *
 * The Samsung TV plugin's decisions, asked on a host in a millisecond.
 *
 * The bench loop (test_samsung_loop.sh) proves the plugin against the
 * reference's mock television; the conformance suite proves the mock
 * against the reference's findings. What neither can ask is here: the
 * mock never refuses a token, never sends a fault with a number in it,
 * never answers device-info without a name, and cannot be asked "what
 * would you have persisted" - the lifecycle is a decision, and decisions
 * are what a host test is for. Everything below runs the code the
 * firmware runs, with cc, no toolchain, no device and no network;
 * json-stream is built in. host_tests.sh builds it.
 *
 * What this does not prove: that the TV agrees. The key names are taken
 * from KEYS.md, the messages from samsung.py, and a TV that changed either
 * would pass here and fail on the bench.
 */
#include <stdio.h>
#include <string.h>

#include "samsung_proto.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

/* ------------------------------------------------------------ keys ------ */

static void keys(void)
{
    /* The verbs the LumiLang document emits (gen_lumilang.py) and the names the
     * reference verified on a real set. */
    static const struct { const char *verb, *key; } want[] = {
        { "volup",  "KEY_VOLUP"  }, { "voldown", "KEY_VOLDOWN" },
        { "mute",   "KEY_MUTE"   }, { "chup",    "KEY_CHUP"    },
        { "chdown", "KEY_CHDOWN" }, { "power",   "KEY_POWER"   },
        { "up",     "KEY_UP"     }, { "down",    "KEY_DOWN"    },
        { "left",   "KEY_LEFT"   }, { "right",   "KEY_RIGHT"   },
        { "ok",     "KEY_ENTER"  }, { "back",    "KEY_RETURN"  },
        { "tvhome", "KEY_HOME"   }, { "tvexit",  "KEY_EXIT"    },
        { "info",   "KEY_INFO"   }, { "guide",   "KEY_GUIDE"   },
        { "source", "KEY_SOURCE" }, { "menu",    "KEY_MENU"    },
    };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        int idx = tv_key_index(want[i].verb);
        char what[96];
        snprintf(what, sizeof(what), "%s is %s", want[i].verb, want[i].key);
        ok(idx >= 0 && strcmp(TV_KEYS[idx].key, want[i].key) == 0, what);
    }
    ok(TV_N_KEYS == sizeof(want) / sizeof(want[0]),
       "the table has exactly the keys the view offers - a key with no "
       "button is one nobody tested");

    ok(strcmp(TV_KEYS[tv_key_index("ok")].key, "KEY_ENTER") == 0,
       "OK is KEY_ENTER: KEY_OK exists in the table every guide copies and "
       "does nothing on this firmware (KEYS.md)");
    ok(strcmp(TV_KEYS[tv_key_index("back")].key, "KEY_RETURN") == 0,
       "back is KEY_RETURN, not KEY_BACK, for the same reason");
    ok(tv_key_index("poweron") < 0,
       "there is no KEY_POWERON: a TV in standby has no socket to receive "
       "it, and the wake is a magic packet (KEYS.md calls it a trap)");
    ok(tv_key_index("") < 0 && tv_key_index(NULL) < 0 && tv_key_index("key.up") < 0,
       "an unknown verb maps to nothing, not to the nearest key");

    /* KEYS.md rule 5: the keys that need a second tap. */
    ok(tv_key_guarded(tv_key_index("power")), "power takes two taps");
    ok(tv_key_guarded(tv_key_index("source")), "source takes two taps");
    ok(!tv_key_guarded(tv_key_index("volup")) && !tv_key_guarded(tv_key_index("ok")),
       "volume and OK take one");
    ok(!tv_key_guarded(-1) && !tv_key_guarded(99), "out-of-range is unguarded, not a crash");

    ok(tv_key_level(tv_key_index("volup")) == 1 && tv_key_level(tv_key_index("voldown")) == -1,
       "the volume keys are the ones the view feeds back on");
    ok(tv_key_level(tv_key_index("mute")) == 0 && tv_key_level(tv_key_index("chup")) == 0,
       "no other key moves the level shown");

    /* The message, byte for byte, as samsung.py's press() sends it. */
    char msg[192];
    size_t n = tv_key_message("KEY_VOLUP", msg, sizeof(msg));
    ok(n > 0 && n == strlen(msg), "a key message has a length");
    ok(strcmp(msg, "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":\"Click\","
                   "\"DataOfCmd\":\"KEY_VOLUP\",\"Option\":\"false\","
                   "\"TypeOfRemote\":\"SendRemoteKey\"}}") == 0,
       "the key message is the reference's, byte for byte");
    ok(tv_key_message("KEY_VOLUP", msg, 40) == 0,
       "a message that does not fit is not sent truncated - a cut JSON "
       "object is a key the TV drops silently, and nobody would know");
}

/* --------------------------------------------------------- channel ------ */

static void channel(void)
{
    char path[128];
    ok(tv_channel_path(NULL, path, sizeof(path)) > 0 &&
       strcmp(path, "/api/v2/channels/samsung.remote.control"
                    "?name=ZGlzcGxheS1mbGVldCBwYW5lbA==") == 0,
       "without a token the path names the panel and nothing else - no "
       "empty token= that the TV would answer with unauthorized");
    ok(tv_channel_path("", path, sizeof(path)) > 0 && !strstr(path, "token"),
       "an empty token is no token");
    ok(tv_channel_path("12345678", path, sizeof(path)) > 0 &&
       strstr(path, "&token=12345678") != NULL,
       "a stored token is presented on reconnect");
    ok(tv_channel_path("12345678", path, 60) == 0,
       "a path that does not fit is refused, not sent short");

    char tok[TV_TOKEN_LEN];
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"token\":\"87654321\","
                      "\"clients\":[]}}", tok, sizeof(tok)) == TV_HELLO_CONNECT &&
       strcmp(tok, "87654321") == 0,
       "a connect carrying a token is a pairing the owner just accepted");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"clients\":[]}}",
                      tok, sizeof(tok)) == TV_HELLO_CONNECT && tok[0] == 0,
       "a connect without one is the stored token being honoured");
    ok(tv_parse_hello("{\"event\":\"ms.channel.unauthorized\"}", tok, sizeof(tok))
       == TV_HELLO_UNAUTHORIZED, "unauthorized is the owner saying no");
    ok(tv_parse_hello("{\"event\":\"ms.channel.clientConnect\",\"data\":{}}", tok, sizeof(tok))
       == TV_HELLO_NOISE, "a client list is noise, not an answer");
    ok(tv_parse_hello("{\"event\":\"ms.channel.timeOut\"}", tok, sizeof(tok))
       == TV_HELLO_NOISE, "the TV's own timeout is noise: the wait is this side's");
    ok(tv_parse_hello("not json", tok, sizeof(tok)) == TV_HELLO_NOISE,
       "garbage is noise");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"token\":\"\"}}",
                      tok, sizeof(tok)) == TV_HELLO_CONNECT && tok[0] == 0,
       "an empty token in a connect is no token issued");
}

/* --------------------------------------------------------- pairing ------ */

static void lifecycle(void)
{
    static const uint8_t cert_a[32] = { 0xa1, 0xa2, 0xa3 };
    static const uint8_t cert_b[32] = { 0xb1, 0xb2, 0xb3 };
    tv_pairing_t p;
    memset(&p, 0, sizeof(p));

    /* Fresh: nothing stored, the first hello arrives, no token issued. */
    ok(!tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "", true, cert_a) && !p.token[0] && !p.has_pin,
       "a connect with nothing issued changes nothing - and pins nothing: "
       "a certificate is trusted by the owner's yes, not by being seen");

    /* Issued over TLS: token and pin land together. */
    ok(tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "12345678", true, cert_a),
       "an issued token is a change to persist");
    ok(strcmp(p.token, "12345678") == 0, "the token is what the TV issued");
    ok(p.has_pin && memcmp(p.pin, cert_a, 32) == 0,
       "the certificate on the wire when the owner said yes is the pin");

    /* Reconnect: the TV honours it, nothing to write. */
    ok(!tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "", true, cert_a) &&
       strcmp(p.token, "12345678") == 0 && memcmp(p.pin, cert_a, 32) == 0,
       "a reconnect the TV accepted leaves token and pin as they were");

    /* The TV rejects the stored token (a reset set, or the owner removed
     * this panel from its list). The mock has no mode for this; the
     * decision is asked here. */
    ok(tv_pairing_apply(&p, TV_OUTCOME_UNAUTHORIZED, NULL, true, NULL),
       "a refusal is a change to persist");
    ok(!p.token[0], "the refused token is forgotten - presenting it again "
                    "would only raise the prompt again");
    ok(p.has_pin && memcmp(p.pin, cert_a, 32) == 0,
       "the pin survives a refusal: the TV is still the TV, only the "
       "consent is gone, and the next pairing must be with this certificate");
    ok(!tv_pairing_apply(&p, TV_OUTCOME_UNAUTHORIZED, NULL, true, NULL),
       "refusing an already-forgotten token changes nothing");

    /* Pair again from the refused state, same certificate. */
    ok(tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "22222222", true, cert_a) &&
       strcmp(p.token, "22222222") == 0 && memcmp(p.pin, cert_a, 32) == 0,
       "a new token over the same certificate re-pins the same certificate");

    /* Timeout and close forget the token the same way. */
    ok(tv_pairing_apply(&p, TV_OUTCOME_TIMEOUT, NULL, true, NULL) && !p.token[0] && p.has_pin,
       "a prompt nobody answered forgets the token, keeps the pin");
    tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "33333333", true, cert_a);
    ok(tv_pairing_apply(&p, TV_OUTCOME_CLOSED, NULL, true, NULL) && !p.token[0] && p.has_pin,
       "a TV that hung up before answering forgets the token, keeps the pin");

    /* Pair again is the only thing that drops the pin - and it drops the
     * token with it, so a replaced TV is trusted on a fresh yes and never
     * on the old token. */
    tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "44444444", true, cert_a);
    ok(tv_pairing_apply(&p, TV_OUTCOME_PAIR_AGAIN, NULL, false, NULL) &&
       !p.token[0] && !p.has_pin,
       "pair again forgets both, so a changed certificate can be trusted "
       "afresh on the owner's say-so and not before");
    ok(!tv_pairing_apply(&p, TV_OUTCOME_PAIR_AGAIN, NULL, false, NULL),
       "pair again with nothing stored writes nothing");
    ok(tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "55555555", true, cert_b) &&
       memcmp(p.pin, cert_b, 32) == 0,
       "and the next yes pins the new certificate");

    /* A token issued over the plain channel (older sets) comes with no
     * certificate, and must not keep a pin from another life. */
    ok(tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "66666666", false, NULL) &&
       strcmp(p.token, "66666666") == 0 && !p.has_pin,
       "a token issued in the clear has no pin, and inherits none");

    /* A connect on a plain channel with a pinned credential (the plugin
     * never asks for that, but the decision must not loosen if it did). */
    tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "77777777", true, cert_a);
    ok(!tv_pairing_apply(&p, TV_OUTCOME_CONNECT, "", false, NULL) && p.has_pin,
       "an accepted reconnect in the clear does not drop a pin");

    /* Never anywhere but the credential: no function here formats the
     * token into anything except the channel path - which is checked
     * above to carry it and is the one thing the capability never logs. */
    ok(sizeof(p.token) == TV_TOKEN_LEN && TV_TOKEN_LEN >= 9,
       "an eight-digit token and its terminator fit");
}

/* ----------------------------------------------------- device info ------ */

static void device(void)
{
    tv_device_t d;
    /* The mock's answer, trimmed to what the plugin reads. */
    ok(tv_parse_device("{\"device\":{\"name\":\"Fernseher\",\"modelName\":\"GQ65Q73AATXZG\","
                       "\"PowerState\":\"on\",\"wifiMac\":\"04:B9:E3:00:00:01\","
                       "\"TokenAuthSupport\":\"true\"},\"version\":\"2.0.25\"}", &d)
       && strcmp(d.name, "Fernseher") == 0 && d.on && d.has_mac &&
       d.mac[0] == 0x04 && d.mac[1] == 0xB9 && d.mac[2] == 0xE3 && d.mac[5] == 0x01,
       "a Samsung TV's device info: name, power, and the MAC the wake needs");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"UE40\",\"PowerState\":\"standby\"}}", &d)
       && !d.on && strcmp(d.name, "UE40") == 0 && !d.has_mac,
       "standby is not on (a set in standby keeps 8001 open, reference "
       "finding 6); no name falls back to the model; no MAC is no MAC");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"UE40\"}}", &d) && d.on,
       "a set too old to report PowerState answered because it is on");
    ok(!tv_parse_device("{\"friendlyName\":\"Sonos\",\"device\":{}}", &d),
       "a device without a modelName is not a Samsung TV, whatever else it "
       "says - this is how discovery sorts what answered ssdp:all");
    ok(!tv_parse_device("<html>", &d) && !tv_parse_device("", &d),
       "not JSON is not a TV");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"X\",\"wifiMac\":\"garbage\"}}", &d)
       && !d.has_mac, "a MAC that does not parse is no MAC: a wake to a "
                      "half-parsed address wakes nothing, and lying about it "
                      "would hide the one thing the wake needs");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"X\",\"name\":\"\"}}", &d)
       && strcmp(d.name, "X") == 0, "an empty name is no name");

    uint8_t m[6];
    ok(tv_parse_mac("04:b9:e3:00:00:01", m) && m[1] == 0xB9, "lower case is the same MAC");
    ok(!tv_parse_mac("04:B9:E3:00:00", m), "five octets is not a MAC");
    ok(!tv_parse_mac("04:B9:E3:00:00:01:02", m), "seven octets is not a MAC");
    ok(!tv_parse_mac("04:B9:E3:00:00:011", m), "a three-digit octet is a typo, not a MAC");
    ok(!tv_parse_mac("", m) && !tv_parse_mac(NULL, m), "nothing is not a MAC");
}

/* ------------------------------------------------------------ JSON ------ */

/* The TV's messages read through json-stream answer as they did through cJSON; where hostile input is
 * read differently, the difference is a refusal of what RFC 8259 refuses or a documented ceiling. */
static void json_reads_hello(void)
{
    static const char connect[] =
        "{\"data\":{\"clients\":[{\"attributes\":{\"name\":\"ZGlzcGxheS1mbGVldCBwYW5lbA==\",\"token\":\"12345678\"},"
        "\"connectTime\":1700000000000,\"id\":\"1f2e3d4c\",\"isHost\":false}],\"id\":\"1f2e3d4c\","
        "\"token\":\"12345678\"},\"event\":\"ms.channel.connect\"}";
    char token[TV_TOKEN_LEN], cut[sizeof connect];
    ok(tv_parse_hello(connect, token, sizeof(token)) == TV_HELLO_CONNECT && strcmp(token, "12345678") == 0,
       "a real set's connect, event last and a client list first, carries its token");
    int answered = 0;
    for (size_t length = 0; length < sizeof connect - 1; length++) {
        memcpy(cut, connect, length);
        cut[length] = 0;
        answered += tv_parse_hello(cut, token, sizeof(token)) != TV_HELLO_NOISE || token[0];
    }
    ok(answered == 0, "every prefix of a connect is noise with no token: a cut message decides nothing");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"token\":\"1\",}}", token, sizeof(token))
       == TV_HELLO_NOISE && !token[0], "a trailing comma is not JSON (lwjson alone would take it)");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"x\":\"\\q\"}", token, sizeof(token)) == TV_HELLO_NOISE,
       "a bad escape anywhere is not JSON");
    ok(tv_parse_hello("{\"event\":\"ms.channel.unauthorized\",\"n\":01}", token, sizeof(token)) == TV_HELLO_NOISE,
       "a number outside RFC 8259 is not JSON");
    ok(tv_parse_hello("{\"n\":1e999,\"m\":-0.5E+2,\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token))
       == TV_HELLO_UNAUTHORIZED, "a huge but well-formed number is read past");
    ok(tv_parse_hello("{\"n\":1234567890123456789012345678901234567890123456789012345678901234,"
                      "\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token)) == TV_HELLO_UNAUTHORIZED
       && tv_parse_hello("{\"n\":12345678901234567890123456789012345678901234567890123456789012345,"
                         "\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token)) == TV_HELLO_NOISE,
       "a number literal is read to json-stream's 64 characters and refused past them, not misread");
    ok(tv_parse_hello("{\"d\":[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]],"
                      "\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token)) == TV_HELLO_UNAUTHORIZED
       && tv_parse_hello("{\"d\":[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]],"
                         "\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token)) == TV_HELLO_NOISE,
       "16 arrays and objects deep are read and a 17th is refused, cJSON's DEV-21 ceiling");
    ok(tv_parse_hello("{\"event\":\"ms.channel.conn\\u0065ct\",\"data\":{\"token\":\"1234\\u0035678\"}}",
                      token, sizeof(token)) == TV_HELLO_CONNECT && strcmp(token, "12345678") == 0,
       "escaped event and token are decoded before they are compared or kept");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"event\":\"ms.channel.unauthorized\"}", token, sizeof(token))
       == TV_HELLO_CONNECT, "a repeated member keeps its first value, as cJSON did");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"token\":12345678}}", token, sizeof(token))
       == TV_HELLO_CONNECT && !token[0], "a token that is a number is no token");
    ok(tv_parse_hello("{\"event\":\"ms.channel.connect\",\"data\":{\"token\":\""
                      "777777777777777777777777777777777777777\"}}", token, sizeof(token)) == TV_HELLO_CONNECT
       && strlen(token) == TV_TOKEN_LEN - 1, "a token longer than the buffer is cut to it, as snprintf did");
}

/* The device-info reply read through json-stream: decoded, cut like a C string, refused when not JSON. */
static void json_reads_device(void)
{
    tv_device_t device_info;
    ok(tv_parse_device("{\"device\":{\"name\":\"Fern\\u00e4\\ud83d\\ude00\",\"modelName\":\"X\","
                       "\"PowerState\":\"on\\u0000x\",\"wifiMac\":\"04:B9:E3:00:00:0\\u0031\"}}", &device_info)
       && strcmp(device_info.name, "Fern\xc3\xa4\xf0\x9f\x98\x80") == 0 && device_info.on && device_info.has_mac && device_info.mac[5] == 0x01,
       "a name, a power state and a MAC are read decoded to UTF-8, each cut at a \\u0000 like any C string");
    ok(!tv_parse_device("{\"device\":{\"modelName\":\"X\",\"name\":\"\\ud83d\"}}", &device_info) && !device_info.name[0],
       "a lone surrogate refuses the reply and leaves nothing behind");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"X\",\"name\":\""
                       "\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041"
                       "\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041"
                       "\\u0041\\u0041\"}}", &device_info) && strlen(device_info.name) == sizeof(device_info.name) - 1,
       "a name of escapes alone still fills the name, cut where snprintf cut it");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"X\",\"PowerState\":true}}", &device_info) && device_info.on,
       "a PowerState that is not a string is no report, so the set is on");
    ok(tv_parse_device("{\"device\":{\"modelName\":\"X\",\"wifiMac\":\"04: B9: E3: 00: 00: 01\"}}", &device_info) && device_info.has_mac,
       "tv_parse_mac() reads the whole string it always read, blanks included");
}

/* ------------------------------------------------------------ SOAP ------ */

static void soap(void)
{
    int v = -1;
    ok(tv_soap_value("<?xml version=\"1.0\"?><s:Envelope><s:Body>"
                     "<u:GetVolumeResponse><CurrentVolume>11</CurrentVolume>"
                     "</u:GetVolumeResponse></s:Body></s:Envelope>", "CurrentVolume", &v)
       && v == 11, "GetVolume's reply reads back");
    ok(tv_soap_value("<CurrentMute>0</CurrentMute>", "CurrentMute", &v) && v == 0,
       "a zero is a reading, not a failure");
    ok(!tv_soap_value("<s:Fault><detail><UPnPError><errorCode>402</errorCode>"
                      "<errorDescription>Invalid Args</errorDescription></UPnPError>"
                      "</detail></s:Fault>", "CurrentVolume", &v),
       "a UPnP fault is refused, and its 402 is never read as a volume");
    ok(!tv_soap_value("<CurrentVolume></CurrentVolume>", "CurrentVolume", &v),
       "an empty element is no reading");
    ok(!tv_soap_value("<CurrentVolume>loud</CurrentVolume>", "CurrentVolume", &v),
       "a word is no reading");
    ok(!tv_soap_value("<Volume>11</Volume>", "CurrentVolume", &v),
       "a different element is not the one asked for");
    ok(!tv_soap_value(NULL, "CurrentVolume", &v), "no reply is no reading");
}

int main(void)
{
    keys();
    channel();
    lifecycle();
    device();
    json_reads_hello();
    json_reads_device();
    soap();
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
