#pragma once
/*
 *
 * The `mqtt_client.h` surface `mqtt_link.c` calls, copied from
 * `espressif/mqtt` v1.1.0 (pinned by mqtt-link's idf_component.yml). Not a
 * `caps/` capability - capability `mqtt` (PLG-93) is what mqtt-link lends
 * other plugins; this is the vendor header beneath it - so it follows
 * PLAB-16's shape: included unchanged, with a double behind it in
 * plugin/host/fakes/fake_esp_mqtt.c. Names, the event struct and
 * signatures match the real header; every config member mqtt_link.c never
 * sets is omitted, not stubbed, so nothing is written against a field the
 * device does not offer.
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

/* @mirrors espressif/mqtt mqtt_client.h: esp_mqtt_connect_return_code_t,
 * esp_mqtt_error_type_t and the esp_mqtt_error_codes_t prefix mqtt_link.c reads. */
typedef enum esp_mqtt_connect_return_code_t {
    MQTT_CONNECTION_ACCEPTED = 0,
    MQTT_CONNECTION_REFUSE_PROTOCOL,
    MQTT_CONNECTION_REFUSE_ID_REJECTED,
    MQTT_CONNECTION_REFUSE_SERVER_UNAVAILABLE,
    MQTT_CONNECTION_REFUSE_BAD_USERNAME,
    MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED
} esp_mqtt_connect_return_code_t;

typedef enum esp_mqtt_error_type_t {
    MQTT_ERROR_TYPE_NONE = 0,
    MQTT_ERROR_TYPE_TCP_TRANSPORT,
    MQTT_ERROR_TYPE_CONNECTION_REFUSED,
    MQTT_ERROR_TYPE_SUBSCRIBE_FAILED
} esp_mqtt_error_type_t;

typedef struct esp_mqtt_error_codes {
    esp_err_t esp_tls_last_esp_err;
    int       esp_tls_stack_err;
    int       esp_tls_cert_verify_flags;
    esp_mqtt_error_type_t          error_type;
    esp_mqtt_connect_return_code_t connect_return_code;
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
 * {certificate,crt_bundle_attach,common_name}, credentials.{username,client_id,authentication.password},
 * session.{last_will,keepalive,disable_clean_session}, network.{timeout_ms,reconnect_timeout_ms}, task.stack_size, buffer.{size,out_size}. */
typedef struct esp_mqtt_client_config_t {
    struct {
        struct {
            const char *uri;
        } address;
        struct {
            const char *certificate;
            esp_err_t (*crt_bundle_attach)(void *conf);
            const char *common_name;
        } verification;
    } broker;
    struct {
        const char *username;
        const char *client_id;
        struct {
            const char *password;
            const char *certificate;
            size_t      certificate_len;
            const char *key;
            size_t      key_len;
        } authentication;
    } credentials;
    struct {
        struct {
            const char *topic;
            const char *msg;
            int         msg_len;   /* 0: msg is NUL-terminated */
            int         qos;
            int         retain;
        } last_will;
        int keepalive;
        bool disable_clean_session;
    } session;
    struct {
        int timeout_ms;
        int reconnect_timeout_ms;   /* 0: esp-mqtt's 10 s */
        bool disable_auto_reconnect;   /* the caller redials with esp_mqtt_client_reconnect() */
    } network;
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
esp_err_t esp_mqtt_client_unregister_event(esp_mqtt_client_handle_t client, esp_mqtt_event_id_t event,
                                           esp_event_handler_t event_handler);
esp_err_t esp_mqtt_client_stop(esp_mqtt_client_handle_t client);
/* With disable_auto_reconnect: ends the wait after a failed or lost connection, so the next dial starts now. */
esp_err_t esp_mqtt_client_reconnect(esp_mqtt_client_handle_t client);
/* Messages not yet sent or acknowledged; the double has none. */
int esp_mqtt_client_get_outbox_size(esp_mqtt_client_handle_t client);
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
