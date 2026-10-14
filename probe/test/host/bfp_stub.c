/* The host world's side of board_fp's ESP layer (bfp_esp.c): the silicon as the truth states it. The pin and ADC reads
 * (bfp_pin.c, bfp_adc.c) run for real. */
#include <string.h>

#include "bfp_esp.h"
#include "idf/idf_all.h"
#include "sim.h"

void bfp_esp_flash_id(int *mfr, int *dev)   // namecheck: ok bfp_esp.h's name
{
    *mfr = T.silicon.flash_maker;
    *dev = T.silicon.flash_device;
}

int bfp_esp_strap(void) { return T.silicon.strap; }   // namecheck: ok bfp_esp.h's name
int bfp_esp_reset_reason(void) { return 1; }

void bfp_esp_silicon(bfp_record_t *record, const char *src)   // namecheck: ok bfp_esp.h's name
{
    bfp_record_init(record, src, T.chip == PL_CHIP_ESP32 ? BFP_ESP32 : BFP_ESP32S3, (unsigned) T.silicon.package);
    strcpy(record->fw, "host");
    record->rev = T.silicon.revision;
    record->cores = 2;
    record->cpu_mhz = T.silicon.cpu_megahertz;
    record->blk = T.silicon.block;
    record->strap = bfp_esp_strap();
    record->rst = bfp_esp_reset_reason();
    record->flash_bytes = (uint32_t) T.silicon.flash_megabytes << 20;
    bfp_esp_flash_id(&record->flash_mfr, &record->flash_dev);
    record->psram_bytes = (uint32_t) T.silicon.psram_megabytes << 20;
    record->psram_mode = T.silicon.psram_mode;
    record->psram_vid = T.silicon.psram_mode ? 0x0d : BFP_NULL;
    record->psram_src = T.silicon.psram_source;
}
