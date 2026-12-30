/* @req PROV-2. One browse for _lumilang._tcp: a one-shot DNS-SD question from an ephemeral port, so servers answer by
 * unicast (RFC 6762 6.7) and the panel joins no group and answers nothing. Each answer is one server: its address is
 * the answer's source, its port the SRV's and its keys the TXT's, so no name is decoded. */
#include "mqtt_link_lan.h"

#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

static const char *TAG = "mqtt-link";

/* The mDNS group in host order, unless a build moves it: the emulator and the host test answer on a known address. */
#ifndef MQTT_LINK_MDNS_ADDRESS
#define MQTT_LINK_MDNS_ADDRESS 0xE00000FBu
#endif
#ifndef MQTT_LINK_MDNS_PORT
#define MQTT_LINK_MDNS_PORT 5353
#endif

static volatile bool s_stop;         /* a hint: the browse ends at its next 200 ms step */

#define QUIET_MS 1500               /* once a server answered, this long without an answer ends the browse */
#define PACKET_MAX 1500
#define TEXTS_MAX 10                /* of the seven wanted keys: a repeated one still ends the list */

enum { TYPE_TXT = 16, TYPE_SRV = 33 };

/* The offset past the name at `offset`, 0 when it runs off the packet. */
static size_t name_end(const uint8_t *packet, size_t length, size_t offset)
{
    while (offset < length) {
        uint8_t label = packet[offset];
        if (!label) {
            return offset + 1;
        }
        if ((label & 0xC0) == 0xC0) {
            return offset + 2 <= length ? offset + 2 : 0;
        }
        offset += 1 + label;
    }
    return 0;
}

/* A key join_record_take() reads: only those take a slot, so other keys before them hide nothing. */
static bool key_wanted(const char *key)
{
    static const char *const WANTED[] = {"v", "id", "name", "tr", "path", "pair", "tls"};
    for (size_t index = 0; index < sizeof WANTED / sizeof WANTED[0]; index++) {
        if (!strcmp(key, WANTED[index])) {
            return true;
        }
    }
    return false;
}

/* TXT strings in place: each length byte becomes the previous string's terminator. */
static size_t texts_read(uint8_t *text, size_t length, join_text_t *texts)
{
    size_t count = 0;
    for (size_t offset = 0; offset < length && count < TEXTS_MAX;) {
        size_t size = text[offset];
        if (offset + 1 + size > length) {
            break;
        }
        memmove(text + offset, text + offset + 1, size);
        text[offset + size] = '\0';
        char *key = (char *) text + offset, *equals = strchr(key, '=');
        if (equals) {
            *equals = '\0';
        }
        if (key_wanted(key)) {
            texts[count++] = (join_text_t) {key, equals ? equals + 1 : NULL};
        }
        offset += size + 1;
    }
    return count;
}

static uint16_t word_at(const uint8_t *packet, size_t offset)
{
    return (uint16_t) (packet[offset] << 8 | packet[offset + 1]);
}

/* The records from `offset` on: the first SRV's port and the first TXT's place; false when one runs off the packet. */
static bool records_read(const uint8_t *packet, size_t length, size_t offset, uint16_t *port, size_t *text,
                         size_t *text_length)
{
    unsigned records = (unsigned) word_at(packet, 6) + word_at(packet, 8) + word_at(packet, 10);
    for (unsigned record = 0; record < records && offset; record++) {
        size_t fixed = name_end(packet, length, offset);
        if (!fixed || fixed + 10 > length) {
            return false;
        }
        uint16_t type = word_at(packet, fixed);
        size_t data = fixed + 10, data_length = word_at(packet, fixed + 8);
        if (data + data_length > length) {
            return false;
        }
        if (type == TYPE_SRV && data_length > 6 && !*port) {
            *port = word_at(packet, data + 4);
        } else if (type == TYPE_TXT && !*text_length) {
            *text = data;
            *text_length = data_length;
        }
        offset = data + data_length;
    }
    return true;
}

