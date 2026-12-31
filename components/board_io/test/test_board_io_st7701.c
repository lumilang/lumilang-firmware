/* @req HW-31 @req HW-70 @req HW-89
 *
 * The ST7701 init on the host: the table against an independent transcription
 * of Arduino_GFX's st7701_type9_init_operations, and the bit stream the
 * 3-wire bus carries decoded back into commands and parameters; a board's own
 * sequence chosen by its id (HW-89); the mirror's bytes (HW-70).
 *
 *   cc -Wall -Wextra -Werror -o test_board_io_st7701 test_board_io_st7701.c ../board_io_st7701.c -I../include
 */
#include <stdio.h>
#include <string.h>

#include "board_io.h"
#include "board_io_st7701.h"

enum { GUITION_STEPS = 36 };
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL  " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* Arduino_GFX src/display/Arduino_RGB_Display.h, the opcodes spelled out. */
enum { BW = 1, CMD8, BYTES, C8D8, C8D16, EW, DELAY };
static const unsigned char TYPE9[] = {
    BW, CMD8, 0xFF, BYTES, 5, 0x77, 0x01, 0x00, 0x00, 0x10,
    C8D16, 0xC0, 0x3B, 0x00, C8D16, 0xC1, 0x0D, 0x02, C8D16, 0xC2, 0x31, 0x05,
    C8D8, 0xCD, 0x00,
    CMD8, 0xB0, BYTES, 16, 0x00, 0x11, 0x18, 0x0E, 0x11, 0x06, 0x07, 0x08,
    0x07, 0x22, 0x04, 0x12, 0x0F, 0xAA, 0x31, 0x18,
    CMD8, 0xB1, BYTES, 16, 0x00, 0x11, 0x19, 0x0E, 0x12, 0x07, 0x08, 0x08,
    0x08, 0x22, 0x04, 0x11, 0x11, 0xA9, 0x32, 0x18,
    CMD8, 0xFF, BYTES, 5, 0x77, 0x01, 0x00, 0x00, 0x11,
    C8D8, 0xB0, 0x60, C8D8, 0xB1, 0x32, C8D8, 0xB2, 0x07, C8D8, 0xB3, 0x80,
    C8D8, 0xB5, 0x49, C8D8, 0xB7, 0x85, C8D8, 0xB8, 0x21, C8D8, 0xC1, 0x78,
    C8D8, 0xC2, 0x78,
    CMD8, 0xE0, BYTES, 3, 0x00, 0x1B, 0x02,
    CMD8, 0xE1, BYTES, 11, 0x08, 0xA0, 0x00, 0x00, 0x07, 0xA0, 0x00, 0x00, 0x00, 0x44, 0x44,
    CMD8, 0xE2, BYTES, 12, 0x11, 0x11, 0x44, 0x44, 0xED, 0xA0, 0x00, 0x00, 0xEC, 0xA0, 0x00, 0x00,
    CMD8, 0xE3, BYTES, 4, 0x00, 0x00, 0x11, 0x11,
    C8D16, 0xE4, 0x44, 0x44,
    CMD8, 0xE5, BYTES, 16, 0x0A, 0xE9, 0xD8, 0xA0, 0x0C, 0xEB, 0xD8, 0xA0,
    0x0E, 0xED, 0xD8, 0xA0, 0x10, 0xEF, 0xD8, 0xA0,
    CMD8, 0xE6, BYTES, 4, 0x00, 0x00, 0x11, 0x11,
    C8D16, 0xE7, 0x44, 0x44,
    CMD8, 0xE8, BYTES, 16, 0x09, 0xE8, 0xD8, 0xA0, 0x0B, 0xEA, 0xD8, 0xA0,
    0x0D, 0xEC, 0xD8, 0xA0, 0x0F, 0xEE, 0xD8, 0xA0,
    CMD8, 0xEB, BYTES, 7, 0x02, 0x00, 0xE4, 0xE4, 0x88, 0x00, 0x40,
    C8D16, 0xEC, 0x3C, 0x00,
    CMD8, 0xED, BYTES, 16, 0xAB, 0x89, 0x76, 0x54, 0x02, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0x20, 0x45, 0x67, 0x98, 0xBA,
    CMD8, 0xFF, BYTES, 5, 0x77, 0x01, 0x00, 0x00, 0x13,
    C8D8, 0xE5, 0xE4,
    CMD8, 0xFF, BYTES, 5, 0x77, 0x01, 0x00, 0x00, 0x00,
    C8D8, 0x3A, 0x60,
    CMD8, 0x11, EW, DELAY, 120, BW, CMD8, 0x29, EW,
};

/* A flat stream: 0x100|cmd for a command, the byte for a parameter. */
static int expect_type9(int *out)
{
    int n = 0;
    for (size_t i = 0; i < sizeof(TYPE9);) {
        switch (TYPE9[i++]) {
        case BW: case EW: break;
        case DELAY: i++; break;
        case CMD8: out[n++] = 0x100 | TYPE9[i++]; break;
        case C8D8: out[n++] = 0x100 | TYPE9[i++]; out[n++] = TYPE9[i++]; break;
        case C8D16: out[n++] = 0x100 | TYPE9[i++]; out[n++] = TYPE9[i++]; out[n++] = TYPE9[i++]; break;
        case BYTES: { int k = TYPE9[i++]; while (k--) out[n++] = TYPE9[i++]; break; }
        default: return -1;
        }
    }
    return n;
}

