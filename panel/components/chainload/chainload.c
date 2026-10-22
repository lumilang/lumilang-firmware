/* @req OTA-11
 * @req OTA-13
 * @req OTA-15
 * @req OTA-2
 */
#include "chainload.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../main/store_url.h"   /* links from the image: panel/main in the app, loader/main in the loader */

static int nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char) (c | 0x20);
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

static bool unhex(const char *text, size_t length, uint8_t out[32])
{
    for (size_t byte_index = 0; length == 64 && byte_index < 32; byte_index++) {
        int high = nibble(text[2 * byte_index]), low = nibble(text[2 * byte_index + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[byte_index] = (uint8_t) (high << 4 | low);
    }
    return length == 64;
}

void chain_hex(const uint8_t sha[32], char out[65])
{
    for (int byte_index = 0; byte_index < 32; byte_index++) {
        snprintf(out + 2 * byte_index, 3, "%02x", sha[byte_index]);
    }
}

static bool decimal(const char *value, size_t length, uint32_t *out)
{
    if (length == 0 || length > 10) {
        return false;
    }
    uint64_t x = 0;
    for (size_t digit_index = 0; digit_index < length; digit_index++) {
        if (value[digit_index] < '0' || value[digit_index] > '9') {
            return false;
        }
        x = x * 10 + (uint64_t) (value[digit_index] - '0');
    }
    if (x > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t) x;
    return true;
}

static bool copy(char *destination, size_t cap, const char *value, size_t length)
{
    if (length == 0 || length >= cap) {
        return false;
    }
    memcpy(destination, value, length);
    destination[length] = '\0';
    return true;
}

#define REFUSE(...) do { snprintf(why, why_size, __VA_ARGS__); return false; } while (0)

typedef bool (*field_parser)(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size);

static bool parse_source(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (length == 3 && !memcmp(value, "url", 3)) {
        order->src = CHAIN_SRC_URL;
        return true;
    }
    if (length == 5 && !memcmp(value, "topic", 5)) {
#if CHAIN_HAS_TOPIC
        order->src = CHAIN_SRC_TOPIC;
        return true;
#else
        REFUSE("this is a release build: it fetches only from an https url, never from a broker topic");
#endif
    }
    REFUSE("src is url or topic");
}

static bool parse_url(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!copy(order->url, sizeof(order->url), value, length)) {
        REFUSE("url is empty or longer than %d", CHAIN_URL_MAX - 1);
    }
    return true;
}

static bool parse_size(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!decimal(value, length, &order->size) || order->size == 0) {
        REFUSE("size is a positive byte count");
    }
    return true;
}

static bool parse_sha256(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!unhex(value, length, order->sha)) {
        REFUSE("sha256 is 64 hex characters");
    }
    order->has_sha = true;
    return true;
}

static bool parse_version(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!copy(order->version, sizeof(order->version), value, length)) {
        REFUSE("version is 1 to %d characters", CHAIN_VER_MAX - 1);
    }
    return true;
}

static bool parse_chunk(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!decimal(value, length, &order->chunk) || order->chunk < CHAIN_CHUNK_MIN || order->chunk > CHAIN_CHUNK_MAX) {
        REFUSE("chunk is %d..%d bytes", CHAIN_CHUNK_MIN, CHAIN_CHUNK_MAX);
    }
    return true;
}

static bool parse_board(chain_order_t *order, const char *value, size_t length, char *why, size_t why_size)
{
    if (!copy(order->board, sizeof(order->board), value, length)) {
        REFUSE("board is 1 to %d characters", CHAIN_ID_MAX - 1);
    }
    return true;
}

static const struct { const char *key; field_parser parse; } FIELDS[] = {
    {"src", parse_source}, {"url", parse_url}, {"size", parse_size}, {"sha256", parse_sha256},
    {"version", parse_version}, {"chunk", parse_chunk}, {"board", parse_board},
};

static bool field(chain_order_t *order, const char *key, size_t key_length, const char *value, size_t value_length, char *why, size_t why_size)
{
    for (size_t field_index = 0; field_index < sizeof(FIELDS) / sizeof(FIELDS[0]); field_index++) {
        if (strlen(FIELDS[field_index].key) == key_length && !memcmp(FIELDS[field_index].key, key, key_length)) {
            return FIELDS[field_index].parse(order, value, value_length, why, why_size);
        }
    }
    REFUSE("unknown key '%.*s'", (int) key_length, key);
}

