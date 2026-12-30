/* @req HW-251. Each colour e-paper vendor's init, byte for byte as its source sends it, and the board rows that pick one; see
 * epd_colour.h. test_board_io_epd_colour.c holds every table to the bytes the board documents cite, test_board_io.py every row
 * to its reference entry. Deviations, all unseen on glass: PON goes per frame (Seeed's 7.3" init sends it last), the vendors'
 * 20-50 ms pauses around PON and DRF are left to BUSY, and a command for two controllers goes to one, then the other. */
#include <stddef.h>
#include <string.h>
#include <strings.h>

#include "board_io_id.h"
#include "epd_colour.h"

#define MASTER EPD_COLOUR_STEP_MASTER
#define END EPD_COLOUR_STEP_END
/* Spectra 6 (Seeed_GFX ED2208_Defines.h and T133A01_Defines.h COLOR_GET) and ACeP (Waveshare epd7in3f.h, Inkplate pins.h). */
#define SPECTRA_CODES {0x0, 0x1, 0x2, 0x3, 0x5, 0x6, EPD_COLOUR_NO_INK}
#define ACEP_CODES {0x0, 0x1, 0x5, 0x4, 0x3, 0x2, 0x6}

/* The ED2208 set as Seeed_GFX, Waveshare's 7.3" F module and OpenPaper 7 send it; they differ only where the macros take a byte. */
#define ED2208_OPEN \
    0xaa, 6, 0x49, 0x55, 0x20, 0x08, 0x09, 0x18, \
    0x01, 6, 0x3f, 0x00, 0x32, 0x2a, 0x0e, 0x2a
#define ED2208_BOOSTERS(btst2_third, btst2_fourth) \
    0x00, 2, 0x5f, 0x69, \
    0x03, 4, 0x00, 0x54, 0x00, 0x44, \
    0x05, 4, 0x40, 0x1f, 0x1f, 0x2c, \
    0x06, 4, 0x6f, 0x1f, btst2_third, btst2_fourth, \
    0x08, 4, 0x6f, 0x1f, 0x1f, 0x22
#define ED2208_CLOSE(pll, t_vdcs) \
    0x13, 2, 0x00, 0x04, \
    0x30, 1, pll, \
    0x41, 1, 0x00, \
    0x50, 1, 0x3f, \
    0x60, 2, 0x02, 0x00, \
    0x61, 4, 0x03, 0x20, 0x01, 0xe0, \
    0x82, 1, 0x1e, \
    0x84, 1, t_vdcs, \
    0x86, 1, 0x00, \
    0xe3, 1, 0x2f, \
    0xe0, 1, 0x00, \
    0xe6, 1, 0x00, \
    END

/* Seed-Studio/Seeed_GFX@0dfdd713 TFT_Drivers/ED2208_Init.h (TFT_eSPI's BSD licence, NOTICE), the reTerminal E1002 and XIAO EE04 7.3" Spectra 6. */
static const uint8_t ED2208_SEEED[] = {ED2208_OPEN, ED2208_BOOSTERS(0x16, 0x25), ED2208_CLOSE(0x02, 0x01)};
/* Waveshare e-Paper Arduino epd7in3f.cpp lines 52-147 (MIT, NOTICE), the 7.3" ACeP seven-colour (F) module. */
static const uint8_t ACEP73_WAVESHARE[] = {ED2208_OPEN, ED2208_BOOSTERS(0x1f, 0x22), ED2208_CLOSE(0x3c, 0x00)};
/* paperlesspaper OpenPaper 7 firmware, its GxEPD2 GDEP073E01 _InitDisplay lines 555-650 (the active block; GPL-3.0, NOTICE): no booster settings. */
static const uint8_t OPENPAPER7[] = {ED2208_OPEN, 0x00, 1, 0x5f, ED2208_CLOSE(0x02, 0x01)};

