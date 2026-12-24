/* @req HW-23 @req HW-46 @req HW-97 @req HW-205 @req HW-207 @req HW-228 @req HW-236 @req HW-241 @req HW-251. SSD1683 (alone or two in
 * cascade), UC8179, SSD1677/SSD2677 (as named or by chip id), JD79676, IT8951 or 4 bpp colour e-paper as an esp_lcd panel over the
 * SPI io: the epd_*.h command streams (two colour controllers get their chip selects from here), the refresh's end (BUSY, or an
 * IT8951's HRDY and LUTAFSR) read by a 20 ms poll, capped if it never clears. SSD168x/SSD1677 hold BUSY high while working,
 * the others BUSY_N low. */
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
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
#define WITH_COLOUR true
#else
#define WITH_COLOUR false
#endif

#if CONFIG_BOARD_IO_DRIVER_IT8951
#define WITH_IT8951 true
#else
#define WITH_IT8951 false
#endif

#if CONFIG_BOARD_IO_DRIVER_JD79676
#define WITH_JD79676 true
#else
#define WITH_JD79676 false
#endif

#if CONFIG_BOARD_IO_DRIVER_SSD1683 && CONFIG_BOARD_IO_DRIVER_SSD1683_CASCADE
#define EPD_SSD1683_CASCADE 1
#else
#define EPD_SSD1683_CASCADE 0
#endif

#include "epd_it8951.h"
#include "epd_jd79676.h"
#include "epd_ssd1683.h"
#include "epd_ssd2677.h"
#include "epd_uc8179.h"

static const char *TAG = "epd";
_Static_assert(EPD_COLOUR_WAIT == EPD_UC_WAIT, "one wait marker for both command streams");

/* SSD1683 settles a full refresh in ~1-4 s, GDEY075T7 in ~3.5 s at 25 C (its spec), a tri-colour 4.2" in ~25 s, the four-colour
 * GDEY0213F51 in 25 s at 25 C (its spec); past the cap BUSY is stuck. */
#define EPD_BUSY_CAP_MS 10000
#define EPD_BUSY_CAP_COLOUR_MS 35000
#define EPD_BUSY_CAP_SSD2677_MS 30000   /* Seeed's reference waits this long on an SSD2677 */
#define EPD_BUSY_CAP_INKS_MS 60000   /* Seeed: a 13.3" Spectra 6 refresh takes 30-40 s */
#define EPD_UNREAD_TEMPERATURE 25       /* an SSD2677 that cannot be read: Seeed's reference takes 25 C on such a bus */
#define EPD_CHUNK 1024
_Static_assert(EPD_CASCADE_BATCH_ROWS * EPD_CHIP_BYTES <= EPD_CHUNK, "a cascade batch is built in the bounce buffer");
_Static_assert(EPD_CHUNK % 4 == 0 && EPD_CHUNK >= 16, "epd_it8951_frame fills whole 4-byte groups into a packet this size");
#define EPD_READY_SPINS 200   /* 5 us each */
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
    bool uc;          /* UC8179, else SSD1683 unless another flag says so */
#if BOARD_IO_WITH_EPD_GREY4
    bool grey;        /* UC8179 four greys: draw_bitmap takes two planes, every refresh full (HW-207) */
#endif
    bool resting;     /* UC8179, SSD2677, JD79676 or 4 bpp: a refresh is out, POF follows it */
    bool four_colour; /* JD79676 (uc false), its stream in ucs */
    epd_ssd1683_t seq;
    epd_uc8179_t ucs;
#if CONFIG_BOARD_IO_DRIVER_IT8951
    bool it;             /* @req HW-241: an IT8951; an image without its switch carries none of these fields */
    bool silent;         /* it answered nothing at its last init: never waited on, sent no frame */
    bool reading_refresh;   /* LUTAFSR is being read for a poll: HRDY is spun on, never slept on */
    bool held;           /* HRDY held a packet of that read back, so the rest of it was skipped */
    epd_it8951_t *its;
#endif
    bool four_bit;    /* a 4 bpp colour glass (HW-251) */
    epd_colour_t *inks;                    /* 4 bpp: its stream state and byte table */
    int selects[2];                        /* 4 bpp with two controllers: their chip selects, driven here (the io has none, owned here) */
    uint8_t *row;                          /* 4 bpp: one row as the controller takes it, DMA-capable */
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
    bool family_1677;          /* the SSD1677 row: SSD1677 or SSD2677, as the board names it or by the chip id */
    bool reads_back;           /* the board named neither part alone: the first reset reads the chip id, a frame the temperature */
    bool ssd2677;              /* named, or the read answered, SSD2677 */
    bool stuck;                /* SSD2677, JD79676: a wait of this frame ran into the cap, so its other waits are skipped */
    int last_command;          /* SSD2677: which command a wait follows */
    epd_ssd2677_t stream_2677;
} epd_t;

/* A controller alone in the image is known without reading the panel, so the others' branches fold away. */
static inline bool is_uc8179(const epd_t *panel)
{
    return WITH_UC8179 && ((!WITH_SSD1683 && !WITH_SSD1677 && !WITH_JD79676 && !WITH_IT8951 && !WITH_COLOUR) || panel->uc);
}

