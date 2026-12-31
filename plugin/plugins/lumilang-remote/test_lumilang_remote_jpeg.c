/* host-def: -DIMAGE_DECODE_SOFTWARE=1 */
/* @req HW-282. A software-decoder chip asks a camera for JPEG with PSRAM, raw without; a bad body leaves the glass.
 * The decoder is faked (panel/components/image_decode/test has it); the header probe is the real one.
 *
 *     python3 plugin/host/harness.py test lumilang-remote
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakes.h"
#include "hostplug.h"
#include "image_decode.h"
#include "plug.h"

#include "test_lumilang_remote_common.h"

#define PICTURE "../../../panel/test/fixtures/jpeg/viewer_420_64x48.jpg"   /* from the host's fixture root */
#define FRAME_BYTES (12 + 64 * 48 * 2)

static bool s_decoder_refuses, s_decoder_starved;
static int s_decodes;

image_decode_status_t image_decode_jpeg_into(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info,
                                             uint16_t *pixels)
{
    s_decodes++;
    hp_check(length > 4 && jpeg[0] == 0xFF && jpeg[1] == 0xD8, "the decoder gets the whole body");
    if (s_decoder_starved) return IMAGE_DECODE_NO_MEMORY;
    if (s_decoder_refuses) return IMAGE_DECODE_UNSUPPORTED;
    for (size_t at = 0; at < (size_t) info->width * info->height; at++) pixels[at] = 0x1234;
    return IMAGE_DECODE_OK;
}

static uint32_t s_slot = 3;   /* another camera after each JPEG refused: that one is asked for raw from then on */
static size_t s_room = SIZE_MAX, s_put_bytes;
static int s_puts, s_held;
static uint8_t s_header[12];
static uint16_t s_first_pixel;
static uint8_t *s_glass;   /* the frame on the glass, lent when a second does not fit */
static size_t s_glass_bytes;

static bool t_want(size_t i, plug_image_want_t *out)
{
    if (i) return false;
    *out = (plug_image_want_t) { .slot = s_slot, .src = "http://192.168.1.20/api/lumilang/camera/tok", .w = 96, .h = 64 };
    return true;
}

static void *t_begin(size_t bytes)
{
    if (bytes > s_room) return NULL;
    s_held++;
    return malloc(bytes);
}

static void *t_lend(uint32_t slot, size_t *bytes)
{
    *bytes = s_glass_bytes;
    return slot == s_slot ? s_glass : NULL;
}

static void t_abandon(void *image)
{
    if (!image || image == s_glass) return;
    s_held--;
    free(image);
}

static bool t_put(uint32_t slot, void *image, size_t bytes)
{
    (void) slot;
    s_puts++;
    s_put_bytes = bytes;
    if (bytes) {
        memcpy(s_header, image, sizeof s_header);
        memcpy(&s_first_pixel, (uint8_t *) image + 12, sizeof s_first_pixel);
    }
    t_abandon(image);
    return true;
}

static const plug_image_ops_t t_ops = { .want = t_want, .begin = t_begin, .lend = t_lend, .put = t_put,
                                        .abandon = t_abandon };

static void fetch_round(int wait_ms)
{
    hp_advance_ms(wait_ms);
    hp_tick();
    hp_settle(1000);
    hp_tick();
}

static void serve(const char *etag)
{
    fake_https_reset();
    fake_https_fixture("/api/lumilang/camera/", PICTURE);
    fake_https_etag(etag);
}

