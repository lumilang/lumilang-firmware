/* @req HW-23 @req HW-46 @req HW-97 @req HW-205. An SSD1683, SSD1677, UC8179 or SSD2677 e-paper as an esp_lcd panel:
 * epd_ssd1683.h's, epd_uc8179.h's or epd_ssd2677.h's command stream over the SPI io, the refresh's end read off BUSY by a 20 ms
 * poll (no edge interrupt to latch stale), capped if BUSY never clears. SSD168x/SSD1677 hold BUSY high while working,
 * UC8179 and SSD2677 hold BUSY_N low. The SSD1677 row reads the chip id at its first reset and drives the part that answers. */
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
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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
#if CONFIG_BOARD_IO_DRIVER_SSD1677
#define WITH_SSD1677 true
#else
#define WITH_SSD1677 false
#endif
#define EPD_WITH_SSD1677 WITH_SSD1677

#include "epd_ssd1683.h"
#include "epd_ssd2677.h"
#include "epd_uc8179.h"

static const char *TAG = "epd";

/* SSD1683 settles a full refresh in ~1-4 s, GDEY075T7 in ~3.5 s at 25 C (its spec), a tri-colour 4.2" in ~25 s;
 * past the cap BUSY is stuck. */
#define EPD_BUSY_CAP_MS 10000
#define EPD_BUSY_CAP_COLOUR_MS 35000
#define EPD_BUSY_CAP_SSD2677_MS 30000   /* Seeed's reference waits this long on an SSD2677 */
#define EPD_CHUNK 1024
#define EPD_POLL_MS 20
#define EPD_LATE_MS 30000   /* no first refresh by then is said once */
#define EPD_PULL_SETTLE_US 100   /* ~45 kOhm into a few pF settles in microseconds */

/* When and how the display was powered, noted before the panel exists. @req HW-133 */
static int64_t s_power_us;
static char s_power_text[sizeof(((epd_check_t *) 0)->power)];

void epd_panel_note_power(int gpio, int level, bool from_line)
{
    size_t used = strlen(s_power_text);
    snprintf(s_power_text + used, sizeof(s_power_text) - used, "%s%d:%d %s", used ? "; " : "", gpio, level,
             from_line ? "pwr" : "table");
    s_power_us = esp_timer_get_time();
}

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
    esp_timer_handle_t late;   /* one shot: no first refresh yet */
    epd_check_t check;         /* @req HW-133 */
    epd_trace_t trace;         /* the refresh out now */
    int64_t trace_us;          /* when its last command went out */
    int refreshes;
    epd_done_cb_t done;
    void *done_ctx;
    bool family_1677;          /* the SSD1677 row: SSD1677 or SSD2677, by the chip id read at the first reset */
    bool ssd2677;              /* that read answered SSD2677 */
    bool stuck;                /* SSD2677: a wait of this frame ran into the cap, so its other waits are skipped */
    int last_command;          /* SSD2677: which command a wait follows */
    epd_ssd2677_t stream_2677;
} epd_t;

static inline bool is_uc8179(const epd_t *panel)
{
    return WITH_UC8179 && ((!WITH_SSD1683 && !WITH_SSD1677) || panel->uc);
}

static inline bool is_ssd2677(const epd_t *panel)
{
    return WITH_SSD1677 && panel->ssd2677;
}

/* BUSY_N, low while working: UC8179 and SSD2677. */
static inline bool busy_active_low(const epd_t *panel)
{
    return is_uc8179(panel) || is_ssd2677(panel);
}

int epd_panel_colour_outcome(esp_lcd_panel_handle_t panel)
{
    epd_t *e = __containerof(panel, epd_t, base);
    int o = e->outcome;
    e->outcome = 0;
    return o;
}

static int wait_idle(epd_t *epd);

