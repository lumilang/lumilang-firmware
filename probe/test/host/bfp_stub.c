/* The host world's side of board_fp's ESP layer (bfp_esp.c), whose chip, flash and reset reads
 * have no host equivalent. The pin and ADC reads (bfp_pin.c, bfp_adc.c) run for real. */
#include "bfp_esp.h"
#include "idf/idf_all.h"
void probe_fingerprint(const char *what);

void bfp_esp_flash_id(int *mfr, int *dev) { *mfr = 0xEF; *dev = 0x4018; }
int bfp_esp_strap(void) { return 0; }
int bfp_esp_reset_reason(void) { return 1; }
void probe_fingerprint(const char *what) { (void) what; }