static inline bool is_jd79676(const epd_t *panel)
{
    return WITH_JD79676 && ((!WITH_SSD1683 && !WITH_UC8179 && !WITH_SSD1677 && !WITH_IT8951 && !WITH_COLOUR) || panel->four_colour);
}

static inline bool is_colour(const epd_t *panel)
{
    return WITH_COLOUR && ((!WITH_SSD1683 && !WITH_UC8179 && !WITH_SSD1677 && !WITH_JD79676 && !WITH_IT8951) || panel->four_bit);
}

static inline bool is_it8951(const epd_t *panel)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    return (!WITH_SSD1683 && !WITH_UC8179 && !WITH_SSD1677 && !WITH_JD79676 && !WITH_COLOUR) || panel->it;
#else
    (void) panel;
    return false;
#endif
}

/* The IT8951's state; NULL in an image without its switch, where no branch that reads it is reached. */
static inline epd_it8951_t *it8951_of(const epd_t *panel)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    return panel->its;
#else
    (void) panel;
    return NULL;
#endif
}

static inline bool is_ssd2677(const epd_t *panel)
{
    return WITH_SSD1677 && panel->ssd2677;
}

/* BUSY_N, low while working: UC8179, SSD2677, JD79676 and the 4 bpp controllers; an IT8951's HRDY likewise. */
static inline bool busy_active_low(const epd_t *panel)
{
    return is_uc8179(panel) || is_ssd2677(panel) || is_jd79676(panel) || is_colour(panel) || is_it8951(panel);
}

static inline bool is_grey(const epd_t *panel)
{
#if BOARD_IO_WITH_EPD_GREY4
    return panel->grey;
#else
    (void) panel;
    return false;
#endif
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

/* @req HW-251. Standard 4-wire SPI ignores D/C: a chip select's low phase is one command and all its data, so two controllers' selects
 * are driven here around each, both low for a command meant for both, as every vendor does. -1 deselects. */
static void select_controllers(const epd_t *e, int target)
{
    if (WITH_COLOUR && e->selects[0] >= 0) {
        gpio_set_level(e->selects[0], 1);
        gpio_set_level(e->selects[1], 1);
        if (target >= 0) {
            gpio_set_level(e->selects[0], target == EPD_COLOUR_TO_SLAVE);
            gpio_set_level(e->selects[1], target == EPD_COLOUR_TO_MASTER);
        }
    }
}

/* A command's chip select frame opens with it: the command without its target bits. */
static int open_frame(const epd_t *e, int cmd)
{
    if (WITH_COLOUR && cmd >= 0) {
        select_controllers(e, cmd & (EPD_COLOUR_TO_MASTER | EPD_COLOUR_TO_SLAVE));
        return cmd & 0xff;
    }
    return cmd;
}

/* A short command's frame closes after it, unless a data phase follows (DTM's frame ends at the next command). */
static void close_frame(const epd_t *e, int cmd)
{
    if (WITH_COLOUR && cmd >= 0 && cmd != EPD_COLOUR_DATA_START) {
        select_controllers(e, -1);
    }
}

/* tx_param is synchronous, so the bounce buffer is free again on return; -1 continues the data phase, in its chip select frame. */
static void note_command(epd_t *e, int cmd)
{
    if (WITH_SSD1677 && cmd >= 0) {
        e->last_command = cmd;
    }
    if (cmd >= 0 && e->check.first <= EPD_FIRST_SENT) {
        e->check.commands++;   /* up to the first refresh's end: the bring-up, not the life of the panel */
    }
}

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
    note_command(e, cmd);
    cmd = open_frame(e, cmd);
    if (n <= 16 || !d) {
        checked(e, esp_lcd_panel_io_tx_param(e->io, cmd, d, n));
        close_frame(e, cmd);
        return;
    }
    if (cmd >= 0) {
        checked(e, esp_lcd_panel_io_tx_param(e->io, cmd, NULL, 0));
    }
    for (size_t off = 0; off < n; off += EPD_CHUNK) {
        size_t k = n - off < EPD_CHUNK ? n - off : EPD_CHUNK;
        const uint8_t *src = d + off;
        if (!(EPD_SSD1683_CASCADE && src == e->bounce) && !esp_ptr_dma_capable(src)) {   /* cascade rows are built there */
            memcpy(e->bounce, src, k);
            src = e->bounce;
        }
        checked(e, esp_lcd_panel_io_tx_param(e->io, -1, src, k));
    }
}

#if CONFIG_BOARD_IO_DRIVER_IT8951
/* The level of BUSY, or HRDY on an IT8951, that means wait. */
static bool pin_waits(const epd_t *epd)
{
    return gpio_get_level(epd->busy) == epd->busy_level;
}

/* @req HW-241. Up to the cap for an IT8951's HRDY before a packet; a cap reached is counted as a bus refusal. HRDY drops for
 * microseconds after each packet, so the first millisecond spins: a tick's sleep there would hold the esp_timer task. */
