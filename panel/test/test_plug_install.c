/* @req PLG-107
 *
 * plug_install_run() on a host `cc`: real PluginFS over the mock block device,
 * a scripted fetch, injected lock/hold/free-memory ports. Each guard in
 * panel_plug_install.c is broken by test_plug_install.py and this suite must
 * go red.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panel_plug_install.h"
#include "plug_bundle.h"
#include "pluginfs_mock.h"

static int fails;

static void report(const char *file, int line) { fails++; printf("  FAIL %s:%d  ", file, line); }
#define CHECK(cond, ...) do { if (!(cond)) { report(__FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

#define BLOCKS 32u
#define ANNOUNCED "[\"python\",\"wifi\"]"

static pluginfs_mock_t mock;
static pluginfs_t fs;

static struct {
    const uint8_t *body;        /* what the fake store serves */
    size_t         body_size;
    size_t         piece;       /* bytes per sink call */
    int            result;      /* what fetch answers */
    bool           stop_after_half;
    int            fetches;
    int            holds, releases;
    bool           held_during_fetch;
    uint32_t       free_internal;
    int            locks, unlocks;
} script;

static void lock_ports(void *context) { (void) context; script.locks++; }
static void unlock_ports(void *context) { (void) context; script.unlocks++; }
static void hold_ports(void *context, bool held)
{
    (void) context;
    if (held) { script.holds++; } else { script.releases++; }
}
static uint32_t free_ports(void *context) { (void) context; return script.free_internal; }

static int fetch_ports(void *context, const char *url, plug_install_sink_t sink, void *sink_context)
{
    (void) context; (void) url;
    script.fetches++;
    script.held_during_fetch = script.holds > script.releases && fs.busy;
    size_t sent = 0;
    size_t limit = script.stop_after_half ? script.body_size / 2 : script.body_size;
    while (sent < limit) {
        size_t piece = limit - sent < script.piece ? limit - sent : script.piece;
        if (!sink(script.body + sent, piece, sink_context)) {
            break;
        }
        sent += piece;
    }
    return script.result;
}

static uint8_t body_a[9000];

static void fresh(void)
{
    pluginfs_mock_init(&mock, BLOCKS);
    pluginfs_mock_reset(&mock);
    pluginfs_mock_backend(&mock);
    CHECK(pluginfs_format(&mock.backend, BLOCKS) == PLUGINFS_OK, "format");
    CHECK(pluginfs_mount(&fs, &mock.backend, BLOCKS, PLUGINFS_RESERVE_PCT_DEFAULT, &pluginfs_mock_digest) == PLUGINFS_OK, "mount");
    memset(&script, 0, sizeof script);
    script.body = body_a;
    script.body_size = sizeof body_a;
    script.piece = 700;
    script.free_internal = PLUG_INSTALL_FLOOR_BYTES + 1000;
}

static void done(void) { pluginfs_mock_free(&mock); }

static plug_install_request_t request(void)
{
    plug_install_request_t r = { .id = "scarf-hare", .kind = "python", .url = "https://store.invalid/scarf-hare.json",
                                 .version = "3", .caps = "python", .bytes = sizeof body_a };
    uint8_t state[PLUGINFS_DIGEST_STATE_LEN];
    pluginfs_mock_digest.init(state);
    pluginfs_mock_digest.update(state, body_a, sizeof body_a);
    pluginfs_mock_digest.final(state, r.sha256);
    return r;
}

static bool run(const plug_install_request_t *r, char *reason, size_t size)
{
    plug_install_ports_t ports = { .fs = &fs, .announced = ANNOUNCED, .lock = lock_ports, .unlock = unlock_ports,
                                   .hold = hold_ports, .free_internal = free_ports, .fetch = fetch_ports };
    return plug_install_run(&ports, r, reason, size);
}