/* Waveshare PhotoPainter (7.3" Spectra 6) display_bsp.cpp lines 186-251; it sends BTST2 again after power-on (lines 149-167). MIT, NOTICE. */
static const uint8_t PHOTOPAINTER[] = {
    0xaa, 6, 0x49, 0x55, 0x20, 0x08, 0x09, 0x18,
    0x01, 1, 0x3f,
    0x00, 2, 0x5f, 0x69,
    0x03, 4, 0x00, 0x54, 0x00, 0x44,
    0x05, 4, 0x40, 0x1f, 0x1f, 0x2c,
    0x06, 4, 0x6f, 0x1f, 0x17, 0x49,
    0x08, 4, 0x6f, 0x1f, 0x1f, 0x22,
    0x30, 1, 0x03,
    0x50, 1, 0x3f,
    0x60, 2, 0x02, 0x00,
    0x61, 4, 0x03, 0x20, 0x01, 0xe0,
    0x84, 1, 0x01,
    0xe3, 1, 0x2f,
    END,
};
static const uint8_t PHOTOPAINTER_POWERED[] = {0x06, 4, 0x6f, 0x1f, 0x17, 0x49, END};

/* Soldered Inkplate library Inkplate6COLORDriver.cpp lines 378-413: the values are the library's, LGPL-3.0 (NOTICE). The AC057TC1
 * 5.65" ACeP on an SPD1656; its display() writes TRES again before the data. */
static const uint8_t UC8159_INKPLATE[] = {
    0x00, 2, 0xef, 0x08,
    0x01, 4, 0x37, 0x00, 0x05, 0x05,
    0x03, 1, 0x00,
    0x06, 3, 0xc7, 0xc7, 0x1d,
    0x41, 1, 0x00,
    0x50, 1, 0x37,
    0x60, 1, 0x20,
    0x61, 4, 0x02, 0x58, 0x01, 0xc0,
    0xe3, 1, 0xaa,
    0x50, 1, 0x37,
    END,
};
static const uint8_t UC8159_INKPLATE_DATA[] = {0x61, 4, 0x02, 0x58, 0x01, 0xc0, END};

/* Seeed_GFX@0dfdd713 TFT_Drivers/T133A01_Defines.h lines 58-80 and 178-219 (TFT_eSPI's BSD licence, NOTICE), the reTerminal E1004 and XIAO EE02 13.3" Spectra 6:
 * a step without its second chip select goes to the master alone. */
static const uint8_t T133A01_SEEED[] = {
    0x74, MASTER | 9, 0x00, 0x0c, 0x0c, 0xd9, 0xdd, 0xdd, 0x15, 0x15, 0x55,
    0xf0, 6, 0x49, 0x55, 0x13, 0x5d, 0x05, 0x10,
    0x00, 2, 0xdf, 0x69,
    0x30, 1, 0x08,
    0xa5, MASTER | 3, 0x44, 0x54, 0x00,
    0x50, 1, 0x37,
    0x60, 2, 0x03, 0x03,
    0x86, 1, 0x10,
    0xe3, 1, 0x22,
    0x61, 4, 0x04, 0xb0, 0x03, 0x20,
    0x01, MASTER | 6, 0x0f, 0x00, 0x28, 0x2c, 0x28, 0x38,
    0xb6, MASTER | 1, 0x07,
    0x06, MASTER | 2, 0xe0, 0x20,
    0xb7, MASTER | 1, 0x01,
    0x05, MASTER | 2, 0xe0, 0x20,
    0xb0, MASTER | 1, 0x01,
    0xb1, MASTER | 1, 0x02,
    END,
};
static const uint8_t T133A01_SEEED_DATA[] = {0xe0, 1, 0x01, END};

/* TRES 1200 x 800 for a 1200 x 1600 glass split in columns is what every vendor sends; none explains it.
 * The 13.3" Spectra 6 tables in Good Display's GDEP133C02 order (its sample code GDEP133C02.c lines 18-75 and 138-210, no licence found, NOTICE); the
 * boards differ only in PSR's second byte, PLL and the booster bytes, as each vendor sends them. */
