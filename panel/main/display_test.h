#pragma once
/* @req UI-118
 * The display test screen: full-screen pictures that make a wrong glass visible (align, motion, colour, burst, ghost,
 * light), each a LumiLang document of the panel's own on lumilang's overlay. It writes nothing to NVS and takes no setup field. */
#include <stdbool.h>
#include <stdint.h>

#include "gesture.h"
#include "keyscheme.h"

typedef enum {
    DISPLAY_TEST_ALIGN, DISPLAY_TEST_MOTION, DISPLAY_TEST_COLOUR, DISPLAY_TEST_BURST, DISPLAY_TEST_GHOST, DISPLAY_TEST_LIGHT,
    DISPLAY_TEST_MODES
} display_test_mode_t;

#define DISPLAY_TEST_VERB "sys.dtest"             /* the settings row's tap; the strip's verbs extend it */
#define DISPLAY_TEST_STRIP_MS 4000
#define DISPLAY_TEST_CAP_MS (10 * 60 * 1000)

/* A colour panel with a touch screen or at least one key: otherwise the test could not be left. */
bool display_test_input_fits(bool paper, bool pointer, int keypads);
/* The same, read from the registered input devices; `paper`: an e-paper (HW-134). */
bool display_test_available(bool paper);

/* LVGL task only. True when the mode is up; a mode lumilang refuses (its pool, CAP-1) is skipped with one log line and false. */
bool display_test_start(display_test_mode_t mode);
void display_test_stop(void);
bool display_test_active(void);

/* A verb under DISPLAY_TEST_VERB, from the settings row or the strip: acted on in the next service pass. False for any other. */
bool display_test_event(const char *verb);
/* From any task: the next service pass starts the mode, or stops the test when `mode` is DISPLAY_TEST_MODES. */
void display_test_request(display_test_mode_t mode);
/* Every pass of the UI loop: acts on a request, steps a mode's phases, hides the strip, ends the test after its cap and
 * keeps `wake` awake. */
void display_test_service(wake_t *wake, uint32_t now_ms);

/* A key by role; true when the test took it (always while it runs). `can_back`: some key says back, else act leaves. */
bool display_test_key(ks_role_t role, bool can_back);

/* The seam for the Display options screen (UI-119): the strip stands this many pixels above the bottom edge, and shows
 * a Settings button when a hook is set. */
void display_test_set_strip_inset(int bottom_pixels);
void display_test_set_settings_hook(void (*hook)(void));
