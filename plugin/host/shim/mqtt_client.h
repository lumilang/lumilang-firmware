#pragma once
/* @req PLAB-20
 *
 * The `mqtt_client.h` surface `mqtt_link.c` actually calls, copied down to
 * the fields and functions it uses from `espressif/mqtt` v1.1.0 (the managed
 * component `panel/managed_components/espressif__mqtt/include/mqtt_client.h`
 * pins - see `plugin/plugins/mqtt-link/idf_component.yml`). This is not a
 * `caps/` capability - there is one consumer, and mqtt-link's own manifest
 * says a second one is what would turn this into `cap_mqtt` - so it follows
 * PLAB-16's shape instead: a header the plugin includes unchanged, with a
 * double behind it in plugin/host/fakes/fake_esp_mqtt.c.
 *
 * Field names, the event struct and the function signatures match the real
 * header exactly, so mqtt_link.c does not know it is talking to a double.
 * What is deliberately thin: every `esp_mqtt_client_config_t` member
 * mqtt_link.c never sets (LWT, the outbox, the transport override, ...) is
 * omitted rather than stubbed, the same way a fake capability implements
 * exactly what a plugin's `uses`/`requires` list names and no more - a wider
 * double would let a plugin be written against a field the device does not
 * offer either.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_event.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct esp_mqtt_client *esp_mqtt_client_handle_t;

/* @mirrors espressif/mqtt mqtt_client.h: esp_mqtt_event_id_t
 * Only the four mqtt_link.c switches on; MQTT_EVENT_ANY mirrors
 * ESP_EVENT_ANY_ID's value (-1) so registering for it means what
 * mqtt_link.c's `esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID,
 * ...)` call intends. */
typedef enum esp_mqtt_event_id_t {
    MQTT_EVENT_ANY = -1,
    MQTT_EVENT_ERROR = 0,
    MQTT_EVENT_CONNECTED,
    MQTT_EVENT_DISCONNECTED,
    MQTT_EVENT_SUBSCRIBED,
    MQTT_EVENT_UNSUBSCRIBED,
    MQTT_EVENT_PUBLISHED,
    MQTT_EVENT_DATA,
    MQTT_EVENT_BEFORE_CONNECT,
    MQTT_EVENT_DELETED,
} esp_mqtt_event_id_t;

/* @mirrors espressif/mqtt mqtt_client.h: esp_mqtt_error_codes_t (the
 * compatible prefix only - mqtt_link.c reads esp_tls_last_esp_err alone). */
typedef struct esp_mqtt_error_codes {
    esp_err_t esp_tls_last_esp_err;
    int       esp_tls_stack_err;
    int       esp_tls_cert_verify_flags;
} esp_mqtt_error_codes_t;

/* @mirrors espressif/mqtt mqtt_client.h: esp_mqtt_event_t. Field order and
 * types match; fields mqtt_link.c never reads (msg_id, session_present,
 * retain, qos, dup) are kept so a future caller reading more of the event
 * still gets the real shape, rather than a struct that only grows the day
 * someone needs the next field - which is what total_data_len and
 * current_data_offset were until mqtt_link.c started telling a whole
 * message from one piece of one. */
typedef struct esp_mqtt_event_t {
    esp_mqtt_event_id_t      event_id;
    esp_mqtt_client_handle_t client;
    char                     *data;
    int                       data_len;
    int                       total_data_len;
    int                       current_data_offset;
    char                     *topic;
    int                       topic_len;
    int                       msg_id;
    int                       session_present;
    esp_mqtt_error_codes_t   *error_handle;
    bool                      retain;
    int                       qos;
    bool                      dup;
} esp_mqtt_event_t;

typedef esp_mqtt_event_t *esp_mqtt_event_handle_t;

/* @mirrors espressif/mqtt mqtt_client.h: esp_mqtt_client_config_t. Only the
 * branches mqtt_link.c sets: broker.address.uri, broker.verification.
 * {certificate,common_name}, credentials.{username,client_id,authentication.password},
 * session.keepalive, task.stack_size, buffer.{size,out_size}. */
typedef struct esp_mqtt_client_config_t {
    struct {
        struct {
            const char *uri;
        } address;
        struct {
            const char *certificate;
            const char *common_name;
        } verification;
    } broker;
    struct {
        const char *username;
        const char *client_id;
        struct {
            const char *password;
        } authentication;
    } credentials;
    struct {
        int keepalive;
    } session;
    struct {
        int stack_size;
    } task;
    /* Real esp-mqtt names these `size` and `out_size` and mallocs one
     * internal-RAM buffer each at esp_mqtt_client_init(); a device that
     * ignored what mqtt_link.c asks for here would be a device whose RAM
     * cost no host test could see. */
    struct {
        int size;
        int out_size;
    } buffer;
} esp_mqtt_client_config_t;

/* @mirrors espressif/mqtt mqtt_client.h: the eight functions mqtt_link.c
 * calls. Real esp-mqtt spells subscribe as a _Generic macro over
 * esp_mqtt_client_subscribe_single/_multiple; mqtt_link.c only ever
 * subscribes one `const char *` topic, so this double is the plain function
 * the macro would have resolved to for that call, spelled directly. */
esp_mqtt_client_handle_t esp_mqtt_client_init(const esp_mqtt_client_config_t *config);
esp_err_t esp_mqtt_client_register_event(esp_mqtt_client_handle_t client,
                                         esp_mqtt_event_id_t event,
                                         esp_event_handler_t event_handler,
                                         void *event_handler_arg);
esp_err_t esp_mqtt_client_start(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client);
esp_err_t esp_mqtt_client_destroy(esp_mqtt_client_handle_t client);
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client,
                              const char *topic, int qos);
int esp_mqtt_client_unsubscribe(esp_mqtt_client_handle_t, const char *);
int esp_mqtt_client_enqueue(esp_mqtt_client_handle_t, const char *, const char *,
                            int, int, int, bool store);
int esp_mqtt_client_publish(esp_mqtt_client_handle_t client, const char *topic,
                            const char *data, int len, int qos, int retain);

#ifdef __cplusplus
}
#endif
