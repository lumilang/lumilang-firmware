/* @req AUD-1 @req AUD-9 @req AUD-7 @req AUD-10. See board_audio_config.h. */
#include "board_audio_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_id.h"
#include "board_io_power.h"

#define PIN_MAX 54   /* the ESP32-P4's GPIO0-54 */

/* A PDM microphone alone: its clock in bclk's place, its data in din's, one slot; `level` is what the line's default leaves without amicpow. */
#define PDM_ROW(clock, data, power, level)                                                                                                         \
    {.microphone = "pdm", .microphone_slots = 1, .slot_left = 0, .slot_right = -1, .slot_reference = -1, .slot_headset = -1, .i2c = {-1, -1},    \
     .i2s = {-1, clock, -1, -1, data}, .amplifier_pin = -1, .microphone_power_pin = power, .microphone_power_level = level, .rate_hz = 16000}
/* Every other row: no microphone power switch (0 would be GPIO0). */
#define UNSWITCHED_AT_16KHZ .microphone_power_pin = -1, .rate_hz = 16000
#define NO_SLOTS .slot_left = -1, .slot_right = -1, .slot_reference = -1, .slot_headset = -1
/* No part on a bus: a speaker on the chip's own DAC. */
#define BUSLESS .i2c = {-1, -1}, .i2s = {-1, -1, -1, -1, -1}, NO_SLOTS
/* A codec-less I2S amplifier whose enable is strapped on: three lines, the `audio` entry of boards/reference/boards/<id>.yaml and its citations. */
#define PLAIN_I2S(bclk, lrclk, dout) {.codec = BOARD_AUDIO_PLAIN_I2S, .i2c = {-1, -1}, .i2s = {-1, bclk, lrclk, dout, -1}, NO_SLOTS, .amplifier_pin = -1, UNSWITCHED_AT_16KHZ}
/* The ES8311's own ADC: one analogue microphone on the left slot of a two-slot frame, no loopback asked for. */
#define ES8311_MICROPHONE .microphone = "es8311", .microphone_address = 0x18, .microphone_slots = 2, .slot_left = 0, .slot_right = -1, .slot_reference = -1, .slot_headset = -1
/* The ES7210 TDM frame is MIC1, MIC3, MIC2, MIC4 (the Tab5 row's vendor demo, the 86 panel's board_devices.yaml); the microphones are MIC1 and MIC2. */
#define ES7210_PAIR(address) .microphone = "es7210", .microphone_address = (address), .microphone_slots = 4, .slot_left = 0, .slot_right = 2, .slot_headset = -1
#define GPIO_AMPLIFIER(gpio, level) .amplifier_expander = "", .amplifier_expander_address = 0, .amplifier_pin = (gpio), .amplifier_level = (level)
#define PANEL_BUS_PINS(data_in) .i2c = {7, 8}, .i2s = {13, 12, 10, 9, (data_in)}
#define WIFI6_PANEL_AUDIO .codec = "es8311", .codec_address = 0x18, .i2c = {7, 8}, .i2s = {13, 12, 10, 9, 11}, GPIO_AMPLIFIER(53, 1), UNSWITCHED_AT_16KHZ

/* Every row's settings are vendor documents' (the URLs are pinned; the rows' notes say which file and line). The ES8311 at 0x18 is its CE pin low
 * (Everest ES8311 datasheet, control interface: address 001100x, x = CE; https://files.waveshare.com/wiki/common/ES8311.DS.pdf). Where a vendor
 * names the amplifier's level it is its BSP's pa_reverted = false (high enables) or its schematic. An amplifier on the panel's expander must be
 * given the panel's handle (board_audio_open's argument): opening the chip a second time resets its other lines. */
