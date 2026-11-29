/* An image whose picture the tree holds (inline data, or a frame a slot was given) moving to another `src`, on the
 * records build: the glass reads as a build of the new state does, and nothing reads the picture let go of, which only
 * a sanitizer sees. The two images are a repeat's, so they share one inline picture. @req UI-60 @req PLG-95 */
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

int main(void)
{
    a_patch_reads_as_a_build_of_its_state();
    a_fetch_that_outlives_its_frame();
    fetches_that_replace_or_fail();
    return tally();
}