bool lan_answer_take(uint8_t *packet, size_t length, uint16_t query_id, const char *address, join_server_t *row)
{
    if (length < 12 || word_at(packet, 0) != query_id || !(packet[2] & 0x80)) {
        return false;   /* not an answer to this question */
    }
    size_t offset = 12, text = 0, text_length = 0;
    uint16_t port = 0;
    for (unsigned question = 0, count = word_at(packet, 4); question < count && offset; question++) {
        offset = name_end(packet, length, offset);
        offset = offset && offset + 4 <= length ? offset + 4 : 0;
    }
    if (!records_read(packet, length, offset, &port, &text, &text_length)) {
        return false;
    }
    join_text_t texts[TEXTS_MAX];
    size_t count = texts_read(packet + text, text_length, texts);
    if (!join_record_take(texts, count, address, port, row)) {
        ESP_LOGW(TAG, "skipped <Redact>%s</Redact>", address);
        return false;
    }
    return true;
}

static size_t question_make(uint8_t *packet, uint16_t query_id)
{
    static const uint8_t QUESTION[] = "\x09_lumilang\x04_tcp\x05local\x00\x00\x0c\x00\x01";
    memset(packet, 0, 12);
    packet[0] = (uint8_t) (query_id >> 8);
    packet[1] = (uint8_t) query_id;
    packet[5] = 1;
    memcpy(packet + 12, QUESTION, sizeof QUESTION - 1);
    return 12 + sizeof QUESTION - 1;
}

void lan_browse_stop(void)
{
    s_stop = true;
}

size_t lan_browse(join_server_t *rows)
{
    s_stop = false;
    uint8_t *packet = malloc(PACKET_MAX);
    int socket_id = packet ? socket(AF_INET, SOCK_DGRAM, 0) : -1;
    size_t count = 0;
    if (socket_id < 0) {
        ESP_LOGW(TAG, "browse: no heap or socket");
        free(packet);
        return 0;
    }
    struct timeval wait = {.tv_sec = 0, .tv_usec = 200 * 1000};
    setsockopt(socket_id, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    struct sockaddr_in group = {.sin_family = AF_INET, .sin_port = htons(MQTT_LINK_MDNS_PORT),
                                .sin_addr.s_addr = htonl(MQTT_LINK_MDNS_ADDRESS)};
    uint16_t query_id = (uint16_t) (esp_random() | 1);
    int64_t start = esp_timer_get_time(), heard_at = 0;
    static const uint16_t SEND_AT_MS[] = {0, 1000, 3000};
    size_t sent = 0;
    for (int64_t now = start; !s_stop && now - start < (int64_t) JOIN_BROWSE_MS * 1000; now = esp_timer_get_time()) {
        if (sent < 3 && now - start >= SEND_AT_MS[sent] * 1000LL) {
            sendto(socket_id, packet, question_make(packet, query_id), 0, (struct sockaddr *) &group, sizeof group);
            sent++;
        }
        struct sockaddr_in from;
        socklen_t from_length = sizeof from;
        ssize_t got = recvfrom(socket_id, packet, PACKET_MAX, 0, (struct sockaddr *) &from, &from_length);
        if (got > 0) {
            join_server_t row;
            char address[16];
            uint32_t source = ntohl(from.sin_addr.s_addr);
            snprintf(address, sizeof address, "%u.%u.%u.%u", (unsigned) (source >> 24), (unsigned) (source >> 16 & 255),
                     (unsigned) (source >> 8 & 255), (unsigned) (source & 255));
            if (lan_answer_take(packet, (size_t) got, query_id, address, &row)) {
                count = join_rows_add(rows, count, &row);
                heard_at = now;
            }
        } else if (heard_at && now - heard_at > QUIET_MS * 1000LL) {
            break;
        }
    }
    close(socket_id);
    free(packet);
    ESP_LOGI(TAG, "browse: %u found", (unsigned) count);
    return count;
}
