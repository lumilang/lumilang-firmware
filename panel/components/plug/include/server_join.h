/* What a panel's pairing has to show: the capability `mqtt` says it (cap_mqtt.h), the core's screen words it
 * (panel/main/ui_server.c). Types alone, so a core built without the capability still compiles. @req PROV-2 @req UI-212 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAP_MQTT_ADDRESS_MAX 96   /* a person's own MQTT server's address (cap_mqtt_own_address()) */

typedef enum {
    CAP_MQTT_JOIN_LOOKING,
    CAP_MQTT_JOIN_NO_NETWORK,    /* no Wi-Fi: it goes on once that is back */
    CAP_MQTT_JOIN_NOTHING,       /* no server answered yet; it keeps looking */
    CAP_MQTT_JOIN_OUTDATED,      /* those that did cannot check a code the way this panel does */
    CAP_MQTT_JOIN_CONNECTING,
    CAP_MQTT_JOIN_UNREACHABLE,   /* no server found answers a connection; it keeps trying */
    CAP_MQTT_JOIN_CODE,
    CAP_MQTT_JOIN_WRONG_CODE,    /* a wrong one was typed; the same code stands */
    CAP_MQTT_JOIN_NEW_CODE,      /* the third wrong one: another code stands */
    CAP_MQTT_JOIN_LOST,          /* every server went away with the code up; it keeps trying */
    CAP_MQTT_JOIN_JOINED,
    CAP_MQTT_JOIN_EXPIRED,
    CAP_MQTT_JOIN_REFUSED,       /* every server refused the panel, or the login could not be kept */
    CAP_MQTT_JOIN_TYPING,        /* the person types an address */
    CAP_MQTT_JOIN_MISTYPED,      /* what they typed is no address */
    CAP_MQTT_JOIN_PHASES
} cap_mqtt_join_phase_t;
#define CAP_MQTT_JOIN_CODE_S 600   /* how long a code stands */

typedef struct {
    cap_mqtt_join_phase_t phase;
    char server[48];             /* the only server's name, JSON-safe; "" with none or several */
    char code[7];                /* the code for the glass and nothing else, else "" @req SEC-36 */
    uint16_t seconds_left;       /* until that code expires, else 0 */
    bool design;                 /* paired, and the server's first design is here: the screen may go on at once */
} cap_mqtt_join_t;