static const struct {
    const char          *board;
    board_audio_wiring_t wiring;
} BOARDS[] = {
    /* M5Stack Tab5: docs.m5stack.com Tab5 pin map and schematic p3 (2026-10-20), esp-bsp m5stack_tab5 f259a6a m5stack_tab5.h 82-88, vendor demo hal_audio.cpp 172 (slot order). */
    {"m5stack-tab5",
     {.codec = "es8388", .codec_address = 0x10, .microphone = "es7210", .microphone_address = 0x40, .microphone_slots = 4,
      .slot_left = 0, .slot_right = 2, .slot_reference = 1, .slot_headset = 3, .i2c = {31, 32}, .i2s = {30, 27, 29, 26, 28},
      .amplifier_expander = "pi4ioe5v6408", .amplifier_expander_address = 0x43, .amplifier_pin = 1, .amplifier_level = 1, UNSWITCHED_AT_16KHZ}},
    /* Guition JC8012P4A1 (all LCD builds): schematic 7_CODEC (U10 ES8311 CE low, MIC1, I2S nets GPIO13/12/10/9/11, U11 NS4150 enable GPIO20 with a
     * 10K pull-down) and 3_ESP32-P4, https://github.com/sukesh-ak/JC8012P4A1-GUITION-ESP32-P4_ESP32-C6/tree/f2777e9132597d7ade122cc434fce034a4addf4b/5-Schematic;
     * guitionofficial/P4-series c2dfeca9 JC8012P4A1C_I_W_Y BSP header 69-70, 77-82. */
    {"jc8012p4a1", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(11), GPIO_AMPLIFIER(20, 1), UNSWITCHED_AT_16KHZ}},
    {"guition_jc8012p4a1_v2", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(11), GPIO_AMPLIFIER(20, 1), UNSWITCHED_AT_16KHZ}},
    {"guition_jc8012p4a1_v3", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(11), GPIO_AMPLIFIER(20, 1), UNSWITCHED_AT_16KHZ}},
    /* Guition JC1060P470C_I_W: https://github.com/guitionofficial/P4-series/blob/c2dfeca968a0dc30fbb50c05a740cc91c1d3c43c/JC1060P470C_I_W/JC1060P470C_I_W/
     * 1-Demo/Demo_IDF/examples/usb_extend_screen/components/esp32_p4_function_ev_board/include/bsp/esp32_p4_function_ev_board.h 34-35, 55-61 and its .c 363-379
     * (pa_reverted false); 5-Schematic/7_CODEC.png (MIC1, an analogue MEMS microphone, into the ES8311; its ASDOUT on GPIO11). */
    {"jc1060p470", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(11), GPIO_AMPLIFIER(20, 1), UNSWITCHED_AT_16KHZ}},
    /* Guition JC1060P470C_I_W_Y: the same repository's JC1060P470C_I_W_Y BSP header 69-70, 77-82, mp3_player.ino 18-27 and
     * 5-Schematic/JC1060P470C_I_W_Y-V1.0.pdf (MIC1 into the ES8311; its ASDOUT on GPIO48). */
    {"guition_jc1060p470_v2", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(48), GPIO_AMPLIFIER(11, 1), UNSWITCHED_AT_16KHZ}},
    /* Guition JC4880P443C_I_W (JC4880P433 is the same board under another catalogue name): the same repository's JC4880P443C_I_W
     * common_components/espressif__esp32_p4_function_ev_board BSP header 69-78 and .c 279-291 (pa_reverted false), mp3_player.ino 18-27,
     * schematic 6_CODEC&TFCARD (ES8311 CE low) and 7_OTHER (one analogue MEMS microphone into the ES8311). */
    {"guition_jc4880p443", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(48), GPIO_AMPLIFIER(11, 1), UNSWITCHED_AT_16KHZ}},
    {"jc4880p433", {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, PANEL_BUS_PINS(48), GPIO_AMPLIFIER(11, 1), UNSWITCHED_AT_16KHZ}},
    /* Waveshare ESP32-S3-Touch-LCD-3.5: schematic Rev2.0 (U7 ES8311 for speaker and microphone, U6 NS4150B on EXIO7, I2C IO8/IO7, I2S IO12-IO16),
     * https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-3.5/ESP32-S3-Touch-LCD-3.5_Rev2.0.pdf; TCA9554 at 0x20 and EXIO7 driven high in
     * https://github.com/waveshareteam/ESP32-S3-Touch-LCD-3.5/tree/c7dc9f7877ae7533a2a2d71d1ad37fb1d87d01e6 factory bsp_board.cpp 129-136. */
    {"waveshare_esp32_s3_touch_lcd_35",
     {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, .i2c = {8, 7}, .i2s = {12, 13, 15, 16, 14}, .amplifier_expander = "tca9554",
      .amplifier_expander_address = 0x20, .amplifier_pin = 7, .amplifier_level = 1, UNSWITCHED_AT_16KHZ}},
    /* Waveshare ESP32-S3-Touch-LCD-4B: schematic Rev2.1.1 (U11 ES8311, U12 ES7210 AD0/AD1 low, U13 NS4150B on EXIO3, I2S IO5/16/7/6/15, I2C IO47/48),
     * https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-4B/ESP32-S3-Touch-LCD-4B.pdf; BSP waveshare/esp32_s3_touch_lcd_4b 2.0.0 header 34-42 and .c 220-221.
     * Which ES7210 input carries the loopback is not read, so no reference slot. */
    {"waveshare_esp32_s3_touch_lcd_4b",
     {.codec = "es8311", .codec_address = 0x18, ES7210_PAIR(0x40), .slot_reference = -1, .i2c = {47, 48}, .i2s = {5, 16, 7, 6, 15},
      .amplifier_expander = "tca9554", .amplifier_expander_address = 0x20, .amplifier_pin = 3, .amplifier_level = 1, UNSWITCHED_AT_16KHZ}},
    /* Waveshare ESP32-P4-WIFI6-Touch-LCD-10.1 and -7: https://github.com/waveshareteam/Waveshare-ESP32-components/blob/f4968653c836e58f2487278ef16748ab205c9ba7/
     * bsp/esp32_p4_wifi6_touch_lcd_x/include/bsp/esp32_p4_wifi6_touch_lcd_x.h 35-44 and its .c 905-928, 953; schematic
     * https://files.waveshare.com/wiki/ESP32-P4-WIFI6-Touch-LCD-X/ESP32-P4-WIFI6-Touch-LCD-X-Schematic.pdf (U14 ES8311, U8 ES7210 0x40, U15 NS4150B, GPIO53 PA_CTRL with a pull-down). */
    {"waveshare_esp32_p4_wifi6_touch_lcd_10_1", {WIFI6_PANEL_AUDIO, ES7210_PAIR(0x40), .slot_reference = -1}},
    {"waveshare_esp32_p4_wifi6_touch_lcd_7", {WIFI6_PANEL_AUDIO, ES7210_PAIR(0x40), .slot_reference = -1}},
    /* Waveshare ESP32-P4-86-Panel-ETH-2RO: main-board schematic p1 (MIC3 is the ES8311 output, the echo reference),
     * https://files.waveshare.com/wiki/ESP32-P4-WIFI6-Touch-LCD-4B/ESP32-P4-WIFI6-Touch-LCD-4B.pdf; waveshare/waveshare_boards 0.3.9 board_peripherals.yaml 2-42. */
    {"waveshare_esp32_p4_86_panel", {WIFI6_PANEL_AUDIO, ES7210_PAIR(0x40), .slot_reference = 1}},
    /* Seeed reTerminal D1001: schematic sheets 1, 6 and 9 (ES8311 0x18 on I2C1 IO20/IO21, its own I2S IO33/32/31/30, NS4150B EN_PA on the PCA9535's
     * line 11, high on), https://files.seeedstudio.com/wiki/reTerminal_d10xx/res/reTerminal_D1001_260715.pdf; BSP
     * https://github.com/Seeed-Studio/reTerminal-D1001/tree/5074d3b2f45626b261298e305aaf792036febc5a header 53-69. Speaker only: the ES7210 has a
     * second I2S port of its own, which this layer does not open. */
    {"seeed_reterminal_d1001",
     {.codec = "es8311", .codec_address = 0x18, NO_SLOTS, .i2c = {20, 21}, .i2s = {33, 32, 31, 30, -1}, .amplifier_expander = "xl9535",
      .amplifier_expander_address = 0x20, .amplifier_pin = 11, .amplifier_level = 1, UNSWITCHED_AT_16KHZ}},
    /* Elecrow CrowPanel Advanced 10.1 V2.0 (V1.x has no codec and fails the open; its PDM microphone, in the reference file, has no row: one id
     * cannot carry both revisions): https://github.com/Elecrow-RD/CrowPanel-Advanced-10.1inch-ESP32-P4-HMI-AI-Display-1024x600-IPS-Touch-Screen/
     * tree/42d3e874c74b0360c96fd52e03eac4efa316aff4 example/V2.0/idf-code Lesson12 bsp_audio.c 15-22, 80-100 (amplifier GPIO30, low on) and Lesson11 (DIN
     * GPIO25). Speaker only: the ES7210's inputs are not read. */
    {"elecrow_crowpanel_101_p4",
     {.codec = "es8311", .codec_address = 0x18, NO_SLOTS, .i2c = {45, 46}, .i2s = {24, 22, 21, 23, 25}, GPIO_AMPLIFIER(30, 0), UNSWITCHED_AT_16KHZ}},
    /* Freenove FNK0104S: schematic Audio (U5 ES8311 CE low, MIC1 analogue MEMS, U6 SC8002B shutdown on GPIO1, low on) and Echo.ino 49-64,
     * https://github.com/Freenove/Freenove_ESP32_S3_Display/tree/90004f874ed567b3c09d534d021172cb716e61a1. */
    {"freenove_fnk0104s",
     {.codec = "es8311", .codec_address = 0x18, ES8311_MICROPHONE, .i2c = {16, 15}, .i2s = {4, 5, 7, 8, 6}, GPIO_AMPLIFIER(1, 0), UNSWITCHED_AT_16KHZ}},
    /* Seeed schematic 260609 p.5 and p.9 (files.seeedstudio.com/wiki/reterminal_sticky/res/), playground bsp_sticky_pins.h e358f4f 38-40: load switch U13, high on. */
    {"seeed_reterminal_sticky", PDM_ROW(19, 20, 38, 1)},
    /* wiki.seeedstudio.com/reterminal_e10xx_with_arduino_peripherals_2 (16 kHz mono PDM, GPIO38 high powers TPS22916), schematic V1.2 p.5 and p.7. */
    {"seeed_reterminal_e1001", PDM_ROW(42, 41, 38, 1)},
    /* Hosyond E32R40T: LCDWIKI specification V1.0 p. 10 (IO26 the DAC output, IO4 the amplifier enable, low enables), schematic U5 SC8002B. */
    {"hosyond_esp32_32e_e32r40t", {BUSLESS, .dac_pin = 26, GPIO_AMPLIFIER(4, 0), UNSWITCHED_AT_16KHZ}},
    /* Sunton ESP32-2432S028R: LCM schematic V0.1 AUDIO block, IO26 through an RC filter into an SC8002B whose SHUTDOWN pin is grounded (always on). */
    {"esp32_2432s028r", {BUSLESS, .dac_pin = 26, .amplifier_pin = -1, UNSWITCHED_AT_16KHZ}},
    {"jc3248w535", PLAIN_I2S(42, 2, 41)},       /* NS4168 */
    {"jc8048w550c", PLAIN_I2S(0, 18, 17)},      /* NS4168-type; BCLK on the BOOT strap */
    {"esp32_8048s070c", PLAIN_I2S(0, 18, 17)},  /* MAX98357; LRCLK shares IO18 with the touch interrupt */
    {"wt32_sc01_plus", PLAIN_I2S(36, 35, 37)},  /* the vendor names no amplifier part */
};