/* Whether the fields together make an order one source can carry out. */
static bool complete(const chain_order_t *order, char *why, size_t why_size)
{
    if (!order->version[0]) {
        REFUSE("an order names the version it installs: the image is held to it, and an older one is refused");
    }
    if (order->src == CHAIN_SRC_URL) {
        if (!order->url[0] || order->chunk) {
            REFUSE("src=url needs url= and takes no chunk=");
        }
        return true;
    }
    if (order->src == CHAIN_SRC_TOPIC) {
        if (order->url[0] || !order->size || !order->has_sha || !order->chunk) {
            REFUSE("src=topic needs size, sha256 and chunk, and takes no url: nothing else says when the image is whole");
        }
        return true;
    }
    REFUSE("no src: src=url url=https://...");
}

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool chain_order_parse(const char *text, chain_order_t *order, char *why, size_t why_size)
{
    memset(order, 0, sizeof(*order));
    if (why && why_size) {
        why[0] = '\0';
    }
    if (!text || strlen(text) >= CHAIN_TEXT_MAX) {
        REFUSE("an order is at most %d characters", CHAIN_TEXT_MAX - 1);
    }
    for (const char *p = text; *p;) {
        while (space(*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *eq = p;
        while (*eq && *eq != '=' && !space(*eq)) {
            eq++;
        }
        if (*eq != '=') {
            REFUSE("'%.*s' is not key=value", (int) (eq - p), p);
        }
        const char *end = eq + 1;
        while (*end && !space(*end)) {
            end++;
        }
        if (!field(order, p, (size_t) (eq - p), eq + 1, (size_t) (end - eq - 1), why, why_size)) {
            return false;
        }
        p = end;
    }
    return complete(order, why, why_size);
}

bool chain_order_format(const chain_order_t *order, char *out, size_t out_size)
{
    if (order->src != CHAIN_SRC_URL && order->src != CHAIN_SRC_TOPIC) {
        return false;
    }
    char head[CHAIN_URL_MAX + 16], size[24] = "", sha[80] = "", ver[CHAIN_VER_MAX + 16] = "";
    if (order->src == CHAIN_SRC_URL) {
        snprintf(head, sizeof(head), "src=url url=%s", order->url);
    } else {
        snprintf(head, sizeof(head), "src=topic chunk=%u", (unsigned) order->chunk);
    }
    if (order->size) {
        snprintf(size, sizeof(size), " size=%u", (unsigned) order->size);
    }
    if (order->has_sha) {
        char hex[65];
        chain_hex(order->sha, hex);
        snprintf(sha, sizeof(sha), " sha256=%s", hex);
    }
    if (order->version[0]) {
        snprintf(ver, sizeof(ver), " version=%s", order->version);
    }
    char board[CHAIN_ID_MAX + 8] = "";
    if (order->board[0]) {
        snprintf(board, sizeof(board), " board=%s", order->board);
    }
    int written = snprintf(out, out_size, "%s%s%s%s%s", head, size, sha, ver, board);
    return written > 0 && (size_t) written < out_size;
}

bool chain_order_same(const chain_order_t *a, const chain_order_t *b)
{
    return !memcmp(a, b, sizeof(*a));   /* parse zeroes the struct first, so padding compares equal */
}

#if CHAIN_HAS_TOPIC
uint32_t chain_order_chunks(const chain_order_t *order)
{
    return order->chunk ? (order->size + order->chunk - 1) / order->chunk : 0;
}

bool chain_chunk_topic(const char *id, uint32_t sequence, char *out, size_t length)
{
    int written = snprintf(out, length, "disp/%s/dn/fw/%u", id, (unsigned) sequence);
    return written > 0 && (size_t) written < length;
}
#endif

bool chain_loader_order_parse(const char *text, chain_order_t *order, char *why, size_t why_size)
{
    if (!chain_order_parse(text, order, why, why_size)) {
        return false;
    }
    if (order->src != CHAIN_SRC_URL || !order->size || !order->has_sha) {
        REFUSE("LOADER is src=url with size and sha256: the probe is erased only for bytes already named");
    }
    return true;
}

bool chain_slot_writable(bool slot_running, bool on_probation, char *why, size_t why_size)
{
    if (slot_running) {
        REFUSE("that slot is the running image");
    }
    if (on_probation) {
        REFUSE("the running image is on probation and would roll back to that slot: try again once it is confirmed");
    }
    return true;
}

/* esptool's layout: image header, first segment header, then esp_app_desc_t. */
enum { CHIP_AT = 12, DESC_AT = 24 + 8, NUMBER_AT = DESC_AT + 4, VERSION_AT = DESC_AT + 16, PROJECT_AT = DESC_AT + 48 };

static uint32_t little_endian_word(const uint8_t *at)
{
    return (uint32_t) at[0] | (uint32_t) at[1] << 8 | (uint32_t) at[2] << 16 | (uint32_t) at[3] << 24;
}

/* A descriptor string: at most 31 bytes, terminated or not. */
static void field_text(char out[CHAIN_VER_MAX], const uint8_t *at)
{
    memcpy(out, at, CHAIN_VER_MAX - 1);
    out[CHAIN_VER_MAX - 1] = '\0';
}

bool chain_head_ok(const uint8_t *head, bool loader_slot, uint16_t chip_id, const char *version,
                   char *why, size_t why_size)
{
    if (head[0] != 0xE9) {
        REFUSE("not an application image (first byte 0x%02x)", head[0]);
    }
    uint16_t chip = (uint16_t) (head[CHIP_AT] | head[CHIP_AT + 1] << 8);
    if (chip != chip_id) {
        REFUSE("the image is for chip id %u and this chip is %u", chip, chip_id);
    }
    if (little_endian_word(head + DESC_AT) != 0xABCD5432) {
        REFUSE("no app descriptor where one has to be");
    }
    char project[CHAIN_VER_MAX], image_version[CHAIN_VER_MAX];
    field_text(project, head + PROJECT_AT);
    field_text(image_version, head + VERSION_AT);
    bool loader = !strcmp(project, CHAIN_LOADER_PROJECT);
    if (loader_slot && !loader) {
        REFUSE("the loader slot takes the loader, and that image is %s", project);
    }
    if (!loader_slot && loader) {
        REFUSE("that image is a loader, not an app");
    }
    if (version && version[0] && strcmp(image_version, version)) {
        REFUSE("the image says %s, the order said %s", image_version, version);
    }
    return true;
}

bool chain_head_number_ok(const uint8_t *head, uint32_t running, uint32_t kept, char *why, size_t why_size)
{
    uint32_t number = little_endian_word(head + NUMBER_AT);
    if (!store_build_number_ok(number, running, kept)) {
        REFUSE("build %u was built before the newest image this panel ran (%u)", (unsigned) number,
               (unsigned) (running > kept ? running : kept));
    }
    return true;
}
