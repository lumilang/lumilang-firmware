/* @req PLG-108 @req OTA-2
 *
 * plug_verify.c against signatures mkstore.py made: a tampered row, unsigned row, wrong key and tampered bytes
 * each get a named refusal. The fixture (keys, signatures, row) comes from test_plug_verify.py, which runs
 * this file on the host and, with --qemu, on QEMU esp32s3 as app_main.
 */
#include <stdio.h>
#include <string.h>

#include "fixture.h"
#include "plug_verify.h"

static int g_checks = 0;
static int g_failures = 0;

static void check(int condition, const char *expression, int line)
{
    g_checks++;
    if (!condition) {
        g_failures++;
        fprintf(stderr, "FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(condition) check((condition) ? 1 : 0, #condition, __LINE__)

static plug_verify_row_t good_row(void)
{
    plug_verify_row_t row = {
        .id = ROW_ID, .kind = ROW_KIND, .version = ROW_VERSION, .sha256_hex = ROW_SHA256,
        .byte_count = sizeof PAYLOAD, .targets = ROW_TARGETS, .target_count = sizeof ROW_TARGETS / sizeof ROW_TARGETS[0],
        .requires = ROW_REQUIRES, .require_count = sizeof ROW_REQUIRES / sizeof ROW_REQUIRES[0],
    };
    return row;
}

static plug_verify_result_t verify_release(const plug_verify_row_t *row, const char *signature)
{
    return plug_verify_row(row, signature, RELEASE_KEY, sizeof RELEASE_KEY);
}

static plug_verify_result_t stream_payload(const plug_verify_row_t *row, const uint8_t *data, size_t length)
{
    plug_verify_bytes_t bytes;
    plug_verify_bytes_begin(&bytes);
    plug_verify_bytes_add(&bytes, data, length / 2);
    plug_verify_bytes_add(&bytes, data + length / 2, length - length / 2);
    return plug_verify_bytes_end(&bytes, row);
}

static void test_the_matching_key_accepts(void)
{
    plug_verify_row_t row = good_row();
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_OK);
    CHECK(plug_verify_row(&row, SIGNATURE_DEV, DEV_KEY, sizeof DEV_KEY) == PLUG_VERIFY_OK);
}

static void test_every_signed_field_is_covered(void)
{
    const char *const other_targets[] = {"esp32s3", "other"};
    const char *const added_targets[] = {"esp32s3", "esp32c3", "other"};
    const char *const other_requires[] = {"display ^1", "other"};
    plug_verify_row_t row = good_row();
    row.id = "other";
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.kind = "wasm2";
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.version = "9.9.9";
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.byte_count += 1;
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.sha256_hex = ROW_SHA256_OTHER;
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.targets = other_targets;
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.targets = added_targets;
    row.target_count = sizeof added_targets / sizeof added_targets[0];
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.requires = other_requires;
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
    row = good_row();
    row.require_count -= 1;
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_SIGNATURE);
}

static void test_a_wrong_key_class_is_refused(void)
{
    plug_verify_row_t row = good_row();
    CHECK(verify_release(&row, SIGNATURE_DEV) == PLUG_VERIFY_BAD_SIGNATURE);
    CHECK(plug_verify_row(&row, SIGNATURE_RELEASE, DEV_KEY, sizeof DEV_KEY) == PLUG_VERIFY_BAD_SIGNATURE);
}

static void test_a_damaged_or_missing_signature_is_refused(void)
{
    plug_verify_row_t row = good_row();
    CHECK(verify_release(&row, SIGNATURE_RELEASE_FLIPPED) == PLUG_VERIFY_BAD_SIGNATURE);
    CHECK(verify_release(&row, SIGNATURE_RELEASE_SHORT) == PLUG_VERIFY_BAD_ROW);
    CHECK(verify_release(&row, SIGNATURE_RELEASE_UPPERCASE) == PLUG_VERIFY_BAD_ROW);
    CHECK(verify_release(&row, NULL) == PLUG_VERIFY_UNSIGNED);
    CHECK(plug_verify_row(&row, SIGNATURE_RELEASE, NULL, 0) == PLUG_VERIFY_NO_KEY);
    row.kind = "script";
    CHECK(verify_release(&row, NULL) == PLUG_VERIFY_UNSIGNED);
}

static void test_a_python_row_needs_no_signature(void)
{
    plug_verify_row_t row = good_row();
    row.kind = "python";
    CHECK(verify_release(&row, NULL) == PLUG_VERIFY_OK);
    CHECK(plug_verify_row(&row, NULL, NULL, 0) == PLUG_VERIFY_OK);
}

static void test_a_field_with_a_newline_cannot_forge_a_line(void)
{
    plug_verify_row_t row = good_row();
    row.version = "1\nbytes=1";
    CHECK(verify_release(&row, SIGNATURE_RELEASE) == PLUG_VERIFY_BAD_ROW);
}

static void test_fetched_bytes_must_match_the_row(void)
{
    uint8_t changed[sizeof PAYLOAD];
    uint8_t longer[sizeof PAYLOAD + 1];
    plug_verify_row_t row = good_row();
    CHECK(stream_payload(&row, PAYLOAD, sizeof PAYLOAD) == PLUG_VERIFY_OK);
    memcpy(changed, PAYLOAD, sizeof PAYLOAD);
    changed[3] ^= 1;
    CHECK(stream_payload(&row, changed, sizeof changed) == PLUG_VERIFY_BYTES_MISMATCH);
    memcpy(longer, PAYLOAD, sizeof PAYLOAD);
    longer[sizeof PAYLOAD] = 0;
    CHECK(stream_payload(&row, longer, sizeof longer) == PLUG_VERIFY_BYTES_MISMATCH);
    row.byte_count += 1;
    CHECK(stream_payload(&row, PAYLOAD, sizeof PAYLOAD) == PLUG_VERIFY_BYTES_MISMATCH);
    row = good_row();
    row.sha256_hex = NULL;
    CHECK(stream_payload(&row, PAYLOAD, sizeof PAYLOAD) == PLUG_VERIFY_BYTES_MISMATCH);
    row = good_row();
    row.sha256_hex = ROW_SHA256_UPPERCASE;
    CHECK(stream_payload(&row, PAYLOAD, sizeof PAYLOAD) == PLUG_VERIFY_BYTES_MISMATCH);
}

static void test_an_image_without_a_key_has_none(void)
{
    size_t length = 99;
    CHECK(plug_verify_image_key(&length) == NULL && length == 0);
    CHECK(strcmp(plug_verify_result_name(PLUG_VERIFY_NO_KEY), "no key in this image") == 0);
}

/* @req OTA-2 */
static plug_verify_result_t verify_manifest(const char *body, const uint8_t *key, size_t key_length, size_t *signed_length)
{
    return plug_verify_manifest(body, strlen(body), signed_length, key, key_length);
}

static void test_a_manifest_is_trusted_only_as_signed(void)
{
    size_t signed_length = 99;
    CHECK(verify_manifest(MANIFEST_RELEASE, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_OK
          && signed_length == strlen(MANIFEST_BODY));
    CHECK(verify_manifest(MANIFEST_DEV, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_BAD_SIGNATURE
          && signed_length == 0);
    CHECK(verify_manifest(MANIFEST_CHANGED, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_BAD_SIGNATURE);
    CHECK(verify_manifest(MANIFEST_UNSIGNED, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_UNSIGNED);
    CHECK(verify_manifest(MANIFEST_TRAILING, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_UNSIGNED);
    CHECK(verify_manifest(MANIFEST_RELABELLED, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_UNSIGNED);
    CHECK(verify_manifest(MANIFEST_JOINED, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_UNSIGNED);
    CHECK(verify_manifest(MANIFEST_UPPERCASE, RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_BAD_ROW);
    CHECK(verify_manifest("", RELEASE_KEY, sizeof RELEASE_KEY, &signed_length) == PLUG_VERIFY_UNSIGNED);
    CHECK(verify_manifest(MANIFEST_RELEASE, NULL, 0, &signed_length) == PLUG_VERIFY_NO_KEY);
    CHECK(verify_manifest(MANIFEST_DEV, DEV_KEY, sizeof DEV_KEY, &signed_length) == PLUG_VERIFY_OK);
}

static int run_checks(void)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        fprintf(stderr, "psa_crypto_init failed\n");
        return 2;
    }
    test_the_matching_key_accepts();
    test_every_signed_field_is_covered();
    test_a_wrong_key_class_is_refused();
    test_a_damaged_or_missing_signature_is_refused();
    test_a_python_row_needs_no_signature();
    test_a_field_with_a_newline_cannot_forge_a_line();
    test_fetched_bytes_must_match_the_row();
    test_an_image_without_a_key_has_none();
    test_a_manifest_is_trusted_only_as_signed();
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

#ifdef ESP_PLATFORM
void app_main(void)
{
    int exit_code = run_checks();
    printf("@@VERIFY exit %d\n", exit_code);
}
#else
int main(void)
{
    return run_checks();
}
#endif