const char *board_audio_board_id(size_t row)
{
    return row < sizeof BOARDS / sizeof BOARDS[0] ? BOARDS[row].board : NULL;
}

const board_audio_wiring_t *board_audio_for_board(const char *board_id)
{
    for (size_t row = 0; board_id && row < sizeof BOARDS / sizeof BOARDS[0]; row++) {
        if (board_io_id_equal(BOARDS[row].board, board_id)) {
            return &BOARDS[row].wiring;
        }
    }
    return NULL;
}

bool board_audio_microphone_is_pdm(const board_audio_wiring_t *wiring)
{
    return !strcmp(wiring->microphone, "pdm");
}

/* A value out of its grammar: what the key wants, or NULL when it was taken. */
typedef const char *(*key_handler_t)(board_audio_wiring_t *wiring, const char *value);

/* A whole decimal or 0x hex number in [low, high] at `text`, or -1 when low allows it; false for anything else, `end` after it. */
static bool number_in(const char *text, long low, long high, long *value, const char **end)
{
    char *stop;
    if (low < 0 && !strncmp(text, "-1", 2) && !isdigit((unsigned char) text[2])) {
        *value = -1;
        *end = text + 2;
        return true;
    }
    if (!isdigit((unsigned char) *text)) {
        return false;
    }
    *value = strtol(text, &stop, (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) ? 16 : 10);
    *end = stop;
    return *value >= low && *value <= high;
}

