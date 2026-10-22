/* @req OTA-11
 * @req OTA-13
 * @req OTA-15
 * @req OTA-2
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
#define CHAIN_HEAD_BYTES     288           /* image header, first segment header, esp_app_desc_t */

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
bool chain_order_parse(const char *text, chain_order_t *out, char *why, size_t why_size);

/* The text form of `o`; false if it does not fit. Round-trips through parse. */
bool chain_order_format(const chain_order_t *order, char *out, size_t out_size);

/* Two orders are the same order. */
bool chain_order_same(const chain_order_t *a, const chain_order_t *b);

#if CHAIN_HAS_TOPIC
/* Chunks a topic order is split into. */
uint32_t chain_order_chunks(const chain_order_t *order);

/* "disp/<id>/dn/fw/<sequence>": where retained chunk `sequence` waits. */
bool chain_chunk_topic(const char *id, uint32_t sequence, char *out, size_t out_size);
#endif

/* Lowercase hex of 32 bytes into out[65]. */
void chain_hex(const uint8_t sha[32], char out[65]);

/* LOADER's order: the CHAIN grammar, src=url only, size and sha256 required. */
bool chain_loader_order_parse(const char *text, chain_order_t *out, char *why, size_t why_size);

/* A slot may be written unless it is running, or the running image is on probation (it rolls back there). */
bool chain_slot_writable(bool slot_running, bool on_probation, char *why, size_t why_size);

/* The first CHAIN_HEAD_BYTES of an image, judged before anything is erased: an app for `chip_id`,
 * the loader exactly when `loader_slot`, at `version` when one is given. */
bool chain_head_ok(const uint8_t *head, bool loader_slot, uint16_t chip_id, const char *version,
                   char *why, size_t why_size);

/* The head's build number (esp_app_desc_t.secure_version) held to store_build_number_ok() against the app it
 * replaces (`running`) and the floor kept in NVS. @req OTA-2 */
bool chain_head_number_ok(const uint8_t *head, uint32_t running, uint32_t kept, char *why, size_t why_size);

#ifdef ESP_PLATFORM
#include "esp_err.h"
#include "esp_partition.h"

/* Both slots of a chain-load table, by label; false on any other table. */
bool chain_layout(const esp_partition_t **loader, const esp_partition_t **app);

/* The order in NVS. load: ESP_ERR_NOT_FOUND when there is none; a record that no longer parses is erased. */
esp_err_t chain_order_store(const chain_order_t *order);
esp_err_t chain_order_load(chain_order_t *order, char *why, size_t why_size);
esp_err_t chain_order_clear(void);

/* This board approved for a pushed image (NVS ota/push_ok, DEV-14's approval). */
bool chain_push_ok(void);

/* The build floor panel_ota.c keeps (NVS ota/floor); 0 when none. @req OTA-2 */
uint32_t chain_kept_floor(void);

/* The loader's last outcome: set by the loader, read once and erased by the app. */
esp_err_t chain_last_set(const char *line);
bool chain_last_take(char *out, size_t n);

/* Store `o` and point otadata at the loader; the caller restarts. On failure the order is cleared and `why` says why.
 * Refused while the loader slot holds anything but the loader (a probe would boot with the order pending). */
esp_err_t chain_handover(const chain_order_t *order, char *why, size_t why_size);

/* What the loader slot holds: its project ("empty" when no image) and version ("" then). */
void chain_loader_held(char project[CHAIN_VER_MAX], char version[CHAIN_VER_MAX]);

/* The image sink: every byte into `slot` as it arrives. The head is held back and judged by chain_head_ok()
 * before the erase, and written last, so the slot holds an image only once all of it passed. Never touches otadata. */
typedef struct chain_sink chain_sink_t;
/* NULL, with `why`, when the slot may not be written or the size does not fit it. */
chain_sink_t *chain_sink_begin(const esp_partition_t *slot, uint32_t size, const chain_order_t *order,
                               char *why, size_t why_size);
bool chain_sink_write(chain_sink_t *sink, const void *data, size_t length, char *why, size_t why_size);
uint32_t chain_sink_written(const chain_sink_t *sink);
/* Length, sha256 (when ordered), then the head, then image validation (and signature in a signed build).
 * True with the image's version in `why`. Frees the sink either way. */
bool chain_sink_end(chain_sink_t *sink, char *why, size_t why_size);
/* Drops the transfer and frees the sink; the slot is left with no image. NULL is a no-op. */
void chain_sink_abort(chain_sink_t *sink);

/* GET order->url into `slot` through a sink; the caller checks the url first (store_fw_url_ok).
 * `progress` (may be NULL) is called at each 10 %. True with the image's version in `why`. */
bool chain_fetch_url(const esp_partition_t *slot, const chain_order_t *order,
                     void (*progress)(uint32_t done, uint32_t total), char *why, size_t why_size);
#endif
