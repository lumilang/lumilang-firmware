/* The one writable copy of the generated tables the firmware reads (see
 * shim_tables.h), and the read-only originals every run starts from. */
#include <string.h>

#include "board_profiles.h"
#include "tables.h"

probe_board_t       sim_boards[PROBE_BOARD_COUNT];
probe_candidate_t   sim_candidates[PROBE_CANDIDATE_COUNT];
probe_ref_board_t   sim_ref[PROBE_REF_COUNT];
probe_rgb_control_t sim_rgb_control[PROBE_RGB_CONTROL_COUNT];

void tables_reset(void)
{
    memcpy(sim_boards, PROBE_BOARDS, sizeof(sim_boards));
    memcpy(sim_candidates, PROBE_CANDIDATES, sizeof(sim_candidates));
    memcpy(sim_ref, PROBE_REF, sizeof(sim_ref));
    memcpy(sim_rgb_control, PROBE_RGB_CONTROL, sizeof(sim_rgb_control));
}

const probe_candidate_t *rom_candidate(const char *id)
{
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        if (!strcmp(PROBE_CANDIDATES[i].id, id)) {
            return &PROBE_CANDIDATES[i];
        }
    }
    return NULL;
}

int rom_candidate_count(void) { return (int) PROBE_CANDIDATE_COUNT; }
const probe_candidate_t *rom_candidate_at(int i) { return &PROBE_CANDIDATES[i]; }

probe_candidate_t *sim_candidate(const char *id)
{
    for (size_t i = 0; i < PROBE_CANDIDATE_COUNT; i++) {
        if (!strcmp(sim_candidates[i].id, id)) {
            return &sim_candidates[i];
        }
    }
    return NULL;
}

probe_board_t *sim_board(const char *id)
{
    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        if (!strcmp(sim_boards[i].id, id)) {
            return &sim_boards[i];
        }
    }
    return NULL;
}

/* The pins the corpus has used for a role, most used first. */
int rom_role_pins(const char *role, int *out, int max)
{
    int n = 0;
    for (size_t f = 0; f < PROBE_PIN_FREQ_COUNT && n < max; f++) {
        if (!strcmp(PROBE_PIN_FREQ[f].role, role)) {
            out[n++] = PROBE_PIN_FREQ[f].pin;
        }
    }
    return n;
}