/* Nothing of `id` is left: no entry, no reservation, no open session, the writer handed back. */
static void check_clean(const char *id, uint32_t entries_before, const char *what)
{
    CHECK(pluginfs_find(&fs, id) == NULL, "%s: an entry is visible", what);
    CHECK(pluginfs_find_reserved(&fs, id) == NULL, "%s: a reservation is left", what);
    CHECK(fs.entry_count == entries_before, "%s: %u entries, wanted %u", what, (unsigned) fs.entry_count, (unsigned) entries_before);
    CHECK(!fs.busy, "%s: the write session is still open", what);
    CHECK(script.holds == script.releases, "%s: hold %d, release %d", what, script.holds, script.releases);
    CHECK(script.locks == script.unlocks, "%s: lock %d, unlock %d", what, script.locks, script.unlocks);
}

static void test_installs_and_reads_back(void)
{
    fresh();
    plug_install_request_t r = request();
    char reason[160];
    CHECK(run(&r, reason, sizeof reason), "install refused: %s", reason);
    const struct plugstore_entry *e = pluginfs_find(&fs, "scarf-hare");
    CHECK(e != NULL && e->length == sizeof body_a, "the entry is missing or the wrong length");
    CHECK(e != NULL && !strcmp(e->filename, "scarf-hare.json"), "a python app is stored as a document");
    CHECK(e != NULL && !strcmp(e->version, "3"), "version not kept");
    static uint8_t back[sizeof body_a];
    CHECK(pluginfs_read(&fs, "scarf-hare", back, sizeof back) == PLUGINFS_OK && !memcmp(back, body_a, sizeof back), "bytes differ");
    CHECK(script.held_during_fetch, "the writer was not held while fetching");
    CHECK(script.holds == 1 && script.releases == 1, "hold/release %d/%d", script.holds, script.releases);
    CHECK(!fs.busy, "session left open");
    done();
}

static void test_sha256_mismatch(void)
{
    fresh();
    plug_install_request_t r = request();
    r.sha256[3] ^= 0x40;
    char reason[160];
    CHECK(!run(&r, reason, sizeof reason), "a wrong sha256 installed");
    CHECK(strstr(reason, "sha256") != NULL, "reason does not name the sha256: %s", reason);
    check_clean("scarf-hare", 0, "sha256");
    done();
}

static void test_byte_count_mismatch(void)
{
    char reason[160];
    fresh();
    plug_install_request_t r = request();
    r.bytes = sizeof body_a - 100;               /* the store declares fewer than it serves */
    uint8_t state[PLUGINFS_DIGEST_STATE_LEN];
    pluginfs_mock_digest.init(state);
    pluginfs_mock_digest.update(state, body_a, r.bytes);
    pluginfs_mock_digest.final(state, r.sha256);
    CHECK(!run(&r, reason, sizeof reason), "a body longer than declared installed");
    CHECK(strstr(reason, "longer") != NULL, "reason: %s", reason);
    check_clean("scarf-hare", 0, "longer");
    done();

    fresh();
    r = request();
    script.body_size = sizeof body_a - 100;      /* the store declares more than it serves */
    CHECK(!run(&r, reason, sizeof reason), "a short body installed");
    CHECK(strstr(reason, "shorter") != NULL, "reason: %s", reason);
    check_clean("scarf-hare", 0, "shorter");
    done();
}

static void test_caps_refusal(void)
{
    fresh();
    plug_install_request_t r = request();
    r.caps = "python,gps";
    char reason[160];
    CHECK(!run(&r, reason, sizeof reason), "an app needing an unannounced capability installed");
    CHECK(strstr(reason, "gps") != NULL, "reason does not name gps: %s", reason);
    CHECK(script.fetches == 0, "fetched before refusing");
    r.caps = "python,wifi";
    CHECK(run(&r, reason, sizeof reason), "announced capabilities refused: %s", reason);
    done();
}

