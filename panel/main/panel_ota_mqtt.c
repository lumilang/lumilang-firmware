/*
 * @req DEV-14
 * @req OTA-2
 *
 * PROD-BLOCKER — an image arrives as MQTT payload and is booted.
 *
 * Flashing a development board by publishing the image to the broker.
 *
 * The measurement that made this exist: the dn/ota trigger (DEV-12) works end
 * to end, and the board still cannot finish the update, because it cannot
 * finish the HTTPS fetch. ~48.5 KB of internal DRAM free and
 * mbedtls_ssl_setup() costs 23,384 B of it, so a second concurrent TLS
 * context does not fit and the handshake dies as
 * PSA_ERROR_INSUFFICIENT_MEMORY surfacing through esp_crt_bundle as
 * mbedtls_ssl_handshake returned -0x3000. The MQTT connection is already
 * open, already authenticated and carries no TLS at all, so pushing the bytes
 * down it needs no memory the board does not already have. That is the whole
 * argument; it is not a better update path, it is the one that fits.
 *
 * Four constraints shape everything below, and each is a measurement rather
 * than a preference:
 *
 * 1. Nothing is buffered. The image is one to two megabytes against ~48 KB of
 *    internal DRAM, so every byte goes to flash through esp_ota_write() as it
 *    arrives and is never held. What is kept is the fixed state in `s` below,
 *    whose size this file prints at bind time so the number is measured
 *    rather than claimed.
 *
 * 2. esp-mqtt fragments. A PUBLISH larger than the client's receive buffer -
 *    1024 bytes, which this path deliberately does not raise, because that
 *    buffer is internal DRAM too - arrives as several MQTT_EVENT_DATA events,
 *    and only the first carries the topic. So a chunk on the wire is not an
 *    event, and this file tracks both.
 *
 * 3. esp_ota_write() is sequential-only. Every chunk therefore opens with a
 *    four-byte big-endian offset saying where it belongs, and a chunk that
 *    does not start exactly where the last one ended aborts the transfer
 *    rather than being written somewhere plausible. Without that prefix a
 *    repeat - which QoS 1 permits by definition - is indistinguishable from
 *    the next chunk, and the image would be silently wrong.
 *
 * 4. Nothing boots unverified. Before esp_ota_set_boot_partition() runs, the
 *    chip target has been checked against this device (store_target_ok(), the
 *    same predicate the manifest path uses), the image's own header and app
 *    descriptor have been read out of the first 288 bytes and checked for the
 *    magic words and this chip's id, the byte count matches what the header
 *    promised, and a SHA-256 taken over everything received matches the
 *    digest the header declared, its base version is not older than the
 *    running one, and - in an image built with PANEL_OTA_KEY -
 *    esp_ota_end() has verified its ESP-IDF signature against the key the
 *    running image carries (OTA-2, SEC-5). And after all of that the image
 *    is still only on probation: main.c's panel_ota_confirm() is what
 *    cancels the rollback, exactly as for an image that came from the store.
 *
 * And one thing it does have, which is not a safety property so much as a
 * fleet property: this board has to have been approved, individually, before
 * a push is even opened. The build flag says a *build* may be pushed to; the
 * approval says this *board* is a deployment target. One image gets flashed
 * onto whatever is on the bench, so without the second the first is the only
 * thing standing between "somebody built a dev image" and "every board that
 * ever ran one accepts firmware". The approval lives in NVS - namespace
 * "ota", the one panel_ota.c already keeps its overridable URL in, key
 * "push_ok" - so it survives a reboot and survives an update, because an OTA
 * install writes an app slot and leaves every other partition alone. It is
 * granted by publishing the board's own id to disp/<id>/dn/ota/approve and
 * taken back with disp/<id>/dn/ota/revoke, both inside the ACL grant the
 * image itself already travels through, and it is reported on
 * disp/<id>/up/health so it can be read rather than remembered. A board that
 * has never been approved refuses, out loud, on up/ota.
 *
 * What this does not have, said plainly because the register says it too: the
 * transport is plaintext and the authentication is a broker password. In a
 * signed image the signature decides what runs; in an unsigned one (no
 * PANEL_OTA_KEY at build) anyone who can publish to this device's dn/ subtree
 * can make it run their code.
 *
 * Where the work happens: inside the MQTT event callback, on esp-mqtt's own
 * task, and that is a decision rather than an oversight. See the note above
 * write_bytes().
 */
#include "panel_ota_mqtt.h"

#include <stdint.h>
#include <string.h>

/* Compiled unconditionally - pure and portable, no ESP-IDF dependency - so
 * panel_plug_mqtt.c (@req PLG-46, its own build flag) can decode a sha256
 * header field the identical way this file already does, without requiring
 * PANEL_MQTT_OTA to be compiled in. Hoisted out of the guarded body below
 * for exactly that reason. */
