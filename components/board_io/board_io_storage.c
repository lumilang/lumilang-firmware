/* @req HW-220. See board_io_storage_esp.h: ESP-IDF's sdmmc and sdspi hosts and its FAT layer, no driver of our own. */
#include "board_io_storage_esp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_vfs_fat.h"
#include "soc/soc_caps.h"
#if SOC_SDMMC_HOST_SUPPORTED
#include "driver/sdmmc_host.h"
#include "hal/sdmmc_periph.h"
#endif
#if SOC_SDMMC_IO_POWER_EXTERNAL
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#endif

/* The display opens SPI2 (board_io_bus.c), so the card takes SPI3 where the chip has one. */
#if SOC_SPI_PERIPH_NUM > 2
#define CARD_SPI_HOST SPI3_HOST
#else
#define CARD_SPI_HOST SPI2_HOST
#endif

struct board_io_storage {
    sdmmc_card_t         *card;
    char                  mount_point[16];
    bool                  spi_bus;
    sd_pwr_ctrl_handle_t  supply;
};

/* A user's card is read as it is: a card FAT cannot mount is refused, never formatted. */
static const esp_vfs_fat_sdmmc_mount_config_t MOUNT = {.format_if_mount_failed = false, .max_files = 4, .allocation_unit_size = 16 * 1024};

#if SOC_SDMMC_HOST_SUPPORTED
static gpio_num_t gpio_of(int pin)
{
    return pin < 0 ? GPIO_NUM_NC : (gpio_num_t) pin;
}
#endif

static esp_err_t sdmmc_mount(const board_io_storage_wiring_t *wiring, board_io_storage_t *storage)
{
#if SOC_SDMMC_HOST_SUPPORTED
    int fixed[SOC_SDMMC_NUM_SLOTS][BOARD_IO_STORAGE_PINS];
    for (int slot = 0; slot < SOC_SDMMC_NUM_SLOTS; slot++) {
        const sdmmc_slot_io_info_t *pins = &sdmmc_slot_gpio_num[slot];
        int row[BOARD_IO_STORAGE_PINS] = {pins->clk, pins->cmd, pins->d0, pins->d1, pins->d2, pins->d3};
        memcpy(fixed[slot], row, sizeof row);
    }
    int slot = board_io_storage_slot(wiring, (const int (*)[BOARD_IO_STORAGE_PINS]) fixed, SOC_SDMMC_NUM_SLOTS);
    if (slot < 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = slot;
    if (wiring->supply_channel) {
#if SOC_SDMMC_IO_POWER_EXTERNAL
        sd_pwr_ctrl_ldo_config_t supply = {.ldo_chan_id = wiring->supply_channel};
        esp_err_t error = sd_pwr_ctrl_new_on_chip_ldo(&supply, &storage->supply);
        if (error != ESP_OK) {
            return error;
        }
        host.pwr_ctrl_handle = storage->supply;
#else
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.clk = gpio_of(wiring->pins[0]), slot_config.cmd = gpio_of(wiring->pins[1]), slot_config.d0 = gpio_of(wiring->pins[2]);
    slot_config.d1 = gpio_of(wiring->pins[3]), slot_config.d2 = gpio_of(wiring->pins[4]), slot_config.d3 = gpio_of(wiring->pins[5]);
    slot_config.width = (uint8_t) wiring->width;
    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    return esp_vfs_fat_sdmmc_mount(storage->mount_point, &host, &slot_config, &MOUNT, &storage->card);
#else
    (void) wiring, (void) storage;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static esp_err_t spi_mount(const board_io_storage_wiring_t *wiring, board_io_expander_handle_t expander, board_io_storage_t *storage)
{
    esp_err_t error = wiring->select_address ? board_io_expander_set(expander, wiring->select_pin, wiring->select_level) : ESP_OK;
    const spi_bus_config_t bus = {.sclk_io_num = wiring->pins[0], .mosi_io_num = wiring->pins[1], .miso_io_num = wiring->pins[2],
                                  .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 4096};
    if (error != ESP_OK || (error = spi_bus_initialize(CARD_SPI_HOST, &bus, SPI_DMA_CH_AUTO)) != ESP_OK) {
        return error;
    }
    storage->spi_bus = true;
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = CARD_SPI_HOST;
    sdspi_device_config_t device = SDSPI_DEVICE_CONFIG_DEFAULT();
    device.host_id = CARD_SPI_HOST;
    device.gpio_cs = wiring->pins[3] < 0 ? SDSPI_SLOT_NO_CS : (gpio_num_t) wiring->pins[3];
    return esp_vfs_fat_sdspi_mount(storage->mount_point, &host, &device, &MOUNT, &storage->card);
}

esp_err_t board_io_storage_mount(const board_io_storage_wiring_t *wiring, board_io_expander_handle_t expander, const char *mount_point,
                                 board_io_storage_t **storage)
{
    if (!wiring || wiring->bus == BOARD_IO_STORAGE_NONE || (wiring->select_address && !expander) || !mount_point
        || strlen(mount_point) >= sizeof ((board_io_storage_t *) 0)->mount_point || !storage) {
        return ESP_ERR_INVALID_ARG;
    }
    board_io_storage_t *opened = calloc(1, sizeof *opened);
    if (!opened) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(opened->mount_point, sizeof opened->mount_point, "%s", mount_point);
    esp_err_t error = wiring->bus == BOARD_IO_STORAGE_SDMMC ? sdmmc_mount(wiring, opened) : spi_mount(wiring, expander, opened);
    if (error != ESP_OK) {
        board_io_storage_unmount(opened);
        return error;
    }
    *storage = opened;
    return ESP_OK;
}

void board_io_storage_unmount(board_io_storage_t *storage)
{
    if (!storage) {
        return;
    }
    if (storage->card) {
        esp_vfs_fat_sdcard_unmount(storage->mount_point, storage->card);
    }
    if (storage->spi_bus) {
        spi_bus_free(CARD_SPI_HOST);
    }
#if SOC_SDMMC_IO_POWER_EXTERNAL
    if (storage->supply) {
        sd_pwr_ctrl_del_on_chip_ldo(storage->supply);
    }
#endif
    free(storage);
}

sdmmc_card_t *board_io_storage_card(const board_io_storage_t *storage)
{
    return storage ? storage->card : NULL;
}
