/* @req PLG-103
 *
 * The Python app host lent a stored app's bytes: a Python app shows as its document, anything else is left to
 * another host, and giving the loan back shows the host's own screen again.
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
                          "\"root\":{\"type\":\"label\",\"id\":\"tiny_n\",\"text\":{\"$\":\"n\"}}}";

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

static const cap_python_host_t PYTHON = { no_state, NULL, NULL, NULL, NULL };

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
    python_host_api.reload(NULL, 0);
    hp_open("python-host");
    hp_check(has("python_host_none"), "the loan given back, the host shows its own screen");
    return hp_done("python-host");
}