bool panel_ota_mqtt_hex32(const char *t, uint8_t out[32])
{
    for (int i = 0; i < 64; i++) {
        char c = t[i];
        int v;
        if (c >= '0' && c <= '9')      { v = c - '0'; }
        else if (c >= 'a' && c <= 'f') { v = c - 'a' + 10; }
        else if (c >= 'A' && c <= 'F') { v = c - 'A' + 10; }
        else                           { return false; }
        if (i & 1) { out[i / 2] |= (uint8_t) v; }
        else       { out[i / 2]  = (uint8_t) (v << 4); }
    }
    return t[64] == '\0';
}

/* Assembles a four-byte big-endian value across MQTT event fragments, into
 * `pre`/`pren` (caller-owned; reset to {*, 0} by the caller when a new
 * PUBLISH starts, off == 0). Consumes from *d and *n as needed; returns true
 * once all four bytes are in hand, with *out holding the decoded value
 * (recomputed harmlessly, from the same unchanged pre[], on every call
 * after the first), and false while more fragments are still needed.
 *
 * Shared, not duplicated: panel_ota_mqtt.c's own chunk offset and
 * panel_plug_mqtt.c's (PLG-46) are the identical mechanism - the
 * sequential-write guard against QoS 1 reordering/duplication - against two
 * different sinks (esp_ota_write(), pluginfs_write_chunk()). Compiled
 * unconditionally for the same reason panel_ota_mqtt_hex32() is. */
bool panel_ota_mqtt_read_prefix(uint8_t pre[4], int *pren, const char **d, int *n, uint32_t *out)
{
    while (*pren < 4 && *n > 0) {
        pre[(*pren)++] = (uint8_t) **d;
        (*d)++;
        (*n)--;
    }
    if (*pren < 4) {
        return false;
    }
    *out = ((uint32_t) pre[0] << 24) | ((uint32_t) pre[1] << 16)
         | ((uint32_t) pre[2] << 8)  | (uint32_t) pre[3];
    return true;
}

bool panel_ota_mqtt_rate_gate(int64_t *last_us, int64_t now_us, int64_t window_us)
{
    if (*last_us && now_us - *last_us < window_us) {
        return false;
    }
    *last_us = now_us;
    return true;
}

bool panel_ota_mqtt_assemble_text(char *buf, size_t buf_cap, int *textn, bool *over,
                                   const char *data, int data_len, int offset, int total)
{
    if (total >= (int) buf_cap) {
        *over = true;
    } else if (data_len > 0 && *textn + data_len < (int) buf_cap) {
        memcpy(buf + *textn, data, (size_t) data_len);
        *textn += data_len;
    }
    if (offset + data_len < total) {
        return false;                    /* more of it to come */
    }
    if (!*over) {
        buf[*textn] = '\0';
    }
    return true;
}

/* ESP_PLATFORM for the same reason panel_mqtt_log.c gives: harness.py reads
 * PANEL_SRCS without seeing the if/else around it, so the host tier compiles
 * this file too, and esp_ota_ops.h exists exactly where the IDF toolchain
 * does. PANEL_MQTT_OTA is the opt-in - separate from PANEL_MQTT_URI, because
 * a trigger and an image push are not the same concession. */
#if defined(ESP_PLATFORM) && defined(PANEL_MQTT_OTA)

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "ota_screen.h"
#include "panel.h"
#include "panel_outputs_esp.h"
#include "panel_wdog.h"
#include "store_url.h"

static const char *TAG = "otaflash";

/* How much of the image has to be in hand before its own header can be read:
 * the image header, the first segment header, and the application descriptor
 * that follows them. esp_https_ota reads the same three to answer the same
 * question. 288 bytes on this chip, asserted below rather than assumed. */
#define PEEK_BYTES (sizeof(esp_image_header_t) \
                    + sizeof(esp_image_segment_header_t) \
                    + sizeof(esp_app_desc_t))

/* The longest header message accepted. A begin header is size, a 64-character
 * digest, a target and a version - about 160 bytes. 256 leaves room and still
 * refuses anything that is not one. */
#define HEADER_MAX 256

#ifdef CONFIG_SECURE_SIGNED_ON_UPDATE
#define PUSH_KIND "signed"
#else
#define PUSH_KIND "unsigned"
#endif

/* How often the receiver says where it has got to.
 *
 * Not decoration, and not only for a person watching: it is the transfer's
 * only end-to-end flow control. MQTT QoS 1 is hop by hop - the PUBACK a
 * publisher waits for comes from the *broker*, not from this device - so a
 * publisher pacing itself on acknowledgements is pacing itself on the broker
 * accepting bytes, and the broker will happily queue a whole image while
 * this device writes the first tenth of it. Mosquitto's own bound on that is
 * max_queued_messages (1000 by default), and a publisher that crosses it has
 * its chunks silently dropped, which arrives here as a gap and aborts the
 * transfer with a confusing reason.
 *
 * So this reports by bytes and not only by percent, and tools/otaflash.py
 * holds a window open against the last offset reported. 32 KB keeps the
 * window small enough to sit far inside any broker's queue and coarse enough
 * that the up channel stays readable - about 37 lines for a 1.2 MB image.
 * @req DEV-14 */
#define REPORT_EVERY 32768

