/* @req OTA-11
 * @req OTA-13
 * @req OTA-15
 * @req OTA-2
 *
 * The chain-load order's text form, and what may be written into a slot. Built twice by CI: plain (a release build,
 * where src=topic must be refused) and with -DPANEL_MQTT_OTA (a dev build), each linked with ../main/store_url.c.
 */
#include <stdio.h>
#include <string.h>

#include "chainload.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SHA "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"

static void url_round_trip(void)
{
    chain_order_t o, p;
    char why[160], text[CHAIN_TEXT_MAX];
    CHECK(chain_order_parse("src=url url=https://h/x/panel.bin size=2097152 sha256=" SHA " version=0.1.2+ab.c3 board=lab-x",
                            &o, why, sizeof(why)));
    CHECK(o.src == CHAIN_SRC_URL && o.size == 2097152 && o.has_sha && o.sha[1] == 0x11);
    CHECK(!strcmp(o.url, "https://h/x/panel.bin") && !strcmp(o.version, "0.1.2+ab.c3"));
    CHECK(chain_order_format(&o, text, sizeof(text)));
    CHECK(chain_order_parse(text, &p, why, sizeof(why)));
    CHECK(chain_order_same(&o, &p) && !strcmp(p.board, "lab-x"));
    /* size and sha256 are optional for a url: the signature and the image's own hash still bind it */
    CHECK(chain_order_parse("src=url url=https://h/p.bin version=1\n", &o, why, sizeof(why)));
    CHECK(o.size == 0 && !o.has_sha && !chain_order_same(&o, &p));
}

static void refusals(void)
{
    chain_order_t o;
    char why[160];
    const char *bad[] = {
        "", "url=https://h/p.bin", "src=url", "src=ftp url=x", "src=url url=https://h size=0 version=1",
        "src=url url=https://h size=4294967296 version=1", "src=url url=https://h sha256=abc version=1",
        "src=url url=https://h sha256=" SHA "0 version=1", "src=url url=https://h colour=red version=1",
        "src=url url=https://h chunk=4096 version=1", "src=url url", "src=url version=0123456789012345678901234567890123 url=https://h",
        "src=url url=https://h/p.bin", "src=url url=https://h version=1 board=0123456789012345678901234567890123",
    };
    for (size_t order_index = 0; order_index < sizeof(bad) / sizeof(bad[0]); order_index++) {
        CHECK(!chain_order_parse(bad[order_index], &o, why, sizeof(why)));
        CHECK(why[0] != '\0');
    }
    char big[CHAIN_TEXT_MAX + 8];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    memcpy(big, "src=url url=", 12);
    CHECK(!chain_order_parse(big, &o, why, sizeof(why)));
}

static void topic(void)
{
    chain_order_t o;
    char why[160];
    bool ok = chain_order_parse("src=topic size=10000 sha256=" SHA " chunk=4096 version=1", &o, why, sizeof(why));
#if CHAIN_HAS_TOPIC
    CHECK(ok && o.src == CHAIN_SRC_TOPIC && chain_order_chunks(&o) == 3);
    char t[64];
    CHECK(chain_chunk_topic("lab-x", 2, t, sizeof(t)) && !strcmp(t, "disp/lab-x/dn/fw/2"));
    CHECK(!chain_order_parse("src=topic size=10000 chunk=4096 version=1", &o, why, sizeof(why)));
    CHECK(!chain_order_parse("src=topic size=10000 sha256=" SHA " chunk=100 version=1", &o, why, sizeof(why)));
    CHECK(!chain_order_parse("src=topic size=1 sha256=" SHA " chunk=4096 version=1 url=https://h", &o, why, sizeof(why)));
#else
    CHECK(!ok && strstr(why, "release build"));   /* @req OTA-13 */
#endif
}

static void loader_orders(void)
{
    chain_order_t order;
    char why[160];
    CHECK(chain_loader_order_parse("src=url url=https://h/chainload.bin size=856064 sha256=" SHA " version=0.2.0 board=lab-x",
                                   &order, why, sizeof(why)));
    CHECK(order.size == 856064 && order.has_sha && !strcmp(order.board, "lab-x"));
    const char *bad[] = {
        "src=url url=https://h/chainload.bin sha256=" SHA " version=0.2.0 board=lab-x",
        "src=url url=https://h/chainload.bin size=856064 version=0.2.0 board=lab-x",
        "src=url url=https://h/chainload.bin version=0.2.0 board=lab-x",
        "src=url size=856064 sha256=" SHA " version=0.2.0",
    };
    for (size_t index = 0; index < sizeof(bad) / sizeof(bad[0]); index++) {
        CHECK(!chain_loader_order_parse(bad[index], &order, why, sizeof(why)) && why[0]);
    }
#if CHAIN_HAS_TOPIC
    CHECK(!chain_loader_order_parse("src=topic size=10000 sha256=" SHA " chunk=4096 version=1", &order, why, sizeof(why)));
    CHECK(strstr(why, "src=url") != NULL);
#endif
}

