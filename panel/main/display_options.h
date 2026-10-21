#pragma once
/* @req UI-119
 * The Display screen: the display options a person can mend at the glass, staged and applied together through
 * panel_settings_propose() (rotation live through UI-115's field), a LumiLang document of the panel's own on lumilang's
 * overlay. Its one key of its own is dtest/resume: after a restart it caused, the display test opens once more. */
#include <stdbool.h>

#include "panel.h"
#include "screen_confirm.h"

#define DISPLAY_OPTIONS_VERB "sys.display"   /* the settings row's tap; the screen's verbs extend it */

/* Early in app_main, with NVS up and this boot's trial step known: reads and erases dtest/resume, hooks the test's
 * Settings control and the kept verdict. */
void display_options_boot(confirm_boot_t step);

/* A colour panel the person can reach: the test's rule (touch or a key, no e-paper) and a stored configuration. */
bool display_options_available(void);

/* From any task: the next service pass opens the screen, the test's overlay gone by then. */
void display_options_request(void);
void display_options_close(void);
bool display_options_active(void);
/* Every pass of the UI loop: opens a requested screen. */
void display_options_service(void);
/* The turn on the glass changed: an open screen is written again at the new size. */
void display_options_turned(void);

/* A verb under DISPLAY_OPTIONS_VERB, plain or with a field's pick as text: true when it was one. */
bool display_options_event(const char *verb);
bool display_options_text(const char *verb, const char *pick);
