/* @req DEV-40
 * @req OTA-11
 * @req OTA-13
 * @req DEV-16
 *
 * The broker as the panel's mqtt-link left it provisioned (NVS `kp.mqtt-link`:
 * uri, account, secret pass, cn, and the panel's id). Reports on disp/<id>/up/ota, takes `CHAIN ...`
 * on disp/<id>/dn/ctrl, <id> being the id mqtt-link kept, never the account. A board with no provisioned broker still installs; it
 * just cannot say so.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"
#include "nvs.h"

#include "loader.h"
#include "mqtt_link_keep.h"
#include "store_url.h"

static const char *TAG = "loader";

#define KEEP_NS "kp." MQTT_LINK_KEEP_NS   /* cap_keep's namespace for plugin `mqtt-link` */

extern const char broker_ca_pem_start[] asm("_binary_broker_ca_pem_start");

static esp_mqtt_client_handle_t s_cli;
static EventGroupHandle_t s_events;
#define UP     BIT0
#define ORDER  BIT1
#define CHUNK  BIT2
static char s_uri[MQTT_LINK_URI_MAX], s_user[MQTT_LINK_ID_MAX], s_panel_id[MQTT_LINK_NAMESPACE_MAX], s_pass[MQTT_LINK_PASS_MAX], s_cn[MQTT_LINK_CN_MAX];
static char s_up[64], s_dn[64], s_reply[64];
static char s_line[CHAIN_TEXT_MAX + 16];
static int s_line_length;

void say(const char *format, ...)
{
    char line[192];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    ESP_LOGW(TAG, "%s", line);
    if (s_cli && s_events && (xEventGroupGetBits(s_events) & UP)) {
        char out[200];
        int length = snprintf(out, sizeof(out), "loader: %s", line);
        esp_mqtt_client_publish(s_cli, s_up, out, length, 0, 0);
    }
}

static void reply(const char *format, ...)
{
    char line[192];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (s_cli) {
        esp_mqtt_client_publish(s_cli, s_reply, line, length, 0, 0);
    }
}

#if CHAIN_HAS_TOPIC
static chain_sink_t *s_sink;   /* the transfer link_fetch_topic() feeds, written from the MQTT task */
static SemaphoreHandle_t s_chunk_lock;   /* a fragment's write against the chunk ending: the sink is freed after */
/* The chunk being fetched: its topic, its expected offset, and whether it arrived whole. */
static struct {
    char topic[64];
    uint32_t offset, expected;
    bool active, placed, bad;
    uint8_t prefix[4];
    int prefix_length;
    uint32_t received;
    char why[160];
} chunk;
#endif

/* `CHAIN <order>` on dn/ctrl: the same verb the app takes, so a board stuck here is repaired the same way. */
static void on_line(char *line)
{
    if (strncmp(line, "CHAIN ", 6)) {
        reply("@@ERR the loader answers CHAIN only");
        return;
    }
    chain_order_t order;
    char why[160];
    if (!chain_order_parse(line + 6, &order, why, sizeof(why))) {
        reply("@@ERR CHAIN %s", why);
        return;
    }
    if (strcmp(order.board, s_panel_id)) {
        reply("@@ERR CHAIN names the board it is for, and this one is %s: board=%s", s_panel_id, s_panel_id);
        return;
    }
    if (order.src == CHAIN_SRC_URL && !store_fw_url_ok(order.url, why, sizeof(why))) {
        reply("@@ERR CHAIN %s", why);
        return;
    }
#if CHAIN_HAS_TOPIC
    if (order.src == CHAIN_SRC_TOPIC && !chain_push_ok()) {
        reply("@@ERR CHAIN this board is not an approved deployment target");
        return;
    }
#endif
    if (chain_order_store(&order) != ESP_OK) {
        reply("@@ERR CHAIN the order could not be stored");
        return;
    }
    reply("@@CHAIN stored");
    xEventGroupSetBits(s_events, ORDER);
}

static bool topic_is(esp_mqtt_event_handle_t event, const char *topic)
{
    return event->topic_len == (int) strlen(topic) && !memcmp(event->topic, topic, event->topic_len);
}

#if CHAIN_HAS_TOPIC

