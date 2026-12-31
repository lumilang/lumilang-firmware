/* @req PLG-21 @req PROV-2
 * esp-mqtt's client over a real socket, for the live panel (plugin/host/live_panel.py): MQTT 3.1.1 over plain
 * TCP, a WebSocket or one inside TLS (real_tls.c), one host task per client, so a handler runs while no other task does.
 * @mirrors espressif/mqtt v1.1.0 mqtt_client.c: events, reconnect after 10 s, a message over the buffer in pieces */
#include "mqtt_client.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "real_tls.h"

static const char *TAG = "mqtt.real";

#define RECONNECT_US 10000000LL
#define CONNECT_US   10000000LL
#define PACKET_LIMIT (1 << 20)
#define STEP_TICKS   10

struct esp_mqtt_client {
    esp_event_handler_t handler;
    void *handler_argument;
    char *uri, *username, *client_id, *password, *will_topic, *will_message;
    int will_length, will_qos, will_retain, keepalive_seconds, buffer_size;
    long long reconnect_us;
    bool manual;                    /* the caller ends the wait with esp_mqtt_client_reconnect() */
    volatile bool redial;
    bool keeps_session, gone, accepted;
    int socket_id, waiting;         /* `waiting`: QoS 1 messages without their PUBACK */
    uint16_t next_id;
    int64_t sent_us;
    uint8_t *input;
    size_t input_length;
    char *common_name;
    esp_err_t (*attach)(void *conf);
    real_tls_t *tls;
    bool framed;                    /* a WebSocket: MQTT's bytes come and go in frames */
    uint8_t *frames;                /* what came of a frame not whole yet */
    size_t frames_length;
};

static char *copied(const char *text) { return text ? strdup(text) : NULL; }

esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config)
{
    struct esp_mqtt_client *client = calloc(1, sizeof *client);
    client->socket_id = -1;
    client->uri = copied(config->broker.address.uri);
    client->username = copied(config->credentials.username);
    client->client_id = copied(config->credentials.client_id);
    client->password = copied(config->credentials.authentication.password);
    client->common_name = copied(config->broker.verification.common_name);
    client->attach = config->broker.verification.crt_bundle_attach;
    client->will_topic = copied(config->session.last_will.topic);
    client->will_message = copied(config->session.last_will.msg);
    client->will_length = config->session.last_will.msg_len;
    if (!client->will_length && client->will_message) {
        client->will_length = (int) strlen(client->will_message);
    }
    client->will_qos = config->session.last_will.qos;
    client->will_retain = config->session.last_will.retain;
    client->keepalive_seconds = config->session.keepalive ? config->session.keepalive : 120;
    client->keeps_session = config->session.disable_clean_session;
    client->manual = config->network.disable_auto_reconnect;
    client->reconnect_us = config->network.reconnect_timeout_ms ? config->network.reconnect_timeout_ms * 1000LL : RECONNECT_US;
    client->buffer_size = config->buffer.size ? config->buffer.size : 1024;
    return client;
}

esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event,
                                         esp_event_handler_t handler, void *argument)
{
    (void) event;
    client->handler = handler;
    client->handler_argument = argument;
    return ESP_OK;
}

static void tell(esp_mqtt_client_handle_t client, esp_mqtt_event_t *event)
{
    if (client->handler && !client->gone) {
        event->client = client;
        client->handler(client->handler_argument, "MQTT_EVENTS", event->event_id, event);
    }
}

static bool bytes_send(esp_mqtt_client_handle_t client, const uint8_t *data, size_t length)
{
    while (length) {
        ssize_t sent = client->tls ? real_tls_write(client->tls, data, length) : send(client->socket_id, data, length, MSG_NOSIGNAL);
        if (sent < 0 && (errno == EAGAIN || errno == EINTR)) {
            struct pollfd ready = {.fd = client->socket_id, .events = POLLOUT};
            if (poll(&ready, 1, 5000) == 1) continue;
        }
        if (sent <= 0) return false;
        data += sent;
        length -= (size_t) sent;
    }
    client->sent_us = esp_timer_get_time();
    return true;
}

static ssize_t bytes_receive(esp_mqtt_client_handle_t client, uint8_t *data, size_t room)
{
    return client->tls ? real_tls_read(client->tls, data, room) : recv(client->socket_id, data, room, 0);
}