/* Where the approval lives.
 *
 * The namespace is panel_ota.c's, not a new one: that file already opens
 * nvs_open("ota", ...) for the overridable update URL, and a second namespace
 * for a second fact about the same subsystem would be two places to look for
 * one board's OTA state. The key is a u8 that is either present and 1, or
 * absent. There is deliberately no stored zero - revoke *erases* the key, so
 * a revoked board and a board that has never been approved are the same
 * bytes, and there is exactly one representation of "no" to reason about.
 *
 * 15 characters is NVS's key limit; "push_ok" is well inside it and reads as
 * the permission it is rather than as a setting. @req DEV-14 */
#define APPR_NS  "ota"
#define APPR_KEY "push_ok"

enum { ST_NONE = 0, ST_BEGIN, ST_DATA, ST_END, ST_APPROVE, ST_REVOKE };

static struct {
    bool   bound;
    char   base[56];            /* "disp/<id>/dn/ota/" - the prefix a verb follows */
    size_t basen;
    char   filter[64];          /* base + '+' */
    panel_ota_mqtt_say_t say;
    void  *ctx;

    /* Which of the three topics the message now being delivered arrived on.
     * Set from the first fragment, which is the only one carrying a topic,
     * and read by every fragment after it. */
    int    stream;

    /* A transfer in flight. `active` means an esp_ota handle is open AND
     * panel_ota.c's in-progress flag is held by us. */
    bool   active;
    esp_ota_handle_t h;
    const esp_partition_t *part;
    uint32_t declared;          /* bytes the header promised */
    uint32_t written;           /* bytes handed to esp_ota_write() */
    uint8_t  want[32];          /* the digest the header promised */
    /* IDF v6.1 / mbedTLS 4's tf-psa-crypto split removed the low-level
     * mbedtls_sha256_* API this used to call; PSA's psa_hash_* is the
     * supported route on both that and the 5.5.x/mbedTLS 3.6 the labs
     * still ran when this file was written. psa_crypto_init() runs at
     * boot (mbedtls/port/esp_psa_crypto_init.c), no call needed here. */
    psa_hash_operation_t sha;
    int      last_pct;
    uint32_t last_report;       /* bytes written when the last one went out */
    int64_t  touched_us;

    /* The chunk now arriving: its four-byte offset prefix, assembled across
     * fragments because nothing guarantees the first fragment is four bytes
     * long, and whether that offset has been checked yet. */
    uint8_t  pre[4];
    int      pren;
    bool     placed;

    /* The image's own first bytes, read once, in flight. Aligned so the two
     * structs can be read in place instead of copied onto a task stack that
     * belongs to esp-mqtt. */
    uint8_t  peek[PEEK_BYTES] __attribute__((aligned(4)));
    int      peekn;
    bool     peeked;

    /* A short text message being assembled - a begin header or an end verb.
     * Both are small enough to arrive whole in practice and neither is
     * allowed to assume it. */
    char     text[HEADER_MAX];
    int      textn;
    bool     text_over;

    int64_t  complained_us;

    /* The approval, cached. Two bytes rather than an NVS read per health line
     * and per begin: up/health asks this every tick, and the value only ever
     * changes through the two verbs below, which update it as they write it.
     * `known` is separate from `on` so that a failed read - NVS not up yet -
     * denies now and is retried later, instead of being cached as a no for
     * the life of the boot. */
    bool     appr_known;
    bool     appr_on;
} s;

_Static_assert(PEEK_BYTES == 288, "the image header this file reads moved");

/* ------------------------------------------------------------------ saying
 *
 * Everything this file decides is published, including - especially - every
 * refusal. The caller publishes at QoS 0 on this device's up/ota, which is
 * the only safe QoS from inside the event callback: a QoS 1 publish issued
 * from esp-mqtt's own task would wait for an acknowledgement that same task
 * has to read. It is also logged, so a board on a serial cable and a board on
 * a broker say the same thing. */
static void say(const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "%s", line);
    if (s.say) {
        s.say(s.ctx, line);
    }
}

/* A refusal about a message that arrived when no transfer was open. Rate
 * limited, because the thing that produces it is a publisher mid-push
 * against a device that has already given up, which is hundreds of chunks a
 * second - and a flood on the up channel is how the one line that says why
 * gets lost. */
static void complain(const char *what)
{
    if (panel_ota_mqtt_rate_gate(&s.complained_us, esp_timer_get_time(), 2000000LL)) {
        say("refused: %s", what);
    }
}

/* ------------------------------------------------------------ the approval
 *
 * Whether this particular board is a deployment target. Persistent, because
 * a permission a reboot forgets is a permission somebody has to re-grant
 * every time the thing it protects is being worked on, and a permission like
 * that gets scripted into the push and stops being a permission. Revocable,
 * because a board leaving the development fleet must not need a cable.
 * Inspectable, because otherwise the only way to find out what a board thinks
 * is to push to it and read the refusal.
 */

/* 1 approved, 0 not, -1 could not ask. The three answers are kept apart here
 * and collapsed by the caller, so that "NVS is not up" is not silently
 * remembered as "no". */
