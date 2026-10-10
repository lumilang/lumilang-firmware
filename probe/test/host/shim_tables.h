/* Force-included ahead of every firmware source. board_profiles.h's tables
 * are `static const` per translation unit, so a mutant could not change one.
 * The header is included here under other names (its #pragma once then makes
 * the firmware's own include a no-op) and the four tables the firmware reads
 * are pointed at one writable copy that tables.c resets for every run. */
#pragma once

#define PROBE_BOARDS      sim_rom_boards
#define PROBE_CANDIDATES  sim_rom_candidates
#define PROBE_REF         sim_rom_ref
#define PROBE_RGB_CONTROL sim_rom_rgb_control
#include "board_profiles.h"
#undef PROBE_BOARDS
#undef PROBE_CANDIDATES
#undef PROBE_REF
#undef PROBE_RGB_CONTROL

extern probe_board_t       sim_boards[PROBE_BOARD_COUNT];
extern probe_candidate_t   sim_candidates[PROBE_CANDIDATE_COUNT];
extern probe_ref_board_t   sim_ref[PROBE_REF_COUNT];
extern probe_rgb_control_t sim_rgb_control[PROBE_RGB_CONTROL_COUNT];
#define PROBE_BOARDS      sim_boards
#define PROBE_CANDIDATES  sim_candidates
#define PROBE_REF         sim_ref
#define PROBE_RGB_CONTROL sim_rgb_control