/* One WebSocket frame, masked as a client's must be (RFC 6455 5.3); the mask hides nothing here, so it is a fixed one. */
static bool frame_send(esp_mqtt_client_handle_t client, uint8_t kind, const uint8_t *data, size_t length)
{
    static const uint8_t MASK[4] = {0x5a, 0xa5, 0x3c, 0xc3};
    uint8_t *frame = malloc(length + 14);
    size_t used = 2;
    frame[0] = (uint8_t) (0x80 | kind);
    if (length < 126) {
        frame[1] = (uint8_t) (0x80 | length);
    } else {
        bool wide = length > 0xFFFF;
        frame[1] = wide ? 0x80 | 127 : 0x80 | 126;
        for (int shift = wide ? 56 : 8; shift >= 0; shift -= 8) frame[used++] = (uint8_t) ((uint64_t) length >> shift);
    }
    memcpy(frame + used, MASK, 4);
    used += 4;
    for (size_t index = 0; index < length; index++) frame[used + index] = data[index] ^ MASK[index % 4];
    bool sent = bytes_send(client, frame, used + length);
    free(frame);
    return sent;
}

static bool send_all(esp_mqtt_client_handle_t client, const uint8_t *data, size_t length)
{
    return client->framed ? frame_send(client, 2, data, length) : bytes_send(client, data, length);
}

static size_t text_put(uint8_t *out, const char *text, size_t length)
{
    out[0] = (uint8_t) (length >> 8);
    out[1] = (uint8_t) length;
    memcpy(out + 2, text, length);
    return length + 2;
}

/* The fixed header, then `length` bytes of `body`. */
static bool packet_send(esp_mqtt_client_handle_t client, uint8_t kind, const uint8_t *body, size_t length)
{
    uint8_t header[5] = {kind};
    size_t used = 1, left = length;
    do {
        header[used] = left % 128;
        left /= 128;
        if (left) header[used] |= 128;
        used++;
    } while (left);
    return client->socket_id >= 0 && send_all(client, header, used) && (!length || send_all(client, body, length));
}

static bool connect_send(esp_mqtt_client_handle_t client)
{
    uint8_t body[4096], flags = client->keeps_session ? 0 : 2;
    size_t used = text_put(body, "MQTT", 4);
    if (client->will_topic && client->will_topic[0]) {
        flags |= (uint8_t) (4 | client->will_qos << 3 | (client->will_retain ? 32 : 0));
    }
    flags |= (client->username ? 128 : 0) | (client->password ? 64 : 0);
    body[used++] = 4;
    body[used++] = flags;
    body[used++] = (uint8_t) (client->keepalive_seconds >> 8);
    body[used++] = (uint8_t) client->keepalive_seconds;
    used += text_put(body + used, client->client_id ? client->client_id : "", client->client_id ? strlen(client->client_id) : 0);
    if (flags & 4) {
        used += text_put(body + used, client->will_topic, strlen(client->will_topic));
        used += text_put(body + used, client->will_message, (size_t) client->will_length);
    }
    if (client->username) used += text_put(body + used, client->username, strlen(client->username));
    if (client->password) used += text_put(body + used, client->password, strlen(client->password));
    return packet_send(client, 0x10, body, used);
}

typedef struct {
    char scheme[8], host[128], path[128];
    int port;
} address_t;

static bool address_read(const char *uri, address_t *address)
{
    *address = (address_t) {.path = "/"};
    int taken = sscanf(uri, "%7[a-z]://%127[^:/]:%d%127s", address->scheme, address->host, &address->port, address->path);
    if (taken == 2) {
        sscanf(uri, "%*[a-z]://%*[^/]%127s", address->path);
    }
    bool web = !strcmp(address->scheme, "ws"), secure = !strcmp(address->scheme, "wss"), plain = !strcmp(address->scheme, "mqtt");
    address->port = address->port ? address->port : web ? 80 : secure ? 443 : plain ? 1883 : 8883;
    return taken >= 2 && (web || secure || plain || !strcmp(address->scheme, "mqtts"));
}

static bool dial(esp_mqtt_client_handle_t client, const address_t *address, int64_t until)
{
    char service[8];
    snprintf(service, sizeof service, "%d", address->port);
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *found = NULL;
    if (getaddrinfo(address->host, service, &hints, &found)) return false;
    client->socket_id = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    int started = connect(client->socket_id, found->ai_addr, found->ai_addrlen);
    freeaddrinfo(found);
    if (started && errno != EINPROGRESS) return false;
    for (; !client->gone && esp_timer_get_time() < until; vTaskDelay(STEP_TICKS)) {
        struct pollfd ready = {.fd = client->socket_id, .events = POLLOUT};
        if (poll(&ready, 1, 0) == 1) {
            int failed = 0;
            socklen_t size = sizeof failed;
            getsockopt(client->socket_id, SOL_SOCKET, SO_ERROR, &failed, &size);
            return !failed;
        }
    }
    return false;
}

