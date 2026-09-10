/* @req PLG-25
 * @req BIZ-4
 *
 * The `keep` capability's contract, held up to the light.
 *
 * There are two implementations of this capability and they have to agree:
 * cap_keep.c, which is NVS on the device, and fake_cap_keep.c, which is a
 * table in memory on a developer's machine. A plugin is written against the
 * second and shipped against the first, so every rule below is one both must
 * follow or the harness is green about a plugin that will not work.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_keep test_cap_keep.c \
 *        ../host/fakes/fake_cap_keep.c -I../caps/cap_keep/include \
 *        -I../host/shim -I../host/fakes
 *
 * What this proves: that a secret does not come back out of the ordinary
 * read, that an ordinary write cannot turn one into a readable value, that
 * the quota refuses rather than truncates, and that erase takes both forms of
 * a key. Those are the four statements the capability makes; the rest of it
 * is a namespace and a spelling.
 *
 * What this cannot prove, and only the device can: that NVS commits before a
 * reset, that a partition with the panel's own keys in it has room for a
 * plugin's, and that the namespace prefix keeps `wifi` out of reach - the
 * fake has no namespaces to be kept out of.
 */
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "fakes.h"

#define ME    "test-plugin"
#define OTHER "other-plugin"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void test_ordinary_and_secret(void)
{
    char v[CAP_KEEP_VALUE_MAX + 1];
    bool secret = false;

    /* --- a panel that has never run this plugin --------------------- */
    fake_reset_all();
    ok(cap_keep_get(ME, "ip", v, sizeof(v)) == ESP_ERR_NOT_FOUND,
       "a key never written is NOT_FOUND, not an empty string");
    ok(cap_keep_used(ME) == 0, "nothing kept is nothing used");

    /* --- an ordinary value ----------------------------------------- */
    ok(cap_keep_set(ME, "ip", "10.0.0.7") == ESP_OK, "an ordinary set works");
    ok(cap_keep_get(ME, "ip", v, sizeof(v)) == ESP_OK && !strcmp(v, "10.0.0.7"),
       "and reads back exactly");
    ok(cap_keep_used(ME) > 0, "and is counted against the allowance");

    /* --- a credential ----------------------------------------------- */
    ok(cap_keep_set_secret(ME, "token", "s3cret-pairing") == ESP_OK,
       "a secret set works");
    ok(cap_keep_get(ME, "token", v, sizeof(v)) == ESP_ERR_NOT_ALLOWED,
       "the ordinary read refuses a secret, and says so rather than "
       "pretending the key is absent");
    ok(cap_keep_get_secret(ME, "token", v, sizeof(v)) == ESP_OK
       && !strcmp(v, "s3cret-pairing"),
       "the one call that can produce a credential, does");

    /* The whole point of the marker: nothing can turn a credential into a
     * value the ordinary read will hand out. */
    ok(cap_keep_set(ME, "token", "plain") == ESP_ERR_NOT_ALLOWED,
       "an ordinary write over a secret is refused");
    ok(cap_keep_get_secret(ME, "token", v, sizeof(v)) == ESP_OK
       && !strcmp(v, "s3cret-pairing"),
       "and the refusal left the credential intact");

    /* Promotion is allowed and leaves no readable copy behind. */
    ok(cap_keep_set(ME, "pin", "abc") == ESP_OK, "an ordinary value");
    ok(cap_keep_set_secret(ME, "pin", "abc") == ESP_OK, "promoted to a secret");
    ok(cap_keep_get(ME, "pin", v, sizeof(v)) == ESP_ERR_NOT_ALLOWED,
       "is no longer readable by the ordinary read");

    /* --- the test's own window -------------------------------------- */
    ok(fake_keep_peek(ME, "token", &secret) != NULL && secret,
       "a test can see that the token was stored, and stored as a secret");
}

