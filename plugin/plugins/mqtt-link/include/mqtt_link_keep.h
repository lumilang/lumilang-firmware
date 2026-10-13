#pragma once
/* mqtt-link's provisioned broker in `keep` (DEV-16): the namespace, the keys
 * and what mqtt-link can hold of each, terminator included. Shared with a
 * provisioning console so it writes, and refuses, what mqtt-link reads. */
#define MQTT_LINK_KEEP_NS    "mqtt-link"
#define MQTT_LINK_KEEP_URI   "uri"    /* written last: marks it provisioned */
#define MQTT_LINK_KEEP_ID    "id"
#define MQTT_LINK_KEEP_PASS  "pass"   /* a keep secret */
#define MQTT_LINK_KEEP_CN    "cn"     /* the name the broker cert must carry */
#define MQTT_LINK_KEEP_CLAIM "claim"  /* a keep secret: proves an install link, until dn/claim */
#define MQTT_LINK_KEEP_GRANTED "ns"   /* the ident id the broker granted disp/<id>/ to (DEV-35) */
#define MQTT_LINK_KEEP_MOVED "moved"  /* the ident id whose username topics were emptied (DEV-35) */

#define MQTT_LINK_URI_MAX  96
#define MQTT_LINK_ID_MAX   32
#define MQTT_LINK_PASS_MAX 96
#define MQTT_LINK_CN_MAX   64
#define MQTT_LINK_CLAIM_MAX 48