/* The bus, sampled on SCK rising edges while CS is low. */
static int s_lv[3], s_bits, s_word, s_words[1024], s_nw, s_cs_frames, s_waited;
static void fpin(void *ctx, int which, int level)
{
    (void) ctx;
    if (which == 1 && level && !s_lv[1] && !s_lv[0]) {
        s_word = (s_word << 1) | s_lv[2];
        if (++s_bits == 9) {
            /* D/C=0 is a command: mark it as the expectation does. */
            s_words[s_nw++] = (s_word & 0x100) ? (s_word & 0xFF) : (0x100 | (s_word & 0xFF));
            s_bits = s_word = 0;
        }
    }
    if (which == 0 && !level && s_lv[0]) {
        s_cs_frames++;
        CHECK(s_bits == 0, "CS fell mid-word");
    }
    s_lv[which] = level;
}
static void fwait(void *ctx, int ms) { (void) ctx; s_waited += ms; }

/* @req HW-89. The Smart 86 Box's own sequence; any other id, and none, the Guition one. */
static void check_sequences(void)
{
    size_t size = 0, guition = 0;
    board_io_step_t steps[64];
    const uint8_t *box = board_io_st7701_sequence("waveshare-esp32-s3-smart-86-box", &size);
    int count = 0;
    for (const uint8_t *at = box; at < box + size && count < 64; count++) {
        at = board_io_step_read(at, &steps[count]);
    }
    CHECK(count == 38 && board_io_steps_count(box, size) == 38 && steps[0].command == 0xFF && steps[1].command == 0x36
          && steps[2].command == 0x3A && steps[3].command == 0x11,
          "the 4B starts with esp_lcd_st7701's bank 0, MADCTL and COLMOD, then sleep-out: %d steps", count);
    CHECK(steps[count - 2].command == 0x21 && steps[count - 2].pause_ms == 120 && steps[count - 1].command == 0x29,
          "and ends with inversion on, 120 ms, display on");
    const uint8_t *fallback = board_io_st7701_sequence(NULL, &guition);
    CHECK(fallback != box && board_io_st7701_sequence("esp32-4848s040c", &size) == fallback && size == guition
          && board_io_steps_count(fallback, size) == GUITION_STEPS,
          "every other board gets the Guition sequence");
}

/* @req HW-31. BGR adds MADCTL 08 after the sequence; RGB sends the sequence alone. */
static void check_colour_order(void)
{
    st7701_port_t port = {.pin = fpin, .wait_ms = fwait};
    s_nw = 0;
    int sent = board_io_st7701_send_init(&port, "waveshare-esp32-s3-smart-86-box", true);
    CHECK(sent == 39 && s_nw >= 2 && s_words[s_nw - 2] == 0x136 && s_words[s_nw - 1] == 0x08, "BGR ends with MADCTL 08: %d ops", sent);
    s_nw = 0;
    CHECK(board_io_st7701_send_init(&port, "waveshare-esp32-s3-smart-86-box", false) == 38 && s_words[s_nw - 1] == 0x129,
          "RGB ends with the table's display on");
}

/* @req HW-176. The dark sequence: what reaches the bus and the light, in order. */
static char s_events[16][24];
static int s_event_count;
static void event(const char *what) { if (s_event_count < 16) snprintf(s_events[s_event_count++], 24, "%s", what); }
static int s_sink_bits, s_sink_word, s_sink_level[3];
static void sink_pin(void *context, int which, int level)
{
    (void) context;
    if (which == 1 && level && !s_sink_level[1] && !s_sink_level[0]) {
        s_sink_word = (s_sink_word << 1) | s_sink_level[2];
        if (++s_sink_bits == 9) {
            char text[24];
            snprintf(text, sizeof text, "%s %02x", (s_sink_word & 0x100) ? "param" : "cmd", s_sink_word & 0xFF);
            event(text);
            s_sink_bits = s_sink_word = 0;
        }
    }
    s_sink_level[which] = level;
}
static void sink_wait(void *context, int ms) { (void) context; (void) ms; event("delay"); }
static void hook_draw(void *context, bool black) { (void) context; event(black ? "black frame" : "first frame"); }
static void hook_frame(void *context) { (void) context; event("frame time"); }
static void hook_light(void *context, bool lit) { (void) context; event(lit ? "light on" : "light off"); }

static bool events_are(const char *const *want, int count)
{
    if (s_event_count != count) {
        return false;
    }
    for (int index = 0; index < count; index++) {
        if (strcmp(s_events[index], want[index])) {
            return false;
        }
    }
    return true;
}

