#pragma once
/* @req PLG-30
 * @req PLAB-16
 *
 * What this image says it is.
 *
 * Copied from components/esp_app_format/include/esp_app_desc.h, with the
 * fields panel/main actually reads - `version` and `project_name`. The rest
 * of the real struct is the bootloader's business and no source above
 * board.h reads it; leaving it out is not a simplification of the OS's view,
 * it is the whole of the OS's view.
 *
 * On a device this comes out of the binary's own DROM and cannot be wrong. On
 * the host it is whatever a scenario said, which is what makes PLG-5's "the
 * set identifier travels in the version string" and OTA's "is this the
 * version I am already running" testable at all.
 */
#include <stdint.h>

#define ESP_APP_DESC_MAGIC_WORD (0xABCD5432)

typedef struct {
    uint32_t magic_word;
    uint32_t secure_version;
    uint32_t reserv1[2];
    char     version[32];
    char     project_name[32];
    char     time[16];
    char     date[16];
    char     idf_ver[32];
    uint8_t  app_elf_sha256[32];
} esp_app_desc_t;

const esp_app_desc_t *esp_app_get_description(void);
