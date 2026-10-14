/* @req OTA-11
 * @req OTA-13
 *
 * The chain-load order: one NVS string (all of it or none after a power cut),
 * the same text the CHAIN verb takes (board= names the board it is for, as RESTART does):
 *   src=url url=https://... version=V [size=N] [sha256=<hex>] [board=ID]
 *   src=topic size=N sha256=<hex> chunk=N version=V [board=ID]   (PANEL_MQTT_OTA builds only)
 * chainload.c is pure C for the host test; chainload_esp.c is the NVS side.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHAIN_NS        "chain"   /* NVS namespace the app and the loader share */
#define CHAIN_KEY_ORDER "next"    /* the order, text form above */
#define CHAIN_KEY_LAST  "last"    /* the loader's last outcome, for the app to report once */
#define CHAIN_LOADER_LABEL "loader"
#define CHAIN_APP_LABEL    "app"
#define CHAIN_LOADER_PROJECT "chainload"   /* the loader's esp_app_desc project_name */

#define CHAIN_URL_MAX   240               /* store_url_ok()'s own limit */
#define CHAIN_VER_MAX   32                /* esp_app_desc_t.version */
#define CHAIN_ID_MAX    33
#define CHAIN_TEXT_MAX  (CHAIN_URL_MAX + 192)
#define CHAIN_CHUNK_MIN 1024
#define CHAIN_CHUNK_MAX 65536

typedef enum { CHAIN_SRC_URL = 1, CHAIN_SRC_TOPIC = 2 } chain_src_t;

typedef struct {
    chain_src_t src;
    char     url[CHAIN_URL_MAX];
    uint32_t size;                 /* 0: unknown (url only) */
    bool     has_sha;
    uint8_t  sha[32];
    char     version[CHAIN_VER_MAX];
    char     board[CHAIN_ID_MAX];      /* the board the order names; checked by the verb, not stored as identity */
    uint32_t chunk;                /* topic only: payload bytes per retained chunk, offset prefix excluded */
} chain_order_t;

/* Whether this build can fetch from a broker topic at all. @req OTA-13 */
#ifdef PANEL_MQTT_OTA
#define CHAIN_HAS_TOPIC 1
#else
#define CHAIN_HAS_TOPIC 0
#endif

/* Parses the text form. On refusal `why` holds an operator sentence. */
bool chain_order_parse(const char *text, chain_order_t *out, char *why, size_t whyn);

/* The text form of `o`; false if it does not fit. Round-trips through parse. */
bool chain_order_format(const chain_order_t *o, char *out, size_t n);

/* Two orders are the same order. */
bool chain_order_same(const chain_order_t *a, const chain_order_t *b);

#if CHAIN_HAS_TOPIC
/* Chunks a topic order is split into. */
uint32_t chain_order_chunks(const chain_order_t *o);

/* "disp/<id>/dn/fw/<seq>": where retained chunk `seq` waits. */
bool chain_chunk_topic(const char *id, uint32_t seq, char *out, size_t n);
#endif

/* Lowercase hex of 32 bytes into out[65]. */
void chain_hex(const uint8_t sha[32], char out[65]);

#ifdef ESP_PLATFORM
#include "esp_err.h"
#include "esp_partition.h"

/* Both slots of a chain-load table, by label; false on any other table. */
bool chain_layout(const esp_partition_t **loader, const esp_partition_t **app);

/* The order in NVS. load: ESP_ERR_NOT_FOUND when there is none; a record that no longer parses is erased. */
esp_err_t chain_order_store(const chain_order_t *o);
esp_err_t chain_order_load(chain_order_t *o, char *why, size_t whyn);
esp_err_t chain_order_clear(void);

/* This board approved for a pushed image (NVS ota/push_ok, DEV-14's approval). */
bool chain_push_ok(void);

/* The loader's last outcome: set by the loader, read once and erased by the app. */
esp_err_t chain_last_set(const char *line);
bool chain_last_take(char *out, size_t n);

/* Store `o` and point otadata at the loader; the caller restarts. On failure the order is cleared and `why` says why. */
esp_err_t chain_handover(const chain_order_t *o, char *why, size_t whyn);
#endif