static int approval_read(void)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(APPR_NS, NVS_READONLY, &h);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        return 0;               /* nothing has ever written this namespace */
    }
    if (e != ESP_OK) {
        return -1;              /* NVS itself is not available yet */
    }
    uint8_t v = 0;
    e = nvs_get_u8(h, APPR_KEY, &v);
    nvs_close(h);
    if (e == ESP_ERR_NVS_NOT_FOUND) {
        return 0;
    }
    if (e != ESP_OK) {
        return -1;
    }
    return v ? 1 : 0;
}

static bool approved(void)
{
    if (!s.appr_known) {
        int v = approval_read();
        if (v < 0) {
            /* Deny, and do not remember denying. On this device NVS is up
             * long before the broker session is - main.c brings it up as part
             * of reading the board configuration, and on the bench explicitly
             * at the top of app_main() - so this is the path nothing should
             * take, and if something does take it the answer that fails
             * closed is the right one. */
            return false;
        }
        s.appr_on = (v == 1);
        s.appr_known = true;
    }
    return s.appr_on;
}

/* Returns false having already said why. Granting writes the key; revoking
 * erases it, so that revoked and never-approved are the same stored state. */
static bool approval_write(bool on)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(APPR_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = on ? nvs_set_u8(h, APPR_KEY, 1) : nvs_erase_key(h, APPR_KEY);
        if (!on && e == ESP_ERR_NVS_NOT_FOUND) {
            e = ESP_OK;         /* revoking what was never granted is done */
        }
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (e != ESP_OK) {
        /* Said rather than swallowed, and the cache is left alone: an
         * approval this device could not store is one it must not act as if
         * it had. @req DEV-14 */
        say("refused: could not %s the approval in NVS (%s) - nothing changed",
            on ? "store" : "erase", esp_err_to_name(e));
        return false;
    }
    s.appr_known = true;
    s.appr_on = on;
    return true;
}

/* --------------------------------------------------------------- the state */

static void drop(const char *why)
{
    if (!s.active) {
        return;
    }
    esp_ota_abort(s.h);
    psa_hash_abort(&s.sha);
    s.active = false;
    s.h = 0;
    s.written = 0;
    s.declared = 0;
    s.peekn = 0;
    s.peeked = false;
    s.pren = 0;
    s.placed = false;
    ota_screen_failed(why);
    /* Last, and only once we are certain we are done with the partition: this
     * is what lets panel_ota.c's watch task install from the store again. */
    panel_ota_release();
    say("aborted: %s", why);
}

void panel_ota_mqtt_reset(const char *why)
{
    if (s.active) {
        drop(why ? why : "the link went away");
    }
    s.stream = ST_NONE;
}

/* -------------------------------------------------------------- the header
 *
 * The first 288 bytes of the image, asked what they are. This is the check
 * the bootloader would otherwise make on the next boot, at which point the
 * board has already restarted, failed, rolled back and said nothing about
 * why - the same silence panel_ota.c refuses a wrong-target manifest to
 * avoid. */
