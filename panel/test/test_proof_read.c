/* @req HW-39
 * @req DEV-21
 * proof_read(): what dn/setup/proof takes and what it refuses, saying why; built by plugin/test/host_tests.sh. */
#include <stdio.h>
#include <string.h>

#include "proof_read.h"

static int passed, failed;

static void expect(const char *json, const char *want_why, const char *want_digits)
{
    bfp_proof_t proof;
    const char *why = proof_read(json, &proof);
    int ok = want_why ? why && !strcmp(why, want_why) : !why && !strcmp(proof.digits, want_digits);
    ok ? passed++ : failed++;
    if (!ok) {
        printf("FAIL %.60s: got %s, digits \"%s\"\n", json, why ? why : "accepted", proof.digits);
    }
}

/* {"deep":...,"digits":"47"} with `levels` arrays and objects open at the deepest point, the root counted. */
static void nested(int levels, const char *want_why)
{
    char json[128] = "{\"deep\":";
    for (int level = 1; level < levels; level++) {
        strcat(json, "[");
    }
    strcat(json, "1");
    for (int level = 1; level < levels; level++) {
        strcat(json, "]");
    }
    strcat(json, ",\"digits\":\"47\"}");
    expect(json, want_why, "47");
}

int main(void)
{
    char url[256];
    expect("{\"url\":\"https://fleet.example.org/s/3kQ9xT2mZpQ\",\"digits\":\"47\",\"colours\":\"RGB\"}", NULL, "47");
    expect(" {\"digits\":\"07\"}\n", NULL, "07");
    expect("{\"d\\u0069gits\":\"12\"}", NULL, "12");
    expect("{\"digits\":\"12\",\"digits\":\"x\"}", NULL, "12");
    nested(16, NULL);
    nested(17, "not JSON, or nested too deep");
    expect("{\"digits\":\"47\"", "not JSON, or nested too deep", NULL);
    expect("{\"digits\":\"47\"}x", "not JSON, or nested too deep", NULL);
    expect("[{\"digits\":\"47\"}]", "not a JSON object", NULL);
    expect("\"{\\\"digits\\\":\\\"47\\\"}\"", "not a JSON object", NULL);
    expect("{\"url\":\"https://a\"}", "digits are missing", NULL);
    expect("{\"digits\":47}", "url, digits and colours are strings", NULL);
    expect("{\"digits\":\"4\\u00007\"}", "digits must be two digits", NULL);
    expect("{\"digits\":\"478\"}", "a field is too long", NULL);
    snprintf(url, sizeof url, "{\"digits\":\"47\",\"url\":\"https://%0156d\"}", 0);
    expect(url, "a field is too long", NULL);
    snprintf(url, sizeof url, "{\"digits\":\"47\",\"url\":\"https://%0152d\"}", 0);
    expect(url, NULL, "47");
    expect("{\"digits\":\"47\",\"colours\":\"rgr\"}", "colours must order r, g and b once each", NULL);
    printf("test_proof_read: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
