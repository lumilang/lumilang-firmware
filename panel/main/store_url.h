#pragma once
/* Which manifest this panel follows; the url is the store's whole attack surface, so it is checked here with no IDF (test_store_url.c). */
/* @req PLG-1 */
/* @req PLG-5 */
/* @req OTA-3 */
/* @req OTA-5 */
/* @req OTA-2 */
/* @req OTA-18 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Where the store is published. This is the deliberate half of "ship the store
 * with the firmware": the image carries the store's *location*, not its
 * catalogue, so a withdrawal or a newly composed set is visible to a panel
 * without an image having to be shipped to tell it - which would be circular,
 * since the image is the thing being announced.
 *
 * The slug is tools/mkstore.py's SLUG, and tools/test_store.py fails if the
 * two ever disagree. Publishing under an unguessable path is WEB-1's pattern
 * and worth exactly what it is worth: this string ships inside every binary,
 * so anyone holding an image holds the path. */
#ifdef PANEL_STORE_ORIGIN_OVERRIDE
/* The bench. panel/main/CMakeLists.txt sets this from the PANEL_STORE_ORIGIN
 * environment variable when a set is composed, so the emulator can be pointed
 * at a store served next to QEMU on 10.0.2.2. There is no public certificate
 * there and no published catalogue, and without this the store plugin could
 * only ever be tested in its failure path.
 *
 * It is a compile-time override rather than a runtime setting on purpose: a
 * panel whose store origin can be moved after it ships is a panel that can be
 * moved to somebody else's store, which is the thing store_url_ok() exists to
 * prevent. */
#define PANEL_STORE_ORIGIN PANEL_STORE_ORIGIN_OVERRIDE
#else
#define PANEL_STORE_ORIGIN \
    "https://OWNER.github.io/lumilang/q3wnp/"
#endif

/* May this panel follow `url`? HTTPS, under the store's own origin, and no ".."
 * (a prefix check a relative segment can climb out of is none). On refusal
 * `why` holds a sentence for the operator; on success it is cleared. */
bool store_url_ok(const char *url, char *why, size_t whyn);

/* The dev firmware site (tools/mksite.py SLUG; panel_ota.c's DEFAULT_MANIFEST lives under it). */
#ifdef PANEL_STORE_ORIGIN_OVERRIDE
#define PANEL_FW_ORIGIN PANEL_STORE_ORIGIN_OVERRIDE
#else
#define PANEL_FW_ORIGIN "https://OWNER.github.io/lumilang/cvsfl/"
#endif

/* May a chain loader fetch an image from `url`? store_url_ok()'s rules, under
 * the store's origin or the firmware site's. @req OTA-13 */
bool store_fw_url_ok(const char *url, char *why, size_t whyn);

#if PANEL_UPDATE_CHANNEL
/* The update channels a Settings choice picks between, stored by name only (NVS ota/ch, never an address). @req OTA-18 */
typedef enum { STORE_CHANNEL_STABLE, STORE_CHANNEL_DEV, STORE_CHANNEL_COUNT } store_channel_t;

/* The one fixed development manifest, the firmware site's; panel_ota.c's DEFAULT_MANIFEST is the same address. */
#define PANEL_DEV_MANIFEST PANEL_FW_ORIGIN "firmware/firmware.json"

const char *store_channel_name(store_channel_t channel);

/* The channel `name` spells exactly ("stable", "dev"); false for anything else. */
bool store_channel_parse(const char *name, store_channel_t *channel);

/* May a word that arrived over a control transport pick this channel? STABLE, in any case, and nothing else:
 * Development is confirmed only on the panel's own settings sheet. */
bool store_channel_remote_word(const char *word);

/* The manifest compiled in for `channel`: dev is PANEL_DEV_MANIFEST, stable the store's manifest for `set_id` (the
 * set of the running version, lower-case letters, digits, '-' and '_'). False when it has no set or does not fit. */
bool store_channel_url(store_channel_t channel, const char *set_id, char *out, size_t out_size);

/* Which manifest to follow, in the order the panel reads them: `out` arrives holding the pinned ota/url ("" when none)
 * and a pin stays; else the stored channel's manifest replaces it. False leaves `out` empty: the caller's default. */
