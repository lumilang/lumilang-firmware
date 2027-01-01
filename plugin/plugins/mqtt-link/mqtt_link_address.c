/* A server's address as text: host, port and scheme, for the join (mqtt_link_join.c) and the setup page's line
 * (mqtt_link_server_line.c). Its own file, so each is tested without the other. Pure. @req PROV-2 @req UI-216 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "mqtt_link_address.h"

/* @req PROV-2 */
bool address_printable(const char *text, const char *refused)
{
    for (; *text; text++) {
        if (*text <= ' ' || *text > '~' || strchr(refused, *text)) {
            return false;
        }
    }
    return true;
}

bool address_plain(const char *text, size_t room)
{
    size_t length = text ? strlen(text) : 0;
    return length && length < room && address_printable(text, "\"\\/@#?+");
}

__attribute__((cold, noinline)) bool address_uri(char uri[MQTT_LINK_URI_MAX], const char *scheme, const char *host, unsigned long port, const char *path)
{
    if (!address_plain(host, MQTT_LINK_URI_MAX) || !port || port > 65535) {
        return false;
    }
    int written = snprintf(uri, MQTT_LINK_URI_MAX, "%s://%s:%lu%s", scheme, host, port, path);
    return written > 0 && written < MQTT_LINK_URI_MAX;
}

__attribute__((cold, noinline)) const char *address_take(const char *text, char host[MQTT_LINK_URI_MAX], unsigned long *port)
{
    size_t length = strcspn(text, ":/");
    if (!length || length >= MQTT_LINK_URI_MAX) {
        return NULL;
    }
    memcpy(host, text, length);
    host[length] = '\0';
    text += length;
    if (*text != ':') {
        return text;
    }
    char *end;
    *port = strtoul(text + 1, &end, 10);
    return text[1] >= '0' && text[1] <= '9' ? end : NULL;
}

__attribute__((cold, noinline)) bool address_own(const char *typed, char uri[MQTT_LINK_URI_MAX])
{
    bool tls = !strncasecmp(typed, "mqtts://", 8);
    typed += tls ? 8 : !strncasecmp(typed, "mqtt://", 7) ? 7 : 0;
    char host[MQTT_LINK_URI_MAX];
    unsigned long port = tls ? 8883 : 1883;
    const char *rest = address_take(typed, host, &port);
    return rest && (!*rest || !strcmp(rest, "/")) && address_uri(uri, tls || port == 8883 ? "mqtts" : "mqtt", host, port, "");
}
