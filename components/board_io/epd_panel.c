/* @req HW-23 @req HW-46 @req HW-97. An SSD1683 or UC8179 e-paper as an esp_lcd panel: epd_ssd1683.h's or epd_uc8179.h's command
 * stream over the SPI io, the refresh's end read off BUSY by a 20 ms poll (no edge interrupt to latch stale), capped if
 * BUSY never clears. SSD1683 holds BUSY high while working, UC8179 holds BUSY_N low. */
#include "sdkconfig.h"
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
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "epd_ssd1683.h"
#include "epd_uc8179.h"

static const char *TAG = "epd";

/* A controller whose Kconfig switch is off leaves its branches constant false, so none of its code links. */
#if CONFIG_BOARD_IO_DRIVER_SSD1683
#define WITH_SSD1683 true
#else
#define WITH_SSD1683 false
#endif
#if CONFIG_BOARD_IO_DRIVER_UC8179
#define WITH_UC8179 true
#else
#define WITH_UC8179 false
#endif

/* SSD1683 settles a full refresh in ~1-4 s, GDEY075T7 in ~3.5 s at 25 C (its spec), a tri-colour 4.2" in ~25 s;
 * past the cap BUSY is stuck. */
#define EPD_BUSY_CAP_MS 10000
#define EPD_BUSY_CAP_COLOUR_MS 35000
#define EPD_CHUNK 1024
#define EPD_POLL_MS 20

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int rst, busy;
    int busy_level;   /* the BUSY level that means working */
    int cap_ms;       /* EPD_BUSY_CAP_MS, or the tri-colour one while a frame with colour is out */
    int outcome;      /* epd_panel_colour_outcome() */
    bool colour;      /* an SSD1683 tri-colour board (HW-46, unconfirmed on glass) */
    bool uc;          /* UC8179, else SSD1683 */
    bool resting;     /* UC8179: a refresh is out, POF follows it */
    epd_ssd1683_t seq;
    epd_uc8179_t ucs;
    uint8_t *shown;   /* PSRAM copy of the glass, for the partial refresh's old-image RAM; NULL = always full */
    uint8_t *bounce;  /* internal, DMA-capable: what a PSRAM source goes to the wire through */
    bool asleep;
    int polls;        /* left before the cap; 0 = no refresh out */
    esp_timer_handle_t poll;
    epd_done_cb_t done;
    void *done_ctx;
} epd_t;

static inline bool is_uc8179(const epd_t *panel)
{
    return WITH_UC8179 && (!WITH_SSD1683 || panel->uc);
}

int epd_panel_colour_outcome(esp_lcd_panel_handle_t panel)
{
    epd_t *e = __containerof(panel, epd_t, base);
    int o = e->outcome;
    e->outcome = 0;
    return o;
}

static void wait_idle(epd_t *e);

/* tx_param is synchronous, so the bounce buffer is free again on return; -1 continues the data phase. */
static void epd_send(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    epd_t *e = ctx;
    if (cmd == EPD_UC_WAIT) {
        vTaskDelay(pdMS_TO_TICKS(1));   /* BUSY_N may not have fallen yet */
        wait_idle(e);
        return;
    }
    if (n <= 16 || !d) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_io_tx_param(e->io, cmd, d, n));
        return;
    }
    if (cmd >= 0) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_io_tx_param(e->io, cmd, NULL, 0));
    }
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

static bool is_busy(const epd_t *e)
{
    return gpio_get_level(e->busy) == e->busy_level;
}

bool epd_panel_busy(esp_lcd_panel_handle_t panel)
{
    return is_busy(__containerof(panel, epd_t, base));
}

static void poll_busy(void *arg)
{
    epd_t *e = arg;
    bool busy = is_busy(e);
    if (busy && --e->polls > 0) {
        return;
    }
    if (busy) {
        ESP_LOGW(TAG, "BUSY still set %d ms after a refresh - handing the frame back anyway", e->cap_ms);
        e->outcome = e->outcome ? -1 : 0;
    }
    e->polls = 0;
    esp_timer_stop(e->poll);
    if (WITH_UC8179 && e->resting) {
        e->resting = false;
        epd_uc8179_rest(&e->ucs);   /* no wait: the next frame waits for idle first */
    }
    if (e->done) {
        e->done(e->done_ctx);
    }
}