/* A failure is told as esp-mqtt does: a transport error with mbedTLS's code, sign dropped. */
static bool tls_start(esp_mqtt_client_handle_t client, const char *host, int64_t until)
{
    client->tls = real_tls_open(client->socket_id, client->common_name ? client->common_name : host, client->attach);
    int step = client->tls ? 0 : -1;
    for (; !step && !client->gone && esp_timer_get_time() < until; vTaskDelay(STEP_TICKS)) {
        step = real_tls_step(client->tls);
    }
    if (step < 0) {
        ESP_LOGW(TAG, "TLS with %s failed: -0x%04x", host, -step);
        esp_mqtt_error_codes_t why = {.error_type = MQTT_ERROR_TYPE_TCP_TRANSPORT, .esp_tls_stack_err = -step};
        tell(client, &(esp_mqtt_event_t) {.event_id = MQTT_EVENT_ERROR, .error_handle = &why});
    }
    return step == 1;
}

/* The upgrade, as transport_ws.c asks for it; what follows the answer's head is already the server's first frame. */
static bool upgrade(esp_mqtt_client_handle_t client, const address_t *address, int64_t until)
{
    char head[512];
    int length = snprintf(head, sizeof head, "GET %s HTTP/1.1\r\nConnection: Upgrade\r\nHost: %s:%d\r\nUpgrade: websocket\r\n"
                          "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Protocol: mqtt\r\n\r\n",
                          address->path, address->host, address->port);
    if (!bytes_send(client, (const uint8_t *) head, (size_t) length)) return false;
    for (client->frames_length = 0; !client->gone && esp_timer_get_time() < until; vTaskDelay(STEP_TICKS)) {
        ssize_t got = bytes_receive(client, client->frames + client->frames_length, 4096 - client->frames_length);
        if (!got) return false;
        client->frames_length += got > 0 ? (size_t) got : 0;
        uint8_t *end = memmem(client->frames, client->frames_length, "\r\n\r\n", 4);
        if (end) {
            client->frames_length -= (size_t) (end + 4 - client->frames);
            bool taken = !strncmp((char *) client->frames, "HTTP/1.1 101", 12);
            memmove(client->frames, end + 4, client->frames_length);
            return client->framed = taken;
        }
    }
    return false;
}

static bool socket_open(esp_mqtt_client_handle_t client)
{
    address_t address;
    if (!address_read(client->uri, &address)) {
        ESP_LOGE(TAG, "%s is not spoken here", client->uri);
        return false;
    }
    int64_t until = esp_timer_get_time() + CONNECT_US;
    return dial(client, &address, until) && (address.scheme[strlen(address.scheme) - 1] != 's' || !strcmp(address.scheme, "ws") || tls_start(client, address.host, until)) &&
           (address.scheme[0] != 'w' || upgrade(client, &address, until));
}

static void socket_close(esp_mqtt_client_handle_t client)
{
    real_tls_close(client->tls);
    client->tls = NULL;
    client->framed = false;
    if (client->socket_id >= 0) close(client->socket_id);
    client->socket_id = -1;
}

static void message_take(esp_mqtt_client_handle_t client, uint8_t flags, uint8_t *body, size_t length)
{
    size_t topic_length = (size_t) body[0] << 8 | body[1], at = 2 + topic_length;
    int qos = flags >> 1 & 3, message_id = 0;
    if (qos) {
        message_id = body[at] << 8 | body[at + 1];
        packet_send(client, 0x40, body + at, 2);
        at += 2;
    }
    size_t total = length - at, offset = 0, room = (size_t) client->buffer_size;
    do {
        size_t head = offset ? 0 : at, piece = total - offset;
        if (piece > room - (head < room ? head : 0)) piece = room - (head < room ? head : 0);
        esp_mqtt_event_t event = {.event_id = MQTT_EVENT_DATA, .topic = offset ? NULL : (char *) body + 2,
                                  .topic_len = offset ? 0 : (int) topic_length, .data = (char *) body + at + offset,
                                  .data_len = (int) piece, .total_data_len = (int) total, .current_data_offset = (int) offset,
                                  .msg_id = message_id, .retain = flags & 1, .qos = qos, .dup = flags >> 3 & 1};
        tell(client, &event);
        offset += piece;
    } while (offset < total && !client->gone);
}

