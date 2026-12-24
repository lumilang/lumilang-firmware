/* @req AUD-1 @req AUD-9 @req AUD-7 @req AUD-10. See board_audio_esp.h. Not compiled by the host test; the bench app's chip builds are its tier. */
#include <stdlib.h>
#include <string.h>

#include "board_audio_esp.h"
#include "board_audio_platform.h"
#include "board_io_i2c.h"
#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "soc/soc_caps.h"
#if SOC_I2S_SUPPORTS_TDM
#include "driver/i2s_tdm.h"
#endif
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"
#if SOC_DAC_SUPPORTED
#include "driver/dac_continuous.h"
#include "soc/dac_channel.h"
#endif

static const char *TAG = "board_audio_esp";

#define AUDIO_I2S_PORT I2S_NUM_1   /* the BSP's default (CONFIG_BSP_I2S_NUM), port 0 on a chip with one (ESP32-C3); esp_codec_dev is told the one taken */
#define PDM_I2S_PORT I2S_NUM_0     /* the only port with a PDM decoder on the chips that have one */
#define MICROPHONE_POWER_MS 50     /* a switched microphone's start-up: Seeed's reTerminal E recording example waits this long */

typedef struct {
    board_audio_wiring_t        wiring;
    i2c_master_bus_handle_t     bus;           /* the lease on the pair; the panel's expander shares it */
    board_io_expander_handle_t  amplifier_chip;
    bool                        amplifier_chip_owned;
    i2s_chan_handle_t           tx, rx;
    int                         i2s_port;      /* the port the channels are on */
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

static esp_err_t port_microphone_power_set(void *context, bool on)
{
    const board_audio_wiring_t *wiring = &((const port_t *) context)->wiring;
    esp_err_t error = gpio_set_level((gpio_num_t) wiring->microphone_power_pin, on ? wiring->microphone_power_level : !wiring->microphone_power_level);
    if (error == ESP_OK && on) {
        vTaskDelay(pdMS_TO_TICKS(MICROPHONE_POWER_MS));
    }
    return error;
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

/* `gpio` made an output already at `level`: the level is latched first, so a low-enabled switch never starts on. */
static esp_err_t output_prepare(int gpio, int level)
{
    gpio_config_t config = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_OUTPUT};
    esp_err_t error = gpio_set_level((gpio_num_t) gpio, (uint32_t) level);
    return error != ESP_OK ? error : gpio_config(&config);
}

#if SOC_DAC_SUPPORTED
#define DAC_BUFFERS 4
#define DAC_BUFFER_BYTES 1024
#define DAC_CHUNK_FRAMES 256
#if CONFIG_DAC_DMA_AUTO_16BIT_ALIGN
#define DAC_QUEUED_CODES (DAC_BUFFERS * DAC_BUFFER_BYTES / 2)   /* the driver widens each code to 16 bits */
#else
#define DAC_QUEUED_CODES (DAC_BUFFERS * DAC_BUFFER_BYTES)
#endif

/* The chip's DAC as esp_codec_dev's data path: 16-bit stereo in (board_audio_play's only format), the left channel out as 8-bit codes through DMA. */
typedef struct {
    audio_codec_data_if_t   base;   /* first: esp_codec_dev frees the object through it */
    dac_continuous_handle_t channel;
    bool                    running;
    uint8_t                 codes[DAC_CHUNK_FRAMES + 1];   /* + 1: the code an odd count repeats */
} dac_data_t;

static bool dac_is_open(const audio_codec_data_if_t *interface)
{
    return ((const dac_data_t *) interface)->channel != NULL;
}

static esp_err_t dac_codes_write(dac_data_t *dac, size_t count)
{
    if (count % 2) {
        dac->codes[count] = dac->codes[count - 1];   /* the driver takes an even count; one repeated code is 1/rate late */
        count++;
    }
    return dac_continuous_write(dac->channel, dac->codes, count, NULL, 1000);
}

static int dac_enable(const audio_codec_data_if_t *interface, esp_codec_dev_type_t type, bool enable)
{
    dac_data_t *dac = (dac_data_t *) interface;
    if (type != ESP_CODEC_DEV_TYPE_OUT || enable == dac->running) {
        return ESP_CODEC_DEV_OK;
    }
    if (enable) {
        dac->running = dac_continuous_enable(dac->channel) == ESP_OK;
        return dac->running ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
    }
    /* A write returns once its codes are queued: midpoint codes push the last of the sound out before the DMA stops. */
    memset(dac->codes, 128, DAC_CHUNK_FRAMES);
    for (int queued = 0; queued < DAC_QUEUED_CODES; queued += DAC_CHUNK_FRAMES) {
        dac_codes_write(dac, DAC_CHUNK_FRAMES);
    }
    dac->running = false;
    return dac_continuous_disable(dac->channel) == ESP_OK ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
}

static int dac_write(const audio_codec_data_if_t *interface, uint8_t *data, int size)
{
    dac_data_t *dac = (dac_data_t *) interface;
    const int16_t *stereo = (const int16_t *) data;
    size_t frames = (size_t) size / (2 * sizeof(int16_t));
    for (size_t done = 0; done < frames; done += DAC_CHUNK_FRAMES) {
        size_t now = frames - done < DAC_CHUNK_FRAMES ? frames - done : DAC_CHUNK_FRAMES;
        board_audio_to_dac(stereo + done * 2, now, dac->codes);
        if (dac_codes_write(dac, now) != ESP_OK) {
            return ESP_CODEC_DEV_WRITE_FAIL;
        }
    }
    return ESP_CODEC_DEV_OK;
}

static int dac_close(const audio_codec_data_if_t *interface)
{
    dac_data_t *dac = (dac_data_t *) interface;
    if (dac->running) {
        dac_continuous_disable(dac->channel);
    }
    if (dac->channel) {
        dac_continuous_del_channels(dac->channel);
        dac->channel = NULL;
    }
    return ESP_CODEC_DEV_OK;
}
#endif

/* The DAC channel on `pin` at `rate_hz`: NOT_SUPPORTED on a chip without a DAC, INVALID_ARG on a pin that is not a DAC output. */
static esp_err_t dac_data_new(int pin, int rate_hz, const audio_codec_data_if_t **out)
{
#if SOC_DAC_SUPPORTED
    dac_channel_mask_t mask = pin == DAC_CHAN0_GPIO_NUM ? DAC_CHANNEL_MASK_CH0 : pin == DAC_CHAN1_GPIO_NUM ? DAC_CHANNEL_MASK_CH1 : 0;
    if (!mask) {
        return ESP_ERR_INVALID_ARG;
    }
    dac_data_t *dac = calloc(1, sizeof *dac);
    if (!dac) {
        return ESP_ERR_NO_MEM;
    }
    dac->base = (audio_codec_data_if_t) {.is_open = dac_is_open, .enable = dac_enable, .write = dac_write, .close = dac_close};
    dac_continuous_config_t config = {.chan_mask = mask, .desc_num = DAC_BUFFERS, .buf_size = DAC_BUFFER_BYTES, .freq_hz = (uint32_t) rate_hz,
#if SOC_CLK_APLL_SUPPORTED
                                      .clk_src = DAC_DIGI_CLK_SRC_APLL,   /* the ESP32's default clock goes no lower than 19.6 kHz, above the 16 kHz voice rate */
#endif
                                      .chan_mode = DAC_CHANNEL_MODE_SIMUL};
    esp_err_t error = dac_continuous_new_channels(&config, &dac->channel);
    if (error != ESP_OK) {
        free(dac);
        return error;
    }
    *out = &dac->base;
    return ESP_OK;
#else
    (void) pin, (void) rate_hz, (void) out;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* The amplifier's switch made an output and driven off: the expander pin's chip opened unless the panel's is given, else a GPIO. */
static esp_err_t amplifier_prepare(port_t *port, board_io_expander_handle_t chip)
{
    const board_audio_wiring_t *wiring = &port->wiring;
    if (wiring->amplifier_pin < 0) {
        return ESP_OK;
    }
    if (!wiring->amplifier_expander_address) {
        return output_prepare(wiring->amplifier_pin, !wiring->amplifier_level);
    }
    port->amplifier_chip = chip;
    if (chip) {
        return ESP_OK;
    }
    if (!port->bus) {
        return ESP_ERR_INVALID_STATE;   /* a DAC wiring leases no bus: its expander amplifier needs the panel's handle */
    }
    port->amplifier_chip_owned = true;
    return board_io_expander_open(port->bus, board_io_expander_kind(wiring->amplifier_expander), (uint8_t) wiring->amplifier_expander_address,
                                  &port->amplifier_chip);
}

/* The microphone's power switch made an output, off. */
static esp_err_t microphone_power_prepare(const port_t *port)
{
    const board_audio_wiring_t *wiring = &port->wiring;
    return wiring->microphone_power_pin < 0 ? ESP_OK : output_prepare(wiring->microphone_power_pin, !wiring->microphone_power_level);
}

/* A PDM microphone alone on the PDM port: 16-bit mono, the chip's decoder makes PCM; a chip without one refuses. */
static esp_err_t pdm_prepare(port_t *port)
{
#if SOC_I2S_SUPPORTS_PDM_RX
    const board_audio_wiring_t *wiring = &port->wiring;
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(PDM_I2S_PORT, I2S_ROLE_MASTER);
    esp_err_t error = i2s_new_channel(&channels, NULL, &port->rx);
    port->i2s_port = PDM_I2S_PORT;
    const i2s_pdm_rx_config_t capture = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG((uint32_t) wiring->rate_hz),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.clk = (gpio_num_t) wiring->i2s[1], .din = (gpio_num_t) wiring->i2s[4]},
    };
    return error != ESP_OK ? error : i2s_channel_init_pdm_rx_mode(port->rx, &capture);
#else
    (void) port;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static esp_err_t i2s_prepare(port_t *port)
{
    const board_audio_wiring_t *wiring = &port->wiring;
    if (board_audio_microphone_is_pdm(wiring)) {
        return pdm_prepare(port);
    }
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    channels.auto_clear = true;   /* a play that underruns sends silence, not the last buffer over and over */
    esp_err_t error = i2s_new_channel(&channels, wiring->codec[0] ? &port->tx : NULL, wiring->microphone[0] ? &port->rx : NULL);
    if (error == ESP_ERR_INVALID_ARG) {   /* the chip has no second port */
        channels.id = I2S_NUM_0;
        error = i2s_new_channel(&channels, wiring->codec[0] ? &port->tx : NULL, wiring->microphone[0] ? &port->rx : NULL);
    }
    port->i2s_port = channels.id;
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
    return ESP_ERR_NOT_SUPPORTED;   /* a frame of more slots is TDM, which this chip's I2S lacks (the ESP32) */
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

/* The lock, the register bus where a part has one, the switches driven off. */
static esp_err_t port_prepare(port_t *port, board_io_expander_handle_t amplifier_expander)
{
    bool bus_named = port->wiring.i2c[0] >= 0;   /* a PDM microphone, a DAC speaker or a plain I2S amplifier has no register bus */
    port->lock = xSemaphoreCreateMutex();
    port->bus = bus_named ? board_io_i2c_lease(port->wiring.i2c[0], port->wiring.i2c[1], BOARD_IO_I2C_UNFILTERED) : NULL;
    esp_err_t error = !port->lock ? ESP_ERR_NO_MEM : bus_named && !port->bus ? ESP_ERR_INVALID_STATE : ESP_OK;
    error = error != ESP_OK ? error : amplifier_prepare(port, amplifier_expander);
    return error != ESP_OK ? error : microphone_power_prepare(port);
}

/* The sound path: the chip's DAC as its own data interface, or the I2S channels esp_codec_dev drives. */
static esp_err_t data_open(port_t *port, const audio_codec_data_if_t **data)
{
    if (port->wiring.dac_pin > 0) {
        return dac_data_new(port->wiring.dac_pin, port->wiring.rate_hz, data);
    }
    esp_err_t error = i2s_prepare(port);
    audio_codec_i2s_cfg_t i2s = {.port = (uint8_t) port->i2s_port, .rx_handle = port->rx, .tx_handle = port->tx};
    *data = error == ESP_OK ? audio_codec_new_i2s_data(&i2s) : NULL;
    return error == ESP_OK && !*data ? ESP_ERR_NO_MEM : error;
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
    const audio_codec_data_if_t *data = NULL;
    esp_err_t error = port_prepare(port, amplifier_expander);
    error = error != ESP_OK ? error : data_open(port, &data);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "audio did not open: %s", esp_err_to_name(error));
        port_close(port);
        return error;
    }
    board_audio_platform_t platform = {.context = port, .control_open = port_control_open, .data = data, .amplifier_set = port_amplifier_set,
                                       .microphone_power_set = port_microphone_power_set, .lock = port_lock, .unlock = port_unlock, .close = port_close};
    return board_audio_open_on(config, &platform, out);
}

esp_err_t board_audio_open_for_board(const char *board_id, board_audio_config_t *config, board_io_expander_handle_t amplifier_expander, board_audio_t **out)
{
    config->wiring = board_audio_for_board(board_id);
    return config->wiring ? board_audio_open(config, amplifier_expander, out) : ESP_ERR_NOT_FOUND;
}
