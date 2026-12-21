/* @req HW-220. An SD card mounted as FAT through ESP-IDF's sdmmc or sdspi host; built only with CONFIG_BOARD_IO_STORAGE. */
#pragma once

#include "board_io_expander.h"
#include "board_io_storage.h"
#include "esp_err.h"
#include "sd_protocol_types.h"

typedef struct board_io_storage board_io_storage_t;

/* The card at `mount_point`, never formatted. `expander` is the panel's open handle on the expander `wiring` selects the card
 * through, NULL when it names none. ESP_ERR_NOT_SUPPORTED for an SDMMC wiring the chip has no slot for, ESP_ERR_INVALID_ARG
 * for a missing expander, a wiring with no bus or a mount point of 16 characters or more, else the host's or FAT's error. */
esp_err_t board_io_storage_mount(const board_io_storage_wiring_t *wiring, board_io_expander_handle_t expander, const char *mount_point,
                                 board_io_storage_t **storage);
/* The card unmounted and its host, bus and supply given back. NULL is fine. */
void board_io_storage_unmount(board_io_storage_t *storage);
/* The mounted card, for sdmmc_card_print_info and its size. */
sdmmc_card_t *board_io_storage_card(const board_io_storage_t *storage);
