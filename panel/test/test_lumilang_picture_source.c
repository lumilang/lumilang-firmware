/* The pictures a tree holds (inline data, or a frame a slot was given), on the records build: an image's `src` moving to
 * another reads as a build of the new state does, bytes from outside are held to what their header says, and nothing
 * reads or writes a picture let go of, which only a sanitizer sees. The two images are a repeat's, so they share one
 * inline picture. @req UI-60 @req PLG-95 */
#include <stdio.h>
#include <stdlib.h>

#include "lumilang_assets.h"
#include "lumilang_records_rig.h"

static const char *const DOC = "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":[{\"type\":\"repeat\",\"count\":2,\"children\":["
                               "{\"type\":\"image\",\"src\":{\"$\":\"art\"},\"width\":40,\"height\":40,\"alt\":\"Waiting\"}]}]}}";

/* 2 x 2 RGB565 pictures: red and blue inline, the same red and blue as the frames a fetch delivers. */
#define INLINE_RED "{\"art\":{\"data\":\"GRIAAAIAAgAEAAAAAPgA+AD4APg=\"}}"
#define INLINE_BLUE "{\"art\":{\"data\":\"GRIAAAIAAgAEAAAAHwAfAB8AHwA=\"}}"
#define BUILT_IN "{\"art\":\"pause\"}"
#define NO_PICTURE "{\"art\":\"no_such_picture\"}"
#define LINK "{\"art\":\"http://example.invalid/a.png\"}"
static const uint8_t FRAME_RED[] = { 0x19, 0x12, 0, 0, 2, 0, 2, 0, 4, 0, 0, 0, 0x00, 0xF8, 0x00, 0xF8, 0x00, 0xF8, 0x00, 0xF8 };
static const uint8_t FRAME_BLUE[] = { 0x19, 0x12, 0, 0, 2, 0, 2, 0, 4, 0, 0, 0, 0x1F, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x1F, 0x00 };
#define IMAGES 2
/* The image formats as a header writes them. */
#define FORMAT_A8 0x0E
#define FORMAT_RGB565 0x12
#define FORMAT_RGB565A8 0x14

static lumilang_report_t report;

/* Past the whole of a built-in's fade. */
static void settle(void) { rig_run(rig_now() + 1000); }

static uint64_t glass(void)
{
    uint64_t hash = 14695981039346656037u;
    for (int32_t y = 0; y < 320; y++)
        for (int32_t x = 0; x < 480; x++) hash = (hash ^ rig_pixel(x, y)) * 1099511628211u;
    return hash;
}

static uint32_t slot_of_image(int image)
{
    lumilang_image_want_t want = { 0 };
    if (!lumilang_image_want((size_t) image, &want)) broke("no slot for image %d", image);
    return want.slot;
}

/* Each image's slot given `frame`; false when one refused it. */
static bool deliver(const uint8_t *frame)
{
    bool shown = true;
    for (int image = 0; image < IMAGES; image++) {
        void *room = lumilang_image_begin(sizeof FRAME_RED);
        memcpy(room, frame, sizeof FRAME_RED);
        shown &= lumilang_image_put(slot_of_image(image), room, sizeof FRAME_RED);
    }
    settle();
    return shown;
}

/* A new screen built from `state`, its links' slots given `frame` unless that is NULL. */
static void build(const char *state, const uint8_t *frame)
{
    world();
    rig_screen_replace();
    rig_load(DOC, state, &report);
    if (frame && !deliver(frame)) broke("a slot refused its frame");
    settle();
}

static void patch(const char *state)
{
    if (lumilang_patch(state, &report) != ESP_OK) broke("the patch %s was refused", state);
    settle();
}

static void reads_as(const char *what, uint64_t want)
{
    check(what, glass() == want, "the glass is not what a build of the new state draws");
}

static void a_patch_reads_as_a_build_of_its_state(void)
{
    static const struct { const char *what, *from, *to; const uint8_t *frame; } CHANGES[] = {
        { "an inline picture to a built-in", INLINE_RED, BUILT_IN, NULL },
        { "an inline picture to a name with no picture", INLINE_RED, NO_PICTURE, NULL },
        { "an inline picture to a link", INLINE_RED, LINK, NULL },
        { "an inline picture to another", INLINE_RED, INLINE_BLUE, NULL },
        { "a built-in to an inline picture", BUILT_IN, INLINE_RED, NULL },
        { "the same inline picture again", INLINE_RED, INLINE_RED, NULL },
        { "a fetched frame to a built-in", LINK, BUILT_IN, FRAME_RED },
        { "a fetched frame to a name with no picture", LINK, NO_PICTURE, FRAME_RED },
        { "a fetched frame to an inline picture", LINK, INLINE_BLUE, FRAME_RED },
    };
    for (unsigned change = 0; change < sizeof CHANGES / sizeof CHANGES[0]; change++) {
        build(CHANGES[change].to, NULL);
        uint64_t want = glass();
        build(CHANGES[change].from, CHANGES[change].frame);
        patch(CHANGES[change].to);
        reads_as(CHANGES[change].what, want);
    }
}

/* A fetch holds each frame while the `src` moves on, then ends: image 0's fails, image 1's delivers. */
static void a_fetch_that_outlives_its_frame(void)
{
    build(BUILT_IN, NULL);
    uint64_t want = glass();
    build(LINK, FRAME_RED);
    void *room[IMAGES];
    uint32_t slot[IMAGES];
    size_t bytes = 0;
    for (int image = 0; image < IMAGES; image++) {
        slot[image] = slot_of_image(image);
        room[image] = lumilang_image_lend(slot[image], &bytes);
    }
    check("each shown frame is lent to a fetch", room[0] && room[1], "none was lent");
    check("the patch is taken", lumilang_patch(BUILT_IN, &report) == ESP_OK, "refused");   /* not settled: a fade would still be running */
    lumilang_image_abandon(room[0]);
    check("a frame delivered after its src moved on is refused", !lumilang_image_put(slot[1], room[1], bytes), "it was taken");
    settle();
    reads_as("a fetched frame still being written to a built-in", want);
}

static void fetches_that_replace_or_fail(void)
{
    build(LINK, FRAME_BLUE);
    uint64_t blue = glass();
    build(LINK, FRAME_RED);
    uint64_t red = glass();
    void *room = lumilang_image_begin(sizeof FRAME_RED);
    memset(room, 0, sizeof FRAME_RED);
    check("a new frame with no image header is refused", !lumilang_image_put(slot_of_image(0), room, sizeof FRAME_RED), "it was taken");
    settle();
    reads_as("a refused frame leaves the one shown", red);
    deliver(FRAME_BLUE);
    reads_as("a frame to the next", blue);
    size_t bytes = 0;
    uint8_t *lent = lumilang_image_lend(slot_of_image(0), &bytes);
    lent[4] = 4;   /* its header's width: no longer the picture the slot shows */
    check("a frame written in place with another header is dropped", !lumilang_image_put(slot_of_image(0), lent, bytes), "it was kept");
    settle();
}

/* A frame of `width` x `height` opaque white with rows `stride` bytes apart, its length what that header promises. */
static bool give_frame(uint8_t format, uint16_t width, uint16_t height, uint16_t stride)
{
    size_t bytes = 12 + (size_t) stride * height + (format == FORMAT_RGB565A8 ? (size_t) (stride / 2) * height : 0);
    const uint8_t header[12] = { 0x19, format, 0, 0, width & 255, width >> 8, height & 255, height >> 8, stride & 255, stride >> 8 };
    uint8_t *room = lumilang_image_begin(bytes);
    memset(room, 0xFF, bytes);
    memcpy(room, header, sizeof header);
    bool shown = lumilang_image_put(slot_of_image(0), room, bytes);
    settle();
    return shown;
}

/* LVGL's rounded clip starts an RGB565A8 mask's row y at y * stride / 2, the mask's rows are stride / 2 apart: an odd
 * stride reads past the mask. Odd rows of 16-bit pixels are misaligned too, which the esp32s3's row copy rules out. */
static void a_16_bit_picture_keeps_its_rows_even(void)
{
    static const char *const ROUNDED = "{\"lumilang\":1,\"root\":{\"type\":\"image\",\"src\":{\"$\":\"art\"},\"width\":4,"
                                       "\"height\":64,\"radius\":2,\"fit\":\"none\",\"alt\":\"Waiting\"}}";
    world();
    rig_screen_replace();
    rig_load(ROUNDED, LINK, &report);
    check("a rounded frame of even rows is shown", give_frame(FORMAT_RGB565A8, 4, 64, 8), "it was refused");
    check("an RGB565A8 frame of odd rows is refused", !give_frame(FORMAT_RGB565A8, 4, 64, 9), "it was shown");
    check("an RGB565 frame of odd rows is refused", !give_frame(FORMAT_RGB565, 4, 64, 9), "it was shown");
    check("an A8 frame of odd rows is shown", give_frame(FORMAT_A8, 5, 64, 5), "it was refused");
    build(NO_PICTURE, NULL);
    uint64_t placeholder = glass();
    build("{\"art\":{\"data\":\"GRIAAAIAAgAFAAAAAPgA+AAA+AD4AA==\"}}", NULL);   /* 2 x 2 RGB565, rows 5 apart */
    reads_as("inline data of odd rows draws the placeholder", placeholder);
}

extern uint32_t lumilang_kept_masks;   /* test-only: scaled A8 masks made */

/* The masks made while a `width` x `height` A8 picture, scaled to `percent` of its size, is drawn. */
static uint32_t masks_kept(unsigned percent, uint16_t width, uint16_t height)
{
    char document[384];
    snprintf(document, sizeof document, "{\"lumilang\":1,\"root\":{\"type\":\"image\",\"src\":{\"$\":\"art\"},\"width\":400,\"height\":300,"
             "\"fit\":\"none\",\"alt\":\"Waiting\",\"while\":[{\"state\":\"{1 == 1}\",\"scale\":{\"to\":%u,\"duration\":0}}]}}", percent);
    world();
    rig_screen_replace();
    rig_load(document, LINK, &report);
    uint32_t before = lumilang_kept_masks;
    if (!give_frame(FORMAT_A8, width, height, width)) broke("the A8 frame was refused");
    return lumilang_kept_masks - before;
}

/* A kept mask's area and key take 16 bits of a scale, and its bytes fit a 32-bit size_t only while its sides are short:
 * 258 x 258 at 25500 % transforms to 2^32 pixels, which wraps such a size to the mask's header alone. @req UI-94 */
static void a_huge_scale_keeps_no_mask(void)
{
    check("a scaled A8 picture keeps its mask", masks_kept(200, 4, 4) > 0, "none was made, so the checks below prove nothing");
    check("a mask with a side past 32767 px is not made", !masks_kept(25500, 960, 1), "it was made");
    check("nor one past a scale of 65535/256", !masks_kept(30000, 4, 4), "it was made");
}

/* A second fetch handed the same frame would write on after the first gave it back and a patch freed it. */
static void a_frame_is_lent_to_one_fetch(void)
{
    build(LINK, FRAME_RED);
    size_t bytes = 0;
    uint32_t slot = slot_of_image(0);
    uint8_t *first = lumilang_image_lend(slot, &bytes), *second = lumilang_image_lend(slot, &bytes);
    check("a frame a fetch writes into is not lent to another", first && !second, "it was lent twice");
    lumilang_image_abandon(first);
    patch(BUILT_IN);
    if (second) {
        memset(second, 0, bytes);   /* what the second fetch would still write */
        lumilang_image_abandon(second);
    }
    build(LINK, FRAME_RED);
    first = lumilang_image_lend(slot_of_image(0), &bytes);
    lumilang_image_abandon(first);
    second = lumilang_image_lend(slot_of_image(0), &bytes);
    check("a frame given back is lent again", first && second == first, "it was not");
    lumilang_image_abandon(second);
}

/* The heap may hand a new block whatever a freed one left: while s_stale is set, a block of s_watched bytes arrives
 * full of it (lumilang_port_host.c calls this for every block the engine takes). */
static size_t s_last_bytes, s_watched;
static uint16_t s_stale;

void *cmp_heap_lumilang_realloc(void *block, size_t bytes);   // namecheck: ok lumilang_port_host.c calls this weak symbol
void *cmp_heap_lumilang_realloc(void *block, size_t bytes)   // namecheck: ok lumilang_port_host.c calls this weak symbol
{
    uint8_t *given = realloc(block, bytes);
    if (!block) s_last_bytes = bytes;
    if (!block && given && s_stale && bytes == s_watched)
        for (size_t byte_index = 0; byte_index + 1 < bytes; byte_index += 2) memcpy(given + byte_index, &s_stale, 2);
    return given;
}

/* An inline picture is matched to a held block by where its data lies in the document: a frame must carry no such
 * place, whatever its memory held before. */
static void a_frame_is_never_an_inline_picture(void)
{
    /* A literal 5 x 2 red picture, 20 B like the 2 x 2 frame with its header, beside a link; `page` unbuilds it. */
    static const char *const BESIDE =
        "{\"lumilang\":1,\"root\":{\"type\":\"col\",\"align\":\"start\",\"children\":["
        "{\"type\":\"image\",\"src\":{\"$\":\"art\"},\"width\":40,\"height\":40,\"fit\":\"fill\",\"alt\":\"Waiting\"},"
        "{\"type\":\"col\",\"hidden\":\"{page != 1}\",\"children\":[{\"type\":\"image\",\"id\":\"logo\",\"width\":40,\"height\":40,"
        "\"fit\":\"fill\",\"alt\":\"Logo\",\"src\":{\"data\":\"GRIAAAUAAgAKAAAAAPgA+AD4APgA+AD4APgA+AD4APg=\"}}]}]}}";
    static const char *const AWAY = "{\"art\":\"http://example.invalid/a.png\",\"page\":0}";
    static const char *const BACK = "{\"art\":\"http://example.invalid/a.png\",\"page\":1}";
    lumilang_image_abandon(lumilang_image_begin(sizeof FRAME_BLUE));
    s_watched = s_last_bytes;
    unsigned wrong = 0;
    for (uint16_t stale = 1; stale <= 400; stale++) {   /* past every place a string of this document can lie */
        world();
        rig_screen_replace();
        rig_load(BESIDE, AWAY, &report);
        s_stale = stale;
        void *room = lumilang_image_begin(sizeof FRAME_BLUE);
        s_stale = 0;
        memcpy(room, FRAME_BLUE, sizeof FRAME_BLUE);
        if (!lumilang_image_put(slot_of_image(0), room, sizeof FRAME_BLUE)) broke("the frame was refused");
        settle();
        patch(BACK);
        lumilang_dump_record_t row;
        if (!rig_record("logo", &row)) broke("no logo shown");
        wrong += rig_pixel((row.area.x1 + row.area.x2) / 2, (row.area.y1 + row.area.y2) / 2) != 0xF800;
    }
    check("a literal picture shows itself beside a frame in stale memory", !wrong, "it showed the fetched frame");
}

int main(void)
{
    a_patch_reads_as_a_build_of_its_state();
    a_fetch_that_outlives_its_frame();
    fetches_that_replace_or_fail();
    a_frame_is_never_an_inline_picture();
    a_frame_is_lent_to_one_fetch();
    a_16_bit_picture_keeps_its_rows_even();
    a_huge_scale_keeps_no_mask();
    return tally();
}
