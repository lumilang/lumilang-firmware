/* @req PLG-25
 * @req PLG-56
 *
 * real_cap_keep.c's own contract, held up to the light - the two properties
 * test_cap_keep.c cannot check because it links the fake:
 *
 *   - a key is a filesystem path component here, not an NVS name, so one
 *     spelled as a parent-directory escape has to be refused rather than
 *     written outside the plugin's namespace directory;
 *   - the quota is counted by the same arithmetic cap_keep.c (NVS) and
 *     fake_cap_keep.c (the double) use - strlen(key) + a byte for the secret
 *     marker + strlen(value) + 1 - not a nearby one that drifts from it by a
 *     byte or two near the boundary.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_keep_real test_cap_keep_real.c \
 *        ../host/real/real_cap_keep.c -I../caps/cap_keep/include \
 *        -I../host/shim
 *
 * Runs against a fresh mkdtemp(3) sandbox - real_cap_keep.c's own default
 * when $CAP_KEEP_DIR is unset - so there is nothing to clean up and nothing
 * shared between runs.
 */
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "esp_log.h"

/* real_cap_keep.c logs through ESP_LOGW/ESP_LOGI, which the host esp_log.h
 * shim gates on this global. Not linked from host_shim.c - defined directly,
 * the same way test_ssdp_wire.c and test_ssdp_send_fail.c already do for the
 * identical reason (neither links the whole shim just for this one symbol). */
esp_log_level_t host_log_level = ESP_LOG_WARN;

#define ME "test-plugin"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

int main(void)
{
    char v[CAP_KEEP_VALUE_MAX + 1];

    /* --- a key that is a path, not an identifier --------------------- */
    ok(cap_keep_set(ME, "../../etc/passwd", "x") == ESP_ERR_INVALID_ARG,
       "a key spelled as a parent-directory escape is refused");
    ok(cap_keep_set(ME, "a/../../b", "x") == ESP_ERR_INVALID_ARG,
       "so is one with the escape in the middle");
    ok(cap_keep_set(ME, "..", "x") == ESP_ERR_INVALID_ARG,
       "and the bare spelling");
    ok(cap_keep_set(ME, "/etc/passwd", "x") == ESP_ERR_INVALID_ARG,
       "a key holding a `/` at all is refused - it is a path component here, "
       "not an NVS name that merely looks odd");
    ok(cap_keep_set_secret(ME, "../x", "x") == ESP_ERR_INVALID_ARG,
       "the secret write refuses the same key");
    ok(cap_keep_get(ME, "../../etc/passwd", v, sizeof(v)) == ESP_ERR_INVALID_ARG,
       "and so does the read - nothing ever resolves the escape to look");

    /* --- the quota, right up to its boundary ------------------------- */
    /* Two entries land this plugin's usage on exactly CAP_KEEP_QUOTA: "a"
     * at the value maximum, "b" at whatever is left. If either the
     * per-write check or the walk that re-derives cap_keep_used() drifts
     * from cap_keep.c's arithmetic by even one byte, one of the next four
     * assertions flips. */
    {
        const char *plugin = "quota-real";
        size_t vlen_a = CAP_KEEP_VALUE_MAX;                 /* 256 */
        size_t cost_a = strlen("a") + vlen_a + 1;           /* 258 */
        size_t vlen_b = CAP_KEEP_QUOTA - cost_a - strlen("b") - 1; /* 252 */

        memset(v, 'x', vlen_a);
        v[vlen_a] = '\0';
        ok(cap_keep_set(plugin, "a", v) == ESP_OK,
           "the first entry, at the value maximum, is accepted");

        memset(v, 'y', vlen_b);
        v[vlen_b] = '\0';
        ok(cap_keep_set(plugin, "b", v) == ESP_OK,
           "the second lands usage exactly on CAP_KEEP_QUOTA and is still "
           "accepted - the boundary itself is not a refusal");
        ok(cap_keep_used(plugin) == CAP_KEEP_QUOTA,
           "cap_keep_used() agrees the plugin is exactly full, not off by "
           "the byte a stripped secret marker or a missing terminator would "
           "cost");

        ok(cap_keep_set(plugin, "c", "") == ESP_ERR_NO_MEM,
           "one more entry - two bytes: a one-character key and its "
           "terminator - is refused, because there is exactly zero room left");
        ok(cap_keep_get(plugin, "c", v, sizeof(v)) == ESP_ERR_NOT_FOUND,
           "and nothing was written for it");

        /* A read whose buffer fits the value with exactly one byte to
         * spare - room for the terminator and nothing past it - has to
         * succeed: fread() never touches the stream when a value's length
         * lands exactly on n-1, so a check keyed off feof() alone cannot
         * tell that case apart from a genuine overflow. */
        char exact[CAP_KEEP_VALUE_MAX + 1];
        ok(cap_keep_get(plugin, "a", exact, vlen_a + 1) == ESP_OK
           && strlen(exact) == vlen_a,
           "a buffer with exactly one byte of headroom past the value "
           "reads it back whole, not INVALID_SIZE");
    }

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
