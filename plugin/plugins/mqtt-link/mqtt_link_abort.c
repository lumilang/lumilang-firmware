/* @req PROV-2. Ends a guest's dial from outside: IDF's WebSocket upgrade waits anew for every byte, so a server that sends
 * one at a time would hold the client, its stack and its heap for most of an hour. IDF names no socket before TCP and TLS
 * are through, so the caller asks again until the dial is over. */
#include <sys/socket.h>

#include "esp_transport.h"
#include "mqtt_link_guest.h"

void guest_socket_cut(esp_mqtt_client_handle_t client, bool secure)
{
    esp_transport_handle_t transport = esp_mqtt_client_get_transport(client, secure ? "wss" : "ws");
    int socket_id = transport ? esp_transport_get_socket(transport) : -1;
    if (socket_id >= 0) {
        shutdown(socket_id, SHUT_RDWR);
    }
}

bool guest_dial_cut(esp_mqtt_client_handle_t client, bool secure)
{
    if (esp_mqtt_client_get_state(client) != MQTT_CLIENT_STATE_CONNECTING) {
        return false;
    }
    guest_socket_cut(client, secure);
    return true;
}