static void too_long(void)
{
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 300000);
    fetch_round(70000);
    hp_check(strstr(fake_https_last_url(), "&fmt=jpeg") != NULL, "another camera is asked for JPEG");
    fetch_round(70000);
    hp_check(strstr(fake_https_last_url(), "&fmt=raw") != NULL, "and for raw once its JPEG was over 256 KiB");
    hp_eq_int(s_puts, 2, "which is put");
    s_puts = 1;
    s_slot++;
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    fake_tcp_resolves("192.168.1.20", "192.168.1.20");
    hp_boot();
    pass();
    fake_mqtt_connect();
    handed_off();
    plug_set_image_ops(&t_ops);
    fake_heap_spiram_free = 8u << 20;
    hp_open("lumilang-remote");
    handed_off();

    serve("\"a\"");
    fetch_round(1000);
    hp_check(strstr(fake_https_last_url(), "?w=96&h=64&fmt=jpeg") != NULL, "asked as JPEG at the drawn box: %s",
             fake_https_last_url());
    hp_eq_int(s_puts, 1, "the picture is put");
    hp_eq_int((long) s_put_bytes, FRAME_BYTES, "as a 64x48 RGB565 image");
    static const uint8_t expected[12] = { 0x19, 0x12, 0, 0, 64, 0, 48, 0, 128, 0, 0, 0 };
    hp_check(!memcmp(s_header, expected, sizeof expected), "with LVGL's header");
    hp_eq_int(s_first_pixel, 0x1234, "and the decoder's pixels behind it");

    fetch_round(5000);
    hp_eq_str(fake_https_last_header(), "If-None-Match: \"a\"", "the frame's ETag is kept");
    hp_eq_int(s_puts, 1, "a 304 is not decoded or put");
    hp_eq_int(s_decodes, 1, "once");

    serve("\"b\"");
    fake_https_truncate_after(100);
    fetch_round(70000);
    hp_eq_int(s_puts, 1, "a body cut short leaves the glass");
    hp_eq_int(s_decodes, 1, "and is not decoded");

    serve("\"c\"");
    s_decoder_refuses = true;
    int publishes = fake_mqtt_publish_count();
    fetch_round(70000);
    s_decoder_refuses = false;
    hp_eq_int(s_puts, 1, "a picture the decoder refuses is not put");
    hp_check(fake_mqtt_publish_count() > publishes && strstr(last(), "\"why\":\"jpeg\""), "and is reported (%s)", last());
    s_slot++;

    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", 500);
    fake_https_etag("\"d\"");
    fetch_round(70000);
    hp_eq_int(s_puts, 1, "a body that is no JPEG is not put");
    s_slot++;
    too_long();

    /* One frame's room: the one on the glass is written in place, and dropped when the decoder fails in it. */
    s_glass_bytes = 12 + 96 * 64 * 2;
    s_glass = calloc(1, s_glass_bytes);
    s_room = 0;
    serve("\"e\"");
    fetch_round(70000);
    hp_eq_int(s_puts, 2, "with no second frame the lent one takes it");
    hp_eq_int((long) s_put_bytes, FRAME_BYTES, "whole");
    serve("\"n\"");
    s_decoder_starved = true;
    publishes = fake_mqtt_publish_count();
    fetch_round(70000);
    s_decoder_starved = false;
    hp_eq_int(s_puts, 2, "no memory for the decoder leaves the lent frame on the glass");
    hp_check(fake_mqtt_publish_count() > publishes && strstr(last(), "\"why\":\"no_room\""), "and says no_room (%s)", last());
    serve("\"f\"");
    s_decoder_refuses = true;
    fetch_round(70000);
    s_decoder_refuses = false;
    hp_check(strstr(fake_https_last_url(), "&fmt=jpeg") != NULL, "a decoder short of memory once is asked again as JPEG");
    hp_eq_int(s_puts, 3, "a failed decode in place hands the frame back");
    hp_eq_int((long) s_put_bytes, 0, "as no picture");
    hp_eq_int(s_held, 0, "every frame begun was put or given back");
    s_slot++;

    s_room = SIZE_MAX;
    fake_heap_internal_free = PLUG_HEAP_RESERVE + 500;   /* room for the job, none for the body */
    serve("\"g\"");
    fetch_round(70000);
    hp_eq_int(s_puts, 4, "with PSRAM the body needs no internal RAM");

    fake_heap_spiram_free = 0;   /* an M5Dial: the decoder's chip, no PSRAM */
    fake_heap_internal_free = SIZE_MAX;
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", FRAME_BYTES);
    fake_https_etag("\"h\"");
    int decodes = s_decodes;
    fetch_round(70000);
    hp_check(strstr(fake_https_last_url(), "?w=96&h=64&fmt=raw") != NULL, "without PSRAM asked as raw: %s",
             fake_https_last_url());
    hp_eq_int(s_puts, 5, "the raw frame is put");
    hp_eq_int((long) s_put_bytes, FRAME_BYTES, "as served");
    hp_eq_int(s_decodes, decodes, "and nothing is decoded");

    plug_set_image_ops(NULL);
    free(s_glass);
    return hp_done("lumilang-remote camera frames as JPEG (plugin)");
}