/* One fragment of the retained chunk being fetched: the 4-byte offset first, then bytes to the sink. */
static void on_chunk(esp_mqtt_event_handle_t event, bool first)
{
    const char *data = event->data;
    int remaining = event->data_len;
    if (first) {
        chunk.prefix_length = 0;
        chunk.received = 0;
        chunk.placed = false;
    }
    while (chunk.prefix_length < 4 && remaining > 0) {   /* the offset prefix may itself be split across fragments */
        chunk.prefix[chunk.prefix_length++] = (uint8_t) *data++;
        remaining--;
    }
    if (chunk.prefix_length == 4 && !chunk.placed) {
        chunk.placed = true;
        uint32_t offset = ((uint32_t) chunk.prefix[0] << 24) | ((uint32_t) chunk.prefix[1] << 16) | ((uint32_t) chunk.prefix[2] << 8) | chunk.prefix[3];
        if (offset != chunk.offset && !chunk.bad) {
            chunk.bad = true;
            snprintf(chunk.why, sizeof(chunk.why), "%.64s says offset %u, expected %u", chunk.topic, (unsigned) offset, (unsigned) chunk.offset);
        }
    }
    if (chunk.placed && !chunk.bad && remaining > 0) {
        chunk.bad = !chain_sink_write(s_sink, data, (size_t) remaining, chunk.why, sizeof(chunk.why));
        chunk.received += (uint32_t) remaining;
    }
    if (event->current_data_offset + event->data_len < event->total_data_len) {
        return;
    }
    if (!chunk.bad && chunk.received != chunk.expected) {
        chunk.bad = true;
        snprintf(chunk.why, sizeof(chunk.why), "%.64s carried %u bytes, expected %u", chunk.topic, (unsigned) chunk.received, (unsigned) chunk.expected);
    }
    chunk.active = false;
    xEventGroupSetBits(s_events, CHUNK);
}
#endif

/* A dn/ctrl line, assembled across fragments. */
static void on_control(esp_mqtt_event_handle_t event, bool first)
{
    if (first) {
        s_line_length = 0;
    }
    if (s_line_length < 0) {
        return;                     /* the rest of a line already refused */
    }
    if (event->total_data_len >= (int) sizeof(s_line)) {
        s_line_length = -1;
        reply("@@ERR line too long");
        return;
    }
    memcpy(s_line + s_line_length, event->data, event->data_len);
    s_line_length += event->data_len;
    if (s_line_length < event->total_data_len) {
        return;
    }
    while (s_line_length && (s_line[s_line_length - 1] == '\n' || s_line[s_line_length - 1] == '\r')) {
        s_line_length--;
    }
    s_line[s_line_length] = '\0';
    s_line_length = -1;
    on_line(s_line);
}

/* Only a message's first fragment names its topic; the continuations follow where it went. */
static void on_data(esp_mqtt_event_handle_t event)
{
    static enum { NONE, CTRL, CHUNK_DATA } route;
    bool first = event->current_data_offset == 0;
    if (first) {
        route = topic_is(event, s_dn) ? CTRL : NONE;
#if CHAIN_HAS_TOPIC
        route = (chunk.active && topic_is(event, chunk.topic)) ? CHUNK_DATA : route;
#endif
    }
#if CHAIN_HAS_TOPIC
    if (route == CHUNK_DATA) {
        xSemaphoreTake(s_chunk_lock, portMAX_DELAY);
        if (chunk.active) {   /* a fragment after a timeout must not reach a sink already freed */
            on_chunk(event, first);
        }
        xSemaphoreGive(s_chunk_lock);
        return;
    }
#endif
    if (route == CTRL) {
        on_control(event, first);
    }
}

static void on_mqtt(void *argument, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t event = data;
    switch ((esp_mqtt_event_id_t) id) {
    case MQTT_EVENT_CONNECTED:
        esp_mqtt_client_subscribe(s_cli, s_dn, 1);
        xEventGroupSetBits(s_events, UP);
        break;
    case MQTT_EVENT_DISCONNECTED:
        xEventGroupClearBits(s_events, UP);
#if CHAIN_HAS_TOPIC
        xSemaphoreTake(s_chunk_lock, portMAX_DELAY);
        if (chunk.active) {
            chunk.bad = true;
            chunk.active = false;
            snprintf(chunk.why, sizeof(chunk.why), "the broker session dropped mid-chunk");
            xEventGroupSetBits(s_events, CHUNK);
        }
        xSemaphoreGive(s_chunk_lock);
#endif
        break;
    case MQTT_EVENT_DATA:
        on_data(event);
        break;
    default:
        break;
    }
}

static bool keep_get(nvs_handle_t handle, const char *key, char *out, size_t size)
{
    size_t length = size;
    return nvs_get_str(handle, key, out, &length) == ESP_OK;
}

