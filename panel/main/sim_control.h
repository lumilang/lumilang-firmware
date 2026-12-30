#pragma once
#include <stdbool.h>

#include "esp_err.h"

/* Start the console reader (line protocol over the console UART). The verbs it
 * feeds are in ctrl_channel.h, which is compiled on every backend; this half
 * is the bench's way in and is compiled only under PANEL_SIM. */
esp_err_t sim_control_init(void);

/* LUMILANG and FSTATE, offered to a line before the plugin registry sees it.
 * Declared weak by ctrl_channel.c so an image without this file simply does
 * not carry them - nor their two SIM_LINE_MAX buffers. */
bool sim_control_verb(const char *line);

/* The bench's finger (FINGER x y): a pointer read of the hardware that is down at x, y for 150 ms, entering ctrl_channel.c's read
 * hook where a touch controller's sample does, so it is a press by hand to the gate and not a stroke of the channel. Declared only
 * under PANEL_SIM; no board image carries it. @req SEC-63 */
#if PANEL_SIM
#include "lumilang.h"
bool sim_finger_read(lumilang_sample_t *sample);
#endif

/* The deferred half of LUMILANG: a render must happen on the LVGL task. Called
 * from ctrl_service(), weak in the same way. */
void sim_control_service(void);