/* `count` comma-separated numbers in [low, high]. */
static bool list_in(const char *text, int count, long low, long high, int *out)
{
    for (int item = 0; item < count; item++) {
        long value;
        const char *end;
        if (!number_in(text, low, high, &value, &end) || *end != (item < count - 1 ? ',' : '\0')) {
            return false;
        }
        out[item] = (int) value;
        text = end + 1;
    }
    return true;
}

/* `PART@0xAA` with PART letters and digits, folded to lower case. */
static bool part_at(const char *text, char *part, int *address, const char **after)
{
    size_t length = strcspn(text, "@");
    long value;
    if (!length || length >= BOARD_AUDIO_PART_MAX || text[length] != '@') {
        return false;
    }
    for (size_t at = 0; at < length; at++) {
        if (!isalnum((unsigned char) text[at])) {
            return false;
        }
        part[at] = (char) tolower((unsigned char) text[at]);
    }
    part[length] = '\0';
    if (!number_in(text + length + 1, 0x08, 0x77, &value, after)) {
        return false;
    }
    *address = (int) value;
    return true;
}

static const char *key_codec(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    if (!strcmp(value, BOARD_AUDIO_PLAIN_I2S)) {
        strcpy(wiring->codec, BOARD_AUDIO_PLAIN_I2S);
        return NULL;
    }
    bool ok = part_at(value, wiring->codec, &wiring->codec_address, &after) && !*after && strcmp(wiring->codec, BOARD_AUDIO_PLAIN_I2S);
    return ok ? NULL : "PART@0xAA, address 0x08-0x77, or i2s";
}

