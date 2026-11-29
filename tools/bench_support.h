#pragma once
/* What the QEMU benches share (tools/lumilangcompare/compare_bench.c, tools/parsebench/parse_bench.c): bench_counter.h's
 * counter, the bundle their driver wrote into raw flash, and the two wraps of the boot. A debug image, never a release one.
 * @req MEA-3 */
#include <stdint.h>
#include <stdio.h>
#include "sdkconfig.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "spi_flash_mmap.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bench_counter.h"

/* The bundle at flash `offset` (a length word, then the fields), mapped and not copied: a document read into the heap would be
 * heap the bench does not own. A bench that cannot find it says so on its console (`tag` names the bench) and ends the emulator. */
static const char *bundle_map(uint32_t offset, const char *tag)
{
    uint32_t length = 0;
    const void *mapped = NULL;
    spi_flash_mmap_handle_t handle;
    if (esp_flash_read(NULL, &length, offset, sizeof length) != ESP_OK || length == 0 || length > 0x180000u) {
        printf("@@%s FATAL {\"why\":\"no bundle at flash offset 0x%x (length %lu)\"}\n@@%s DONE {}\n", tag, (unsigned) offset,
               (unsigned long) length, tag);
    } else if (spi_flash_mmap(offset, (length + 4 + 0xffffu) & ~0xffffu, SPI_FLASH_MMAP_DATA, &mapped, &handle) != ESP_OK) {
        printf("@@%s FATAL {\"why\":\"cannot map the bundle\"}\n@@%s DONE {}\n", tag, tag);
        mapped = NULL;
    }
    if (!mapped) {
        fflush(stdout);
        esp_restart();   /* QEMU runs with -no-reboot, so a finished bench ends the emulator: the driver needs no signal */
    }
    return (const char *) mapped + 4;
}

/* app_main (wrap/ swaps it) starts the bench's task, and esp_adc's boot-time self-calibration, which QEMU's SAR never
 * finishes, is skipped. */
#define BENCH_BOOT(task_function, task_name, stack_bytes)                                                                    \
    void __wrap_app_main(void) { xTaskCreatePinnedToCore(task_function, task_name, stack_bytes, NULL, 5, NULL, 0); }          \
    void __wrap_adc_calc_hw_calibration_code(int unit, int attenuation);                                                     \
    void __wrap_adc_calc_hw_calibration_code(int unit, int attenuation)                                                      \
    {                                                                                                                        \
        (void) unit;                                                                                                         \
        (void) attenuation;                                                                                                  \
    }
