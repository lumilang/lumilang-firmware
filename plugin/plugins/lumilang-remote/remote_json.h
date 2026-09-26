#pragma once
/* Just enough JSON for lumilang-remote's state: top-level object members, never
 * a parse tree. @req PLG-94 */
#include <stdbool.h>
#include <stddef.h>

/* `base` with `patch`'s members over it: a patch key replaces the value, a
 * `null` removes the key. NULL base is `{}`. Malloc'd, or NULL when either is
 * not one well-formed object. */
char *rj_merge(const char *base, const char *patch);

/* A top-level string member, copied raw into `out`; false when absent. */
bool rj_string(const char *obj, const char *key, char *out, size_t n);
