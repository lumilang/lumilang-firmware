/* @req PLG-103 @req PLG-124
 *
 * The Python app host lent a stored app's bytes: a Python app shows as its document, anything else is left to
 * another host, and giving the loan back shows the host's own screen again. A network grant leading the bytes is
 * lent and cut from the document; any other shape refuses the app.
 *
 *     python3 plugin/host/harness.py test python-host
 */
#include <stdint.h>
#include <string.h>

#include "cap_python.h"
#include "fakes.h"
#include "hostplug.h"

extern const plug_api_t python_host_api;

static const char APP[] = " {\"lumilang\":1,\"id\":\"tiny\",\"script\":\"lumilang.set(n=1)\\n\","
                          "\"root\":{\"type\":\"label\",\"id\":\"tiny_n\",\"text\":\"{n}\"}}";

static bool has(const char *needle)
{
    const char *d = hp_doc();
    return d && strstr(d, needle);
}

static bool no_state(const char *key, cap_python_value_t *out)
{
    (void) key;
    (void) out;
    return false;
}

static const cap_python_host_t PYTHON = { no_state, NULL, NULL, NULL, NULL, NULL };

int main(void)
{
    hp_boot();
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_ERR_NOT_SUPPORTED,
             "a Python app is refused while this panel has no python heap");
    cap_python_up(&PYTHON);
    static const char MODULE[] = "\0asm\1\0\0\0";
    hp_check(python_host_api.reload((const uint8_t *) MODULE, sizeof MODULE - 1) == ESP_ERR_NOT_SUPPORTED,
             "a module's bytes are left to another host");
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_OK,
             "a Python app is taken into the one heap of a host with no PSRAM");
    fake_heap_spiram_free = SIZE_MAX;
    hp_check(python_host_api.reload((const uint8_t *) APP, strlen(APP)) == ESP_OK,
             "and into PSRAM where there is some");
    hp_open("python-host");
    hp_check(has("\"id\":\"tiny_n\""), "the lent app's document is the host's view");
    uint8_t digest[32];
    hp_check(!fake_python_network(digest), "an app without a grant is lent no network");

    static const char GRANTED[] = "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"},"
                                  "\"lumilang\":1,\"id\":\"tiny\",\"script\":\"x=1\\n\",\"root\":{\"type\":\"label\",\"id\":\"tiny_n\",\"text\":\"n\"}}";
    hp_check(python_host_api.reload((const uint8_t *) GRANTED, strlen(GRANTED)) == ESP_OK, "a network-granted app is taken");
    hp_check(fake_python_network(digest) && digest[0] == 0x00 && digest[1] == 0xff && digest[3] == 0xab && digest[31] == 0x42,
             "its grant is lent, the script's sha256 as plugc wrote it");
    hp_open("python-host");
    hp_check(has("{\"lumilang\":1,\"id\":\"tiny\"") && !has("hardware"), "and the document is shown without it");
    static const char *const MALFORMED[] = {
        "{\"hardware\":{\"i2c\":{\"bus\":0}},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":true},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00FF10AB00000000000000000000000000000000000000000000000000000042\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff\"},\"script\":\"x\"}",
        "{\"hardware\":{\"network\":\"00ff10ab00000000000000000000000000000000000000000000000000000042\"}},\"script\":\"x\"}",
    };
    for (size_t index = 0; index < sizeof MALFORMED / sizeof MALFORMED[0]; index++)
        hp_check(python_host_api.reload((const uint8_t *) MALFORMED[index], strlen(MALFORMED[index])) == ESP_ERR_INVALID_ARG,
                 "a grant of another shape refuses the app (%u)", (unsigned) index);
    hp_check(fake_python_network(digest), "and the app before keeps its grant");

    python_host_api.reload(NULL, 0);
    hp_check(!fake_python_network(digest), "giving the app back takes the grant back");
    hp_open("python-host");
    hp_check(has("python_host_none"), "the loan given back, the host shows its own screen");
    return hp_done("python-host");
}
