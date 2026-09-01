#pragma once
/*
 * Capability `store` - which set this panel follows.
 *
 * Under PLG-1 a plugin set is composed into an image, so "install a plugin"
 * cannot mean download-and-run here. It means: follow a different manifest.
 * The panel already fetches one once a minute and installs anything newer
 * (OTA-3), already puts the set identifier in its version string (PLG-5), and
 * already has probation and rollback around the whole thing (OTA-2, OTA-4).
 * So the entire device side of a store is choosing a URL.
 *
 * Nothing here downloads, verifies, writes flash or reboots. A store that
 * needed a new way to reach a device would have misunderstood the device, and
 * a second update path is where OTA-2's signing and OTA-4's recoverability
 * would have to be built again, worse.
 *
 * The application supplies the implementation at boot rather than this
 * component calling into it, because that is the only direction that links -
 * see CMakeLists.txt. A plugin never sees the difference.
 */
/* @req PLG-1 */
/* @req OTA-3 */
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* --- what a plugin calls ------------------------------------------------ */

/* Where the store is published - the origin every channel must sit under.
 * Ships inside the image, which is the deliberate half of "the firmware
 * carries the store": the location, never the catalogue. Empty string if no
 * application registered one. */
const char *cap_store_origin(void);

/* The manifest this panel is following right now. */
void cap_store_channel(char *out, size_t n);

/* The set identifier out of the running version string, or false for a
 * firmware built outside the composer. */
bool cap_store_set(char *out, size_t n);

/* Follow `url`. Refused, with a sentence in `why`, unless it is HTTPS, under
 * the store's origin, and free of relative segments. Those three rules live in
 * panel/main/store_url.c and are tested with a host compiler. */
esp_err_t cap_store_follow(const char *url, char *why, size_t whyn);

/* --- what the application calls, once, at boot -------------------------- */

/* Hand this capability the panel's store. Four function pointers rather than a
 * struct so the caller needs no type from this header: the application
 * declares this prototype `weak` and skips the call in an image composed
 * without the capability, which it cannot do if it must name a struct that is
 * not there. */
void cap_store_provide(const char *(*origin)(void),
                       void (*channel)(char *, size_t),
                       bool (*set)(char *, size_t),
                       esp_err_t (*follow)(const char *, char *, size_t));
