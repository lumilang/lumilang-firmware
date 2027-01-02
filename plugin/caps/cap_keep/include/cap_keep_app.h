#pragma once
/* What a Python app stores; no plugin's to call. @req PLG-206
 * Under a namespace that is this store's alone: the app's id with its first letter, a to z, as the character `!` to `:` in its place.
 * No plugin's (`kp.`), none of the panel's and none that cap_keep.h's calls can name (a letter or `kp.`) begins so, so nothing kept
 * anywhere else, such as a limit a person set for the app, can be read, replaced or forgotten through here, and nothing here through there. In NVS as well, a value being one blob: a power cut leaves the old one or the new one, and one whose bytes went bad
 * reads as not there. */
#include <stddef.h>

#include "esp_err.h"

/* What one app may store, names and values together: a year of dates for a dozen bins is about 2,200 bytes. */
#define CAP_KEEP_APP_QUOTA  4000
/* And how many names: each value takes three entries of 32 bytes of the flash besides its own bytes, which the quota does not see,
 * so 4,000 bytes of one-byte values would be 96 bytes each. With this an app takes at most 8 KB of the store. */
#define CAP_KEEP_APP_NAMES  32

/* `name`'s bytes into `out`, which has *length, and their number. ESP_ERR_NOT_FOUND: there is none, or it cannot be read;
 * ESP_ERR_INVALID_SIZE, and the number, when `out` is NULL or too small; ESP_ERR_INVALID_ARG: no such name can be. */
esp_err_t cap_keep_app_get(const char *app, const char *name, void *out, size_t *length);

/* `length` bytes kept as `name`; NULL: forgotten. The value before it is still there after ESP_ERR_INVALID_SIZE, the app's quota or its number of names is full;
 * ESP_ERR_NO_MEM, the panel's flash is; and ESP_ERR_NOT_FINISHED, this app, or all together, wrote more than the flash stands for long.
 * The bytes that are there already are not written again. */
esp_err_t cap_keep_app_set(const char *app, const char *name, const void *data, size_t length);

/* All of it, when the app is removed. */
esp_err_t cap_keep_app_forget(const char *app);