static const char *key_microphone(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long slots;
    bool ok = part_at(value, wiring->microphone, &wiring->microphone_address, &after) && *after == '/'
              && number_in(after + 1, 1, BOARD_AUDIO_SLOT_MAX, &slots, &after) && !*after && !board_audio_microphone_is_pdm(wiring);
    wiring->microphone_slots = ok ? (int) slots : 0;
    return ok ? NULL : "PART@0xAA/SLOTS, 1-8 slots, not pdm (apdm)";
}

static const char *key_slot_map(board_audio_wiring_t *wiring, const char *value)
{
    int slots[4];
    if (!list_in(value, 4, -1, BOARD_AUDIO_SLOT_MAX - 1, slots)) {
        return "LEFT,RIGHT,REFERENCE,HEADSET, slot 0-7 or -1";
    }
    wiring->slot_left = slots[0], wiring->slot_right = slots[1], wiring->slot_reference = slots[2], wiring->slot_headset = slots[3];
    return NULL;
}

static const char *key_bus(board_audio_wiring_t *wiring, const char *value)
{
    return list_in(value, 2, 0, PIN_MAX, wiring->i2c) ? NULL : "SDA,SCL, GPIO 0-54";
}

static const char *key_i2s(board_audio_wiring_t *wiring, const char *value)
{
    return list_in(value, 5, -1, PIN_MAX, wiring->i2s) ? NULL : "MCLK,BCLK,LRCLK,DOUT,DIN, GPIO 0-54 or -1";
}

