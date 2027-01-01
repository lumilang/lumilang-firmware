/* @req SEC-2 @req PROV-1. Any body at the setup page: what is stored is a name of 1 to 32 bytes and a password of at
 * most 64, or nothing; a kept broker fits what mqtt-link holds and has a login, unless it is
 * a person's own server, which may have none. */
#define main wifi_portal_test_main
#include "test_wifi_portal.c"
#undef main

#include <stdlib.h>

#include "mqtt_link_keep.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)   // namecheck: ok libFuzzer's name
{
    static bool up;
    if (!up) {
        up = true;
        if (!freopen("/dev/null", "w", stdout)) abort();
        portal_up();
    }
    fake_nvs_reset();
    nvs_flash_init();
    char *body = strndup((const char *) data, size);
    fake_httpd_request("/save", HTTP_POST, body);
    free(body);
    char name[128] = "", password[128] = "";
    if (stored("ssid", name, sizeof name)
        && (!name[0] || strlen(name) > 32 || !stored("pass", password, sizeof password) || strlen(password) > 64)) {
        abort();
    }
    const char *uri = fake_keep_peek("mqtt-link", "uri", NULL), *login = fake_keep_peek("mqtt-link", "id", NULL);
    if (uri && (strlen(uri) >= MQTT_LINK_URI_MAX || !login || (!login[0] && !fake_keep_peek("mqtt-link", "own", NULL)) || strlen(login) >= MQTT_LINK_ID_MAX)) {
        abort();
    }
    fake_keep_reset();
    return 0;
}
