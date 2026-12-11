/* @req HW-34
 * What the probe and the panel harnesses share: the silicon, the pins and the secrets they are
 * seeded with. The records, the console lines and the collector are the firmware's own. */
#pragma once

#include <stdbool.h>

#include "bfp_esp.h"
#include "board_fp.h"

/* Fake credentials: every harness prints nothing of them, so one that shows up in an output
 * came out of the firmware. Short enough for the panel_config_t string fields. */
extern const char *const HOST_CANARY[];

bool host_pick_chip(const char *name);            /* esp32, esp32s3 or esp32c3 */
void host_seed_secrets(void);                      /* canaries into freed heap and stack */
const bfp_hal_t *host_hal(void);
int  host_main_chip_args(int argc, char **argv);  /* handles --canaries; -1: go on */
