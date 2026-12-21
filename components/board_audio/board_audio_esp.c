/* @req AUD-1. See board_audio_esp.h. Not compiled by the host test; the esp32p4 bench app is its tier. */
#include <stdlib.h>

#include "board_audio_esp.h"
#include "board_audio_platform.h"
#include "board_io_i2c.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "soc/soc_caps.h"
#if SOC_I2S_SUPPORTS_TDM
#include "driver/i2s_tdm.h"
#endif
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "board_audio_esp";

#define AUDIO_I2S_PORT I2S_NUM_1   /* the BSP's default (CONFIG_BSP_I2S_NUM); esp_codec_dev is told the port it was given */

typedef struct {
    board_audio_wiring_t        wiring;
    i2c_master_bus_handle_t     bus;           /* the lease on the pair; the panel's expander shares it */
    board_io_expander_handle_t  amplifier_chip;
    bool                        amplifier_chip_owned;
    i2s_chan_handle_t           tx, rx;
    SemaphoreHandle_t           lock;
} port_t;

static esp_err_t port_amplifier_set(void *context, bool on)
{
    const port_t *port = context;
    const board_audio_wiring_t *wiring = &port->wiring;
    bool level = on ? wiring->amplifier_level : !wiring->amplifier_level;
    return wiring->amplifier_expander_address ? board_io_expander_set(port->amplifier_chip, wiring->amplifier_pin, level)
                                              : gpio_set_level((gpio_num_t) wiring->amplifier_pin, level);
}

static const audio_codec_ctrl_if_t *port_control_open(void *context, int address)
{
    const port_t *port = context;
    audio_codec_i2c_cfg_t control = {.addr = (uint8_t) (address << 1), .bus_handle = port->bus};   /* esp_codec_dev takes the 8-bit form */
    return audio_codec_new_i2c_ctrl(&control);
}

static void port_lock(void *context)
{
    xSemaphoreTake(((port_t *) context)->lock, portMAX_DELAY);
}

static void port_unlock(void *context)
{
    xSemaphoreGive(((port_t *) context)->lock);
}

static void port_close(void *context)
{
    port_t *port = context;
    if (port->tx) {
        i2s_del_channel(port->tx);
    }
    if (port->rx) {
        i2s_del_channel(port->rx);
    }
    if (port->amplifier_chip_owned) {
        board_io_expander_close(port->amplifier_chip);
    }
    if (port->bus) {
        board_io_i2c_release(port->bus);
    }
    if (port->lock) {
        vSemaphoreDelete(port->lock);
    }
    free(port);
}

/* The amplifier's switch made an output and driven off: the expander pin's chip opened unless the panel's is given, else a GPIO. */
static esp_err_t amplifier_prepare(port_t *port, board_io_expander_handle_t chip)
{
    const board_audio_wiring_t *wiring = &port->wiring;
    if (wiring->amplifier_pin < 0) {
        return ESP_OK;
    }
    if (!wiring->amplifier_expander_address) {
        gpio_config_t config = {.pin_bit_mask = 1ULL << wiring->amplifier_pin, .mode = GPIO_MODE_OUTPUT};
        return gpio_config(&config);
    }
    port->amplifier_chip = chip;
    if (chip) {
        return ESP_OK;
    }
    port->amplifier_chip_owned = true;
    return board_io_expander_open(port->bus, board_io_expander_kind(wiring->amplifier_expander), (uint8_t) wiring->amplifier_expander_address,
                                  &port->amplifier_chip);
}

