/* @req PROV-1. The broker from the panel's own setup page. */
#include <stdio.h>
#include <string.h>

#include "cap_keep.h"
#include "cap_mqtt.h"
#include "hex_text.h"
#include "mqtt_link_address.h"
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

/* The server kept goes, and all kept for it. The address first: a cut erase leaves no server kept. */
bool mqtt_link_login_erase(void)
{
    static const char *const keys[] = {MQTT_LINK_KEEP_URI, MQTT_LINK_KEEP_OWN, MQTT_LINK_KEEP_ID, MQTT_LINK_KEEP_PASS, MQTT_LINK_KEEP_CN,
                                       MQTT_LINK_KEEP_CLAIM, MQTT_LINK_KEEP_SERVER, MQTT_LINK_KEEP_PAIRING};
    bool erased = true;
    for (size_t index = 0; index < sizeof keys / sizeof keys[0]; index++) {
        erased = mqtt_link_erased(keys[index]) && erased;
    }
    return erased;
}

/* All of the earlier server goes first and the new address comes last: cut in between, no server is kept, and none has
 * another's rights. `own`: a person's own MQTT server. @req SEC-72 */
static __attribute__((cold, noinline)) bool login_keep(const char *address, const char *login, const char *password, const char *claim, bool own)
{
    return mqtt_link_login_erase() &&
           (!claim || !claim[0] || cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_CLAIM, claim) == ESP_OK) &&
           (!own || cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_OWN, address) == ESP_OK) &&
           cap_keep_set_secret(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_PASS, password) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_ID, login) == ESP_OK &&
           cap_keep_set(MQTT_LINK_KEEP_NS, MQTT_LINK_KEEP_URI, address) == ESP_OK;
}

__attribute__((cold, noinline)) bool cap_mqtt_own_keep(const char *address, const char *user, const char *password)
{
    return strlen(address) < MQTT_LINK_URI_MAX && strlen(user) < MQTT_LINK_ID_MAX && strlen(password) < MQTT_LINK_PASS_MAX &&
           login_keep(address, user, password, NULL, true);
}

_Static_assert(CAP_MQTT_ADDRESS_MAX == MQTT_LINK_URI_MAX, "a consumer's buffer holds any address kept");
bool cap_mqtt_own_address(const char *typed, char address[CAP_MQTT_ADDRESS_MAX])
{
    return address_own(typed, address);
}

/* The server line `scheme://login:password@address#claim` into keep, login and password escaped as in any URI. Only the `#`,
 * a claim after it or not, makes it Home Assistant's install link; any other line is a person's own server, its address
 * read as one typed on the panel. False when a part is missing or does not fit. @req SEC-72 */
__attribute__((cold, noinline)) bool cap_mqtt_server_line_keep(char *server)
{
    bool known = !strncmp(server, "mqtt", 4) || !strncmp(server, "ws", 2);
    char *login = strstr(server, "://"), *address = login ? strrchr(login, '@') : NULL;
    char uri[MQTT_LINK_URI_MAX];
    if (!address) {   /* an address alone: no login */
        return address_own(server, uri) && cap_mqtt_own_keep(uri, "", "");
    }
    login += 3;
    *address++ = '\0';
    char *claim = cut(address, '#'), *password = cut(login, ':');
    if (!known || !part_fits(login, MQTT_LINK_ID_MAX) || !login[0] || !part_fits(password, MQTT_LINK_PASS_MAX) ||
        !part_fits(claim, MQTT_LINK_CLAIM_MAX) ||
        snprintf(uri, sizeof uri, "%.*s%s", (int) (login - server), server, address) >= (int) sizeof uri) {
        return false;
    }
    password = password ? password : "";
    char own[MQTT_LINK_URI_MAX];
    return claim ? login_keep(uri, login, password, claim, false) : address_own(uri, own) && cap_mqtt_own_keep(own, login, password);
}
