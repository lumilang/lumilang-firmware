/* @req HW-1
 * @req HW-10
 *
 * Bringing up one known panel, and handing it to LVGL.
 *
 * The probe has a thousand lines for this because it does not know what it is
 * driving. Here the answer is already in hand, so this is short on purpose:
 * open the bus the config names, apply the settings the probe measured, and
 * get out of LVGL's way.
 */
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_ili9488.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "soc/soc_caps.h"
#if SOC_LCD_RGB_SUPPORTED
#include "esp_lcd_panel_rgb.h"
#endif
#include "esp_timer.h"
#include "lvgl.h"

#include "lumilang.h"
#include "panel.h"

static const char *TAG = "disp";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;
static lv_display_t          *s_lv_disp;
static panel_config_t         s_cfg;

void panel_display_backlight(bool on)
{
    int pin = s_cfg.sig[panel_backlight_slot(s_cfg.bus)];
    if (pin < 0) {
        return;
    }
    gpio_set_level(pin, s_cfg.backlight_active_low ? !on : on);
}

/* LVGL hands us a rectangle and a buffer; esp_lcd wants the same thing with
 * an exclusive upper bound. The +1 is the whole adaptation. */
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    esp_lcd_panel_draw_bitmap(s_panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
    lv_display_flush_ready(d);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x[1], y[1];
    uint8_t count = 0;
    if (!s_touch) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    esp_lcd_touch_read_data(s_touch);
    if (esp_lcd_touch_get_coordinates(s_touch, x, y, NULL, &count, 1) && count) {
        data->point.x = x[0];
        data->point.y = y[0];
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void tick(void *arg)
{
    lv_tick_inc(2);
}

static esp_err_t open_bus(const panel_config_t *c, esp_lcd_panel_io_handle_t *io)
{
    if (c->bus == PANEL_BUS_I80) {
        esp_lcd_i80_bus_config_t bus = {
            .clk_src = LCD_CLK_SRC_DEFAULT,
            .dc_gpio_num = c->sig[2],
            .wr_gpio_num = c->sig[0],
            .bus_width = c->data_width,
            .max_transfer_bytes = c->width * 40 * sizeof(uint16_t),
        };
        for (int i = 0; i < c->data_width; i++) {
            bus.data_gpio_nums[i] = c->data[i];
        }
        esp_lcd_i80_bus_handle_t h = NULL;
        ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&bus, &h));

        /* The RD line is not part of esp_lcd's model of an i80 bus, and a
         * panel whose RD floats will not answer. Holding it high is what the
         * probe found necessary and is cheaper than reading nothing. */
        if (c->sig[1] >= 0) {
            gpio_config_t rd = {.pin_bit_mask = 1ULL << c->sig[1],
                                .mode = GPIO_MODE_OUTPUT};
            gpio_config(&rd);
            gpio_set_level(c->sig[1], 1);
        }
        esp_lcd_panel_io_i80_config_t iocfg = {
            .cs_gpio_num = c->sig[3],
            .pclk_hz = 10 * 1000 * 1000,
            .trans_queue_depth = 10,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .dc_levels = {.dc_idle_level = 0, .dc_cmd_level = 0,
                          .dc_dummy_level = 0, .dc_data_level = 1},
        };
        return esp_lcd_new_panel_io_i80(h, &iocfg, io);
    }

    spi_bus_config_t bus = {
        .sclk_io_num = c->sig[0],
        .mosi_io_num = c->sig[1],
        .miso_io_num = c->sig[2],
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = c->width * 40 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_spi_config_t iocfg = {
        .dc_gpio_num = c->sig[4],
        .cs_gpio_num = c->sig[3],
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t) SPI2_HOST,
                                    &iocfg, io);
}

/* An rgb panel, brought up from the timing the probe ended on.
 *
 * Nothing is sent to it. There is no command bus and no init sequence - the
 * peripheral starts shifting pixels and the panel either locks to them or
 * does not - so everything that could be wrong here is in the numbers, which
 * is why they travel with the pin map rather than being regenerated.
 *
 * The frame buffer is the whole panel at once, which at 800x480 and 16 bpp is
 * 750 kB and has no version that fits in internal SRAM. So this path needs
 * PSRAM, and saying that in a sentence is worth more than returning the
 * driver's ESP_ERR_NO_MEM. */