static const char *key_amplifier_expander(board_audio_wiring_t *wiring, const char *value)
{
    board_io_expander_hold_t holds[BOARD_IO_HOLD_MAX];   /* the parser may write every slot before it counts */
    if (board_io_expander_holds_parse(value, holds) != 1) {
        return "0xAA:PIN:LEVEL, one expander output";
    }
    wiring->amplifier_expander_address = holds[0].address, wiring->amplifier_pin = holds[0].pin, wiring->amplifier_level = holds[0].level;
    if (!wiring->amplifier_expander[0]) {
        strcpy(wiring->amplifier_expander, "pi4ioe5v6408");   /* the chip a line named before aampc existed */
    }
    return NULL;
}

static const char *key_amplifier_chip(board_audio_wiring_t *wiring, const char *value)
{
    size_t length = strlen(value);
    for (size_t at = 0; at < length; at++) {
        if (!isalnum((unsigned char) value[at])) {
            return "letters and digits";
        }
    }
    if (!length || length >= BOARD_AUDIO_PART_MAX) {
        return "a chip name of 1-15 characters";
    }
    for (size_t at = 0; at <= length; at++) {
        wiring->amplifier_expander[at] = (char) tolower((unsigned char) value[at]);
    }
    return NULL;
}

/* `GPIO:LEVEL` with the level 0 or 1. */
static bool gpio_level_in(const char *value, int *gpio, int *level)
{
    const char *after;
    long pin = 0, high = 0;
    bool ok = number_in(value, 0, PIN_MAX, &pin, &after) && *after == ':' && number_in(after + 1, 0, 1, &high, &after) && !*after;
    *gpio = ok ? (int) pin : -1, *level = ok ? (int) high : 0;
    return ok;
}

static const char *key_amplifier_gpio(board_audio_wiring_t *wiring, const char *value)
{
    wiring->amplifier_expander[0] = '\0', wiring->amplifier_expander_address = 0;
    return gpio_level_in(value, &wiring->amplifier_pin, &wiring->amplifier_level) ? NULL : "GPIO:LEVEL";
}

static const char *key_pdm(board_audio_wiring_t *wiring, const char *value)
{
    int pins[2];
    if (!list_in(value, 2, 0, PIN_MAX, pins)) {
        return "CLK,DIN, GPIO 0-54";
    }
    strcpy(wiring->microphone, "pdm");
    wiring->microphone_slots = 1, wiring->slot_left = 0, wiring->i2s[1] = pins[0], wiring->i2s[4] = pins[1];
    return NULL;
}

static const char *key_microphone_power(board_audio_wiring_t *wiring, const char *value)
{
    return gpio_level_in(value, &wiring->microphone_power_pin, &wiring->microphone_power_level) ? NULL : "GPIO:LEVEL";
}

static const char *key_dac(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long gpio = 0;
    bool ok = number_in(value, 1, PIN_MAX, &gpio, &after) && !*after;
    wiring->dac_pin = ok ? (int) gpio : 0;
    return ok ? NULL : "GPIO 1-54";
}

static const char *key_allowed(board_audio_wiring_t *wiring, const char *value)
{
    wiring->allowed_at_start = value[0] == '1';
    return (value[0] == '0' || value[0] == '1') && !value[1] ? NULL : "0 or 1";
}

static const char *key_rate(board_audio_wiring_t *wiring, const char *value)
{
    const char *after;
    long rate = 0;
    wiring->rate_hz = number_in(value, 8000, 48000, &rate, &after) && !*after ? (int) rate : 0;
    return wiring->rate_hz ? NULL : "8000-48000";
}

