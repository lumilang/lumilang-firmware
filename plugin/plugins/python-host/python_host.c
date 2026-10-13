/*
 * The Python app host: a stored Python app (PLG-103) is a LumiLang document whose top-level `script` the python
 * capability runs. Lent one by the runtime's store (plug.h), this shows that document as its own view; the
 * renderer starts the script when it goes up and stops it when it goes. No app is named here, and no binding
 * is added: the script reaches only what cap_python's `lumilang` module gives every script. Experimental.
 */
/* @req PLG-103 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cap_python.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "plug.h"

static const char *TAG = "python.host";

#define PYTHON_HOST_DOC_MAX (CAP_PYTHON_SOURCE_MAX * 4u)   /* the script and the scene it draws */

static char *s_doc;   /* the lent app's document, NUL-terminated; NULL while none is lent */

static const char NONE_VIEW[] =
    "{\"lumilang\":1,\"id\":\"python_host\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
    "\"padding\":\"2mm\",\"justify\":\"center\",\"align\":\"center\",\"children\":["
    "{\"type\":\"label\",\"id\":\"python_host_none\",\"text\":\"No Python app is open\"}]}}";

/* A Python app is a JSON object with a top-level "script"; anything else is some other host's. */
static bool is_python_app(const uint8_t *bytes, size_t len)
{
    size_t at = 0;
    while (at < len && (bytes[at] == ' ' || bytes[at] == '\n' || bytes[at] == '\r' || bytes[at] == '\t')) at++;
    static const char key[] = "\"script\"";
    if (at == len || bytes[at] != '{') return false;
    for (size_t probe = at; probe + sizeof key - 1 <= len; probe++)
        if (!memcmp(bytes + probe, key, sizeof key - 1)) return true;
    return false;
}

/* plug.h's reload(): NULL gives the lent document back; bytes are copied, so the caller keeps its own. */
static esp_err_t reload(const uint8_t *bytes, size_t len)
{
    if (bytes == NULL) {
        heap_caps_free(s_doc);
        s_doc = NULL;
        return ESP_OK;
    }
    if (!is_python_app(bytes, len)) return ESP_ERR_NOT_SUPPORTED;
    if (!cap_python_ready()) {
        ESP_LOGW(TAG, "a Python app was offered, and this panel has no python heap: not opened");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (len > PYTHON_HOST_DOC_MAX) {
        ESP_LOGW(TAG, "a Python app of %u bytes is refused: %u is the bound", (unsigned) len,
                 (unsigned) PYTHON_HOST_DOC_MAX);
        return ESP_ERR_INVALID_SIZE;
    }
    /* PSRAM where the part is (the python heap needs it on a board); a host's one heap where none is. */
    uint32_t caps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT : MALLOC_CAP_8BIT;
    char *copy = heap_caps_malloc(len + 1, caps);
    if (copy == NULL) {
        ESP_LOGW(TAG, "no %u bytes for a Python app's document: not opened", (unsigned) len + 1);
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, bytes, len);
    copy[len] = '\0';
    heap_caps_free(s_doc);
    s_doc = copy;
    return ESP_OK;
}

static esp_err_t init(void)
{
    return ESP_OK;
}

static const char *view(void)
{
    return s_doc ? s_doc : NONE_VIEW;
}

/* The script heard the verb from the renderer already (lumilang.on); the host has nothing to add. */
static void event(const char *verb)
{
    (void) verb;
}

const plug_api_t python_host_api = {
    .init   = init,
    .view   = view,
    .event  = event,
    .reload = reload,
};