#if SOC_LCD_RGB_SUPPORTED
static esp_err_t start_rgb(const panel_config_t *c)
{
    size_t fb = (size_t) c->width * c->height * 2;
    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < fb) {
        ESP_LOGE(TAG, "an rgb frame buffer is the whole panel at once - "
                      "%dx%d at 16bpp is %u bytes - and this board has %u "
                      "bytes of usable PSRAM", c->width, c->height,
                 (unsigned) fb, (unsigned) psram);
        return ESP_ERR_NO_MEM;
    }

    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = (uint32_t) c->rgb.pclk_hz,
            .h_res = (uint32_t) c->width,
            .v_res = (uint32_t) c->height,
            .hsync_pulse_width = (uint32_t) c->rgb.hpw,
            .hsync_back_porch = (uint32_t) c->rgb.hbp,
            .hsync_front_porch = (uint32_t) c->rgb.hfp,
            .vsync_pulse_width = (uint32_t) c->rgb.vpw,
            .vsync_back_porch = (uint32_t) c->rgb.vbp,
            .vsync_front_porch = (uint32_t) c->rgb.vfp,
            .flags = {
                .hsync_idle_low = c->rgb.hsync_idle_low,
                .vsync_idle_low = c->rgb.vsync_idle_low,
                .de_idle_high = c->rgb.de_idle_high,
                .pclk_active_neg = c->rgb.pclk_neg,
            },
        },
        .data_width = 16,
        .bits_per_pixel = 16,
        /* Two buffers here, where the probe uses one. The probe draws static
         * strips and double buffering would show it half-frames; an
         * application animates, and tearing is what the second buffer is for.
         * 800x480 costs 1.5 MB of the 8 MB part. */
        .num_fbs = 2,
        .hsync_gpio_num = c->sig[2],
        .vsync_gpio_num = c->sig[1],
        .de_gpio_num = c->sig[0],
        .pclk_gpio_num = c->sig[3],
        .disp_gpio_num = -1,
        .flags = { .fb_in_psram = 1 },
    };
    for (int i = 0; i < 16; i++) {
        cfg.data_gpio_nums[i] = c->data[i];
    }

    esp_err_t err = esp_lcd_new_rgb_panel(&cfg, &s_panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the rgb peripheral refused these pins or this timing "
                      "(%s)", esp_err_to_name(err));
        s_panel = NULL;
        return err;
    }
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    ESP_LOGI(TAG, "rgb panel scanning: %dx%d at %d Hz, de %d vsync %d hsync %d "
                  "pclk %d", c->width, c->height, c->rgb.pclk_hz,
             c->sig[0], c->sig[1], c->sig[2], c->sig[3]);
    return ESP_OK;
}
#endif

