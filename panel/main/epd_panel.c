/* @req HW-23. The SSD1683 e-paper as an esp_lcd panel: epd_ssd1683.h's command stream over the SPI io, the
 * refresh's end read off BUSY by a 20 ms poll (no edge interrupt to latch stale), capped if BUSY never falls. */
#include "epd_panel.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "epd_ssd1683.h"

static const char *TAG = "epd";

/* SSD1683 settles a full refresh in ~1-4 s depending on temperature; past this BUSY is not coming back. */
#define EPD_BUSY_CAP_MS 10000
#define EPD_CHUNK 1024
#define EPD_POLL_MS 20

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int rst, busy;
    epd_ssd1683_t seq;
    uint8_t *shown;   /* PSRAM copy of the glass, for the partial refresh's old-image RAM; NULL = always full */
    uint8_t *bounce;  /* internal, DMA-capable: what a PSRAM source goes to the wire through */
    bool asleep;
    int polls;        /* left before the cap; 0 = no refresh out */
    esp_timer_handle_t poll;
    epd_done_cb_t done;
    void *done_ctx;
} epd_t;

/* tx_param is synchronous, so the bounce buffer is free again on return; -1 continues the data phase. */
static void epd_send(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    epd_t *e = ctx;
    if (n <= 16 || !d) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_io_tx_param(e->io, cmd, d, n));
        return;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_io_tx_param(e->io, cmd, NULL, 0));
    for (size_t off = 0; off < n; off += EPD_CHUNK) {
        size_t k = n - off < EPD_CHUNK ? n - off : EPD_CHUNK;
        const uint8_t *src = d + off;
        if (!esp_ptr_dma_capable(src)) {
            memcpy(e->bounce, src, k);
            src = e->bounce;
        }
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_io_tx_param(e->io, -1, src, k));
    }
}

static void poll_busy(void *arg)
{
    epd_t *e = arg;
    bool busy = gpio_get_level(e->busy);
    if (busy && --e->polls > 0) {
        return;
    }
    if (busy) {
        ESP_LOGW(TAG, "BUSY still high %d ms after a refresh - handing the frame back anyway", EPD_BUSY_CAP_MS);
    }
    e->polls = 0;
    esp_timer_stop(e->poll);
    if (e->done) {
        e->done(e->done_ctx);
    }
}

static void wait_idle(epd_t *e)
{
    for (int ms = 0; gpio_get_level(e->busy) && ms < EPD_BUSY_CAP_MS; ms += 5) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

static esp_err_t epd_reset(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (e->rst >= 0) {
        gpio_set_level(e->rst, 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(e->rst, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    wait_idle(e);
    return ESP_OK;
}

static esp_err_t epd_init(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    epd_ssd1683_swreset(&e->seq);
    vTaskDelay(pdMS_TO_TICKS(10));   /* BUSY may not have risen yet */
    wait_idle(e);
    epd_ssd1683_init(&e->seq);
    e->asleep = false;
    return ESP_OK;
}

static esp_err_t epd_draw(esp_lcd_panel_t *p, int x0, int y0, int x1, int y1, const void *px)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (x0 || y0 || x1 != e->seq.width || y1 != e->seq.height) {
        ESP_LOGE(TAG, "only whole %dx%d frames, not %d,%d-%d,%d", e->seq.width, e->seq.height, x0, y0, x1, y1);
        if (e->done) {
            e->done(e->done_ctx);   /* refused, but never left pending: LVGL would wait forever */
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (e->asleep) {
        epd_reset(p);
        epd_init(p);
    }
    wait_idle(e);
    bool full = epd_ssd1683_frame(&e->seq, px, e->shown);
    if (e->shown) {
        memcpy(e->shown, px, (size_t) e->seq.width / 8 * e->seq.height);
    }
    ESP_LOGD(TAG, "%s refresh", full ? "full" : "partial");
    e->polls = EPD_BUSY_CAP_MS / EPD_POLL_MS;
    esp_timer_stop(e->poll);
    return esp_timer_start_periodic(e->poll, EPD_POLL_MS * 1000);
}

static esp_err_t epd_on_off(esp_lcd_panel_t *p, bool on)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (!on && !e->asleep) {
        wait_idle(e);
        epd_ssd1683_power_off(&e->seq);
        vTaskDelay(pdMS_TO_TICKS(10));
        wait_idle(e);
        epd_ssd1683_sleep(&e->seq);
        e->asleep = true;
    }
    return ESP_OK;
}

static esp_err_t epd_mirror(esp_lcd_panel_t *p, bool x, bool y)
{
    (void) p;
    return x || y ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

static esp_err_t epd_swap(esp_lcd_panel_t *p, bool swap)
{
    (void) p;
    return swap ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

static esp_err_t epd_del(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    esp_timer_stop(e->poll);
    esp_timer_delete(e->poll);
    heap_caps_free(e->shown);
    heap_caps_free(e->bounce);
    free(e);
    return ESP_OK;
}

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out)
{
    ESP_RETURN_ON_FALSE(cfg->busy >= 0 && cfg->width % 8 == 0, ESP_ERR_INVALID_ARG, TAG, "needs BUSY and width/8");
    epd_t *e = calloc(1, sizeof(*e));
    ESP_RETURN_ON_FALSE(e, ESP_ERR_NO_MEM, TAG, "no memory");
    e->io = io;
    e->rst = cfg->rst;
    e->busy = cfg->busy;
    e->seq = (epd_ssd1683_t) {.send = epd_send, .ctx = e, .width = cfg->width, .height = cfg->height, .partials = -1};
    e->bounce = heap_caps_malloc(EPD_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    e->shown = heap_caps_malloc((size_t) cfg->width / 8 * cfg->height, MALLOC_CAP_SPIRAM);
    if (!e->shown) {
        ESP_LOGW(TAG, "no PSRAM for the previous frame - every refresh is a full one");
    }
    esp_timer_create_args_t ta = {.callback = poll_busy, .arg = e, .name = "epd_busy"};
    esp_err_t err = e->bounce ? esp_timer_create(&ta, &e->poll) : ESP_ERR_NO_MEM;
    if (err == ESP_OK && e->rst >= 0) {
        gpio_config_t o = {.pin_bit_mask = 1ULL << e->rst, .mode = GPIO_MODE_OUTPUT};
        err = gpio_config(&o);
    }
    if (err == ESP_OK) {
        gpio_config_t b = {.pin_bit_mask = 1ULL << e->busy, .mode = GPIO_MODE_INPUT,
                           .pull_down_en = GPIO_PULLDOWN_ENABLE};
        err = gpio_config(&b);
    }
    if (err != ESP_OK) {
        if (e->poll) {
            esp_timer_delete(e->poll);
        }
        heap_caps_free(e->shown);
        heap_caps_free(e->bounce);
        free(e);
        return err;
    }
    e->base = (esp_lcd_panel_t) {.reset = epd_reset, .init = epd_init, .del = epd_del, .draw_bitmap = epd_draw,
                                 .mirror = epd_mirror, .swap_xy = epd_swap, .disp_on_off = epd_on_off};
    *out = &e->base;
    return ESP_OK;
}

void epd_panel_on_done(esp_lcd_panel_handle_t p, epd_done_cb_t cb, void *ctx)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->done_ctx = ctx;
    e->done = cb;
}