static void test_single_writer(void)
{
    fresh();
    pluginfs_write_handle_t *other = NULL;
    uint8_t chunk[16] = { 1 };
    CHECK(pluginfs_write_begin(&fs, "other", "other.wasm", 64, "1", NULL, NULL, NULL, &other) == PLUGINFS_OK, "other begin");
    CHECK(pluginfs_write_chunk(&fs, other, chunk, sizeof chunk) == PLUGINFS_OK, "other chunk");
    plug_install_request_t r = request();
    char reason[160];
    CHECK(!run(&r, reason, sizeof reason), "installed beside an open writer");
    CHECK(strstr(reason, "already open") != NULL, "reason: %s", reason);
    CHECK(script.fetches == 0, "fetched with no session to write to");
    CHECK(fs.busy && fs.session.written == sizeof chunk, "the other writer's session was disturbed");
    CHECK(script.holds == script.releases, "hold unbalanced");
    done();
}

static void test_floor(void)
{
    fresh();
    plug_install_request_t r = request();
    char reason[160];
    script.free_internal = PLUG_INSTALL_FLOOR_BYTES - 1;
    CHECK(!run(&r, reason, sizeof reason), "installed under the floor");
    CHECK(script.fetches == 0 && !fs.busy, "touched the network or storage under the floor");
    script.free_internal = PLUG_INSTALL_FLOOR_BYTES;
    CHECK(run(&r, reason, sizeof reason), "refused at the floor: %s", reason);
    done();
}

static void test_kind_and_id(void)
{
    fresh();
    char reason[160];
    plug_install_request_t r = request();
    r.kind = "wasm";
    CHECK(!run(&r, reason, sizeof reason), "a wasm module installed from the store");
    r.kind = NULL;
    CHECK(!run(&r, reason, sizeof reason), "an app with no kind installed");
    r = request();
    r.id = "bad\"id";
    CHECK(!run(&r, reason, sizeof reason), "a malformed id installed");
    r.id = "an-id-that-is-far-too-long";
    CHECK(!run(&r, reason, sizeof reason), "an over-long id installed");
    CHECK(script.fetches == 0 && !fs.busy && fs.entry_count == 0, "refusals touched the network or storage");
    static const struct { const char *announced, *wanted; bool there; } VERSIONS[] = {   /* @req PLG-209 */
        { "[\"python\",\"python-net\",\"python-1.1\"]", "python-1.1", true }, { "[\"python\",\"python-net\",\"python-1.1\"]", "python-1.0", true },
        { "[\"python-1.10\",\"python\"]", "python-1.9", true }, { "[\"python-1.9\",\"python\"]", "python-1.10", false },
        { "[\"python\",\"python-net\",\"python-1.1\"]", "python-2.0", false }, { "[\"python-2.3\"]", "python-1.1", false }, { "[\"python-11.3\"]", "python-1.1", false },
        { "[\"python\",\"python-net\"]", "python-1.1", false }, { "[\"python-1.1\"]", "python-net", false }, { "[\"python-1.1\"]", "python-1", false }, { "[\"python-1.1\"]", "python-", false },
    };
    for (size_t at = 0; at < sizeof VERSIONS / sizeof VERSIONS[0]; at++) {
        CHECK(plug_install_cap_announced(VERSIONS[at].announced, VERSIONS[at].wanted) == VERSIONS[at].there, "%s in %s", VERSIONS[at].wanted, VERSIONS[at].announced);
    }
    CHECK(!strcmp(plug_install_missing_hint("python-1.12"), ": update the panel") && !plug_install_missing_hint("python-net")[0], "only a version is answered by an update");
    CHECK(plug_install_kind_ok("python", false) && !plug_install_kind_ok("wasm", false)
          && !plug_install_kind_ok("wasm", true), "the kind policy");
    done();
}