bool store_channel_manifest(char *out, size_t out_size, const char *channel_name, const char *set_id);
#endif

/* The set identifier out of an app version string.
 *
 * PLG-5 puts it there: the version is "<base>+<setid>", and since OTA-5
 * "<base>+<setid>.<build>" - the set stops at the dot, so the store's channels
 * and the plugin manager's "on <set>" key on the set alone and never on the
 * build. Returns false for a version with no set in it, which is what a
 * firmware built outside the composer looks like. */
bool store_url_set_id(const char *version, char *out, size_t n);

/* The build out of a version string: what follows the dot after the set. The
 * short commit sha CI composed the image from, or "dev" for anything composed
 * without one. False, and an empty `out`, for the older form with no build.
 * @req OTA-5 */
bool store_url_build(const char *version, char *out, size_t n);

/* Is this a hand build? True exactly when the build is "dev" - the form every
 * image composed outside CI carries, including a bare `idf.py build` - and the
 * form panel_ota.c holds for by default. @req OTA-5 */
bool store_url_dev_build(const char *version);

/* May an image belonging to `manifest_app` be installed on a device running
 * `running_app`?
 *
 * This exists because a store makes the mistake reachable. The channels are
 * one directory apart, they are all in the same catalogue, and following the
 * wrong one would replace a panel's application with a different program that
 * boots, draws nothing anybody expects, and is not what the person meant by
 * "install a plugin". A manifest that names no application is allowed through:
 * that is every manifest published before this field existed, and refusing
 * those would stop the fleet updating at all.
 */
bool store_app_ok(const char *manifest_app, const char *running_app);

/* May an image built for `manifest_target` run on a device whose own chip is
 * `running_target`?
 *
 * A set is composed for one chip - the c3 and s3 builds of the same plugins
 * are different sets with different images - and esp_https_ota only checks
 * image *format*, not chip identity: it will download and write an image for
 * the wrong chip without complaint. The bootloader's own header check catches
 * that afterward and falls back to the last-known-good slot without ever
 * running app_main() on the bad image - which means panel_ota_confirm() is
 * never reached, no probation logic runs, and the panel just reboots back
 * into what it was already running. From outside that looks like nothing
 * happened, forever. Refusing here, before anything is downloaded, is what
 * turns that into a logged refusal instead of a silent no-op.
 *
 * Same shape as store_app_ok(): a manifest that names no target is let
 * through, because that is every manifest published before this field
 * existed, and refusing those would stop the fleet updating at all.
 */
bool store_target_ok(const char *manifest_target, const char *running_target);

/* May a manifest naming `manifest_table` (and `manifest_target`) feed a board on `running_table` (NULL: a table no manifest names)?
 * Strict: a board on a named table takes only a manifest naming it and a chip; any other takes only one naming none. @req OTA-11 */
bool store_table_ok(const char *manifest_table, const char *manifest_target, const char *running_table);

/* Is `candidate`'s base (the dotted numbers before '+') lower than `running`'s?
 * False when either has no numeric base: an unordered pair is not a replay. */
bool store_version_older(const char *candidate, const char *running);

/* May an image whose build number (esp_app_desc_t.secure_version) is `candidate` replace one numbered `running`, on a
 * panel whose kept floor is `kept`? 0 is an image with no number. @req OTA-2 */
bool store_build_number_ok(uint32_t candidate, uint32_t running, uint32_t kept);

/* The image this board may install: the url whose key digest is `mine`,
 * `fallback` when the board checks no key or the manifest names none, NULL
 * when it names keys and none is this board's. @req OTA-2 */
const char *store_pick_url(const char *mine, int n, const char *const digests[],
                           const char *const urls[], const char *fallback);

/* This device's own chip, to pass as store_target_ok()'s running_target -
 * defined once here rather than at every call site. CONFIG_IDF_TARGET only
 * exists under the real toolchain; the host tier has no chip to be wrong
 * for, and store_target_ok() already treats a NULL running_target as
 * "nothing to compare against, not a reason to refuse" - so PANEL_TARGET
 * being NULL on host is not a special case a caller has to know about, it
 * is the same function doing the same thing with the fact that applies. */
#ifdef ESP_PLATFORM
#define PANEL_TARGET CONFIG_IDF_TARGET
#else
#define PANEL_TARGET NULL
#endif