esp_err_t panel_display_start(const panel_config_t *c)
{
    s_cfg = *c;

    /* @req HW-11
     *
     * The board's shape reaching the renderer, at the moment the board comes
     * up and before anything is laid out. It goes here rather than beside
     * lumilang_set_dpi() in main.c because a shape is a property of the display
     * being started, and because the host tier (plugin/host/board/) answers
     * the same entry point - so both paths get it from one place instead of
     * two that can disagree. panel_shape() says so on the console when the
     * board did not state one. */
    lumilang_set_shape(panel_shape(c));

    int bl = c->sig[panel_backlight_slot(c->bus)];
    if (bl >= 0) {
        gpio_config_t g = {.pin_bit_mask = 1ULL << bl, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&g);
        panel_display_backlight(false);     /* dark until there is something */
    }

    if (c->bus == PANEL_BUS_RGB) {
#if SOC_LCD_RGB_SUPPORTED
        esp_err_t r = start_rgb(c);
        if (r != ESP_OK) {
            return r;
        }
#else
        /* Not a property of this build - a property of the die. The classic
         * ESP32 has no LCD_CAM peripheral at all, so there is nothing here to
         * enable and nothing to work around. */
        ESP_LOGE(TAG, "this configuration is an rgb panel and this chip has no "
                      "rgb peripheral to drive one with");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else {
        esp_lcd_panel_io_handle_t io = NULL;
        ESP_ERROR_CHECK(open_bus(c, &io));

        esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = c->sig[c->bus == PANEL_BUS_SPI ? 5 : 4],
        .rgb_ele_order = c->bgr ? LCD_RGB_ELEMENT_ORDER_BGR
                                : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .flags.reset_active_high = false,
    };
        if (strstr(c->controller, "9488")) {
            ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(io, &dev, c->width * 40,
                                                      &s_panel));
        } else {
            ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &dev, &s_panel));
        }
        ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
        if (c->invert) {
            ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
        }
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
    }

    /* Order matters: swapping the axes after mirroring mirrors the wrong one.
     * The probe reports these three together for the same reason.
     *
     * On an rgb bus these are a software transform costing a full-frame copy
     * per draw, and the driver may refuse them outright. A refusal is worth a
     * line in the log and is not worth failing over: an upside-down panel is
     * still a panel, and this is a wall display rather than an instrument. */
    esp_err_t rot = ESP_OK;
    if (c->swap_xy) {
        rot = esp_lcd_panel_swap_xy(s_panel, true);
    }
    esp_err_t mir = esp_lcd_panel_mirror(s_panel, c->mirror_x, c->mirror_y);
    if (rot != ESP_OK || mir != ESP_OK) {
        if (c->bus == PANEL_BUS_RGB) {
            ESP_LOGW(TAG, "this rgb panel will not rotate or mirror in the "
                          "driver - the picture may be flipped");
        } else {
            ESP_ERROR_CHECK(rot);
            ESP_ERROR_CHECK(mir);
        }
    }

    lv_init();
    s_lv_disp = lv_display_create(c->width, c->height);
    lv_display_set_flush_cb(s_lv_disp, flush);

    /* Two partial buffers, forty lines each. Enough that LVGL can render one
     * while the other is in flight, small enough to live in internal RAM on a
     * board whose PSRAM the probe could not find. */
    size_t px = (size_t) c->width * 40;
    void *b1 = heap_caps_malloc(px * 2, MALLOC_CAP_DMA);
    void *b2 = heap_caps_malloc(px * 2, MALLOC_CAP_DMA);
    if (!b1 || !b2) {
        ESP_LOGE(TAG, "no DMA memory for the draw buffers");
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_buffers(s_lv_disp, b1, b2, px * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_color_format(s_lv_disp, LV_COLOR_FORMAT_RGB565);
    if (c->swap_bytes) {
        lv_display_set_color_format(s_lv_disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    }

    if (c->touch_sda >= 0) {
        i2c_master_bus_config_t bcfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = c->touch_sda,
            .scl_io_num = c->touch_scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .flags.enable_internal_pullup = true,
        };
        i2c_master_bus_handle_t bus = NULL;
        if (i2c_new_master_bus(&bcfg, &bus) == ESP_OK) {
            /* Two controllers, two addresses, and the probe already knows
             * which answered - it scans the bus and reports the part by name.
             * Compiling in one of them is how a board with the other comes up
             * with a working screen and a dead touchscreen, which reads as a
             * hardware fault and is not one. The named one is tried first and
             * the other is still tried after it, because a name is evidence
             * and the address is the thing that actually answers. */
            bool want_gt911 = strstr(c->touch_controller, "GT911") != NULL
                           || strstr(c->touch_controller, "gt911") != NULL;
            esp_lcd_panel_io_handle_t tio = NULL;
            esp_lcd_panel_io_i2c_config_t tcfg =
                want_gt911 ? (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG()
                           : (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
            if (esp_lcd_new_panel_io_i2c(bus, &tcfg, &tio) == ESP_OK) {
                esp_lcd_touch_config_t tp = {
                    /* The controller's own frame, before the swap - which is
                     * the opposite of the display's. esp_lcd_touch swaps the
                     * axes first and then mirrors against these maxima, so on
                     * a board with swap_xy the display's 480x320 is the
                     * controller's 320x480, and passing the display's way
                     * round makes every mirrored coordinate arithmetic
                     * against the wrong number: a touch that lands nowhere
                     * near the finger, and on a rotated panel one that can
                     * underflow. The probe reaches the same conclusion in
                     * probe_touch_open() and it has to be the same convention
                     * on both sides, because what crosses between them is the
                     * transform and not the maxima. */
                    .x_max = c->swap_xy ? c->height : c->width,
                    .y_max = c->swap_xy ? c->width  : c->height,
                    .rst_gpio_num = -1,
                    .int_gpio_num = -1,
                    /* The panel's transform, applied to taps as well. Without
                     * this the screen is right way up and the touches are
                     * not, which is a confusing thing to debug and a
                     * one-line thing to prevent. */
                    .flags = {.swap_xy = c->swap_xy,
                              .mirror_x = c->mirror_x,
                              .mirror_y = c->mirror_y},
                };
                esp_err_t t = want_gt911
                    ? esp_lcd_touch_new_i2c_gt911(tio, &tp, &s_touch)
                    : esp_lcd_touch_new_i2c_ft5x06(tio, &tp, &s_touch);
                if (t != ESP_OK) {
                    ESP_LOGW(TAG, "%s did not answer - trying the other one",
                             want_gt911 ? "GT911" : "FT5x06");
                    esp_lcd_panel_io_del(tio);
                    tio = NULL;
                    esp_lcd_panel_io_i2c_config_t alt =
                        want_gt911 ? (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG()
                                   : (esp_lcd_panel_io_i2c_config_t) ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
                    if (esp_lcd_new_panel_io_i2c(bus, &alt, &tio) == ESP_OK) {
                        t = want_gt911
                            ? esp_lcd_touch_new_i2c_ft5x06(tio, &tp, &s_touch)
                            : esp_lcd_touch_new_i2c_gt911(tio, &tp, &s_touch);
                    }
                }
                if (t != ESP_OK) {
                    ESP_LOGW(TAG, "no touch controller answered on sda %d scl "
                                  "%d - carrying on without it",
                             c->touch_sda, c->touch_scl);
                }
            }
        }
    }
    if (s_touch) {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, touch_read);
        lv_indev_set_display(indev, s_lv_disp);
    }

    const esp_timer_create_args_t ta = {.callback = tick, .name = "lv_tick"};
    esp_timer_handle_t t;
    ESP_ERROR_CHECK(esp_timer_create(&ta, &t));
    ESP_ERROR_CHECK(esp_timer_start_periodic(t, 2000));

    ESP_LOGI(TAG, "panel up: %dx%d, touch %s", c->width, c->height,
             s_touch ? "yes" : "no");
    return ESP_OK;
}