/* False: the session is over. */
static bool packet_take(esp_mqtt_client_handle_t client, uint8_t kind, uint8_t *body, size_t length)
{
    esp_mqtt_event_t event = {.msg_id = length >= 2 ? body[0] << 8 | body[1] : 0};
    switch (kind >> 4) {
    case 2:
        if (body[1]) {
            esp_mqtt_error_codes_t why = {.error_type = MQTT_ERROR_TYPE_CONNECTION_REFUSED, .connect_return_code = body[1]};
            ESP_LOGW(TAG, "refused: %d", body[1]);
            tell(client, &(esp_mqtt_event_t) {.event_id = MQTT_EVENT_ERROR, .error_handle = &why});
            return false;
        }
        client->accepted = true;
        tell(client, &(esp_mqtt_event_t) {.event_id = MQTT_EVENT_CONNECTED, .session_present = body[0] & 1});
        return true;
    case 3:
        message_take(client, kind & 15, body, length);
        return true;
    case 4:
        client->waiting -= client->waiting > 0;
        event.event_id = MQTT_EVENT_PUBLISHED;
        break;
    case 9:
        event.event_id = MQTT_EVENT_SUBSCRIBED;
        event.data = (char *) body + 2;
        event.data_len = (int) length - 2;
        break;
    case 11:
        event.event_id = MQTT_EVENT_UNSUBSCRIBED;
        break;
    default:
        return kind >> 4 == 13;   /* PINGRESP */
    }
    tell(client, &event);
    return true;
}

/* Every whole packet in the input; false once the session is over. */
static bool input_take(esp_mqtt_client_handle_t client)
{
    while (!client->gone) {
        size_t length = 0, at = 1;
        int shift = 0;
        do {
            if (at >= client->input_length || at > 4) return at <= 4;
            length |= (size_t) (client->input[at] & 127) << shift;
            shift += 7;
        } while (client->input[at++] & 128);
        if (length > PACKET_LIMIT) return false;
        if (client->input_length < at + length) return true;
        if (!packet_take(client, client->input[0], client->input + at, length)) return false;
        client->input_length -= at + length;
        memmove(client->input, client->input + at + length, client->input_length);
    }
    return false;
}

typedef struct {
    size_t head, length;
} frame_t;

/* A frame's size, its header whole; false for one still coming. */
static bool frame_size(const uint8_t *frame, size_t come, frame_t *size)
{
    *size = (frame_t) {2, come < 2 ? 0 : frame[1] & 127};
    if (come < 2 || size->length < 126) return come >= 2;
    size->head += size->length == 126 ? 2 : 8;
    size->length = 0;
    for (size_t index = 2; index < size->head && come >= size->head; index++) size->length = size->length << 8 | frame[index];
    return come >= size->head;
}

/* The whole frames that came, their data moved to the input; false for a close or what no server sends. */
static bool frames_take(esp_mqtt_client_handle_t client)
{
    uint8_t *frame = client->frames;
    for (frame_t size; frame_size(frame, client->frames_length, &size);) {
        size_t whole = size.head + size.length;
        if (frame[1] & 128 || size.length > PACKET_LIMIT) return false;
        if (client->frames_length < whole) break;
        uint8_t kind = frame[0] & 15;
        if (kind == 8 || (kind == 9 && !frame_send(client, 10, frame + size.head, size.length))) return false;
        if (kind <= 2) {
            if (client->input_length + size.length > PACKET_LIMIT + 8) return false;
            memcpy(client->input + client->input_length, frame + size.head, size.length);
            client->input_length += size.length;
        }
        client->frames_length -= whole;
        memmove(frame, frame + whole, client->frames_length);
    }
    return true;
}

static bool session_step(esp_mqtt_client_handle_t client)
{
    uint8_t *into = client->framed ? client->frames : client->input;
    size_t *length = client->framed ? &client->frames_length : &client->input_length;
    ssize_t got = bytes_receive(client, into + *length, PACKET_LIMIT + 8 - *length);
    if (!got || (got < 0 && errno != EAGAIN && errno != EINTR)) return false;
    *length += got > 0 ? (size_t) got : 0;
    if (client->framed && !frames_take(client)) return false;
    if (!input_take(client)) return false;
    bool due = esp_timer_get_time() - client->sent_us > client->keepalive_seconds * 500000LL;
    return !due || packet_send(client, 0xC0, NULL, 0);
}