static bool wait_ready(epd_t *epd)
{
    int64_t start_us = esp_timer_get_time();
    for (int spin = 0; pin_waits(epd) && !epd->held; spin++) {
        if (spin < EPD_READY_SPINS) {
            esp_rom_delay_us(5);
            continue;
        }
        if (epd->reading_refresh) {
            epd->held = true;   /* the poll runs on the esp_timer task: it reads "refreshing" and tries again */
            break;
        }
        if (esp_timer_get_time() - start_us >= EPD_BUSY_CAP_MS * 1000LL) {
            epd->check.spi_errors++;
            ESP_LOGW(TAG, "HRDY still low after %d ms", EPD_BUSY_CAP_MS);
            break;
        }
        vTaskDelay(1);
        esp_task_wdt_reset();   /* a controller booting or busy for up to the cap is not a stall (DEV-27) */
    }
    return !epd->held;
}

/* @req HW-241. One IT8951 packet: its preamble as the io's 16-bit command, the bytes in the same chip-select frame. */
static void it_send(void *context, int preamble, const uint8_t *data, size_t length)
{
    epd_t *epd = context;
    if (!wait_ready(epd)) {
        return;
    }
    if (preamble == IT_PREAMBLE_COMMAND && epd->check.first <= EPD_FIRST_SENT) {
        epd->check.commands++;
    }
    checked(epd, esp_lcd_panel_io_tx_param(epd->io, preamble, data, length));
}

/* @req HW-241. One IT8951 read packet into the bounce buffer: preamble 0x1000, the dummy word, then the words. */
static bool it_read(void *context, uint16_t *words, size_t count)
{
    epd_t *epd = context;
    size_t length = 2 * (count + 1);
    if (length > EPD_CHUNK) {
        return false;
    }
    if (!wait_ready(epd)) {
        return false;
    }
    esp_err_t result = esp_lcd_panel_io_rx_param(epd->io, IT_PREAMBLE_READ, epd->bounce, length);
    checked(epd, result);
    for (size_t index = 0; index < count; index++) {
        words[index] = (uint16_t) (epd->bounce[2 + 2 * index] << 8 | epd->bounce[3 + 2 * index]);
    }
    return result == ESP_OK;
}

/* A refresh runs: HRDY low (the controller is still taking a packet in) or LUTAFSR non-zero. LUTAFSR is read only with HRDY
 * up and a packet HRDY holds back ends the read as "refreshing", so the poll on the esp_timer task never sleeps on HRDY. */
static bool it_refreshing(epd_t *epd)
{
    if (epd->silent || pin_waits(epd)) {
        return !epd->silent;
    }
    epd->reading_refresh = true;
    epd->held = false;
    bool refreshing = epd_it8951_busy(epd->its) || epd->held;
    epd->reading_refresh = epd->held = false;
    return refreshing;
}
#endif

/* @req HW-205. One byte the controller answers, over the 3-wire io; `command` -1 reads without a command phase. */
static int epd_read(void *context, int command)
{
    epd_t *epd = context;
    if (!epd->reads_back) {
        return EPD_UNREAD_TEMPERATURE;   /* only the SSD2677's temperature read reaches here */
    }
    uint8_t answer = 0;
    esp_err_t result = esp_lcd_panel_io_rx_param(epd->io, command, &answer, 1);
    checked(epd, result);
    return result == ESP_OK ? answer : -1;
}

/* BUSY reads working; on an IT8951, a refresh is out (the poll alone reads it then, so two tasks never interleave its
 * packets) or LUTAFSR says one runs. */
static bool is_busy(epd_t *e)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    if (is_it8951(e)) {
        return e->polls > 0 || it_refreshing(e);
    }
#endif
    return gpio_get_level(e->busy) == e->busy_level;
}

/* A colour glass put to sleep is not working, whatever BUSY reads: a UC8159 holds BUSY_N low after POF. */
bool epd_panel_busy(esp_lcd_panel_handle_t panel)
{
    epd_t *e = __containerof(panel, epd_t, base);
    return !(is_colour(e) && e->asleep) && is_busy(e);
}

/* A UC8179, SSD2677, JD79676 or colour glass powers down once its refresh settled; no wait: the next frame waits for idle first. */
static void rest_if_asked(epd_t *e)
{
    if ((WITH_UC8179 || WITH_SSD1677 || WITH_JD79676 || WITH_COLOUR) && e->resting) {
        e->resting = false;
        if (is_colour(e)) {
            epd_colour_rest(e->inks);
            /* UC8159: BUSY_N falls after POF and stays low (Waveshare epd5in65f, Inkplate 6COLOR), so the next frame resets first. */
            e->asleep = e->inks->profile->bare;
        } else if (is_ssd2677(e)) {
            epd_ssd2677_rest(&e->stream_2677);
        } else if (is_jd79676(e)) {
            epd_jd79676_rest(&e->ucs);
        } else if (WITH_UC8179) {
            epd_uc8179_rest(&e->ucs);
        }
    }
}

/* The poll's own reading: on an IT8951 the refresh itself, not the poll that is out. */
static bool poll_reads_busy(epd_t *e)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    if (is_it8951(e)) {
        return it_refreshing(e);
    }
#endif
    return is_busy(e);
}

