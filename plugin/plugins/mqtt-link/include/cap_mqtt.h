#ifndef CAP_MQTT_H
#define CAP_MQTT_H
/*
 * Capability `mqtt` 1.4, provided by mqtt-link: the panel's one broker
 * connection, lent to a second consumer. @req PLG-93
 *
 * Topics are leaves under the device's own namespace, the only part
 * mosquitto's ACL lets it touch: a subscription names `disp/<id>/dn/<leaf>`,
 * a publish `disp/<id>/up/<leaf>`. mqtt-link keeps the connection, the
 * credential and the subscriptions across reconnects.
 */
#include <stddef.h>

/* One whole message, on mqtt-link's MQTT task, never the UI task. A message
 * larger than the client's buffer is reassembled first. `msg` is
 * NUL-terminated and the callee owns it (free()); NULL means the message was
 * refused whole - over the subscription's `max`, or no memory for it - and
 * `n` is the size it announced. A call already in flight may still land
 * after cap_mqtt_unsubscribe() returns. */
typedef void (*cap_mqtt_msg_fn)(const char *leaf, char *msg, size_t n);

#include <stdbool.h>

/* The longest leaf, and how many subscriptions the connection carries. */
#define CAP_MQTT_LEAF_MAX 36   /* with its NUL; lumilang/state/<name> needs 32, and a name one too long must still arrive to be refused (1.4) */
#define CAP_MQTT_SUBS_MAX 10   /* lumilang-remote's seven (its rev included) and the link's own config/power, brightness and out/+ */

/* Subscribe `fn` to `disp/<id>/dn/<leaf>` at QoS 1, bounding a message at
 * `max` bytes. False for a leaf too long or a full table. */
bool cap_mqtt_subscribe(const char *leaf, size_t max, cap_mqtt_msg_fn fn);

/* Every subscription `fn` holds, dropped. */
void cap_mqtt_unsubscribe(cap_mqtt_msg_fn fn);

/* A message as its pieces arrive, nothing reassembled (1.1): on mqtt-link's
 * MQTT task, in order, `off` where the piece starts and `total` the whole
 * message's length; an empty message is one call with n == 0. `piece` NULL
 * means the message was dropped - over `max`, a gap, or the session lost
 * mid-message - and nothing more of it follows. @req CAP-6 */
typedef void (*cap_mqtt_piece_fn)(const char *leaf, const char *piece, size_t n,
                                  size_t off, size_t total);
bool cap_mqtt_subscribe_pieces(const char *leaf, size_t max, cap_mqtt_piece_fn fn);
void cap_mqtt_unsubscribe_pieces(cap_mqtt_piece_fn fn);

/* Inside a piece callback: the message is the broker replaying a retained
 * one (after a subscribe or reconnect), not a publish made while subscribed
 * (1.3). Holds across the pieces of one message. @req PLG-94 */
bool cap_mqtt_retained(void);

/* Queue `n` bytes for `disp/<id>/up/<leaf>`, in order behind every earlier
 * publish; enqueued by the MQTT task or the runtime's worker, so the caller
 * never waits on esp-mqtt's lock or a socket. False when offline, or when the
 * hand-off is full or out of memory (counted in up/health's `mqtt_drop`):
 * nothing is kept for a later connection. */
bool cap_mqtt_publish(const char *leaf, const char *bytes, size_t n, int qos,
                      bool retain);

/* Whether the broker session is up, and the device id topics are under. */
bool cap_mqtt_connected(void);
const char *cap_mqtt_id(void);

/* Where the connection is, for a screen a person reads (1.2). @req WEB-16 */
typedef enum {
    CAP_MQTT_UNSET,        /* no broker kept: the panel was never set up */
    CAP_MQTT_JOINING,      /* no network address yet this boot */
    CAP_MQTT_LOST,         /* had a network this boot, and has none now */
    CAP_MQTT_REACHING,     /* a network, and the broker not answered yet */
    CAP_MQTT_UP,
    CAP_MQTT_REFUSED,      /* the broker answered and said no */
    CAP_MQTT_FAILED,       /* the client would not start; waiting will not fix it */
} cap_mqtt_state_t;

/* `why`, when not NULL, gets the broker's refusal or the failure in words,
 * else NULL; the string lives as long as the state. */
cap_mqtt_state_t cap_mqtt_state(const char **why);

/* The broker line of the panel's own setup page, `scheme://login:password@address#claim` (1.5): kept for the next boot, or
 * false with no broker kept. `line` is changed. @req PROV-1 */
bool cap_mqtt_server_line_keep(char *line);

#endif