/* @req PLG-186 - a local upload: documents and Python apps, no url, no sha256, and every other guard still holds. */
static void test_local_upload(void)
{
    fresh();
    char reason[160];
    plug_install_request_t upload = { .id = "screen", .kind = "document", .bytes = sizeof body_a, .local = true };
    CHECK(run(&upload, reason, sizeof reason), "a local document refused: %s", reason);
    const struct plugstore_entry *entry = pluginfs_find(&fs, "screen");
    CHECK(entry != NULL && entry->length == sizeof body_a && !strcmp(entry->filename, "screen.json"), "the document is not stored");
    upload.id = "app";
    upload.kind = "python";
    CHECK(run(&upload, reason, sizeof reason), "a local Python app refused: %s", reason);
    upload.kind = "wasm";
    CHECK(!run(&upload, reason, sizeof reason), "a local wasm module was stored");
    upload.kind = "document";
    upload.local = false;
    CHECK(!run(&upload, reason, sizeof reason), "a document installed from the store");
    upload.local = true;
    upload.bytes = sizeof body_a + 1;
    CHECK(!run(&upload, reason, sizeof reason), "a local upload shorter than it said was stored");
    check_clean("app2", 2, "short local upload");
    upload = request();
    upload.url = "";
    CHECK(!run(&upload, reason, sizeof reason), "a store install with no url ran");
    CHECK(plug_install_local_kind_ok("document") && plug_install_local_kind_ok("python")
          && !plug_install_local_kind_ok("wasm") && !plug_install_local_kind_ok(NULL), "the local kind policy");
    done();
}

static void test_cleanup_on_failure(void)
{
    char reason[160];
    fresh();
    plug_install_request_t r = request();
    script.result = -7;                           /* the link broke after most of the body */
    script.stop_after_half = true;
    CHECK(!run(&r, reason, sizeof reason), "a broken fetch installed");
    check_clean("scarf-hare", 0, "fetch failure");
    script.result = 0;
    script.stop_after_half = false;
    CHECK(run(&r, reason, sizeof reason), "storage not reusable after a failure: %s", reason);
    done();

    fresh();
    r = request();
    mock.fail_after = (int32_t) mock.op_count + 3;   /* the flash dies mid-stream */
    CHECK(!run(&r, reason, sizeof reason), "installed on a dead device");
    CHECK(!fs.busy && script.holds == script.releases, "a storage failure left the writer held");
    CHECK(pluginfs_find(&fs, "scarf-hare") == NULL, "entry visible after a storage failure");
    done();
}

/* A bundle installs where this image opens bundles; built with PLUG_BUNDLE_OPENS=0 it is refused by name, nothing kept. @req PLG-126 */
static void test_bundle_follows_the_build_flag(void)
{
    fresh();
    memcpy(body_a, LUMIBUNDLE_MAGIC, 4);
    plug_install_request_t bundle = request();
    char reason[160] = "";
    bool installed = run(&bundle, reason, sizeof reason);
    if (PLUG_BUNDLE_OPENS) {
        CHECK(installed, "a bundle was refused where bundles open: %s", reason);
    } else {
        CHECK(!installed && !strcmp(reason, PLUG_BUNDLE_OFF), "a bundle was not refused by name: %s", reason);
        check_clean("scarf-hare", 0, "bundle off");
        CHECK(script.fetches == 1, "the refusal came from the bytes, not before the fetch");
    }
    body_a[0] = 7;
    done();
}

int main(void)
{
    for (size_t index = 0; index < sizeof body_a; index++) {
        body_a[index] = (uint8_t)(index * 31u + 7u);
    }
    test_installs_and_reads_back();
    test_sha256_mismatch();
    test_byte_count_mismatch();
    test_caps_refusal();
    test_single_writer();
    test_floor();
    test_kind_and_id();
    test_cleanup_on_failure();
    test_local_upload();
    test_bundle_follows_the_build_flag();
    printf(fails ? "test_plug_install: %d FAILED\n" : "test_plug_install: ok\n", fails);
    return fails != 0;
}