static void wait_idle(epd_t *e)
{
    for (int ms = 0; is_busy(e) && ms < e->cap_ms; ms += 5) {
        vTaskDelay(pdMS_TO_TICKS(5));
        esp_task_wdt_reset();   /* a wait of up to the cap, on the display task, is not a stall (DEV-27) */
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
    if (is_uc8179(e)) {
        epd_uc8179_init(&e->ucs);   /* no soft reset command: the hardware reset before this one is it */
        e->asleep = false;
        return ESP_OK;
    }
    epd_ssd1683_swreset(&e->seq);
    vTaskDelay(pdMS_TO_TICKS(10));   /* BUSY may not have risen yet */
    wait_idle(e);
    epd_ssd1683_init(&e->seq);
    e->asleep = false;
    return ESP_OK;
}

/* The frame to the controller. */
static void send_frame(epd_t *e, const void *px, int w, int h, bool *full)
{
    if (PANEL_EPD_COLOUR && WITH_SSD1683 && e->colour) {   /* black plane, then colour plane */
        bool coloured;
        *full = epd_ssd1683_frame_tri(&e->seq, px, (const uint8_t *) px + (size_t) w / 8 * h, e->shown, &coloured);
        e->cap_ms = coloured ? EPD_BUSY_CAP_COLOUR_MS : EPD_BUSY_CAP_MS;
        e->outcome = coloured ? 1 : 0;
    } else if (is_uc8179(e)) {
        e->resting = epd_uc8179_frame(&e->ucs, px, e->shown, full);
    } else {
        *full = epd_ssd1683_frame(&e->seq, px, e->shown);
    }
    if (e->shown) {
        memcpy(e->shown, px, (size_t) w / 8 * h);
    }
}

static esp_err_t epd_draw(esp_lcd_panel_t *p, int x0, int y0, int x1, int y1, const void *px)
{
    epd_t *e = __containerof(p, epd_t, base);
    int width = is_uc8179(e) ? e->ucs.width : e->seq.width, height = is_uc8179(e) ? e->ucs.height : e->seq.height;
    if (x0 || y0 || x1 != width || y1 != height) {
        ESP_LOGE(TAG, "only whole %dx%d frames, not %d,%d-%d,%d", width, height, x0, y0, x1, y1);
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
    bool full = true;
    send_frame(e, px, width, height, &full);
    ESP_LOGD(TAG, "%s refresh", is_uc8179(e) && !e->resting ? "no" : full ? "full" : "partial");
    e->polls = e->cap_ms / EPD_POLL_MS;
    esp_timer_stop(e->poll);
    return esp_timer_start_periodic(e->poll, EPD_POLL_MS * 1000);
}

static esp_err_t epd_on_off(esp_lcd_panel_t *p, bool on)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (!on && !e->asleep && is_uc8179(e)) {
        wait_idle(e);
        e->resting = false;   /* the sleep's own POF replaces the pending rest */
        epd_uc8179_sleep(&e->ucs);
        e->asleep = true;
    } else if (!on && !e->asleep && WITH_SSD1683) {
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

int epd_panel_partials(esp_lcd_panel_handle_t panel)
{
    epd_t *e = __containerof(panel, epd_t, base);
    return !e->shown ? 0 : is_uc8179(e) ? EPD_UC_PARTIALS_PER_FULL : EPD_PARTIALS_PER_FULL;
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
    ESP_RETURN_ON_FALSE(cfg->controller == EPD_UC8179 ? WITH_UC8179 : WITH_SSD1683, ESP_ERR_NOT_SUPPORTED, TAG, "controller not in this image");
    ESP_RETURN_ON_FALSE(!(cfg->colour && cfg->controller == EPD_UC8179), ESP_ERR_NOT_SUPPORTED, TAG, "tri-colour is SSD1683 only");
    epd_t *e = calloc(1, sizeof(*e));
    ESP_RETURN_ON_FALSE(e, ESP_ERR_NO_MEM, TAG, "no memory");
    e->io = io;
    e->rst = cfg->rst;
    e->busy = cfg->busy;
    e->uc = cfg->controller == EPD_UC8179;
    e->busy_level = is_uc8179(e) ? 0 : 1;
    e->cap_ms = EPD_BUSY_CAP_MS;
    e->colour = PANEL_EPD_COLOUR && cfg->colour;
    e->seq = (epd_ssd1683_t) {.send = epd_send, .ctx = e, .width = cfg->width, .height = cfg->height, .partials = -1};
    e->ucs = (epd_uc8179_t) {.send = epd_send, .ctx = e, .width = cfg->width, .height = cfg->height, .partials = -1};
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
        /* Pulled to the idle level, so an unpowered or absent panel reads idle and the cap never runs. */
        gpio_config_t b = {.pin_bit_mask = 1ULL << e->busy, .mode = GPIO_MODE_INPUT,
                           .pull_down_en = !is_uc8179(e), .pull_up_en = is_uc8179(e)};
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

/* @req HW-39. The next frame is a full refresh on either controller. */
void epd_panel_full_next(esp_lcd_panel_handle_t p)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->seq.partials = -1;
    e->ucs.partials = -1;
}

void epd_panel_on_done(esp_lcd_panel_handle_t p, epd_done_cb_t cb, void *ctx)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->done_ctx = ctx;
    e->done = cb;
}