#define T133_HEAD(psr) \
    0x74, MASTER | 9, 0xc0, 0x1c, 0x1c, 0xcc, 0xcc, 0xcc, 0x15, 0x15, 0x55, \
    0xf0, 6, 0x49, 0x55, 0x13, 0x5d, 0x05, 0x10, \
    0x00, 2, 0xdf, psr
#define T133_TAIL(booster_first, booster_second) \
    0x50, 1, 0xf7, \
    0x60, 2, 0x03, 0x03, \
    0x86, 1, 0x10, \
    0xe3, 1, 0x22, \
    0xe0, 1, 0x01, \
    0x61, 4, 0x04, 0xb0, 0x03, 0x20, \
    0x01, MASTER | 6, 0x0f, 0x00, 0x28, 0x2c, 0x28, 0x38, \
    0xb6, MASTER | 1, 0x07, \
    0x06, MASTER | 2, booster_first, booster_second, \
    0xb7, MASTER | 1, 0x01, \
    0x05, MASTER | 2, booster_first, booster_second, \
    0xb0, MASTER | 1, 0x01, \
    0xb1, MASTER | 1, 0x02, \
    END

/* Good Display's own ESP32-S3 board (GDEP133C02.c). */
static const uint8_t T133_GOODDISPLAY[] = {T133_HEAD(0x09), T133_TAIL(0xe8, 0x28)};
/* Waveshare 13.3" E6 epaper_port.c lines 18-73 and 285-358 (Apache-2.0, NOTICE). */
static const uint8_t T133_WAVESHARE[] = {T133_HEAD(0x69), T133_TAIL(0xe8, 0x28)};
/* Soldered Inkplate 13SPECTRA pins.h lines 70-89 and screenInit 630-660: the library's values, LGPL-3.0 (NOTICE); PLL as well. */
static const uint8_t T133_INKPLATE[] = {T133_HEAD(0x6b), 0x30, 1, 0x08, T133_TAIL(0xd8, 0x18)};
/* paperlesspaper OpenPaper L firmware, its GxEPD2 default init lines 729-753 (GPL-3.0, NOTICE). */
static const uint8_t T133_OPENPAPER[] = {T133_HEAD(0x69), T133_TAIL(0xd8, 0x18)};

enum {
    PROFILE_ED2208,
    PROFILE_ACEP73,
    PROFILE_PHOTOPAINTER,
    PROFILE_OPENPAPER7,
    PROFILE_UC8159,
    PROFILE_T133A01,
    PROFILE_T133_GOODDISPLAY,
    PROFILE_T133_WAVESHARE,
    PROFILE_T133_INKPLATE,
    PROFILE_T133_OPENPAPER,
};

static const epd_colour_profile_t PROFILES[] = {
    [PROFILE_ED2208] = {"ed2208 (Seeed)", ED2208_SEEED, NULL, NULL, SPECTRA_CODES, 800, 480, 10, false, false},
    [PROFILE_ACEP73] = {"7.3F ACeP (Waveshare)", ACEP73_WAVESHARE, NULL, NULL, ACEP_CODES, 800, 480, 10, false, false},
    [PROFILE_PHOTOPAINTER] = {"PhotoPainter (Waveshare)", PHOTOPAINTER, NULL, PHOTOPAINTER_POWERED, SPECTRA_CODES, 800, 480, 10, false, false},
    [PROFILE_OPENPAPER7] = {"OpenPaper 7 (paperlesspaper)", OPENPAPER7, NULL, NULL, SPECTRA_CODES, 800, 480, 10, false, false},
    [PROFILE_UC8159] = {"uc8159 (Inkplate 6COLOR)", UC8159_INKPLATE, UC8159_INKPLATE_DATA, NULL, ACEP_CODES, 600, 448, 2, false, true},
    [PROFILE_T133A01] = {"t133a01 (Seeed)", T133A01_SEEED, T133A01_SEEED_DATA, NULL, SPECTRA_CODES, 1200, 1600, 10, true, false},
    [PROFILE_T133_GOODDISPLAY] = {"GDEP133C02 (Good Display)", T133_GOODDISPLAY, NULL, NULL, SPECTRA_CODES, 1200, 1600, 10, true, false},
    [PROFILE_T133_WAVESHARE] = {"13.3E6 (Waveshare)", T133_WAVESHARE, NULL, NULL, SPECTRA_CODES, 1200, 1600, 10, true, false},
    [PROFILE_T133_INKPLATE] = {"Inkplate 13SPECTRA (Soldered)", T133_INKPLATE, NULL, NULL, SPECTRA_CODES, 1200, 1600, 10, true, false},
    [PROFILE_T133_OPENPAPER] = {"OpenPaper L (paperlesspaper)", T133_OPENPAPER, NULL, NULL, SPECTRA_CODES, 1200, 1600, 10, true, false},
};