static const struct {
    const char    *key;
    key_handler_t  handler;
} KEYS[] = {
    {"acodec", key_codec}, {"amic", key_microphone}, {"amicmap", key_slot_map}, {"abus", key_bus}, {"ai2s", key_i2s},
    {"aampc", key_amplifier_chip}, {"aamp", key_amplifier_expander}, {"aampg", key_amplifier_gpio}, {"arate", key_rate}, {"aon", key_allowed},
    {"adac", key_dac}, {"apdm", key_pdm}, {"amicpow", key_microphone_power},
};
enum {
    KEY_CODEC, KEY_MICROPHONE, KEY_SLOT_MAP, KEY_BUS, KEY_I2S, KEY_AMPLIFIER_CHIP, KEY_AMPLIFIER_EXPANDER, KEY_AMPLIFIER_GPIO, KEY_RATE, KEY_ALLOWED,
    KEY_DAC, KEY_PDM, KEY_MICROPHONE_POWER, KEY_COUNT
};
_Static_assert(sizeof KEYS / sizeof KEYS[0] == KEY_COUNT, "a key without its place");

static int reject(char *reason, size_t size, const char *key, const char *why)
{
    snprintf(reason, size, "%s: %s", key, why);
    return -1;
}

/* One `key=value` word of `length` characters at `word`, taken into `wiring`; -1 with the reason when it is not whole. `seen` marks the keys met. */
static int word_take(const char *word, size_t length, board_audio_wiring_t *wiring, bool *seen, char *reason, size_t size)
{
    const char *equals = memchr(word, '=', length);
    char key[16], value[64];
    if (!equals || equals == word || equals == word + length - 1) {
        return reject(reason, size, "word", "not key=value");
    }
    if ((size_t) (equals - word) >= sizeof key || (size_t) (word + length - equals - 1) >= sizeof value) {
        return reject(reason, size, "word", "too long");
    }
    memcpy(key, word, (size_t) (equals - word));
    key[equals - word] = '\0';
    memcpy(value, equals + 1, (size_t) (word + length - equals - 1));
    value[word + length - equals - 1] = '\0';
    for (int known = 0; known < KEY_COUNT; known++) {
        if (strcmp(KEYS[known].key, key)) {
            continue;
        }
        if (seen[known]) {
            return reject(reason, size, key, "repeated");
        }
        seen[known] = true;
        const char *why = KEYS[known].handler(wiring, value);
        return why ? reject(reason, size, key, why) : 0;
    }
    return reject(reason, size, key, "unknown key");
}

static void wiring_defaults(board_audio_wiring_t *wiring)
{
    memset(wiring, 0, sizeof *wiring);
    wiring->slot_left = wiring->slot_right = wiring->slot_reference = wiring->slot_headset = wiring->amplifier_pin = wiring->microphone_power_pin = -1;
    wiring->i2c[0] = wiring->i2c[1] = -1;
    for (int pin = 0; pin < 5; pin++) {
        wiring->i2s[pin] = -1;
    }
    wiring->rate_hz = 16000;
}

/* The I2S lines the parts need are wired, and no GPIO is named twice (a line not wired, -1, may repeat); a PDM microphone needs its clock and data only, a DAC speaker none. */
static const char *pins_problem(const board_audio_wiring_t *wiring, bool clocked, const char **key)
{
    int amplifier_gpio = wiring->amplifier_expander_address ? -1 : wiring->amplifier_pin;
    int pins[] = {wiring->i2c[0], wiring->i2c[1], wiring->i2s[0], wiring->i2s[1], wiring->i2s[2], wiring->i2s[3], wiring->i2s[4], wiring->microphone_power_pin,
                  wiring->dac_pin ? wiring->dac_pin : -1, amplifier_gpio};
    int count = (int) (sizeof pins / sizeof pins[0]);
    *key = "ai2s";
    if (clocked
        && (wiring->i2s[1] < 0 || wiring->i2s[2] < 0 || (wiring->codec[0] && wiring->i2s[3] < 0) || (wiring->microphone[0] && wiring->i2s[4] < 0))) {
        return "missing, or a line the parts need is -1";
    }
    *key = "pins";
    for (int first = 0; first < count; first++) {
        for (int second = first + 1; second < count; second++) {
            if (pins[first] >= 0 && pins[first] == pins[second]) {
                return "a GPIO is named twice";
            }
        }
    }
    return NULL;
}