static void slot_writable(void)
{
    char why[160];
    CHECK(chain_slot_writable(false, false, why, sizeof(why)));
    CHECK(!chain_slot_writable(true, false, why, sizeof(why)) && strstr(why, "running"));
    CHECK(!chain_slot_writable(false, true, why, sizeof(why)) && strstr(why, "probation"));
}

/* An image head as esptool lays it out: header, first segment header, esp_app_desc_t. */
static void make_head(uint8_t head[CHAIN_HEAD_BYTES], uint16_t chip, const char *project, const char *version)
{
    memset(head, 0, CHAIN_HEAD_BYTES);
    head[0] = 0xE9;
    head[12] = (uint8_t) chip;
    head[13] = (uint8_t) (chip >> 8);
    static const uint8_t magic[4] = {0x32, 0x54, 0xCD, 0xAB};
    memcpy(head + 32, magic, 4);
    strncpy((char *) head + 48, version, 32);
    strncpy((char *) head + 80, project, 32);
}

static void heads(void)
{
    uint8_t head[CHAIN_HEAD_BYTES];
    char why[160];
    make_head(head, 5, "chainload", "0.2.0");
    CHECK(chain_head_ok(head, true, 5, "0.2.0", why, sizeof(why)));
    CHECK(!chain_head_ok(head, false, 5, "0.2.0", why, sizeof(why)) && strstr(why, "a loader, not an app"));
    CHECK(!chain_head_ok(head, true, 9, "0.2.0", why, sizeof(why)) && strstr(why, "chip"));
    CHECK(!chain_head_ok(head, true, 5, "0.2.1", why, sizeof(why)) && strstr(why, "the order said 0.2.1"));
    make_head(head, 5, "board-probe", "0.2.0");
    CHECK(!chain_head_ok(head, true, 5, "0.2.0", why, sizeof(why)) && strstr(why, "board-probe"));
    make_head(head, 5, "panel", "1.0.0");
    CHECK(chain_head_ok(head, false, 5, "1.0.0", why, sizeof(why)));
    CHECK(!chain_head_ok(head, true, 5, "1.0.0", why, sizeof(why)) && strstr(why, "panel"));
    head[33] = 0;
    CHECK(!chain_head_ok(head, false, 5, "1.0.0", why, sizeof(why)) && strstr(why, "descriptor"));
    make_head(head, 5, "panel", "1.0.0");
    head[0] = 0xFF;
    CHECK(!chain_head_ok(head, false, 5, "1.0.0", why, sizeof(why)) && strstr(why, "0xff"));
    /* a 32-byte project with no terminator is read as its first 31 bytes, never past the field */
    make_head(head, 5, "chainloadXXXXXXXXXXXXXXXXXXXXXXX", "1.0.0");
    memset(head + 112, 'Y', 16);
    CHECK(!chain_head_ok(head, true, 5, "1.0.0", why, sizeof(why)) && !strstr(why, "Y"));
}

static void stamp_number(uint8_t head[CHAIN_HEAD_BYTES], uint32_t number)
{
    for (int byte_index = 0; byte_index < 4; byte_index++) {
        head[36 + byte_index] = (uint8_t) (number >> (8 * byte_index));
    }
}

/* The replay floor: the app slot's number and the NVS floor, through store_url.c's rule. @req OTA-2 */
static void build_numbers(void)
{
    uint8_t head[CHAIN_HEAD_BYTES];
    char why[160];
    make_head(head, 5, "panel", "1.0.0");
    stamp_number(head, 199);
    CHECK(!chain_head_number_ok(head, 200, 0, why, sizeof(why)) && strstr(why, "build 199") && strstr(why, "(200)"));
    CHECK(!chain_head_number_ok(head, 0, 200, why, sizeof(why)) && strstr(why, "(200)"));
    CHECK(!chain_head_number_ok(head, 150, 300, why, sizeof(why)) && strstr(why, "(300)"));
    stamp_number(head, 200);
    CHECK(chain_head_number_ok(head, 200, 200, why, sizeof(why)));
    stamp_number(head, 201);
    CHECK(chain_head_number_ok(head, 200, 150, why, sizeof(why)));
    stamp_number(head, 0x01000000);
    CHECK(chain_head_number_ok(head, 0x00FFFFFF, 0, why, sizeof(why)));   /* the high byte is read, not dropped */
    stamp_number(head, 0);
    CHECK(chain_head_number_ok(head, 0, 0, why, sizeof(why)) && !chain_head_number_ok(head, 1, 0, why, sizeof(why)));
}

int main(void)
{
    url_round_trip();
    refusals();
    topic();
    loader_orders();
    slot_writable();
    heads();
    build_numbers();
    printf("test_chainload (%s): %s\n", CHAIN_HAS_TOPIC ? "dev" : "release", fails ? "FAIL" : "ok");
    return fails != 0;
}