static void client_task(void *argument)
{
    esp_mqtt_client_handle_t client = argument;
    while (!client->gone) {
        client->input_length = 0;
        client->accepted = false;
        if (socket_open(client) && connect_send(client)) {
            while (!client->gone && session_step(client)) vTaskDelay(STEP_TICKS);
        }
        socket_close(client);
        client->waiting = 0;
        esp_mqtt_error_codes_t none = {0};
        tell(client, &(esp_mqtt_event_t) {.event_id = MQTT_EVENT_DISCONNECTED, .error_handle = &none});
        for (int64_t until = esp_timer_get_time() + client->reconnect_us;
             !client->gone && (client->manual ? !client->redial : esp_timer_get_time() < until);) {
            vTaskDelay(STEP_TICKS);
        }
        client->redial = false;
    }
    char *const owned[] = {client->uri, client->username, client->client_id, client->password, client->will_topic, client->will_message, client->common_name};
    for (size_t index = 0; index < sizeof owned / sizeof owned[0]; index++) free(owned[index]);
    free(client->input);
    free(client->frames);
    free(client);
    vTaskDelete(NULL);
}

esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client)
{
    client->input = malloc(PACKET_LIMIT + 8);
    client->frames = malloc(PACKET_LIMIT + 8);
    return xTaskCreate(client_task, "mqtt_task", 6144, client, 5, NULL) == pdPASS ? ESP_OK : ESP_FAIL;
}

/* The task frees the client at its next step; no event reaches the handler from here on. */
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client)
{
    if (client->accepted) packet_send(client, 0xE0, NULL, 0);
    client->gone = true;
    return ESP_OK;
}

esp_err_t esp_mqtt_client_unregister_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event, esp_event_handler_t handler)
{
    (void) event;
    client->handler = client->handler == handler ? NULL : client->handler;
    return ESP_OK;
}

/* mqtt_link_abort.c on the target: this client never waits inside a dial. */
bool guest_dial_cut(esp_mqtt_client_handle_t client, bool secure)
{
    (void) client;
    (void) secure;
    return false;
}

void guest_socket_cut(esp_mqtt_client_handle_t client, bool secure)
{
    (void) client;
    (void) secure;
}

esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client) { (void) client; return ESP_OK; }

esp_err_t esp_mqtt_client_reconnect(esp_mqtt_client_handle_t client)
{
    if (!client->manual) return ESP_FAIL;
    client->redial = true;
    return ESP_OK;
}
int esp_mqtt_client_get_outbox_size(esp_mqtt_client_handle_t client) { return client->waiting; }

static int topic_send(esp_mqtt_client_handle_t client, uint8_t kind, const char *topic, int qos)
{
    uint8_t body[512];
    if (!client->accepted || strlen(topic) > sizeof body - 8) return -1;
    int message_id = client->next_id = (uint16_t) (client->next_id % 65535 + 1);
    body[0] = (uint8_t) (message_id >> 8);
    body[1] = (uint8_t) message_id;
    size_t used = 2 + text_put(body + 2, topic, strlen(topic));
    if (qos >= 0) body[used++] = (uint8_t) qos;
    return packet_send(client, kind, body, used) ? message_id : -1;
}

int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos) { return topic_send(client, 0x82, topic, qos); }
int esp_mqtt_client_unsubscribe(esp_mqtt_client_handle_t client, const char *topic) { return topic_send(client, 0xA2, topic, -1); }

int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic, const char *data, int length, int qos, int retain)
{
    if (!client->accepted) return -1;
    size_t payload = length ? (size_t) length : data ? strlen(data) : 0, used = strlen(topic);
    uint8_t *body = malloc(used + payload + 4);
    used = text_put(body, topic, used);
    int message_id = 0;
    if (qos) {
        message_id = client->next_id = (uint16_t) (client->next_id % 65535 + 1);
        body[used++] = (uint8_t) (message_id >> 8);
        body[used++] = (uint8_t) message_id;
        client->waiting++;
    }
    if (payload) memcpy(body + used, data, payload);
    bool sent = packet_send(client, (uint8_t) (0x30 | qos << 1 | (retain ? 1 : 0)), body, used + payload);
    free(body);
    return sent ? message_id : -1;
}

int esp_mqtt_client_enqueue(esp_mqtt_client_handle_t client, const char *topic, const char *data, int length, int qos, int retain, bool store)
{
    (void) store;
    return esp_mqtt_client_publish(client, topic, data, length, qos, retain);
}

/* What the build embeds for a broker of its own: the live panel has none. */
const char live_broker_ca[] asm("_binary_broker_ca_pem_start") = "no certificate: the live panel has no build broker";
