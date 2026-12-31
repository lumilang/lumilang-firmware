/* host-def: -DIMAGE_DECODE_SOFTWARE=1 */
/* @req PLG-191. The connection the camera links share: open from one frame to the next, closed when none is wanted soon,
 * never on a board without PSRAM; and how several cameras, and one whose JPEG cannot be unpacked, are asked for.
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
#define FRAME_BYTES (12 + 96 * 64 * 2)

static bool s_decoder_refuses;

image_decode_status_t image_decode_jpeg_into(const uint8_t *jpeg, size_t length, const image_jpeg_info_t *info, uint16_t *pixels)
{
    (void) jpeg, (void) length;
    if (s_decoder_refuses) return IMAGE_DECODE_HARDWARE;
    memset(pixels, 0, (size_t) info->width * info->height * 2);
    return IMAGE_DECODE_OK;
}

static size_t s_cameras;
static uint16_t s_width = 96;
static const char *s_links[2] = { "https://ha.lan:8123/api/lumilang/camera/one", "https://ha.lan:8123/api/lumilang/camera/two" };

static bool t_want(size_t i, plug_image_want_t *out)
{
    if (i >= s_cameras) return false;
    *out = (plug_image_want_t) { .slot = 3 + (uint32_t) i, .src = s_links[i], .w = s_width, .h = 64 };
    return true;
}
static void *t_begin(size_t bytes) { return malloc(bytes); }
static void *t_lend(uint32_t slot, size_t *bytes) { (void) slot, (void) bytes; return NULL; }
static void t_abandon(void *image) { free(image); }
static bool t_put(uint32_t slot, void *image, size_t bytes) { (void) slot, (void) bytes; free(image); return true; }
static const plug_image_ops_t t_ops = { .want = t_want, .begin = t_begin, .lend = t_lend, .put = t_put, .abandon = t_abandon };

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

static bool asked(const char *what) { return strstr(fake_https_last_url(), what) != NULL; }

static void it_stays_open(void)
{
    s_cameras = 1;
    serve("\"a\"");
    fetch_round(1000);
    hp_check(fake_https_link_open() && fake_https_links_opened() == 1, "a frame leaves its connection open");
    int resolves = fake_tcp_resolve_count();
    serve("\"b\"");
    fetch_round(0);
    s_links[0] = "https://ha.lan:8123/api/lumilang/camera/rotated";
    serve("\"c\"");
    fetch_round(300);
    hp_check(asked("rotated") && fake_https_links_opened() == 1, "for the next one, and for the link's next token");
    hp_eq_int(fake_tcp_resolve_count(), resolves, "whose address is not looked up again");
    hp_check(!asked("hold="), "a lone camera may be held for as long as the server does");
}

static void it_is_closed(void)
{
    s_cameras = 0;
    fetch_round(0);
    hp_check(!fake_https_link_open(), "no camera on the glass closes it");
    s_cameras = 1;
    serve("\"d\"");
    fetch_round(1000);
    hp_check(fake_https_link_open(), "one that comes back opens it");
    serve("\"d\"");
    fake_https_retry_after(4);
    fetch_round(0);
    fetch_round(100);
    hp_check(fake_https_link_open(), "a wait of seconds holds it");
    serve("\"d\"");
    fake_https_retry_after(30);
    fetch_round(4000);
    fetch_round(100);
    hp_check(!fake_https_link_open(), "a camera that is asked for twice a minute does not");
    serve("\"e\"");
    fetch_round(30000);
    hp_check(fake_https_link_open(), "it is fetched all the same");
    fake_https_reset();
    fake_https_fail("/api/lumilang/camera/", ESP_FAIL);
    fetch_round(0);
    hp_check(!fake_https_link_open(), "an error closes it");
    serve("\"f\"");
    fetch_round(1000);
    hp_check(fake_https_link_open(), "until the next fetch");
}

static void several(void)
{
    s_cameras = 2;
    serve("\"g\"");
    fetch_round(1000);
    fetch_round(0);
    hp_check(asked("&hold=60"), "with two cameras neither is held for long: %s", fake_https_last_url());
    fake_https_retry_after(0);
    fetch_round(0);
    fetch_round(0);
    int calls = fake_https_call_count();
    for (int turn = 0; turn < 20; turn++) {   /* no time passes */
        plug_tick();
        hp_pump();
    }
    hp_check(fake_https_call_count() <= calls + 2, "nothing new and no wait named: not asked again in the same moment (%d)", fake_https_call_count() - calls);
    calls = fake_https_call_count();
    fetch_round(20);
    hp_check(fake_https_call_count() > calls, "but soon");
    s_cameras = 1;
}

static void a_picture_that_cannot_be_unpacked(void)
{
    serve("\"h\"");
    s_decoder_refuses = true;
    fetch_round(1000);
    s_decoder_refuses = false;
    hp_check(asked("fmt=jpeg"), "asked for as JPEG");
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", FRAME_BYTES);
    fetch_round(70000);
    hp_check(asked("fmt=raw"), "after one the decoder refuses, the camera is asked for raw");
    s_width = 88;
    serve("\"i\"");
    fetch_round(300);
    hp_check(asked("fmt=jpeg"), "until its box changes");
    s_width = 96;
}

static void no_psram(void)
{
    s_cameras = 0;
    fetch_round(0);
    fake_heap_spiram_free = 0;
    s_cameras = 1;
    int opened = fake_https_links_opened();
    fake_https_reset();
    fake_https_reply_of_size("/api/lumilang/camera/", FRAME_BYTES);
    fetch_round(1000);
    hp_check(asked("fmt=raw") && fake_https_links_opened() == opened && !fake_https_link_open(), "without PSRAM no connection is kept");
    fake_heap_spiram_free = 8u << 20;
}

int main(void)
{
    fake_reset_all();
    fake_ident_provision();
    fake_tcp_set_up(ESP_OK);
    fake_tcp_resolves("ha.lan", "192.168.1.20");
    hp_boot();
    pass();
    fake_mqtt_connect();
    handed_off();
    plug_set_image_ops(&t_ops);
    fake_heap_spiram_free = 8u << 20;
    hp_open("lumilang-remote");
    handed_off();

    it_stays_open();
    it_is_closed();
    several();
    a_picture_that_cannot_be_unpacked();
    no_psram();

    plug_set_image_ops(NULL);
    return hp_done("lumilang-remote's camera connection (plugin)");
}