static esp_err_t i2s_prepare(port_t *port)
{
    const board_audio_wiring_t *wiring = &port->wiring;
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    channels.auto_clear = true;   /* a play that underruns sends silence, not the last buffer over and over */
    esp_err_t error = i2s_new_channel(&channels, wiring->codec[0] ? &port->tx : NULL, wiring->microphone[0] ? &port->rx : NULL);
    if (error != ESP_OK) {
        return error;
    }
    const i2s_std_gpio_config_t pins = {.mclk = wiring->i2s[0], .bclk = wiring->i2s[1], .ws = wiring->i2s[2], .dout = wiring->i2s[3],
                                        .din = wiring->i2s[4]};
    const i2s_std_config_t playback = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG((uint32_t) wiring->rate_hz),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = pins,
    };
    error = port->tx ? i2s_channel_init_std_mode(port->tx, &playback) : ESP_OK;
    if (error != ESP_OK || !port->rx) {
        return error;
    }
    if (wiring->microphone_slots <= 2) {   /* an ES8311's frame: plain stereo, which every chip's I2S has */
        return i2s_channel_init_std_mode(port->rx, &playback);
    }
#if !SOC_I2S_SUPPORTS_TDM
    return ESP_ERR_NOT_SUPPORTED;
#else
    const i2s_tdm_config_t capture = {
        .clk_cfg = {.sample_rate_hz = (uint32_t) wiring->rate_hz, .clk_src = I2S_CLK_SRC_DEFAULT, .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                    .bclk_div = 8},
        .slot_cfg = {.data_bit_width = I2S_DATA_BIT_WIDTH_16BIT, .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO, .slot_mode = I2S_SLOT_MODE_STEREO,
                     .slot_mask = (i2s_tdm_slot_mask_t) ((1u << wiring->microphone_slots) - 1u), .ws_width = I2S_TDM_AUTO_WS_WIDTH,
                     .ws_pol = false, .bit_shift = true, .left_align = false, .big_endian = false, .bit_order_lsb = false, .skip_mask = false,
                     .total_slot = I2S_TDM_AUTO_SLOT_NUM},
        .gpio_cfg = {.mclk = pins.mclk, .bclk = pins.bclk, .ws = pins.ws, .dout = pins.dout, .din = pins.din},
    };
    return i2s_channel_init_tdm_mode(port->rx, &capture);
#endif
}

esp_err_t board_audio_open(const board_audio_config_t *config, board_io_expander_handle_t amplifier_expander, board_audio_t **out)
{
    if (!config || !config->wiring || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    port_t *port = calloc(1, sizeof *port);
    if (!port) {
        return ESP_ERR_NO_MEM;
    }
    port->wiring = *config->wiring;
    port->lock = xSemaphoreCreateMutex();
    port->bus = board_io_i2c_lease(port->wiring.i2c[0], port->wiring.i2c[1], BOARD_IO_I2C_UNFILTERED);
    esp_err_t error = !port->lock ? ESP_ERR_NO_MEM : !port->bus ? ESP_ERR_INVALID_STATE : ESP_OK;
    error = error != ESP_OK ? error : amplifier_prepare(port, amplifier_expander);
    error = error != ESP_OK ? error : i2s_prepare(port);
    audio_codec_i2s_cfg_t i2s = {.port = AUDIO_I2S_PORT, .rx_handle = port->rx, .tx_handle = port->tx};
    const audio_codec_data_if_t *data = error == ESP_OK ? audio_codec_new_i2s_data(&i2s) : NULL;
    error = error == ESP_OK && !data ? ESP_ERR_NO_MEM : error;
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "audio did not open: %s", esp_err_to_name(error));
        port_close(port);
        return error;
    }
    board_audio_platform_t platform = {.context = port, .control_open = port_control_open, .data = data, .amplifier_set = port_amplifier_set,
                                       .lock = port_lock, .unlock = port_unlock, .close = port_close};
    return board_audio_open_on(config, &platform, out);
}

esp_err_t board_audio_open_for_board(const char *board_id, board_audio_config_t *config, board_io_expander_handle_t amplifier_expander, board_audio_t **out)
{
    config->wiring = board_audio_for_board(board_id);
    return config->wiring ? board_audio_open(config, amplifier_expander, out) : ESP_ERR_NOT_FOUND;
}
