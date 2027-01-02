#pragma once
/*
 * Capability `keep` - the small things a plugin has to remember.
 *
 * Why this exists
 * ---------------
 * A plugin that pairs with something owns a fact it cannot re-derive: a
 * token the owner granted once by pressing accept on a television, the
 * certificate that was on the wire when they did, the address the thing was
 * last at. Asking the owner again on every boot is not an option, so that
 * fact has to outlive a reboot.
 *
 * Until this capability there was no sanctioned way to do it, and the first
 * plugin that paired did the only thing left: it included `nvs.h` and called ESP-IDF's
 * key/value API directly. That is not a misbehaving plugin, it is a missing
 * capability - which is why the answer here is a new boundary rather than a
 * rule telling plugins not to do the thing they have to do.
 *
 * It is emphatically not `store`. That capability is about the firmware
 * store: which manifest this panel follows, and where the panel gets images
 * from. The names collide and the concepts do not.
 *
 * What the namespace buys, and what it does not
 * ---------------------------------------------
 * `nvs_open` takes a namespace string and checks nothing, so a plugin holding
 * the raw API can open any of them. The panel keeps its Wi-Fi credentials in
 * the namespace `wifi`, in plaintext, under the keys `ssid` and `pass`
 * (panel/main/panel_wifi.c). A plugin with `nvs.h` can therefore read the
 * password of the house it is hanging in. That is the whole reason this file
 * exists.
 *
 * So every key here lands under `kp.<plugin>`, and the prefix is added by
 * this capability and cannot be spelled away by a caller. Whatever a plugin
 * passes as `plugin`, the namespace it reaches begins with `kp.`, and `wifi`,
 * `panelcfg` and `ota` are not reachable through this API at all. That part
 * is absolute and holds at runtime.
 *
 * The `plugin` argument itself is checked at build time, not at run time.
 * Under PLG-1 a set is composed into one image with one address space, so
 * there is nothing at run time that could tell one caller from another and
 * this capability does not pretend otherwise. What it does instead is make
 * the honest call the easy one: every call passes `CAP_KEEP_ID`, which the
 * plugin's CMakeLists sets to its own id and which plugin/test/
 * test_boundaries.py checks against plugin.json. A plugin that named another
 * plugin's keep would have to write a different token at the call site, and
 * that fails the check and shows up in a diff. The worst it could reach is
 * another plugin's keep - never the panel's.
 *
 * A credential is not an ordinary value
 * -------------------------------------
 * BIZ-4: a secret goes in, is used, and nothing in the system prints it
 * again. A pairing token has to be readable by the plugin that holds it -
 * it gets sent to the television - so "unreadable" cannot be literal here.
 * What is literal:
 *
 *   - `cap_keep_get` refuses a key that was written as a secret, with
 *     ESP_ERR_NOT_ALLOWED. Any general-purpose reader - a console verb, a
 *     configuration dump, a future plugin that walks its own keys - gets a
 *     refusal rather than a credential, without having to know which keys
 *     are which.
 *   - `cap_keep_get_secret` is the one call that can produce one, so the
 *     complete list of places a credential is read is a grep for a single
 *     name. test_boundaries.py prints every plugin that calls it, every run,
 *     because a granted exception nobody sees again is not a granted
 *     exception.
 *   - This capability never puts a value in a log line. Keys, lengths and
 *     error names, never values; and nothing here reaches the `@@` console
 *     stream, which carries the widget tree and nothing from NVS.
 *
 * NVS is plaintext unless flash encryption is on, which it is not in this
 * project's sdkconfig. A secret here is protected from other code in the
 * image, not from someone holding the flash chip. Saying so is the point of
 * BIZ-4's "says where they are".
 *
 * Bounded
 * -------
 * The NVS partition is 0x6000 - twenty-four kilobytes, total, shared with the
 * panel's own Wi-Fi credentials, configuration and OTA state
 * (panel/partitions.csv). A plugin that writes without limit does not fill
 * its own allowance, it breaks the panel. So each plugin gets
 * CAP_KEEP_QUOTA bytes, counted across its own namespace, and a write that
 * would exceed it is refused with ESP_ERR_NO_MEM and writes nothing. Not
 * truncated: a half-written pairing token is a plugin that thinks it is
 * paired and is not.
 */