static void check_dark(void)
{
    static const char *const SLEEP[] = {"black frame", "frame time", "cmd 28", "light off"};
    static const char *const WAKE[] = {"first frame", "frame time", "cmd 29", "light on"};
    const char *board = "waveshare-esp32-s3-smart-86-box";
    st7701_port_t port = {.pin = sink_pin, .wait_ms = sink_wait};
    st7701_dark_t hooks = {.draw = hook_draw, .frame_wait = hook_frame, .backlight = hook_light};
    s_sink_level[0] = 1;

    s_event_count = 0;
    CHECK(board_io_st7701_dark(board, &port, &hooks, true) && events_are(SLEEP, 4), "sleep: black frame, frame time, 0x28, light off");
    s_event_count = 0;
    CHECK(board_io_st7701_dark(board, &port, &hooks, false) && events_are(WAKE, 4), "wake: first frame, frame time, 0x29, light on");
    s_event_count = 0;
    CHECK(!board_io_st7701_dark("esp32-4848s040c", &port, &hooks, true) && s_event_count == 0, "another board sends nothing");
    CHECK(!board_io_st7701_dark(board, NULL, &hooks, true) && s_event_count == 0, "no init bus, nothing sent and the caller lights alone");
    CHECK(board_io_st7701_blank(board, true) == 0x28 && board_io_st7701_blank(board, false) == 0x29 && !board_io_st7701_blank(NULL, true),
          "0x28 off, 0x29 on, no board none");
}

/* @req HW-70. A mirror is bank 0's SDIR then MADCTL in the command set, BGR kept; a swap sends nothing. */
static void check_mirror(void)
{
    static const struct {
        board_io_flip_t flip;
        bool bgr;
        int source_direction, madctl;
    } CASES[] = {
        {{false, false, false}, false, 0x00, 0x00}, {{false, true, false}, false, 0x04, 0x00},
        {{false, false, true}, true, 0x00, 0x18},   {{false, true, true}, true, 0x04, 0x18},
    };
    st7701_port_t port = {.pin = fpin, .wait_ms = fwait};
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        const int want[] = {0x1FF, 0x77, 0x01, 0x00, 0x00, 0x10, 0x1C7, CASES[index].source_direction,
                            0x1FF, 0x77, 0x01, 0x00, 0x00, 0x00, 0x136, CASES[index].madctl};
        s_nw = 0;
        CHECK(board_io_st7701_mirror(&port, CASES[index].flip, CASES[index].bgr), "case %zu refused", index);
        CHECK(s_nw == (int) (sizeof want / sizeof want[0]) && !memcmp(s_words, want, sizeof want),
              "case %zu: %d words, SDIR %02x MADCTL %02x", index, s_nw, s_nw > 7 ? s_words[7] : -1, s_nw > 15 ? s_words[15] : -1);
    }
    s_nw = 0;
    CHECK(!board_io_st7701_mirror(&port, (board_io_flip_t) {true, false, false}, false) && s_nw == 0, "a swap is refused, nothing sent");
}

int main(void)
{
    int want[1024];
    int nwant = expect_type9(want);
    CHECK(nwant > 0, "the transcription did not parse");

    s_lv[0] = 1;
    st7701_port_t port = {.pin = fpin, .wait_ms = fwait};
    CHECK(board_io_st7701_send_init(&port, "esp32-4848s040c", false) == GUITION_STEPS, "the Guition sequence alone");

    CHECK(s_nw >= 1 && s_words[0] == 0x101, "the init starts with SWRESET (no reset line)");
    CHECK(s_nw - 1 == nwant, "words after SWRESET: %d, Arduino_GFX type9 has %d", s_nw - 1, nwant);
    for (int i = 0; i < nwant && i + 1 < s_nw; i++) {
        if (s_words[i + 1] != want[i]) {
            CHECK(0, "word %d: sent %03x, type9 has %03x", i, s_words[i + 1], want[i]);
            break;
        }
    }
    CHECK(s_cs_frames == GUITION_STEPS, "one CS frame per command: %d of %d",
          s_cs_frames, GUITION_STEPS);
    CHECK(s_lv[0] == 1, "CS ends released");
    CHECK(s_waited == 240, "SWRESET and sleep-out each wait 120 ms, waited %d", s_waited);
    CHECK(board_io_st7701_wants("ST7701") && board_io_st7701_wants("st7701s")
          && !board_io_st7701_wants("ST7262") && !board_io_st7701_wants(NULL),
          "ST7701 and ST7701S want the init, a TCON does not");

    check_sequences();
    check_mirror();
    check_colour_order();
    check_dark();

    /* @req HW-31. The bounce-buffer bound the RGB bus is opened with. */
    CHECK(board_io_rgb_bounce_lines(4, 480, 480, 100000) == 4, "four lines fit beside the reserve");
    CHECK(board_io_rgb_bounce_lines(7, 480, 480, 100000) == 6, "a non-divisor drops to one (480 %% 7)");
    CHECK(board_io_rgb_bounce_lines(40, 800, 480, 1UL << 20) == 16, "at most 16 lines");
    CHECK(board_io_rgb_bounce_lines(4, 480, 480, 40000) == 3 && board_io_rgb_bounce_lines(4, 480, 480, 30000) == 0,
          "and never into the 32 KB reserve");
    printf("st7701: %d ops, %d words, %s\n", GUITION_STEPS, s_nw,
           fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