/* One amplifier switch, and a chip name only beside its expander output. */
static const char *amplifier_problem(const bool *seen, const char **key)
{
    *key = "aamp";
    if (seen[KEY_AMPLIFIER_EXPANDER] && seen[KEY_AMPLIFIER_GPIO]) {
        return "an expander output and a GPIO both";
    }
    *key = "aampc";
    return seen[KEY_AMPLIFIER_CHIP] && !seen[KEY_AMPLIFIER_EXPANDER] ? "a chip without aamp" : NULL;
}

/* A DAC speaker and a PDM microphone each stand alone, and only the PDM microphone has a power switch: a codec would lose its registers with it. */
static const char *alone_problem(const bool *seen, const char **key)
{
    bool wired = seen[KEY_CODEC] || seen[KEY_MICROPHONE] || seen[KEY_BUS] || seen[KEY_I2S];
    *key = "adac";
    if (seen[KEY_DAC] && (wired || seen[KEY_PDM])) {
        return "a DAC speaker takes no part, I2C or I2S";
    }
    *key = "apdm";
    if (seen[KEY_PDM] && (wired || seen[KEY_SLOT_MAP])) {
        return "it takes no codec, bus or I2S key";
    }
    *key = "amicpow";
    return seen[KEY_MICROPHONE_POWER] && !seen[KEY_PDM] ? "it switches a PDM microphone only" : NULL;
}

/* The register bus a codec, an ADC or an I2S speaker's expander needs; a DAC's expander is the panel's own. */
static const char *bus_problem(const board_audio_wiring_t *wiring, const bool *seen, bool clocked, const char **key)
{
    bool registers = (seen[KEY_CODEC] && strcmp(wiring->codec, BOARD_AUDIO_PLAIN_I2S)) || seen[KEY_MICROPHONE];
    *key = "abus";
    return !seen[KEY_BUS] && (registers || (clocked && seen[KEY_AMPLIFIER_EXPANDER])) ? "missing" : NULL;
}

/* What the keys together must give: a part to drive, its buses, one amplifier switch, a GPIO named once. NULL when whole, else the key and reason. */
static const char *whole_problem(const board_audio_wiring_t *wiring, const bool *seen, const char **key)
{
    bool clocked = seen[KEY_CODEC] || seen[KEY_MICROPHONE];
    *key = "acodec";
    if (!clocked && !seen[KEY_DAC] && !seen[KEY_PDM]) {
        return "no acodec, amic, adac or apdm";
    }
    const char *problem = amplifier_problem(seen, key);
    problem = problem ? problem : alone_problem(seen, key);
    problem = problem ? problem : bus_problem(wiring, seen, clocked, key);
    return problem ? problem : pins_problem(wiring, clocked, key);
}

/* The microphone's slots: a left one inside the frame, none beyond it, none twice. */
static const char *slots_problem(const board_audio_wiring_t *wiring)
{
    int slot[4] = {wiring->slot_left, wiring->slot_right, wiring->slot_reference, wiring->slot_headset};
    if (slot[0] < 0 || slot[0] >= wiring->microphone_slots) {
        return "no left slot in the frame";
    }
    for (int first = 0; first < 4; first++) {
        if (slot[first] >= wiring->microphone_slots) {
            return "a slot beyond the frame";
        }
        for (int second = first + 1; second < 4; second++) {
            if (slot[first] >= 0 && slot[first] == slot[second]) {
                return "a slot named twice";
            }
        }
    }
    return NULL;
}

int board_audio_line_parse(const char *body, board_audio_wiring_t *wiring, char *reason, size_t reason_size)
{
    bool seen[KEY_COUNT] = {false};
    wiring_defaults(wiring);
    if (!body || strlen(body) > 255) {
        return reject(reason, reason_size, "line", "empty or over 255 characters");
    }
    for (const char *at = body; *at;) {
        at += strspn(at, " ");
        size_t length = strcspn(at, " ");
        if (length && word_take(at, length, wiring, seen, reason, reason_size)) {
            return -1;
        }
        at += length;
    }
    const char *key, *problem = whole_problem(wiring, seen, &key);
    if (!problem && wiring->microphone[0]) {
        key = "amicmap";
        problem = slots_problem(wiring);
    }
    return problem ? reject(reason, reason_size, key, problem) : 0;
}
