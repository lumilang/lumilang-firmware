/* @req PROV-1. The broker from the panel's own setup page. */
#include <string.h>

#include "cap_keep.h"
#include "cap_mqtt.h"
#include "hex_text.h"
#include "mqtt_link_keep.h"

/* `text` cut at its first `mark`: what follows it, or NULL. */
static char *cut(char *text, char mark)
{
    char *found = strchr(text, mark);
    if (found) {
        *found++ = '\0';
    }
    return found;
}

/* One part of the server line, decoded in place, NULL when absent; false when it does not fit what this plugin holds. */
static bool part_fits(char *part, size_t room)
{
    return !part || (percent_decode(part) && strlen(part) < room);
}

bool mqtt_link_erased(const char *key)
{
    esp_err_t done = cap_keep_erase(MQTT_LINK_KEEP_NS, key);
    return done == ESP_OK || done == ESP_ERR_NOT_FOUND;
}

/* A broker from this line is no LAN server a seek may move (PROV-2). */
static bool login_keep(const char *login, const char *password, const char *claim)
{
    return mqtt_link_erased(MQTT_LINK_KEEP_SERVER) && mqtt_link_erased(MQTT_LINK_KEEP_PAIRING) && mqtt_link_erased(MQTT_LINK_KEEP_CN) &&
           (!claim || cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_CLAIM, claim) == ESP_OK) &&
           cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PASS, password) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_ID, login) == ESP_OK;
}

/* The server line `scheme://login:password@address#claim` into keep, login and password escaped
 * as in any URI; the address is written last because it marks the broker kept. False when a part is missing or does not fit. */
bool cap_mqtt_server_line_keep(char *server)
{
    bool known = !strncmp(server, "mqtt", 4) || !strncmp(server, "ws", 2);
    char *login = strstr(server, "://"), *address = login ? strrchr(login, '@') : NULL;
    if (!known || !address) {
        return false;
    }
    login += 3;
    *address++ = '\0';
    char *claim = cut(address, '#'), *password = cut(login, ':');
    if (!part_fits(login, MQTT_LINK_ID_MAX) || !login[0] || !part_fits(password, MQTT_LINK_PASS_MAX) ||
        !part_fits(claim, MQTT_LINK_CLAIM_MAX) || (size_t) (login - server) + strlen(address) >= MQTT_LINK_URI_MAX) {
        return false;
    }
    if (!login_keep(login, password ? password : "", claim)) {
        return false;
    }
    memmove(login, address, strlen(address) + 1);
    return cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, server) == ESP_OK;
}