/* @req PLG-25 */
#include <stddef.h>

#include "esp_err.h"

/* A key is at most this many characters. NVS allows fifteen; one is spent on
 * the marker that distinguishes a secret from an ordinary value. */
#define CAP_KEEP_KEY_MAX    14

/* A value is at most this many bytes, not counting the terminator. Long
 * enough for a pairing token, a hex certificate digest or an address; short
 * enough that the quota below is a number of entries rather than one. */
#define CAP_KEEP_VALUE_MAX  256

/* What one plugin may occupy, key bytes and value bytes together. Two
 * hundred bytes is a paired television - address, name, MAC, token, pinned
 * digest - with room to spare, and twelve plugins at this quota still fit
 * beside the panel's own keys. */
#define CAP_KEEP_QUOTA      512

/* Read an ordinary value into `out`, NUL-terminated.
 *
 * ESP_ERR_NOT_FOUND if the key was never written, ESP_ERR_NOT_ALLOWED if it
 * was written by cap_keep_set_secret, ESP_ERR_INVALID_SIZE if the value does
 * not fit in `n`. `plugin` is always CAP_KEEP_ID. */
esp_err_t cap_keep_get(const char *plugin, const char *key, char *out, size_t n);

/* Write an ordinary value. Refused with ESP_ERR_NOT_ALLOWED if the key
 * already holds a secret, so a credential cannot be turned into a readable
 * value by writing over it. ESP_ERR_NO_MEM if the quota is reached; nothing
 * is written in that case. */
esp_err_t cap_keep_set(const char *plugin, const char *key, const char *value);

/* Write a credential. Same key space, same quota; what changes is that
 * cap_keep_get will not return it afterwards. */
esp_err_t cap_keep_set_secret(const char *plugin, const char *key, const char *value);

/* Read a credential back. The only call in this project that can produce one,
 * which is what makes the list of them countable. */
esp_err_t cap_keep_get_secret(const char *plugin, const char *key, char *out, size_t n);

/* Forget a key, secret or not. ESP_OK whether or not it was there: the
 * caller wants it gone, and it is. */
esp_err_t cap_keep_erase(const char *plugin, const char *key);

/* ------------------------------------------------- what a Python app stores
 * @req PLG-206. Under a namespace of its own: the app's id with its first letter in upper case, which no plugin's (`kp.`) and none of
 * the panel's has. In NVS as well, a value being one blob: a power cut leaves the old one or the new one, and one whose bytes went bad
 * reads as not there. */

/* What one app may store, names and values together: a year of dates for a dozen bins is about 2,200 bytes. */
#define CAP_KEEP_APP_QUOTA  4000

/* `name`'s bytes into `out`, which has *length, and their number. ESP_ERR_NOT_FOUND: there is none, or it cannot be read;
 * ESP_ERR_INVALID_SIZE, and the number, when `out` is NULL or too small; ESP_ERR_INVALID_ARG: no such name can be. */
esp_err_t cap_keep_app_get(const char *app, const char *name, void *out, size_t *length);

/* `length` bytes kept as `name`; NULL: forgotten. The value before it is still there after ESP_ERR_INVALID_SIZE, the app's quota is full;
 * ESP_ERR_NO_MEM, the panel's flash is; and ESP_ERR_NOT_FINISHED, this app, or all together, wrote more than the flash stands for long.
 * The bytes that are there already are not written again. */
esp_err_t cap_keep_app_set(const char *app, const char *name, const void *data, size_t length);

/* All of it, when the app is removed. */
esp_err_t cap_keep_app_forget(const char *app);

/* Bytes of the quota this plugin is using, so a plugin that keeps a growing
 * thing can decide before it is refused rather than after. */
size_t cap_keep_used(const char *plugin);