static void poll_busy(void *arg)
{
    epd_t *e = arg;
    bool busy = poll_reads_busy(e);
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
    rest_if_asked(e);
    if (e->done) {
        e->done(e->done_ctx);
    }
}

/* How long BUSY was active, in ms, up to the cap. */
static int wait_idle(epd_t *epd)
{
    int ms = 0;
    if ((is_ssd2677(epd) || is_jd79676(epd)) && epd->stuck) {
        return 0;   /* a frame waits several times: one stuck BUSY costs one cap, not one per wait */
    }
    for (; is_busy(epd) && ms < epd->cap_ms; ms += 5) {
        vTaskDelay(pdMS_TO_TICKS(5));
        esp_task_wdt_reset();   /* a wait of up to the cap, on the display task, is not a stall (DEV-27) */
    }
    if (WITH_SSD1677 || WITH_JD79676) {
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

/* @req HW-205. The SSD2677's stream: BUSY_N low while working and its longer cap; an SSD1677 keeps the SSD168x ones. */
static void drive_as_ssd2677(epd_t *epd)
{
    epd->ssd2677 = true;
    epd->busy_level = 0;
    epd->cap_ms = EPD_BUSY_CAP_SSD2677_MS;
    epd->check.active_low = true;
}

/* @req HW-205. An SSD1677 row whose board names its part drives that part and never reads; otherwise the first reset reads. */
static void take_named_part(epd_t *panel, const epd_panel_config_t *config)
{
#if BOARD_IO_WITH_SSD1677
    panel->reads_back = panel->family_1677 && config->ssd1677_part == BOARD_IO_SSD1677_BY_CHIP_ID;
    if (panel->family_1677 && config->ssd1677_part == BOARD_IO_SSD2677_NAMED) {
        drive_as_ssd2677(panel);
    }
#else
    (void) panel, (void) config;
#endif
}

/* @req HW-205. Right after the first reset pulse: the chip id an SSD2677 answers to 0x70 picks its stream; any other answer is
 * an SSD1677. Said once, with the byte read. */
static void pick_ssd1677_or_ssd2677(epd_t *epd)
{
    int chip_id = epd_read(epd, 0x70);
    if (epd_is_ssd2677(chip_id)) {
        drive_as_ssd2677(epd);
        gpio_set_pull_mode(epd->busy, GPIO_PULLUP_ONLY);
    }
    ESP_LOGI(TAG, "chip id 0x%02x to 0x70: driven as %s", chip_id & 0xff, epd->ssd2677 ? "SSD2677" : "SSD1677");
}

static void pulse_reset(epd_t *e)
{
    if (e->rst >= 0) {
        gpio_set_level(e->rst, 0);
        vTaskDelay(pdMS_TO_TICKS((WITH_SSD1677 && e->family_1677) || is_jd79676(e) ? 20 : 10));   /* SSD2677, JD79676: Seeed's 20 ms */
        gpio_set_level(e->rst, 1);
        vTaskDelay(pdMS_TO_TICKS(is_jd79676(e) ? 20 : 10));   /* JD79676: 20 ms each way, Seeed's reference */
    }
}

static esp_err_t epd_reset(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    bool first = e->check.first == EPD_FIRST_NOT_YET;   /* a wake from sleep is not the bring-up */
    if (first) {
        read_pulls(e);
        e->check.power_to_reset_ms = s_power_us ? (int) ((esp_timer_get_time() - s_power_us) / 1000) : -1;
    }
    pulse_reset(e);
    if (WITH_SSD1677 && first && e->family_1677 && e->reads_back) {
        pick_ssd1677_or_ssd2677(e);   /* a part the board names was set at open */
    }
    if (first) {
        e->check.after_reset = gpio_get_level(e->busy);
        ESP_LOGI(TAG, "reset: power %s, %d ms before it; BUSY reads %d under a pull-up and %d under a pull-down%s; %d after the pulse",
                 e->check.power[0] ? e->check.power : "not declared", e->check.power_to_reset_ms, e->check.pull_up,
                 e->check.pull_down, epd_check_undriven(&e->check) ? " (nothing drives it)" : "", e->check.after_reset);
    }
#if CONFIG_BOARD_IO_DRIVER_IT8951
    if (is_it8951(e)) {
        /* Waveshare's and GxEPD2's IT8951 drivers wait 200 ms after the reset rises: HRDY may read ready before the boot. */
        vTaskDelay(pdMS_TO_TICKS(e->rst >= 0 ? 190 : 0));
        wait_ready(e);   /* LUTAFSR means nothing yet */
        return ESP_OK;
    }
#endif
    wait_idle(e);
    return ESP_OK;
}

/* @req HW-241. An IT8951 that answered nothing at init is not waited on and sent no frame, so the display task never runs
 * into the HRDY cap for it; the next wake's init asks again. */
static void it_set_silent(epd_t *epd, bool silent)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    epd->silent = silent;
#else
    (void) epd;
    (void) silent;
#endif
}

static bool it_answers(const epd_t *epd)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    return !epd->silent;
#else
    (void) epd;
    return false;
#endif
}