static bool image_ok(void)
{
    const esp_image_header_t *ih = (const esp_image_header_t *) s.peek;
    if (ih->magic != ESP_IMAGE_HEADER_MAGIC) {
        say("refused: not an ESP application image (first byte 0x%02x, "
            "expected 0x%02x)", ih->magic, ESP_IMAGE_HEADER_MAGIC);
        return false;
    }
    if ((int) ih->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
        say("refused: image is for chip id 0x%04x and this is 0x%04x - the "
            "bootloader would refuse it after a reboot and say nothing",
            (unsigned) ih->chip_id, (unsigned) CONFIG_IDF_FIRMWARE_CHIP_ID);
        return false;
    }
    const esp_app_desc_t *ad = (const esp_app_desc_t *)
        (s.peek + sizeof(esp_image_header_t)
                + sizeof(esp_image_segment_header_t));
    if (ad->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        say("refused: no application descriptor where one has to be");
        return false;
    }
    say("image says: %.*s %.*s (idf %.*s)",
        (int) sizeof(ad->project_name), ad->project_name,
        (int) sizeof(ad->version), ad->version,
        (int) sizeof(ad->idf_ver), ad->idf_ver);
    char ver[sizeof(ad->version) + 1];
    snprintf(ver, sizeof(ver), "%.*s", (int) sizeof(ad->version), ad->version);
    if (store_version_older(ver, panel_ota_running_version())) {
        say("refused: %s is older than the running %s", ver,
            panel_ota_running_version());
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------- the bytes
 *
 * Written from inside esp-mqtt's event callback, on esp-mqtt's own task, and
 * that is the choice rather than a ring buffer plus a writer task.
 *
 * What it costs: the mqtt task is blocked for one sector erase plus a page
 * write per 4 KB - tens of milliseconds - against a keepalive of 120 seconds.
 * Three orders of magnitude of margin, and the whole transfer holds the
 * session open through hundreds of those, which is the thing to look at in
 * the log rather than to argue about here.
 *
 * What it buys: a ring big enough to be worth having (8 KB) plus a writer
 * task's stack (3 KB) is ~11 KB of the ~48 KB of internal DRAM that is the
 * entire reason this path exists instead of the HTTPS one. Spending a quarter
 * of the budget to avoid a 40 ms stall against a 120 s timeout is the trade
 * the wrong way round.
 *
 * What it does NOT buy, and this was believed and is wrong: it is not flow
 * control. esp-mqtt does send the QoS 1 PUBACK after this returns, but that
 * PUBACK goes to the *broker*, which acknowledged the publisher long before -
 * MQTT QoS 1 is hop by hop and there is no end-to-end acknowledgement in the
 * protocol at all. A publisher pacing itself on acknowledgements is pacing
 * itself on the broker's willingness to queue. The pacing is the REPORT_EVERY
 * offsets above, which tools/otaflash.py holds a window against. Measured
 * 2026-09-04 on the bench: 1,202,672 bytes "sent" in 0.1 s at 9 MB/s, which
 * is the broker's socket and not this device's flash. */
static bool write_bytes(const char *d, int n)
{
    if (!s.peeked) {
        int take = (int) PEEK_BYTES - s.peekn;
        if (take > n) {
            take = n;
        }
        memcpy(s.peek + s.peekn, d, (size_t) take);
        s.peekn += take;
        if (s.peekn == (int) PEEK_BYTES) {
            if (!image_ok()) {
                drop("the image is not one this device can run");
                return false;
            }
            s.peeked = true;
        }
    }
    esp_err_t e = esp_ota_write(s.h, d, (size_t) n);
    if (e != ESP_OK) {
        say("refused: flash write failed at %u (%s)",
            (unsigned) s.written, esp_err_to_name(e));
        drop("the flash would not take it");
        return false;
    }
    psa_hash_update(&s.sha, (const uint8_t *) d, (size_t) n);
    s.written += (uint32_t) n;

    int pct = s.declared ? (int) ((uint64_t) s.written * 100 / s.declared) : 0;
    if (pct / 5 != s.last_pct / 5
        || s.written - s.last_report >= REPORT_EVERY) {
        s.last_pct = pct;
        s.last_report = s.written;
        ota_screen_progress(pct);
        say("%d%% (%u/%u)", pct, (unsigned) s.written, (unsigned) s.declared);
    }
    return true;
}

/* ---------------------------------------------------------------- the verbs */

/* This device's own id, out of the topic prefix rather than out of a second
 * copy of it. base is "disp/<id>/dn/ota/", so the id starts 5 bytes in and
 * the 8 bytes of "/dn/ota/" follow it. */
static const char *dev_id(size_t *len)
{
    *len = s.basen - 5 - 8;
    return s.base + 5;
}

/* dn/ota/approve, carrying this board's own id.
 *
 * Naming the board in the payload is the point, and it is not ceremony. The
 * only thing that decides which board an approve reaches is a device id typed
 * into a topic, and a typo there is not an error anybody sees: it enrols some
 * other board, quietly and permanently, and the board the operator meant goes
 * on refusing. Making the message say who it is for turns that into a
 * refusal on the wrong board's up/ota, which is a thing a person reads.
 *
 * Revoke is deliberately not symmetric - it takes no payload. The asymmetry
 * is the direction of the two: approve grants, and must be exact; revoke
 * withdraws, and must be as hard to fail as possible. A revoke that lands on
 * the wrong board costs one approve to put back, which is the cheap mistake
 * of the two. @req DEV-14 */
static void do_approve(char *body)
{
    /* A person publishing by hand from a shell will send a newline with it. */
    size_t n = strlen(body);
    while (n && (body[n - 1] == '\n' || body[n - 1] == '\r'
                 || body[n - 1] == ' ')) {
        body[--n] = '\0';
    }

    size_t idn;
    const char *id = dev_id(&idn);
    if (n != idn || memcmp(body, id, idn)) {
        say("refused: an approve has to name the board it enrols, and this "
            "one names '%.24s' on %.*s's topic", body, (int) idn, id);
        return;
    }
    if (approved()) {
        say("approved: %.*s was already a deployment target", (int) idn, id);
        return;
    }
    if (approval_write(true)) {
        say("approved: %.*s is a deployment target for pushed firmware. It "
            "survives a reboot and an update; dn/ota/revoke takes it back",
            (int) idn, id);
    }
}

/* dn/ota/revoke. Payload ignored.
 *
 * A transfer in flight is dropped first. A push that was authorised when it
 * started and is not authorised now must not be allowed to finish just
 * because it was early - "revocation works" has to mean the board stops, not
 * that it stops next time. */
static void do_revoke(void)
{
    if (s.active) {
        drop("the approval for this board was revoked mid-push");
    }
    if (!approved()) {
        say("revoked: this board was not a deployment target to begin with");
        return;
    }
    if (approval_write(false)) {
        size_t idn;
        const char *id = dev_id(&idn);
        say("revoked: %.*s is no longer a deployment target. A pushed image "
            "is refused from here, this reboot and every one after it",
            (int) idn, id);
    }
}

static void do_begin(const char *json)
{
    int64_t now = esp_timer_get_time();

    /* Before anything is claimed, opened or parsed: is this board a
     * deployment target at all? Refused here rather than deeper so that an
     * unapproved board never takes the update partition, never erases a
     * sector, and answers on the first message instead of after a megabyte.
     *
     * Never silently. A push that is dropped without a word is bug #54's
     * shape exactly - the operator watches a board that looks connected and
     * healthy do nothing, and has no way to tell "refused" from "never
     * arrived". @req DEV-14 */
    if (!approved()) {
        say("refused: this board is not an approved deployment target. "
            "Publish its id to dn/ota/approve to enrol it; the approval is "
            "kept in NVS and survives a reboot");
        return;
    }

    /* Ours and stale: the publisher went away mid-push. Take it back rather
     * than needing a reboot to try again. Ours and live: two publishers, and
     * the second one is told so. */
    if (s.active) {
        if (now - s.touched_us < PANEL_MQTT_STALE_US) {
            say("refused: a push is already running (%u/%u bytes) - send "
                "dn/ota/end with `abort` first",
                (unsigned) s.written, (unsigned) s.declared);
            return;
        }
        drop("superseded: the previous push went quiet");
    }

    /* Not ours: panel_ota.c is installing from the store, on the same update
     * partition. Refusing here is the whole reason panel_ota_claim() exists -
     * without it the watch task and this path write the same flash. */
    if (!panel_ota_claim()) {
        say("refused: this panel is already installing an update");
        return;
    }

    cJSON *j = cJSON_Parse(json);
    if (!j) {
        panel_ota_release();
        say("refused: the header is not JSON");
        return;
    }

    const char *why = NULL;
    uint32_t size = 0;
    uint8_t want[32];
    const cJSON *jsize = cJSON_GetObjectItem(j, "size");
    const cJSON *jsha = cJSON_GetObjectItem(j, "sha256");
    const cJSON *jtgt = cJSON_GetObjectItem(j, "target");
    const cJSON *jver = cJSON_GetObjectItem(j, "version");

    if (!cJSON_IsNumber(jsize) || jsize->valuedouble <= 0) {
        why = "the header names no size";
    } else if (!cJSON_IsString(jsha) || !panel_ota_mqtt_hex32(jsha->valuestring, want)) {
        why = "the header names no sha256, or not 64 hex characters of one";
    } else if (cJSON_IsString(jtgt)
               && !store_target_ok(jtgt->valuestring, PANEL_TARGET)) {
        /* The same predicate, and the same argument, as a manifest naming
         * another chip: an image for the wrong target writes and boots and
         * then falls back without this device ever running it or saying
         * why. store_url.c owns this question; this is a second caller, not
         * a second copy. */
        why = "the header names another chip's target";
    } else {
        size = (uint32_t) jsize->valuedouble;
    }

    const esp_partition_t *part = why ? NULL
                                      : esp_ota_get_next_update_partition(NULL);
    if (!why && !part) {
        why = "there is no update partition to write";
    } else if (!why && size < PEEK_BYTES) {
        why = "the image is too short to be an application image";
    } else if (!why && size > part->size) {
        why = "the image does not fit the update partition";
    }
    if (why) {
        cJSON_Delete(j);
        panel_ota_release();
        say("refused: %s", why);
        return;
    }

    ota_screen_begin();   /* blocks this (esp-mqtt's) task up to 3 s while the UI task clears. @req OTA-14 */
    esp_err_t e = esp_ota_begin(part, size, &s.h);
    if (e != ESP_OK) {
        cJSON_Delete(j);
        ota_screen_failed("the update partition would not open");
        panel_ota_release();
        if (e == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
            /* The safety net, not a fault in the push: the running image is on
             * probation and its slot is the only one known to work. Every bench
             * boot (main.c compiles panel_ota_confirm() out under PANEL_SIM);
             * on a board it clears once the panel has drawn and is online. */
            say("refused: the running image is still on probation and has not "
                "confirmed itself, so nothing may overwrite the slot it would "
                "roll back to. Reboot, or let it confirm first.");
        } else {
            say("refused: esp_ota_begin failed (%s)", esp_err_to_name(e));
        }
        return;
    }

    s.active = true;
    s.part = part;
    s.declared = size;
    s.written = 0;
    s.last_pct = -5;
    s.last_report = 0;
    s.peekn = 0;
    s.peeked = false;
    s.pren = 0;
    s.placed = false;
    s.touched_us = now;
    s.complained_us = 0;
    memcpy(s.want, want, sizeof(s.want));
    s.sha = (psa_hash_operation_t) PSA_HASH_OPERATION_INIT;
    psa_hash_setup(&s.sha, PSA_ALG_SHA_256);

    say("begin: %u bytes -> %s, version %s", (unsigned) size, part->label,
        cJSON_IsString(jver) ? jver->valuestring : "(unnamed)");
    cJSON_Delete(j);
}

static void do_data(const char *d, int n, int off, int total)
{
    if (!s.active) {
        complain("no transfer open - publish dn/ota/begin first");
        return;
    }
    s.touched_us = esp_timer_get_time();
    panel_agent_control_note("OTA");   /* @req DEV-41: a push can outlast the control period */

    if (total < 4) {
        /* Nothing to place it by. Refused rather than dropped: a chunk this
         * short cannot be the next 4 KB of an image, and silently skipping it
         * would desynchronise the stream in the one way the offset prefix
         * exists to make impossible. */
        say("refused: a data message of %d bytes carries no offset", total);
        drop("a chunk arrived without an offset");
        return;
    }

    /* A new PUBLISH: a new chunk, so a new four-byte offset to read. */
    if (off == 0) {
        s.pren = 0;
        s.placed = false;
    }
    uint32_t at;
    if (!panel_ota_mqtt_read_prefix(s.pre, &s.pren, &d, &n, &at)) {
        return;                 /* still assembling the prefix; more to come */
    }
    if (!s.placed) {
        if (at != s.written) {
            /* A gap or a repeat. esp_ota_write() is sequential-only, so
             * there is nothing sensible to do with either: writing it would
             * put these bytes at the wrong address and the digest at the end
             * would be the only thing that noticed, after a megabyte. QoS 1
             * makes a repeat legitimate rather than exceptional, which is
             * exactly why the offset is on the wire at all. */
            say("refused: chunk declares offset %u, expected %u",
                (unsigned) at, (unsigned) s.written);
            drop("a chunk arrived out of order");
            return;
        }
        if ((uint64_t) s.written + (uint64_t) (total - 4) > s.declared) {
            say("refused: chunk at %u would carry the image past the %u "
                "bytes the header promised",
                (unsigned) at, (unsigned) s.declared);
            drop("more bytes than the header promised");
            return;
        }
        s.placed = true;
    }
    if (n > 0) {
        write_bytes(d, n);
    }
}

static void do_end(const char *verb)
{
    if (!s.active) {
        complain("no transfer open");
        return;
    }
    if (!strcmp(verb, "abort")) {
        drop("asked to abort");
        return;
    }
    if (s.written != s.declared) {
        say("refused: %u bytes arrived, the header promised %u",
            (unsigned) s.written, (unsigned) s.declared);
        drop("the image is incomplete");
        return;
    }
    if (!s.peeked) {
        say("refused: the image never reached its own header");
        drop("nothing to check");
        return;
    }

    uint8_t got[32];
    size_t  got_len = 0;
    psa_status_t hst = psa_hash_finish(&s.sha, got, sizeof(got), &got_len);
    if (hst != PSA_SUCCESS || got_len != sizeof(got)
        || memcmp(got, s.want, sizeof(got))) {
        say("refused: sha256 mismatch - %02x%02x%02x%02x… arrived, "
            "%02x%02x%02x%02x… was promised",
            got[0], got[1], got[2], got[3],
            s.want[0], s.want[1], s.want[2], s.want[3]);
        drop("the bytes are not the ones the header described");
        return;
    }

    /* esp_ota_end() is the image's own validation - it recomputes the
     * appended checksum and refuses a truncated or corrupted write. It also
     * closes the handle either way, so there is nothing left to abort after
     * this line and drop() must not be called past it. */
    esp_err_t e = esp_ota_end(s.h);
    s.h = 0;
    psa_hash_abort(&s.sha);
    if (e != ESP_OK) {
        s.active = false;
        ota_screen_failed("the image did not validate");
        panel_ota_release();
        say("refused: %s (%s) - the running image and boot slot are untouched",
            e == ESP_ERR_OTA_VALIDATE_FAILED
                ? "not signed by this board's key, or damaged"
                : "the written image did not validate",
            esp_err_to_name(e));
        return;
    }

    e = esp_ota_set_boot_partition(s.part);
    s.active = false;
    panel_ota_release();
    if (e != ESP_OK) {
        ota_screen_failed("the boot partition would not change");
        say("refused: could not set the boot partition (%s)",
            esp_err_to_name(e));
        return;
    }

    /* On probation from here, exactly like an image from the store: nothing
     * in this file calls esp_ota_mark_app_valid_cancel_rollback(). main.c's
     * panel_ota_confirm() does, once the panel has drawn, and a firmware that
     * cannot get that far costs a reboot rather than a board. It is the only
     * backstop against an image that installs and does not work. */
    say("installed %u bytes on %s - restarting into it, on probation",
        (unsigned) s.declared, s.part->label);
    vTaskDelay(pdMS_TO_TICKS(1500));    /* let the publish and the log drain */
    panel_restart_planned();
}

/* --------------------------------------------------------------- the router */

static const char *verb_name(int stream)
{
    switch (stream) {
    case ST_BEGIN:   return "begin";
    case ST_DATA:    return "data";
    case ST_APPROVE: return "approve";
    case ST_REVOKE:  return "revoke";
    default:         return "end";
    }
}

bool panel_ota_mqtt_available(void) { return true; }

const char *panel_ota_mqtt_approval(void)
{
    return approved() ? "approved" : "unapproved";
}

const char *panel_ota_mqtt_filter(void) { return s.filter; }

void panel_ota_mqtt_bind(const char *device_id,
                         panel_ota_mqtt_say_t answer, void *ctx)
{
    if (s.bound) {
        return;
    }
    s.bound = true;
    s.say = answer;
    s.ctx = ctx;
    snprintf(s.base, sizeof(s.base), "disp/%s/dn/ota/",
             device_id ? device_id : "?");
    s.basen = strlen(s.base);
    snprintf(s.filter, sizeof(s.filter), "%s+", s.base);
    /* The measured number, not a claimed one: everything this path keeps
     * resident, printed by the thing that keeps it. */
    ESP_LOGW(TAG, "PROD-BLOCKER: %s firmware over plaintext MQTT is "
                  "enabled on this image. Listening on %s, %u B of internal "
                  "DRAM held. This board is %s",
             PUSH_KIND,
             s.filter, (unsigned) sizeof(s), panel_ota_mqtt_approval());
}

/* A chain-load table's other slot is the loader: a push would write over it. @req OTA-11 */
static void begin(const char *json)
{
    if (panel_chain_table()) {
        say("refused: this board chain-loads - its other slot is the loader. "
            "Use CHAIN (otaflash.py --chain-url) instead");
        return;
    }
    do_begin(json);
}

bool panel_ota_mqtt_data(const char *topic, int topic_len,
                         const char *data, int data_len,
                         int offset, int total)
{
    if (!s.bound) {
        return false;
    }
    /* Only the first fragment of a PUBLISH carries a topic; the rest belong
     * to whatever that one was. CONFIG_MQTT_TOPIC_PRESENT_ALL_DATA_EVENTS
     * would repeat it and is not set - and turning it on would make esp-mqtt
     * strndup() the topic per message, out of the heap this path is short
     * of. So the routing decision is made once and remembered. */
    if (offset == 0) {
        s.stream = ST_NONE;
        if (!topic || topic_len <= (int) s.basen
            || memcmp(topic, s.base, s.basen)) {
            return false;
        }
        const char *verb = topic + s.basen;
        int vn = topic_len - (int) s.basen;
        if (vn == 5 && !memcmp(verb, "begin", 5)) {
            s.stream = ST_BEGIN;
            s.textn = 0;
            s.text_over = false;
        } else if (vn == 4 && !memcmp(verb, "data", 4)) {
            s.stream = ST_DATA;
        } else if (vn == 3 && !memcmp(verb, "end", 3)) {
            s.stream = ST_END;
            s.textn = 0;
            s.text_over = false;
        } else if (vn == 7 && !memcmp(verb, "approve", 7)) {
            s.stream = ST_APPROVE;
            s.textn = 0;
            s.text_over = false;
        } else if (vn == 6 && !memcmp(verb, "revoke", 6)) {
            s.stream = ST_REVOKE;
            s.textn = 0;
            s.text_over = false;
        } else {
            /* Inside our subtree and not a verb we have. Said once rather
             * than ignored: a typo in a topic is otherwise indistinguishable
             * from a device that is not listening. */
            complain("unknown verb under dn/ota/");
            return true;
        }
    }
    switch (s.stream) {
    case ST_DATA:
        do_data(data, data_len, offset, total);
        return true;

    case ST_BEGIN:
    case ST_END:
    case ST_APPROVE:
    case ST_REVOKE: {
        /* All four are short texts, assembled rather than assumed whole -
         * "it fits in one event" is a property of the receive buffer and of
         * how long the device id is, not of the message. */
        if (!panel_ota_mqtt_assemble_text(s.text, sizeof(s.text), &s.textn,
                                           &s.text_over, data, data_len, offset, total)) {
            return true;                    /* more of it to come */
        }
        if (s.text_over) {
            say("refused: a dn/ota/%s message over %d bytes",
                verb_name(s.stream), HEADER_MAX);
            s.stream = ST_NONE;
            return true;
        }
        switch (s.stream) {
        case ST_BEGIN:   begin(s.text);      break;
        case ST_APPROVE: do_approve(s.text); break;
        case ST_REVOKE:  do_revoke();        break;
        default:         do_end(s.text);     break;
        }
        s.stream = ST_NONE;
        return true;
    }

    default:
        return false;                       /* a continuation of not-ours */
    }
}

#else  /* the path is not compiled in */

/* Every build that did not ask for it, which is every build that is not a
 * bench one - and the host tier, which has neither a broker nor a flash to
 * write. The stubs exist so panel_mqtt_log.c has one call site rather than
 * an #ifdef around each of four. */

bool panel_ota_mqtt_available(void) { return false; }

/* Not "unapproved", which would describe a board that could be approved.
 * There is no receiver in this image to approve, no NVS key it would read and
 * no topic it would listen on, and up/health should say that rather than
 * imply a switch somebody could flip over the wire. @req DEV-14 */
const char *panel_ota_mqtt_approval(void) { return "absent"; }

const char *panel_ota_mqtt_filter(void) { return ""; }

void panel_ota_mqtt_bind(const char *device_id,
                         panel_ota_mqtt_say_t say, void *ctx)
{
    (void) device_id;
    (void) say;
    (void) ctx;
}

bool panel_ota_mqtt_data(const char *topic, int topic_len,
                         const char *data, int data_len,
                         int offset, int total)
{
    (void) topic; (void) topic_len; (void) data; (void) data_len;
    (void) offset; (void) total;
    return false;
}

void panel_ota_mqtt_reset(const char *why) { (void) why; }

#endif