/* A controller name's family and the table it takes when no board row says otherwise. */
static const struct {
    const char *number;
    uint8_t     profile;
} FAMILIES[] = {
    {"2208", PROFILE_ED2208}, {"T133", PROFILE_T133A01}, {"8159", PROFILE_UC8159}, {"SPD1656", PROFILE_UC8159},
};

/* The sources are the reference entries' (boards/reference/boards/<id>.yaml) and their confirmations; the second chip select is the
 * right half's. */
typedef struct {
    const char *board;
    uint8_t     profile;
    int8_t      second_cs;
} board_row_t;

static const board_row_t BOARDS[] = {
    {"seeed_reterminal_e1002", PROFILE_ED2208, -1},
    {"seeed_ee04_73e6", PROFILE_ED2208, -1},
    {"waveshare_photopainter_73", PROFILE_PHOTOPAINTER, -1},
    {"paperlesspaper_openpaper_7", PROFILE_OPENPAPER7, -1},
    {"waveshare_epaper_73f", PROFILE_ACEP73, -1},
    {"soldered_inkplate_6color", PROFILE_UC8159, -1},
    {"seeed_reterminal_e1004", PROFILE_T133A01, 2},
    {"seeed_ee02", PROFILE_T133A01, 41},
    {"gooddisplay_esp32_133c02", PROFILE_T133_GOODDISPLAY, 17},
    {"soldered_inkplate_13spectra", PROFILE_T133_INKPLATE, 39},
    {"waveshare_133e6", PROFILE_T133_WAVESHARE, 3},
    {"paperlesspaper_openpaper_l", PROFILE_T133_OPENPAPER, 19},
};

/* Case-insensitive, as board_io_panel_kind() reads a part number. */
static int family_of(const char *controller)
{
    for (size_t family = 0; controller && family < sizeof FAMILIES / sizeof FAMILIES[0]; family++) {
        size_t length = strlen(FAMILIES[family].number);
        for (const char *at = controller; *at; at++) {
            if (!strncasecmp(at, FAMILIES[family].number, length)) {
                return (int) family;
            }
        }
    }
    return -1;
}

bool epd_colour_named(const char *controller)
{
    return family_of(controller) >= 0;
}

const epd_colour_profile_t *epd_colour_profile(const char *board, const char *controller, int *second_cs)
{
    int family = family_of(controller);
    const board_row_t *row = board_io_id_row(BOARDS, sizeof BOARDS / sizeof BOARDS[0], sizeof BOARDS[0], board);
    *second_cs = -1;
    if (family < 0) {
        return NULL;
    }
    const epd_colour_profile_t *standard = &PROFILES[FAMILIES[family].profile];
    if (row && PROFILES[row->profile].dual == standard->dual) {
        *second_cs = row->second_cs;
        return &PROFILES[row->profile];
    }
    return standard->dual ? NULL : standard;
}

int epd_colour_clock_hz(const char *board, const char *controller, int fallback)
{
    int second_cs;
    const epd_colour_profile_t *profile = epd_colour_profile(board, controller, &second_cs);
    int vendor_hz = profile ? profile->clock_mhz * 1000 * 1000 : fallback;
    return vendor_hz < fallback ? vendor_hz : fallback;
}