static void test_namespace_and_erase(void)
{
    char v[CAP_KEEP_VALUE_MAX + 1];

    /* --- one plugin's keep is not another's -------------------------- */
    ok(cap_keep_get(OTHER, "ip", v, sizeof(v)) == ESP_ERR_NOT_FOUND,
       "a different plugin's namespace does not see these keys");

    /* --- erase takes both forms of a key ----------------------------- */
    ok(cap_keep_erase(ME, "token") == ESP_OK, "erase works");
    ok(cap_keep_get_secret(ME, "token", v, sizeof(v)) == ESP_ERR_NOT_FOUND,
       "and the credential is gone");
    ok(cap_keep_erase(ME, "never-set") == ESP_OK,
       "erasing what was not there is ESP_OK: the caller wants it gone, "
       "and it is");
}

static void test_quota_bounded(void)
{
    char v[CAP_KEEP_VALUE_MAX + 1];

    /* --- bounded, and refusing rather than truncating ---------------- */
    fake_reset_all();
    memset(v, 'x', CAP_KEEP_VALUE_MAX + 1);
    v[CAP_KEEP_VALUE_MAX + 1 - 1] = '\0';
    ok(cap_keep_set(ME, "big", v) == ESP_OK,
       "a value at the maximum length is accepted");

    fake_keep_fill(ME, 8);
    size_t before = cap_keep_used(ME);
    ok(cap_keep_set(ME, "over", "0123456789") == ESP_ERR_NO_MEM,
       "a write past the allowance is refused with NO_MEM");
    ok(cap_keep_get(ME, "over", v, sizeof(v)) == ESP_ERR_NOT_FOUND,
       "and wrote nothing - a half-written pairing token is a panel that "
       "believes it is paired and is not");
    ok(cap_keep_used(ME) == before, "and moved the accounting not at all");

    /* Replacing a value with a shorter one is never a quota failure, which
     * is why the check counts what the write will leave behind rather than
     * what is there now. */
    fake_reset_all();
    memset(v, 'y', 200);
    v[200] = '\0';
    ok(cap_keep_set(ME, "k", v) == ESP_OK, "a long value fits");
    ok(cap_keep_set(ME, "k", "short") == ESP_OK,
       "and replacing it with a short one is not refused");
}

static void test_quota_boundary(void)
{
    /* Pinned to the same two numbers test_cap_keep_real.c checks against
     * real_cap_keep.c: a write landing exactly on CAP_KEEP_QUOTA is
     * accepted, the next byte is not. If this file's arithmetic and the
     * real tier's ever drift apart, one binary's assertions flip and the
     * other's do not. */
    char v[CAP_KEEP_VALUE_MAX + 1];
    size_t vlen_a = CAP_KEEP_VALUE_MAX;                         /* 256 */
    size_t cost_a = strlen("a") + vlen_a + 1;                   /* 258 */
    size_t vlen_b = CAP_KEEP_QUOTA - cost_a - strlen("b") - 1;  /* 252 */

    fake_reset_all();
    memset(v, 'x', vlen_a);
    v[vlen_a] = '\0';
    ok(cap_keep_set(ME, "a", v) == ESP_OK,
       "the first entry, at the value maximum, is accepted");

    memset(v, 'y', vlen_b);
    v[vlen_b] = '\0';
    ok(cap_keep_set(ME, "b", v) == ESP_OK,
       "the second lands usage exactly on CAP_KEEP_QUOTA and is still "
       "accepted");
    ok(cap_keep_used(ME) == CAP_KEEP_QUOTA,
       "cap_keep_used() agrees the plugin is exactly full");

    ok(cap_keep_set(ME, "c", "") == ESP_ERR_NO_MEM,
       "one more entry, however small, is refused - there is exactly "
       "zero room left");
}

static void test_bad_keys(void)
{
    ok(cap_keep_set(ME, "", "x") == ESP_ERR_INVALID_ARG, "an empty key is refused");
    ok(cap_keep_set(ME, "!sneaky", "x") == ESP_ERR_INVALID_ARG,
       "a key beginning with the secret marker is refused, so a plugin "
       "cannot spell its way into the other half of the key space");
    ok(cap_keep_set(ME, "far-too-long-a-key", "x") == ESP_ERR_INVALID_ARG,
       "a key past CAP_KEEP_KEY_MAX is refused rather than truncated into "
       "somebody else's");
}

int main(void)
{
    test_ordinary_and_secret();
    test_namespace_and_erase();
    test_quota_bounded();
    test_quota_boundary();
    test_bad_keys();

    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "ok", checks, fails);
    return fails ? 1 : 0;
}
