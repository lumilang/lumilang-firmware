/* truths.c: the boards the console tests run against. */
#pragma once

#include "panel_map.h"
#include "sim.h"

bool truth_rail_board(const char *id, truth_t *truth);
bool truth_esp32p4_rail_board(const char *id, truth_t *truth);
bool truth_i2c_case(const char *id, truth_t *truth);
bool truth_console_pins_case(const char *id, truth_t *truth);   /* @req HW-116 */
bool truth_expander_case(const char *id, truth_t *truth);   /* @req HW-84 @req HW-85 */
bool truth_fingerprint_profile(const char *id, truth_t *truth);   /* @req HW-34 */