/* A bus refusal is counted for the self-check as well as logged. */
static void checked(epd_t *epd, esp_err_t result)
{
    if (result != ESP_OK) {
        epd->check.spi_errors++;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(result);
}

/* The stream's wait for idle; the first refresh's PON time is the one it records. */
static void wait_command(epd_t *epd)
{
    vTaskDelay(pdMS_TO_TICKS(1));   /* BUSY_N may not have fallen yet */
    int waited = wait_idle(epd);
    bool after_power_on = !is_ssd2677(epd) || epd->last_command == 0x04;   /* an SSD2677 frame also waits on 0x40 and 0xA5 */
    if (after_power_on && epd->check.first == EPD_FIRST_SENT && epd->check.power_on_ms < 0) {
        epd->check.power_on_ms = waited;   /* the first refresh's PON: an alive controller holds BUSY_N low for it */
    }
}

/* tx_param is synchronous, so the bounce buffer is free again on return; -1 continues the data phase. */
static void epd_send(void *ctx, int cmd, const uint8_t *d, size_t n)
{
    epd_t *e = ctx;
    if (cmd == EPD_UC_WAIT) {
        wait_command(e);
        return;
    }
    if (WITH_SSD1677 && cmd == EPD_SSD2677_PAUSE) {
        vTaskDelay(pdMS_TO_TICKS(10));
        return;
    }
    if (WITH_SSD1677 && cmd >= 0) {
        e->last_command = cmd;
    }
    if (cmd >= 0 && e->check.first <= EPD_FIRST_SENT) {
        e->check.commands++;   /* up to the first refresh's end: the bring-up, not the life of the panel */
    }
    if (n <= 16 || !d) {
        checked(e, esp_lcd_panel_io_tx_param(e->io, cmd, d, n));
        return;
    }
    if (cmd >= 0) {
        checked(e, esp_lcd_panel_io_tx_param(e->io, cmd, NULL, 0));
    }
    for (size_t off = 0; off < n; off += EPD_CHUNK) {
        size_t k = n - off < EPD_CHUNK ? n - off : EPD_CHUNK;
        const uint8_t *src = d + off;
        if (!esp_ptr_dma_capable(src)) {
            memcpy(e->bounce, src, k);
            src = e->bounce;
        }
        checked(e, esp_lcd_panel_io_tx_param(e->io, -1, src, k));
    }
}

/* @req HW-205. One byte the controller answers, over the 3-wire io; `command` -1 reads without a command phase. */
static int epd_read(void *context, int command)
{
    epd_t *epd = context;
    uint8_t answer = 0;
    esp_err_t result = esp_lcd_panel_io_rx_param(epd->io, command, &answer, 1);
    checked(epd, result);
    return result == ESP_OK ? answer : -1;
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
    bool first = e->check.first == EPD_FIRST_SENT;
    int elapsed_ms = (int) ((esp_timer_get_time() - e->trace_us) / 1000);
    epd_trace_sample(&e->trace, elapsed_ms, gpio_get_level(e->busy), busy);
    if (busy && --e->polls > 0) {
        return;
    }
    e->trace.idle_ms = elapsed_ms;
    e->refreshes++;
    if (e->refreshes <= 3 || e->trace.active_ms < 0) {
        ESP_LOGI(TAG, "refresh %d: BUSY was %d before the commands, active after %d ms, idle after %d ms, levels %s (0 ms then every %d ms), "
                 "pull-%s on", e->refreshes, e->trace.before, e->trace.active_ms, e->trace.idle_ms, e->trace.levels, EPD_POLL_MS,
                 busy_active_low(e) ? "up" : "down");
    }
    if (busy) {
        ESP_LOGW(TAG, "BUSY still set %d ms after a refresh - handing the frame back anyway", e->cap_ms);
        e->outcome = e->outcome ? -1 : 0;
    }
    if (first) {
        e->check.busy_ms = epd_trace_busy_ms(&e->trace);
        e->check.first = busy ? EPD_FIRST_CAPPED : EPD_FIRST_SETTLED;
        ESP_LOGI(TAG, "first refresh: BUSY active %d ms in PON's wait and %d ms in the refresh: %s - %s", e->check.power_on_ms,
                 e->check.busy_ms, epd_check_verdict(&e->check), epd_check_hint(&e->check));
    }
    e->polls = 0;
    esp_timer_stop(e->poll);
    if ((WITH_UC8179 || WITH_SSD1677) && e->resting) {
        e->resting = false;   /* no wait: the next frame waits for idle first */
        if (is_ssd2677(e)) {
            epd_ssd2677_rest(&e->stream_2677);
        } else {
            epd_uc8179_rest(&e->ucs);
        }
    }
    if (e->done) {
        e->done(e->done_ctx);
    }
}

/* How long BUSY was active, in ms, up to the cap. */
static int wait_idle(epd_t *epd)
{
    int ms = 0;
    if (is_ssd2677(epd) && epd->stuck) {
        return 0;   /* an SSD2677 frame waits four times: one stuck BUSY costs one cap, not four */
    }
    for (; is_busy(epd) && ms < epd->cap_ms; ms += 5) {
        vTaskDelay(pdMS_TO_TICKS(5));
        esp_task_wdt_reset();   /* a wait of up to the cap, on the display task, is not a stall (DEV-27) */
    }
    if (WITH_SSD1677) {
        epd->stuck = ms >= epd->cap_ms;
    }
    return ms;
}

/* BUSY under each pull: a line that follows both has nothing driving it (an unpowered panel, an unwired pin). */
static void read_pulls(epd_t *epd)
{
    gpio_set_pull_mode(epd->busy, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(EPD_PULL_SETTLE_US);
    epd->check.pull_up = gpio_get_level(epd->busy);
    gpio_set_pull_mode(epd->busy, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(EPD_PULL_SETTLE_US);
    epd->check.pull_down = gpio_get_level(epd->busy);
    gpio_set_pull_mode(epd->busy, busy_active_low(epd) ? GPIO_PULLUP_ONLY : GPIO_PULLDOWN_ONLY);
}

/* @req HW-205. Right after the first reset pulse: the chip id an SSD2677 answers to 0x70 picks its stream, BUSY_N polarity and
 * cap; any other answer is an SSD1677, which keeps the SSD168x ones. Said once, with the byte read. */
static void pick_ssd1677_or_ssd2677(epd_t *epd)
{
    int chip_id = epd_read(epd, 0x70);
    epd->ssd2677 = epd_is_ssd2677(chip_id);
    if (epd->ssd2677) {
        epd->busy_level = 0;
        epd->cap_ms = EPD_BUSY_CAP_SSD2677_MS;
        epd->check.active_low = true;
        gpio_set_pull_mode(epd->busy, GPIO_PULLUP_ONLY);
    }
    ESP_LOGI(TAG, "chip id 0x%02x to 0x70: driven as %s", chip_id & 0xff, epd->ssd2677 ? "SSD2677" : "SSD1677");
}

static esp_err_t epd_reset(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    bool first = e->check.first == EPD_FIRST_NOT_YET;   /* a wake from sleep is not the bring-up */
    if (first) {
        read_pulls(e);
        e->check.power_to_reset_ms = s_power_us ? (int) ((esp_timer_get_time() - s_power_us) / 1000) : -1;
    }
    if (e->rst >= 0) {
        gpio_set_level(e->rst, 0);
        vTaskDelay(pdMS_TO_TICKS(WITH_SSD1677 && e->family_1677 ? 20 : 10));   /* SSD2677: 20 ms, Seeed's reference */
        gpio_set_level(e->rst, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (WITH_SSD1677 && first && e->family_1677) {
        pick_ssd1677_or_ssd2677(e);
    }
    if (first) {
        e->check.after_reset = gpio_get_level(e->busy);
        ESP_LOGI(TAG, "reset: power %s, %d ms before it; BUSY reads %d under a pull-up and %d under a pull-down%s; %d after the pulse",
                 e->check.power[0] ? e->check.power : "not declared", e->check.power_to_reset_ms, e->check.pull_up,
                 e->check.pull_down, epd_check_undriven(&e->check) ? " (nothing drives it)" : "", e->check.after_reset);
    }
    wait_idle(e);
    return ESP_OK;
}

static esp_err_t epd_init(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (is_ssd2677(e)) {
        epd_ssd2677_init(&e->stream_2677);   /* no soft reset command either */
        e->asleep = false;
        ESP_LOGI(TAG, "init: %d commands sent, %d refused by the bus", e->check.commands, e->check.spi_errors);
        return ESP_OK;
    }
    if (is_uc8179(e)) {
        epd_uc8179_init(&e->ucs);   /* no soft reset command: the hardware reset before this one is it */
        e->asleep = false;
        ESP_LOGI(TAG, "init: %d commands sent, %d refused by the bus", e->check.commands, e->check.spi_errors);
        return ESP_OK;
    }
    epd_ssd1683_swreset(&e->seq);
    vTaskDelay(pdMS_TO_TICKS(10));   /* BUSY may not have risen yet */
    wait_idle(e);
    epd_ssd1683_init(&e->seq);
    e->asleep = false;
    ESP_LOGI(TAG, "init: %d commands sent, %d refused by the bus", e->check.commands, e->check.spi_errors);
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
    } else if (is_ssd2677(e)) {
        *full = epd_ssd2677_frame(&e->stream_2677, px, e->shown);
        e->resting = true;   /* a full refresh's POF follows it */
    } else if (is_uc8179(e)) {
        e->resting = epd_uc8179_frame(&e->ucs, px, e->shown, full);
    } else {
        *full = epd_ssd1683_frame(&e->seq, px, e->shown);
    }
    if (e->shown) {
        memcpy(e->shown, px, (size_t) w / 8 * h);
    }
}

/* @req HW-133. The first frame handed to the driver. */
static void note_first_request(epd_t *epd, int busy_before)
{
    if (epd->check.first == EPD_FIRST_NOT_YET) {
        epd->check.first = EPD_FIRST_SENT;
        epd->check.before = busy_before;
        ESP_LOGI(TAG, "first refresh requested at %d ms; BUSY reads %d", (int) (esp_timer_get_time() / 1000), busy_before);
    }
}

/* @req HW-133. A refresh's BUSY from its last command: one read now, then one per poll_busy. */
static void start_trace(epd_t *epd, int busy_before)
{
    epd->trace_us = esp_timer_get_time();
    epd_trace_begin(&epd->trace, busy_before);
    epd_trace_sample(&epd->trace, 0, gpio_get_level(epd->busy), is_busy(epd));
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
    if (WITH_SSD1677) {
        e->stuck = false;   /* each frame gets its own cap */
    }
    if (e->asleep) {
        epd_reset(p);
        epd_init(p);
    }
    wait_idle(e);
    int busy_before = gpio_get_level(e->busy);
    note_first_request(e, busy_before);
    bool full = true;
    send_frame(e, px, width, height, &full);
    ESP_LOGD(TAG, "%s refresh", is_uc8179(e) && !e->resting ? "no" : full ? "full" : "partial");
    start_trace(e, busy_before);
    e->polls = e->cap_ms / EPD_POLL_MS;
    esp_timer_stop(e->poll);
    return esp_timer_start_periodic(e->poll, EPD_POLL_MS * 1000);
}

static esp_err_t epd_on_off(esp_lcd_panel_t *p, bool on)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (WITH_SSD1677) {
        e->stuck = false;
    }
    if (!on && !e->asleep && is_ssd2677(e)) {
        wait_idle(e);
        e->resting = false;   /* the sleep's own POF replaces the pending rest */
        epd_ssd2677_sleep(&e->stream_2677);
        e->asleep = true;
    } else if (!on && !e->asleep && is_uc8179(e)) {
        wait_idle(e);
        e->resting = false;   /* the sleep's own POF replaces the pending rest */
        epd_uc8179_sleep(&e->ucs);
        e->asleep = true;
    } else if (!on && !e->asleep && (WITH_SSD1683 || WITH_SSD1677)) {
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

static void drop_timer(esp_timer_handle_t timer)
{
    if (timer) {
        esp_timer_stop(timer);
        esp_timer_delete(timer);
    }
}

/* Everything epd_panel_new acquired, whichever of it it got. */
static void release(epd_t *epd)
{
    drop_timer(epd->poll);
    drop_timer(epd->late);
    heap_caps_free(epd->shown);
    heap_caps_free(epd->bounce);
    free(epd);
}

static esp_err_t epd_del(esp_lcd_panel_t *p)
{
    release(__containerof(p, epd_t, base));
    return ESP_OK;
}

static void say_late(void *context)
{
    epd_t *epd = context;
    if (epd->check.first == EPD_FIRST_NOT_YET) {
        ESP_LOGW(TAG, "no first refresh %d s after the panel started: %s", EPD_LATE_MS / 1000, epd_check_hint(&epd->check));
    }
}

void epd_panel_check(esp_lcd_panel_handle_t panel, epd_check_t *out)
{
    *out = __containerof(panel, epd_t, base)->check;
}

static esp_err_t epd_panel_open(epd_t *panel, esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, bool family_1677,
                                 esp_lcd_panel_handle_t *out);

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out)
{
    ESP_RETURN_ON_FALSE(cfg->busy >= 0 && cfg->width % 8 == 0, ESP_ERR_INVALID_ARG, TAG, "needs BUSY and width/8");
    bool family_1677 = WITH_SSD1677 && cfg->controller == EPD_SSD1677;   /* constant false in an image without the row */
    ESP_RETURN_ON_FALSE(family_1677 || (cfg->controller == EPD_UC8179 ? WITH_UC8179 : WITH_SSD1683), ESP_ERR_NOT_SUPPORTED, TAG,
                        "controller not in this image");
    ESP_RETURN_ON_FALSE(!(cfg->colour && (cfg->controller == EPD_UC8179 || family_1677)), ESP_ERR_NOT_SUPPORTED, TAG,
                        "tri-colour is SSD1683 only");
    epd_t *panel = calloc(1, sizeof(*panel));   /* here: an ESP_RETURN_ON_FALSE in epd_panel_open would add its name to flash */
    ESP_RETURN_ON_FALSE(panel, ESP_ERR_NO_MEM, TAG, "no memory");
    return epd_panel_open(panel, io, cfg, family_1677, out);
}

/* epd_panel_new once the controller is known to be in this image and `panel` is allocated. */
static esp_err_t epd_panel_open(epd_t *panel, esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, bool family_1677,
                                 esp_lcd_panel_handle_t *out)
{
    panel->io = io;
    panel->rst = config->rst;
    panel->busy = config->busy;
    panel->uc = config->controller == EPD_UC8179;
    if (WITH_SSD1677) {
        panel->family_1677 = family_1677;
    }
    panel->busy_level = is_uc8179(panel) ? 0 : 1;
    panel->cap_ms = EPD_BUSY_CAP_MS;
    panel->colour = PANEL_EPD_COLOUR && config->colour;
    panel->seq = (epd_ssd1683_t) {.send = epd_send, .ctx = panel, .width = config->width, .height = config->height, .partials = -1};
    if (WITH_SSD1677) {
        epd_ssd1683_set_wide(&panel->seq, panel->family_1677);
        panel->stream_2677 = (epd_ssd2677_t) {.send = epd_send, .read = epd_read, .context = panel, .width = config->width,
                                              .height = config->height, .partials = -1};
    }
    panel->ucs = (epd_uc8179_t) {.send = epd_send, .ctx = panel, .width = config->width, .height = config->height, .partials = -1};
    panel->bounce = heap_caps_malloc(EPD_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    panel->shown = heap_caps_malloc((size_t) config->width / 8 * config->height, MALLOC_CAP_SPIRAM);
    if (!panel->shown) {
        ESP_LOGW(TAG, "no PSRAM for the previous frame - every refresh is a full one");
    }
    epd_check_clear(&panel->check, is_uc8179(panel));
    memcpy(panel->check.power, s_power_text, sizeof(panel->check.power));
    esp_timer_create_args_t busy_timer = {.callback = poll_busy, .arg = panel, .name = "epd_busy"};
    esp_timer_create_args_t late_timer = {.callback = say_late, .arg = panel, .name = "epd_late"};
    esp_err_t result = panel->bounce ? esp_timer_create(&busy_timer, &panel->poll) : ESP_ERR_NO_MEM;
    result = result == ESP_OK ? esp_timer_create(&late_timer, &panel->late) : result;
    if (result == ESP_OK && panel->rst >= 0) {
        gpio_config_t reset_pin = {.pin_bit_mask = 1ULL << panel->rst, .mode = GPIO_MODE_OUTPUT};
        result = gpio_config(&reset_pin);
    }
    if (result == ESP_OK) {
        /* Pulled to the idle level, so an unpowered or absent panel reads idle and the cap never runs. */
        gpio_config_t busy_pin = {.pin_bit_mask = 1ULL << panel->busy, .mode = GPIO_MODE_INPUT,
                                  .pull_down_en = !is_uc8179(panel), .pull_up_en = is_uc8179(panel)};
        result = gpio_config(&busy_pin);
    }
    if (result == ESP_OK) {
        result = esp_timer_start_once(panel->late, EPD_LATE_MS * 1000LL);
    }
    if (result != ESP_OK) {
        release(panel);
        return result;
    }
    panel->base = (esp_lcd_panel_t) {.reset = epd_reset, .init = epd_init, .del = epd_del, .draw_bitmap = epd_draw,
                                     .mirror = epd_mirror, .swap_xy = epd_swap, .disp_on_off = epd_on_off};
    *out = &panel->base;
    return ESP_OK;
}

/* @req HW-39. The next frame is a full refresh on either controller. */
void epd_panel_full_next(esp_lcd_panel_handle_t p)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->seq.partials = -1;
    e->ucs.partials = -1;
    if (WITH_SSD1677) {
        e->stream_2677.partials = -1;
    }
}

void epd_panel_on_done(esp_lcd_panel_handle_t p, epd_done_cb_t cb, void *ctx)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->done_ctx = ctx;
    e->done = cb;
}