void link_start(void)
{
    s_events = xEventGroupCreate();
#if CHAIN_HAS_TOPIC
    s_chunk_lock = xSemaphoreCreateMutex();
#endif
    nvs_handle_t handle;
    if (nvs_open(KEEP_NS, NVS_READONLY, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "no broker provisioned (NVS %s): installing without reporting", KEEP_NS);
        return;
    }
    bool ok = keep_get(handle, MQTT_LINK_KEEP_URI, s_uri, sizeof(s_uri)) && keep_get(handle, MQTT_LINK_KEEP_ID, s_user, sizeof(s_user));
    bool named = keep_get(handle, MQTT_LINK_KEEP_NAMESPACE, s_panel_id, sizeof(s_panel_id));
    keep_get(handle, "!" MQTT_LINK_KEEP_PASS, s_pass, sizeof(s_pass));   /* cap_keep marks a secret with '!' */
    keep_get(handle, MQTT_LINK_KEEP_CN, s_cn, sizeof(s_cn));
    char typed[sizeof s_uri];
    size_t typed_size = sizeof typed;
    esp_err_t got = nvs_get_str(handle, MQTT_LINK_KEEP_OWN, typed, &typed_size);
    bool own = got == ESP_OK ? !strcmp(typed, s_uri) : got != ESP_ERR_NVS_NOT_FOUND;   /* unreadable: the fewer rights */
    nvs_close(handle);
    if (own) {   /* a person's own MQTT server shows designs; what is installed here is not its to say. @req SEC-72 */
        ESP_LOGI(TAG, "the kept server only shows designs: installing without reporting");
        return;
    }
    if (!ok) {
        ESP_LOGW(TAG, "provisioned broker has no uri and id: installing without reporting");
        return;
    }
    if (!named) {   /* the account is not a name: mqtt-link keeps the panel's id here once it has one */
        ESP_LOGW(TAG, "the panel's id was never kept: installing without reporting");
        return;
    }
    snprintf(s_up, sizeof(s_up), "disp/%s/up/ota", s_panel_id);
    snprintf(s_reply, sizeof(s_reply), "disp/%s/up/ctrl", s_panel_id);
    snprintf(s_dn, sizeof(s_dn), "disp/%s/dn/ctrl", s_panel_id);
    esp_mqtt_client_config_t config = {
        .broker.address.uri = s_uri,
        .credentials = { .username = s_user, .client_id = s_panel_id, .authentication.password = s_pass },
        .buffer.size = 4096,
        .session.keepalive = 30,
        .network.reconnect_timeout_ms = 5000,
    };
    if (!strncmp(s_uri, "mqtts://", 8)) {
        if (!strstr(broker_ca_pem_start, "BEGIN CERTIFICATE")) {
            ESP_LOGW(TAG, "mqtts broker and no CA in this loader: installing without reporting");
            return;
        }
        config.broker.verification.certificate = broker_ca_pem_start;
        config.broker.verification.common_name = s_cn[0] ? s_cn : NULL;
    }
    s_cli = esp_mqtt_client_init(&config);
    esp_mqtt_client_register_event(s_cli, ESP_EVENT_ANY_ID, on_mqtt, NULL);
    esp_mqtt_client_start(s_cli);
}

bool link_ready(int timeout_seconds)
{
    return s_cli && (xEventGroupWaitBits(s_events, UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_seconds * 1000)) & UP);
}

bool link_wait_order(int timeout_seconds)
{
    if (!s_cli) {
        vTaskDelay(pdMS_TO_TICKS(timeout_seconds * 1000));
        return false;
    }
    return xEventGroupWaitBits(s_events, ORDER, pdTRUE, pdTRUE, pdMS_TO_TICKS(timeout_seconds * 1000)) & ORDER;
}

#if CHAIN_HAS_TOPIC
/* One retained chunk at a time, subscribed in order: retained delivery order across topics is not defined. */
bool link_fetch_topic(const chain_order_t *order, chain_sink_t *sink, char *why, size_t why_size)
{
    if (!link_ready(30)) {
        snprintf(why, why_size, "no broker session to fetch the image over");
        return false;
    }
    s_sink = sink;
    uint32_t chunks = chain_order_chunks(order);
    for (uint32_t chunk_index = 0; chunk_index < chunks; chunk_index++) {
        xSemaphoreTake(s_chunk_lock, portMAX_DELAY);
        memset(&chunk, 0, sizeof(chunk));
        chain_chunk_topic(s_panel_id, chunk_index, chunk.topic, sizeof(chunk.topic));
        chunk.offset = chunk_index * order->chunk;
        chunk.expected = (chunk_index + 1 < chunks) ? order->chunk : order->size - chunk.offset;
        xEventGroupClearBits(s_events, CHUNK);
        chunk.active = true;
        xSemaphoreGive(s_chunk_lock);
        esp_mqtt_client_subscribe(s_cli, chunk.topic, 1);
        bool arrived = xEventGroupWaitBits(s_events, CHUNK, pdTRUE, pdTRUE, pdMS_TO_TICKS(30000)) & CHUNK;
        xSemaphoreTake(s_chunk_lock, portMAX_DELAY);
        chunk.active = false;
        xSemaphoreGive(s_chunk_lock);
        esp_mqtt_client_unsubscribe(s_cli, chunk.topic);
        if (!arrived || chunk.bad) {
            if (arrived) {
                snprintf(why, why_size, "%s", chunk.why);
            } else {
                snprintf(why, why_size, "%s is not waiting on the broker (30 s)", chunk.topic);
            }
            return false;
        }
        if (chunk_index % 16 == 0 || chunk_index + 1 == chunks) {
            say("%u%% (%u/%u)", (unsigned) ((uint64_t) chain_sink_written(sink) * 100 / order->size),
                (unsigned) chain_sink_written(sink), (unsigned) order->size);
        }
    }
    return true;
}
#endif
