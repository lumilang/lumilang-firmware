#pragma once
#include <stdbool.h>

/* mqtt-link's provisioned broker in `keep` (DEV-16): the namespace, the keys
 * and what mqtt-link can hold of each, terminator included. Shared with a
 * provisioning console so it writes, and refuses, what mqtt-link reads. */
#define MQTT_LINK_KEEP_NS    "mqtt-link"
#define MQTT_LINK_KEEP_URI   "uri"    /* written last: marks it provisioned */
#define MQTT_LINK_KEEP_ID    "id"
#define MQTT_LINK_KEEP_PASS  "pass"   /* a keep secret */
#define MQTT_LINK_KEEP_CN    "cn"     /* the name the broker cert must carry; for wss:// `name:` or `pin:` (mqtt_link_tls.h) */
#define MQTT_LINK_KEEP_CLAIM "claim"  /* a keep secret: proves an install link, until dn/claim */
#define MQTT_LINK_KEEP_SERVER "server" /* the LAN server's id a join kept (PROV-2): only that server may move it */
#define MQTT_LINK_KEEP_PAIRING "pair"   /* a keep secret: the key that server proves before the panel dials it anew */
#define MQTT_LINK_KEEP_OWN   "own"    /* the address a person typed: while `uri` is it, that server may show designs and do nothing else. @req SEC-72 */
#define MQTT_LINK_KEEP_NAMESPACE "ns"   /* the ident id the panel answers under; the loader has no key code and reads it (DEV-40) */

#define MQTT_LINK_URI_MAX  96
#define MQTT_LINK_ID_MAX   32
#define MQTT_LINK_PASS_MAX 96
#define MQTT_LINK_CN_MAX   72   /* "pin:", 64 hex digits and the terminator */
#define MQTT_LINK_CLAIM_MAX 48
#define MQTT_LINK_NAMESPACE_MAX 33   /* an ident id (32 digits) and its terminator */

/* Whether `key` is out of mqtt-link's namespace now, also when it never was in it. */
bool mqtt_link_erased(const char *key);
/* The server kept goes, and all kept for it. */
bool mqtt_link_login_erase(void);