/* @req HW-241. What the controller said about itself, once per bring-up. */
static void it_say(const epd_t *epd, epd_it8951_status_t status)
{
    const epd_it8951_t *its = it8951_of(epd);
    if (status == EPD_IT_NO_ANSWER) {
        ESP_LOGE(TAG, "IT8951: no device information (%dx%d, image at 0x%08lx): not answering on MISO, or not powered", its->info_width,
                 its->info_height, (unsigned long) its->image_address);
        return;
    }
    ESP_LOGI(TAG, "IT8951: %dx%d, image at 0x%08lx, firmware \"%s\", LUT \"%s\", VCOM %d mV held%s", its->info_width,
             its->info_height, (unsigned long) its->image_address, its->firmware, its->lut, its->voltage_found_millivolts,
             its->voltage_millivolts > 0 && its->voltage_found_millivolts != its->voltage_millivolts ? "" : ", kept");
    if (its->voltage_millivolts > 0 && its->voltage_found_millivolts != its->voltage_millivolts) {
        ESP_LOGW(TAG, "IT8951: VCOM %d mV asked, %d mV read back%s", its->voltage_millivolts, its->voltage_after_millivolts,
                 its->voltage_after_millivolts == its->voltage_millivolts ? "" : ": the controller ignored the write");
    }
    if (status == EPD_IT_OTHER_SIZE) {
        ESP_LOGW(TAG, "IT8951: drives %dx%d, the board says %dx%d: frames go to the board's size", its->info_width, its->info_height,
                 its->width, its->height);
    }
}

static esp_err_t epd_init(esp_lcd_panel_t *p)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (is_it8951(e)) {
        epd_it8951_status_t status = epd_it8951_init(it8951_of(e));
        e->check.spi_errors += status == EPD_IT_NO_ANSWER;
        it_set_silent(e, status == EPD_IT_NO_ANSWER);
        it_say(e, status);
        e->asleep = false;
        return ESP_OK;
    }
    if (is_grey(e)) {
        epd_uc8179_grey_init(&e->ucs);
        e->asleep = false;
        ESP_LOGI(TAG, "init, four greys: %d commands sent, %d refused by the bus", e->check.commands, e->check.spi_errors);
        return ESP_OK;
    }
    if (is_ssd2677(e)) {
        epd_ssd2677_init(&e->stream_2677);   /* no soft reset command either */
        e->asleep = false;
        ESP_LOGI(TAG, "init: %d commands sent, %d refused by the bus", e->check.commands, e->check.spi_errors);
        return ESP_OK;
    }
    if (is_uc8179(e) || is_jd79676(e) || is_colour(e)) {   /* no soft reset command: the hardware reset before this one is it */
        if (is_colour(e)) {
            epd_colour_init(e->inks);
        } else if (is_jd79676(e)) {
            epd_jd79676_init(&e->ucs);
        } else {
            epd_uc8179_init(&e->ucs);
        }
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
    if (is_it8951(e)) {
        if (it_answers(e)) {
            epd_it8951_frame(it8951_of(e), px, e->shown, full);   /* an unchanged frame sends nothing; the poll hands it back */
        }
    } else if (PANEL_EPD_COLOUR && WITH_SSD1683 && e->colour) {   /* black plane, then colour plane */
        bool coloured;
        *full = epd_ssd1683_frame_tri(&e->seq, px, (const uint8_t *) px + (size_t) w / 8 * h, e->shown, &coloured);
        e->cap_ms = coloured ? EPD_BUSY_CAP_COLOUR_MS : EPD_BUSY_CAP_MS;
        e->outcome = coloured ? 1 : 0;
    } else if (is_colour(e)) {
        epd_colour_frame(e->inks, px, e->row);   /* the glass has no partial refresh in colour */
        e->resting = true;
    } else if (is_jd79676(e)) {
        epd_jd79676_frame(&e->ucs, px);
        e->resting = true;
    } else if (is_grey(e)) {
        epd_uc8179_frame_grey(&e->ucs, px, (const uint8_t *) px + (size_t) w / 8 * h);
        e->resting = true;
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
    int width = e->seq.width, height = e->seq.height;   /* every stream was given the config's size */
    if (x0 || y0 || x1 != width || y1 != height) {
        ESP_LOGE(TAG, "only whole %dx%d frames, not %d,%d-%d,%d", width, height, x0, y0, x1, y1);
        if (e->done) {
            e->done(e->done_ctx);   /* refused, but never left pending: LVGL would wait forever */
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (WITH_SSD1677 || WITH_JD79676) {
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
    ESP_LOGD(TAG, "%s refresh", busy_active_low(e) && !e->resting ? "no" : full ? "full" : "partial");
    start_trace(e, busy_before);
    e->polls = e->cap_ms / EPD_POLL_MS;
    esp_timer_stop(e->poll);
    return esp_timer_start_periodic(e->poll, EPD_POLL_MS * 1000);
}

/* A UC8179 or colour glass to deep sleep; a UC8159 only powers off, as BUSY_N stays low after its POF. */
static void sleep_uc_family(epd_t *e)
{
    if (is_colour(e) && e->inks->profile->bare) {
        epd_colour_rest(e->inks);
    } else if (is_colour(e)) {
        epd_colour_sleep(e->inks);
    } else if (is_jd79676(e)) {
        epd_jd79676_sleep(&e->ucs);
    } else {
        epd_uc8179_sleep(&e->ucs);
    }
}

static esp_err_t epd_on_off(esp_lcd_panel_t *p, bool on)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (WITH_SSD1677 || WITH_JD79676) {
        e->stuck = false;
    }
    if (on || e->asleep) {
        return ESP_OK;
    }
    if (is_it8951(e)) {
        wait_idle(e);
        epd_it8951_sleep(it8951_of(e));
        e->asleep = true;
    } else if (is_ssd2677(e)) {
        wait_idle(e);
        e->resting = false;   /* the sleep's own POF replaces the pending rest */
        epd_ssd2677_sleep(&e->stream_2677);
        e->asleep = true;
    } else if (is_uc8179(e) || is_jd79676(e) || is_colour(e)) {
        wait_idle(e);
        e->resting = false;   /* the sleep's own POF replaces the pending rest */
        sleep_uc_family(e);
        e->asleep = true;
    } else if (WITH_SSD1683 || WITH_SSD1677) {
        wait_idle(e);
        epd_ssd1683_power_off(&e->seq);
        vTaskDelay(pdMS_TO_TICKS(10));
        wait_idle(e);
        epd_ssd1683_sleep(&e->seq);
        e->asleep = true;
    }
    return ESP_OK;
}

/* An IT8951 (HW-241) and a 4 bpp glass (HW-251) mirror as their pixels go out; an SSD1677's stream mirrors y by its scan order (board panel.mirror_y);
 * x, and the other controllers, not at all. */
static esp_err_t epd_mirror(esp_lcd_panel_t *p, bool x, bool y)
{
    epd_t *e = __containerof(p, epd_t, base);
    if (is_it8951(e)) {
        it8951_of(e)->mirror_x = x;
        it8951_of(e)->mirror_y = y;
        it8951_of(e)->partials = -1;   /* the glass holds the other orientation */
        return ESP_OK;
    }
    if (is_colour(e)) {
        e->inks->mirror_x = x;
        e->inks->mirror_y = y;
        return ESP_OK;
    }
#if EPD_WITH_SSD1677
    if (!x && e->family_1677 && !is_ssd2677(e)) {
        e->seq.reverse_y = y;
        e->seq.partials = -1;   /* the glass may hold the other way up: the next frame is full */
        return ESP_OK;
    }
#endif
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
    return !e->shown ? 0 : is_it8951(e) ? EPD_IT_PARTIALS_PER_FULL : is_uc8179(e) ? EPD_UC_PARTIALS_PER_FULL : EPD_PARTIALS_PER_FULL;
}

int epd_panel_cap_ms(esp_lcd_panel_handle_t panel)
{
    return __containerof(panel, epd_t, base)->cap_ms;
}

int epd_panel_pixel_bits(esp_lcd_panel_handle_t panel)
{
    return is_jd79676(__containerof(panel, epd_t, base)) ? 2 : 1;
}

unsigned epd_panel_inks(esp_lcd_panel_handle_t panel)
{
    epd_t *e = __containerof(panel, epd_t, base);
    unsigned inks = 0;
    for (int ink = 0; is_colour(e) && ink < EPD_COLOUR_INKS; ink++) {
        inks |= (e->inks->profile->codes[ink] != EPD_COLOUR_NO_INK) << ink;
    }
    return inks;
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
    if (WITH_COLOUR) {
        heap_caps_free(epd->row);
        free(epd->inks);
        if (epd->selects[0] >= 0) {
            esp_lcd_panel_io_del(epd->io);
        }
    }
#if CONFIG_BOARD_IO_DRIVER_IT8951
    free(epd->its);
#endif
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

/* board_io_panel.c asks for an IT8951 only where its switch is on. */
static inline bool in_image(epd_controller_t controller)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    if (controller == EPD_IT8951) {
        return true;
    }
#endif
    return controller == EPD_UC8179 ? WITH_UC8179 : WITH_SSD1683;
}

/* A colour plane is drawn where the build keeps that path, the board asks for it, and the controller is no IT8951. */
static inline bool draws_colour(const epd_panel_config_t *config)
{
    return PANEL_EPD_COLOUR && config->colour && !(WITH_IT8951 && config->controller == EPD_IT8951);
}

/* @req HW-241. Gives an IT8951 its state, whose packets go out of the bounce buffer allocated before; false when that state
 * finds no memory. */
static bool it_attach(epd_t *panel, const epd_panel_config_t *config)
{
#if CONFIG_BOARD_IO_DRIVER_IT8951
    if (panel->it) {
        panel->its = calloc(1, sizeof(*panel->its));
        if (!panel->its) {
            return false;
        }
        *panel->its = (epd_it8951_t) {.send = it_send, .read = it_read, .context = panel, .packet = panel->bounce, .packet_size = EPD_CHUNK,
                                  .width = config->width, .height = config->height, .voltage_millivolts = config->voltage_millivolts, .partials = -1};
    }
#else
    (void) panel;
    (void) config;
#endif
    return true;
}

/* @req HW-236. Wider than one SSD1683's sources is two in cascade: at most two chips' worth, black and white. */
static bool cascade_wanted(const epd_panel_config_t *config)
{
    return EPD_SSD1683_CASCADE && config->controller == EPD_SSD1683 && config->width > EPD_SSD1683_SOURCES;
}

static bool cascade_fits(const epd_panel_config_t *config)
{
    return !cascade_wanted(config) || (config->width <= 2 * EPD_SSD1683_SOURCES && config->height <= EPD_SSD1683_GATES && !config->colour);
}

static esp_err_t epd_panel_open(epd_t *panel, esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, bool family_1677,
                                 esp_lcd_panel_handle_t *out);

#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
/* @req HW-251. The vendor's init is written for one glass, and two controllers need two chip selects. */
static esp_err_t colour_fits(const epd_panel_config_t *cfg)
{
    if (cfg->controller != EPD_FOUR_BIT) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(cfg->profile && cfg->width == cfg->profile->width && cfg->height == cfg->profile->height,
                        ESP_ERR_INVALID_ARG, TAG, "the colour init is for another glass than %dx%d", cfg->width, cfg->height);
    ESP_RETURN_ON_FALSE(!cfg->profile->dual || (cfg->chip_selects[0] >= 0 && cfg->chip_selects[1] >= 0
                                                 && cfg->chip_selects[0] != cfg->chip_selects[1]),
                        ESP_ERR_INVALID_ARG, TAG, "two controllers need two chip selects");
    return ESP_OK;
}
#endif

esp_err_t epd_panel_new(esp_lcd_panel_io_handle_t io, const epd_panel_config_t *cfg, esp_lcd_panel_handle_t *out)
{
    ESP_RETURN_ON_FALSE(cfg->busy >= 0 && cfg->width % 8 == 0, ESP_ERR_INVALID_ARG, TAG, "needs BUSY and width/8");
    bool family_1677 = WITH_SSD1677 && cfg->controller == EPD_SSD1677;   /* constant false in an image without the row */
    bool four_colour = WITH_JD79676 && cfg->controller == EPD_JD79676;   /* likewise */
    bool four_bit = WITH_COLOUR && cfg->controller == EPD_FOUR_BIT;       /* likewise */
    ESP_RETURN_ON_FALSE(family_1677 || four_colour || four_bit || in_image(cfg->controller), ESP_ERR_NOT_SUPPORTED, TAG,
                        "controller not in this image");
    bool ignores_colour = WITH_IT8951 && cfg->controller == EPD_IT8951;
    ESP_RETURN_ON_FALSE(!cfg->colour || cfg->controller == EPD_SSD1683 || ignores_colour, ESP_ERR_NOT_SUPPORTED, TAG,
                        "tri-colour is SSD1683 only");
#if BOARD_IO_WITH_EPD_GREY4
    ESP_RETURN_ON_FALSE(!cfg->grey || cfg->controller == EPD_UC8179, ESP_ERR_NOT_SUPPORTED, TAG, "four greys are UC8179 only");
#endif
    ESP_RETURN_ON_FALSE(cascade_fits(cfg), ESP_ERR_NOT_SUPPORTED, TAG, "a cascade drives at most 800x300, black and white");
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    esp_err_t fits = colour_fits(cfg);
    if (fits != ESP_OK) {
        return fits;
    }
#endif
    epd_t *panel = calloc(1, sizeof(*panel));   /* here: an ESP_RETURN_ON_FALSE in epd_panel_open would add its name to flash */
    ESP_RETURN_ON_FALSE(panel, ESP_ERR_NO_MEM, TAG, "no memory");
    return epd_panel_open(panel, io, cfg, family_1677, out);
}

/* The config's pins, controller and streams, into the zeroed `panel`. */
static void take_config(epd_t *panel, esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, bool family_1677)
{
    panel->io = io;
    panel->rst = config->rst;
    panel->busy = config->busy;
    panel->uc = config->controller == EPD_UC8179;
#if BOARD_IO_WITH_EPD_GREY4
    panel->grey = config->grey;
#endif
    if (WITH_SSD1677) {
        panel->family_1677 = family_1677;
    }
#if CONFIG_BOARD_IO_DRIVER_IT8951
    panel->it = config->controller == EPD_IT8951;
#endif
    if (WITH_JD79676) {
        panel->four_colour = config->controller == EPD_JD79676;
    }
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    panel->four_bit = config->controller == EPD_FOUR_BIT;
    panel->selects[0] = panel->four_bit && config->profile->dual ? config->chip_selects[0] : -1;
    panel->selects[1] = panel->four_bit && config->profile->dual ? config->chip_selects[1] : -1;
#endif
    panel->busy_level = busy_active_low(panel) ? 0 : 1;
    panel->cap_ms = is_colour(panel) ? EPD_BUSY_CAP_INKS_MS : is_jd79676(panel) ? EPD_BUSY_CAP_COLOUR_MS : EPD_BUSY_CAP_MS;
    panel->colour = draws_colour(config);
    panel->seq = (epd_ssd1683_t) {.send = epd_send, .ctx = panel, .width = config->width, .height = config->height, .partials = -1};
    if (WITH_SSD1677) {
        take_named_part(panel, config);
        epd_ssd1683_set_wide(&panel->seq, panel->family_1677);
        panel->stream_2677 = (epd_ssd2677_t) {.send = epd_send, .read = epd_read, .context = panel, .width = config->width,
                                              .height = config->height, .partials = -1};
    }
    panel->ucs = (epd_uc8179_t) {.send = epd_send, .ctx = panel, .width = config->width, .height = config->height, .partials = -1};
}

/* The bounce buffer, and the colour path's ink table and DMA row or the 1 bpp path's previous frame (optional); false when a
 * needed one is missing. */
static bool frame_memory(epd_t *panel, const epd_panel_config_t *config)
{
    panel->bounce = heap_caps_malloc(EPD_CHUNK, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
#if CONFIG_BOARD_IO_DRIVER_EPD_COLOUR
    if (is_colour(panel)) {
        panel->inks = calloc(1, sizeof(*panel->inks));
        panel->row = heap_caps_malloc((size_t) config->width / 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!panel->inks || !panel->row) {
            return false;
        }
        *panel->inks = (epd_colour_t) {.send = epd_send, .ctx = panel, .profile = config->profile, .width = config->width,
                                       .height = config->height};
        epd_colour_bind(panel->inks);
        ESP_LOGI(TAG, "4 bpp colour e-paper, %s init, %s", config->profile->name, config->profile->dual ? "two controllers" : "one controller");
        return panel->bounce;
    }
#endif
    const bool attached = it_attach(panel, config);
#if EPD_SSD1683_CASCADE
    panel->seq.cascade = cascade_wanted(config);
    panel->seq.rows = panel->bounce;
#endif
    bool full_only = is_grey(panel) || is_jd79676(panel);   /* they refresh only fully, so they keep no old frame */
    panel->shown = full_only ? NULL : heap_caps_malloc((size_t) config->width / 8 * config->height, MALLOC_CAP_SPIRAM);
    if (!panel->shown && !full_only) {
        ESP_LOGW(TAG, "no PSRAM for the previous frame - every refresh is a full one");
    }
    return panel->bounce && attached;
}

/* The BUSY poll and the late notice, then the reset pin, the colour chip selects and BUSY: the first error, nothing undone. */
static esp_err_t start(epd_t *panel)
{
    esp_timer_create_args_t busy_timer = {.callback = poll_busy, .arg = panel, .name = "epd_busy"};
    esp_timer_create_args_t late_timer = {.callback = say_late, .arg = panel, .name = "epd_late"};
    esp_err_t result = esp_timer_create(&busy_timer, &panel->poll);
    result = result == ESP_OK ? esp_timer_create(&late_timer, &panel->late) : result;
    if (result == ESP_OK && panel->rst >= 0) {
        gpio_config_t reset_pin = {.pin_bit_mask = 1ULL << panel->rst, .mode = GPIO_MODE_OUTPUT};
        result = gpio_config(&reset_pin);
    }
    for (int side = 0; WITH_COLOUR && result == ESP_OK && side < 2 && panel->selects[0] >= 0; side++) {
        gpio_set_level(panel->selects[side], 1);
        gpio_config_t select_pin = {.pin_bit_mask = 1ULL << panel->selects[side], .mode = GPIO_MODE_OUTPUT};
        result = gpio_config(&select_pin);
    }
    if (result == ESP_OK) {
        /* Pulled to the idle level, so an unpowered or absent panel reads idle and the cap never runs. */
        gpio_config_t busy_pin = {.pin_bit_mask = 1ULL << panel->busy, .mode = GPIO_MODE_INPUT,
                                  .pull_down_en = !busy_active_low(panel), .pull_up_en = busy_active_low(panel)};
        result = gpio_config(&busy_pin);
    }
    return result == ESP_OK ? esp_timer_start_once(panel->late, EPD_LATE_MS * 1000LL) : result;
}

/* epd_panel_new once the controller is known to be in this image and `panel` is allocated. */
static esp_err_t epd_panel_open(epd_t *panel, esp_lcd_panel_io_handle_t io, const epd_panel_config_t *config, bool family_1677,
                                 esp_lcd_panel_handle_t *out)
{
    take_config(panel, io, config, family_1677);
    bool memory_ready = frame_memory(panel, config);
    epd_check_clear(&panel->check, busy_active_low(panel));
#if CONFIG_BOARD_IO_DRIVER_IT8951
    panel->check.timing_controller = panel->it;
#endif
    memcpy(panel->check.power, s_power_text, sizeof(panel->check.power));
    esp_err_t result = memory_ready ? start(panel) : ESP_ERR_NO_MEM;
    if (result != ESP_OK) {
        if (WITH_COLOUR) {
            panel->selects[0] = -1;   /* the io is the caller's again on failure */
        }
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
    if (is_it8951(e)) {
        it8951_of(e)->partials = -1;
    }
}

void epd_panel_on_done(esp_lcd_panel_handle_t p, epd_done_cb_t cb, void *ctx)
{
    epd_t *e = __containerof(p, epd_t, base);
    e->done_ctx = ctx;
    e->done = cb;
}
