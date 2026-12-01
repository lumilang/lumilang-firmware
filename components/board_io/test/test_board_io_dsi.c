/* @req HW-93. @req HW-95. board_io_dsi.c's copy hook against a lossy, late and refusing PPA; built by test_board_io.py (check_dsi_copy). */
#include "fake_dsi_idf.h"
#include "board_io_display.h"
#include "board_io_orient.h"

#include <stdarg.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

enum { GLASS_WIDTH = 160, GLASS_HEIGHT = 200, RECTANGLES_MAX = 8, PENDING_MAX = 32, STRIPS = 10 };
enum { SENTINEL = 0xffff, FLUSH_LIMIT_US = 3000000, LATE_END_US = 650000 };
typedef enum { PPA_ENDS, PPA_LOSES, PPA_ENDS_LATE, PPA_FAILS, PPA_REFUSES } ppa_fate_t;

static int s_failures;
int fake_in_isr;
static uint64_t s_trace = 1469598103934665603ull;   /* FNV-1a of every job submitted */
enum { BUFFER_PIXELS = GLASS_HEIGHT * GLASS_WIDTH };
static uint16_t s_glass[BUFFER_PIXELS], s_buffers[2][BUFFER_PIXELS], s_expected[BUFFER_PIXELS];
static uint16_t *s_buffer = s_buffers[0];   /* the one this flush hands to the copy */
static const char *s_scenario = "";

#define CHECK(condition, ...)                                      \
    do {                                                           \
        if (!(condition)) {                                        \
            s_failures++;                                          \
            if (s_failures <= 5) {                                 \
                printf("FAIL %s, line %d: ", s_scenario, __LINE__); \
                printf(__VA_ARGS__);                               \
                printf("\n");                                      \
            }                                                      \
        }                                                          \
    } while (0)

static void die(const char *why)
{
    printf("FAIL %s: %s\n", s_scenario, why);
    fflush(stdout);
    _exit(1);
}

/* ---- simulated time: one PPA job in flight and one timer ---- */

static int64_t s_now_us = 1000000;

static struct {
    ppa_trans_t *job;
    int64_t write_us, end_us;
    bool written, lost;
} s_flight;

struct fake_timer {
    void (*callback)(void *argument);
    bool active;
    int64_t expires_us;
};
static struct fake_timer s_timer;

static ppa_engine_t s_engine;
static ppa_fate_t s_script[8];
static int s_script_count, s_script_at;
static unsigned s_lose_percent, s_late_percent, s_fail_percent, s_random = 1;
static int s_submitted, s_lost, s_late, s_failed;

static unsigned random_below(unsigned limit)
{
    s_random ^= s_random << 13;
    s_random ^= s_random >> 17;
    s_random ^= s_random << 5;
    return s_random % limit;
}

static ppa_fate_t next_fate(void)
{
    if (s_script_at < s_script_count) {
        return s_script[s_script_at++];
    }
    unsigned roll = random_below(100);
    return roll < s_lose_percent                                    ? PPA_LOSES
           : roll < s_lose_percent + s_late_percent                 ? PPA_ENDS_LATE
           : roll < s_lose_percent + s_late_percent + s_fail_percent ? PPA_FAILS
                                                                     : PPA_ENDS;
}

static ppa_fate_t s_fate_of[PENDING_MAX];
static ppa_trans_t s_elements[2][PENDING_MAX];
static ppa_client_t s_clients[2];
static int s_client_count;

static void flight_start(ppa_trans_t *job)
{
    int client = job->client == &s_clients[1];
    ppa_fate_t fate = s_fate_of[job - s_elements[client]];
    int64_t duration_us = 100 + job->config.in.block_w * job->config.in.block_h / 100;
    s_flight.job = job;
    s_flight.write_us = s_now_us + duration_us;
    s_flight.end_us = fate == PPA_ENDS_LATE ? s_now_us + LATE_END_US : s_flight.write_us;
    s_flight.lost = fate == PPA_LOSES;
    s_flight.written = s_flight.lost;   /* a lost job writes nothing here: the worst a board showed is a missing last row group */
}

/* The PPA's own work: the block scaled (nearest), turned counter-clockwise, written at the output offset. */
static void flight_write(void)
{
    const ppa_srm_oper_config_t *job = &s_flight.job->config;
    int width = (int) (job->in.block_w * job->scale_x + 0.001f), height = (int) (job->in.block_h * job->scale_y + 0.001f);
    int turns = (int) job->rotation_angle;
    int out_width = turns % 2 ? height : width, out_height = turns % 2 ? width : height;
    if (job->out.block_offset_x + out_width > job->out.pic_w || job->out.block_offset_y + out_height > job->out.pic_h) {
        die("a PPA job writes outside the framebuffer");
    }
    uint16_t *out = job->out.buffer;
    const uint16_t *in = job->in.buffer;
    for (int out_y = 0; out_y < out_height; out_y++) {
        for (int out_x = 0; out_x < out_width; out_x++) {
            int x = turns == 0 ? out_x : turns == 1 ? width - 1 - out_y : turns == 2 ? width - 1 - out_x : out_y;
            int y = turns == 0 ? out_y : turns == 1 ? out_x : turns == 2 ? height - 1 - out_y : height - 1 - out_x;
            int in_x = (int) job->in.block_offset_x + (int) (x / job->scale_x), in_y = (int) job->in.block_offset_y + (int) (y / job->scale_y);
            out[(job->out.block_offset_y + out_y) * job->out.pic_w + job->out.block_offset_x + out_x] = in[(size_t) in_y * job->in.pic_w + in_x];
        }
    }
    s_flight.written = true;
}

/* ppa_transaction_done_cb(): off the queue, the next started, the element freed, then the client's callback. */
static void flight_end(void)
{
    ppa_trans_t *job = s_flight.job;
    ppa_client_t *client = job->client;
    void *user_data = job->config.user_data;
    s_flight.job = NULL;
    STAILQ_REMOVE(&s_engine.trans_stailq, job, ppa_trans_s, entry);
    job->used = false;
    client->trans_cnt--;
    if (STAILQ_FIRST(&s_engine.trans_stailq)) {
        flight_start(STAILQ_FIRST(&s_engine.trans_stailq));
    } else {
        s_engine.busy = false;
    }
    ppa_event_data_t event = {0};
    fake_in_isr = 1;
    client->done_cb(client, &event, user_data);
    fake_in_isr = 0;
}

/* Runs the earliest event due by `deadline_us`; false where none is. */
static bool next_event(int64_t deadline_us)
{
    int64_t write_us = s_flight.job && !s_flight.written ? s_flight.write_us : INT64_MAX;
    int64_t end_us = s_flight.job && !s_flight.lost ? s_flight.end_us : INT64_MAX;
    int64_t timer_us = s_timer.active ? s_timer.expires_us : INT64_MAX;
    int64_t first_us = write_us < end_us ? write_us : end_us;
    first_us = timer_us < first_us ? timer_us : first_us;
    if (first_us == INT64_MAX || first_us > deadline_us) {
        return false;
    }
    s_now_us = first_us > s_now_us ? first_us : s_now_us;
    if (first_us == write_us) {
        flight_write();
    } else if (first_us == end_us) {
        flight_end();
    } else {
        s_timer.active = false;
        s_timer.callback(NULL);
    }
    return true;
}

static void run_until(int64_t until_us)
{
    while (next_event(until_us)) {
    }
    s_now_us = until_us > s_now_us ? until_us : s_now_us;
}

/* ---- FreeRTOS and esp_timer ---- */

SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage)
{
    storage->count = 0;
    return storage;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks)
{
    int64_t deadline_us = ticks == portMAX_DELAY ? INT64_MAX - 1 : s_now_us + (int64_t) ticks * 1000;
    while (!semaphore->count) {
        if (!next_event(deadline_us)) {
            if (ticks == portMAX_DELAY) {
                die("the task waits for ever on a semaphore nothing will give: the screen hangs");
            }
            s_now_us = deadline_us;
            return pdFALSE;
        }
    }
    semaphore->count = 0;
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    semaphore->count = 1;
    return pdTRUE;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t semaphore, BaseType_t *woken)
{
    if (woken) {
        *woken = pdTRUE;
    }
    return xSemaphoreGive(semaphore);
}

void vTaskDelay(TickType_t ticks) { run_until(s_now_us + (int64_t) ticks * 1000); }   // namecheck: ok FreeRTOS's name
void esp_rom_delay_us(uint32_t microseconds) { run_until(s_now_us + microseconds); }
int64_t esp_timer_get_time(void) { return s_now_us; }

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *timer)
{
    s_timer.callback = args->callback;
    *timer = &s_timer;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t microseconds)
{
    if (timer->active) {
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = true;
    timer->expires_us = s_now_us + (int64_t) microseconds;
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    bool was_active = timer->active;
    timer->active = false;
    return was_active ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* ---- the PPA driver and the 2D-DMA ---- */

esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *client)
{
    if (s_client_count == 2 || config->max_pending_trans_num > PENDING_MAX) {
        return ESP_ERR_NO_MEM;
    }
    ppa_client_t *made = &s_clients[s_client_count++];
    *made = (ppa_client_t) {.engine = &s_engine, .max_pending = config->max_pending_trans_num};
    made->trans_elm_ptr_queue = (QueueHandle_t) made;
    *client = made;
    return ESP_OK;
}

esp_err_t ppa_unregister_client(ppa_client_handle_t client) { return client->trans_cnt ? ESP_ERR_INVALID_STATE : ESP_OK; }

esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t client, const ppa_event_callbacks_t *callbacks)
{
    client->done_cb = callbacks->on_trans_done;
    return ESP_OK;
}

esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t client, const ppa_srm_oper_config_t *config)
{
    if (client->trans_cnt >= (int) client->max_pending) {
        return ESP_FAIL;
    }
    ppa_fate_t fate = next_fate();
    if (fate == PPA_FAILS || fate == PPA_REFUSES) {
        s_failed++;
        return fate == PPA_FAILS ? ESP_FAIL : ESP_ERR_INVALID_ARG;
    }
    ppa_trans_t *elements = s_elements[client == &s_clients[1]];
    int free_at = 0;
    while (elements[free_at].used) {
        free_at++;
    }
    ppa_trans_t *job = &elements[free_at];
    *job = (ppa_trans_t) {.client = client, .config = *config, .used = true};
    job->dma_trans.owner = job;
    job->dma_trans_placeholder = &job->dma_trans;
    s_fate_of[free_at] = fate;
    s_submitted++;
    const long long job_numbers[] = {(const uint16_t *) config->in.buffer - s_buffer, config->in.pic_w, config->in.pic_h, config->in.block_w,
                                     config->in.block_h, config->in.block_offset_x, config->in.block_offset_y,
                                     (uint16_t *) config->out.buffer - s_glass, config->out.block_offset_x, config->out.block_offset_y,
                                     config->rotation_angle, (long long) (config->scale_x * 16), (long long) (config->scale_y * 16)};
    for (size_t index = 0; index < sizeof job_numbers / sizeof job_numbers[0]; index++) {
        s_trace = (s_trace ^ (uint64_t) job_numbers[index]) * 1099511628211ull;
    }
    s_lost += fate == PPA_LOSES;
    s_late += fate == PPA_ENDS_LATE;
    STAILQ_INSERT_TAIL(&s_engine.trans_stailq, job, entry);
    client->trans_cnt++;
    if (!s_engine.busy) {
        s_engine.busy = true;
        flight_start(job);
    }
    return ESP_OK;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks)
{
    (void) queue, (void) ticks;
    (*(ppa_trans_t *const *) item)->used = false;
    return pdTRUE;
}

esp_err_t dma2d_force_end(dma2d_trans_t *transaction, bool *need_yield)
{
    *need_yield = false;
    if (s_flight.job == transaction->owner) {
        s_flight.job = NULL;
    }
    return ESP_OK;
}

dma2d_dev_t fake_dma2d;

/* PPADEV lose=N masks the end interrupt of the job in flight: its pixels still land. */
void dma2d_ll_rx_enable_interrupt(dma2d_dev_t *dev, uint32_t channel, uint32_t mask, bool enable)   // namecheck: ok ESP-IDF's name
{
    (void) dev, (void) mask;
    if (!channel && !enable && s_flight.job && !s_flight.lost) {
        s_flight.lost = true;
        s_lost++;
    }
}

/* ---- the DPI panel and what the driver's open takes (never called here) ---- */

static esp_lcd_dpi_panel_event_callbacks_t s_callbacks;
static esp_lcd_panel_draw_bitmap_hook_t s_hook;

esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t panel, const esp_lcd_dpi_panel_event_callbacks_t *callbacks, void *context)
{
    (void) panel, (void) context;
    s_callbacks = *callbacks;
    return ESP_OK;
}

esp_err_t esp_lcd_dpi_panel_register_hooks(esp_lcd_panel_handle_t panel, const esp_lcd_panel_hooks_t *hooks, void *context)
{
    (void) panel, (void) context;
    s_hook = hooks->draw_bitmap_hook;
    return ESP_OK;
}

static bool hook_end(esp_lcd_panel_handle_t panel) { return s_callbacks.on_color_trans_done(panel, NULL, NULL); }

esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t count, void **first, ...) { (void) panel, (void) count, (void) first; return ESP_FAIL; }
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *channel) { (void) config, (void) channel; return ESP_FAIL; }
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t channel) { (void) channel; return ESP_OK; }
esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *config, esp_lcd_dsi_bus_handle_t *bus) { (void) config, (void) bus; return ESP_FAIL; }
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus) { (void) bus; return ESP_OK; }
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *config, esp_lcd_panel_io_handle_t *io) { (void) bus, (void) config, (void) io; return ESP_FAIL; }
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io) { (void) io; return ESP_OK; }
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_FAIL; }
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_FAIL; }
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel) { (void) panel; return ESP_OK; }
board_io_panel_kind_t board_io_panel_kind(const char *controller) { (void) controller; return BOARD_IO_PANEL_UNKNOWN; }
bool board_io_dsi_controller(board_io_panel_kind_t kind) { (void) kind; return false; }
const board_io_init_override_t *board_io_init_override(const char *board, board_io_panel_kind_t controller) { (void) board, (void) controller; return NULL; }
esp_err_t esp_cache_msync(void *address, size_t size, int flags) { (void) address, (void) size, (void) flags; return ESP_OK; }
const char *esp_err_to_name(esp_err_t error) { return error == ESP_OK ? "ESP_OK" : "an error"; }

size_t fake_strlcpy(char *to, const char *from, size_t size)   // namecheck: ok stands for libc's strlcpy
{
    snprintf(to, size, "%s", from);
    return strlen(from);
}

void fake_log(const char *level, const char *tag, const char *format, ...)
{
    if (!getenv("DSI_TEST_LOG")) {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    printf("%s (%lld) %s: ", level, (long long) (s_now_us / 1000), tag);
    vprintf(format, arguments);
    printf("\n");
    va_end(arguments);
}

/* ---- LVGL's side: one draw buffer, a flush of one or more draws, given back when the last reports ---- */

typedef struct {
    int x, y, width, height;   /* as it lands on the glass */
    int stride, offset;        /* board_io_dsi_copy_block()'s; 0: the pixels are the landed area, packed */
    size_t from;               /* where in the draw buffer its pixels start */
} rectangle_t;

static struct {
    rectangle_t rectangles[RECTANGLES_MAX];
    int count, done, degrees;
    bool strips;
} s_flush;
static uint16_t s_strip_starts[STRIPS + 1];
static uint8_t s_strip_sixteenths[STRIPS];

static void glass_check(const char *when)
{
    for (int index = 0; index < s_flush.count; index++) {
        const rectangle_t *rectangle = &s_flush.rectangles[index];
        int wrong = 0;
        for (int y = rectangle->y; y < rectangle->y + rectangle->height; y++) {
            for (int x = rectangle->x; x < rectangle->x + rectangle->width; x++) {
                size_t at = (size_t) y * GLASS_WIDTH + x;
                wrong += s_flush.strips ? s_glass[at] == SENTINEL : s_glass[at] != s_expected[at];   /* a scaled pixel's value is the filter's */
            }
        }
        CHECK(!wrong, "%d of %d pixels wrong %s (rectangle %d of %d, %dx%d at %d,%d, %d degrees)", wrong, rectangle->width * rectangle->height, when,
              index + 1, s_flush.count, rectangle->width, rectangle->height, rectangle->x, rectangle->y, s_flush.degrees);
    }
}

static void copied(void *context)
{
    (void) context;
    if (++s_flush.done == s_flush.count) {
        glass_check("when the buffer is handed back");
    }
}

static void draw(const rectangle_t *rectangle)
{
    esp_lcd_draw_bitmap_hook_data_t hook = {.dst_data = s_glass, .dst_x_size = GLASS_WIDTH, .dst_y_size = GLASS_HEIGHT,
                                            .dst_x_start = rectangle->x, .dst_y_start = rectangle->y, .dst_x_end = rectangle->x + rectangle->width,
                                            .dst_y_end = rectangle->y + rectangle->height, .src_data = s_buffer + rectangle->from,
                                            .bits_per_pixel = 16, .on_hook_end = hook_end};
    s_hook(NULL, &hook, NULL);
}

/* What panel_display.c's flush does: the draws of one LVGL area, then its wait for the last report. */
static void flush_run(void)
{
    static unsigned stamp;
    stamp++;
    s_buffer = s_buffers[stamp % 2];
    for (size_t index = 0; index < BUFFER_PIXELS; index++) {
        s_buffer[index] = (uint16_t) ((index * 7 + stamp * 131) & 0x7fff);
    }
    for (int index = 0; index < s_flush.count; index++) {
        const rectangle_t *rectangle = &s_flush.rectangles[index];
        int stride = rectangle->stride ? rectangle->stride : s_flush.degrees % 180 ? rectangle->height : rectangle->width;
        for (int y = 0; y < rectangle->height; y++) {
            size_t at = (size_t) (rectangle->y + y) * GLASS_WIDTH + rectangle->x;
            if (!s_flush.strips) {
                board_io_turn_row(s_expected + at, s_buffer + rectangle->from + rectangle->offset, stride, rectangle->width, rectangle->height, y, s_flush.degrees);
            }
            for (int x = 0; x < rectangle->width; x++) {
                s_glass[at + x] = SENTINEL;
            }
        }
    }
    s_flush.done = 0;
    board_io_dsi_copy_turn(s_flush.degrees);
    int64_t start_us = s_now_us;
    for (int index = 0; index < s_flush.count; index++) {
        if (s_flush.rectangles[index].stride) {
            board_io_dsi_copy_block(s_flush.rectangles[index].stride, s_flush.rectangles[index].offset);
        }
        draw(&s_flush.rectangles[index]);
    }
    board_io_dsi_copy_block(0, 0);
    for (size_t index = 0; index < BUFFER_PIXELS; index++) {   /* every draw is submitted: LVGL now draws into the other buffer */
        s_buffers[(stamp + 1) % 2][index] = (uint16_t) (index & 0x7fff) ^ 0x2aaa;
    }
    while (s_flush.done < s_flush.count) {
        if (!next_event(start_us + FLUSH_LIMIT_US)) {
            printf("FAIL %s: %d of %d draws reported done after %d s: the screen hangs\n", s_scenario, s_flush.done, s_flush.count,
                   FLUSH_LIMIT_US / 1000000);
            fflush(stdout);
            _exit(1);
        }
    }
    run_until(s_now_us + 2 * LATE_END_US);
    CHECK(s_flush.done == s_flush.count, "%d reports for %d draws: the buffer was handed back too often", s_flush.done, s_flush.count);
    glass_check("after everything ran");
}

static void one_area(int degrees, int width, int height, int x, int y)
{
    s_flush.degrees = degrees;
    s_flush.count = 1;
    s_flush.strips = false;
    s_flush.rectangles[0] = (rectangle_t) {.x = x, .y = y, .width = width, .height = height};
    flush_run();
}

/* HW-95's stretched flush: `count` runs of lines, stacked down the glass; at 90 and 270 the lines are the buffer's columns. */
static void stretched(int degrees, int width, const int *heights, int count)
{
    s_flush.degrees = degrees;
    s_flush.count = count;
    s_flush.strips = false;
    int total = 0;
    for (int index = 0; index < count; index++) {
        total += heights[index];
    }
    for (int index = 0, above = 0; index < count; above += heights[index++]) {
        s_flush.rectangles[index] = (rectangle_t) {.x = 0, .y = above, .width = width, .height = heights[index]};
        if (degrees % 180) {
            s_flush.rectangles[index].stride = total;
            s_flush.rectangles[index].offset = above;
        } else {
            s_flush.rectangles[index].from = (size_t) above * width;
        }
    }
    flush_run();
}

static void strips_start(void)
{
    for (int strip = 0, at = 0; strip <= STRIPS; at += strip++ % 2 ? 15 : 16) {
        s_strip_starts[strip] = (uint16_t) at;
        if (strip) {
            s_strip_sixteenths[strip - 1] = (uint8_t) (at - s_strip_starts[strip - 1]);
        }
    }
    CHECK(board_io_dsi_copy_strips(s_strip_starts, s_strip_sixteenths, STRIPS), "no strips");
}

/* HW-95's squeeze: strips `first`..`first + count - 1` of 16 logical columns, copied onto their glass columns. */
static void squeezed(int degrees, int first, int count, int rows)
{
    int from = s_strip_starts[first], to = s_strip_starts[first + count];
    s_flush.degrees = degrees;
    s_flush.count = 1;
    s_flush.strips = true;
    s_flush.rectangles[0] = (rectangle_t) {.x = degrees == 90 || degrees == 180 ? GLASS_WIDTH - to : from, .y = 8, .width = to - from, .height = rows};
    board_io_dsi_copy_source(first * 16, count * 16);
    flush_run();
    board_io_dsi_copy_source(0, 0);
}

static board_io_ppa_stats_t stats(void)
{
    board_io_ppa_stats_t now;
    board_io_dsi_ppa_stats(&now);
    return now;
}

static void script(const ppa_fate_t *fates, int count)
{
    memcpy(s_script, fates, (size_t) count * sizeof *fates);
    s_script_count = count;
    s_script_at = 0;
}

#define SCRIPT(...) script((const ppa_fate_t[]) {__VA_ARGS__}, (int) (sizeof((const ppa_fate_t[]) {__VA_ARGS__}) / sizeof(ppa_fate_t)))

/* ---- the scenarios ---- */

static void a_lost_end_is_copied_by_the_cpu(void)
{
    SCRIPT(PPA_LOSES);
    one_area(90, 100, 50, 3, 5);
    CHECK(stats().timeouts == 1, "no timeout");
    one_area(90, 100, 50, 3, 5);   /* the path is reset and the back-off runs */
    run_until(s_now_us + 2000000);
    one_area(270, 96, 48, 0, 0);
    board_io_ppa_stats_t after = stats();
    CHECK(after.recoveries == 1 && after.timeouts == 1, "recoveries %u, timeouts %u", (unsigned) after.recoveries, (unsigned) after.timeouts);
}

static void a_late_end_reports_once(void)
{
    SCRIPT(PPA_ENDS_LATE);
    one_area(90, 100, 50, 3, 5);
    run_until(s_now_us + 2000000);
    one_area(0, 100, 50, 3, 5);
    CHECK(stats().timeouts == 1, "no timeout");
}

/* A squeeze the guard sends to the CPU leaves no part counted, so a stall line cannot blame the PPA for it. */
static void a_squeeze_on_the_cpu_counts_no_part(void)
{
    strips_start();
    squeezed(90, 0, 3, 40);
    CHECK(s_submitted == 0 && board_io_dsi_parts_left() == 0, "%d jobs, %d parts left", s_submitted, board_io_dsi_parts_left());
}

/* The area is refused: no job is queued, so PPADEV lose=N waits for the next one. */
static void a_refused_area_arms_nothing(void)
{
    char said[256];
    CHECK(board_io_dsi_ppa_options("lose=1", said, sizeof said), "lose=1 refused: %s", said);
    SCRIPT(PPA_FAILS);
    one_area(90, 100, 50, 3, 5);
    CHECK(stats().timeouts == 0, "a timeout for no job");
    one_area(90, 100, 50, 3, 5);
    CHECK(stats().timeouts == 1, "lose=1 was spent on a refused area");
}

static void a_refusal_costs_the_cpu_copy(void)
{
    SCRIPT(PPA_REFUSES);
    one_area(180, 100, 50, 3, 5);
    one_area(90, 100, 50, 3, 5);
    CHECK(s_submitted == 0, "a PPA given up for an invalid argument took a job");
}

static void the_lose_hook_forces_a_timeout(void)
{
    char said[256];
    CHECK(board_io_dsi_ppa_options("lose=1", said, sizeof said), "lose=1 refused: %s", said);
    one_area(90, 100, 50, 3, 5);
    CHECK(stats().timeouts == 1, "no timeout");
}

/* @req HW-93. The shapes a Tab5 lost are one PPA job each: no cut and no CPU copy. */
static void a_lost_shape_is_one_ppa_job(void)
{
    one_area(90, 7, 190, 29, 3);
    one_area(270, 6, 176, 31, 5);
    one_area(0, 7, 190, 29, 3);
    one_area(180, 6, 176, 31, 5);
    board_io_ppa_stats_t after = stats();
    CHECK(s_submitted == 4 && after.jobs == 4 && !after.guarded && !after.timeouts, "four thin columns: %d PPA jobs, %u ended, %u guarded, %u timed out",
          s_submitted, (unsigned) after.jobs, (unsigned) after.guarded, (unsigned) after.timeouts);
}

static const int RUNS[] = {20, 1, 20, 1, 20, 1, 20, 1};   /* every 21st line lands twice, as at pxa 1048 */

static void a_stretched_flush_stays_on_the_ppa(void)
{
    stretched(0, 120, RUNS, 8);
    board_io_ppa_stats_t after = stats();
    CHECK(s_submitted == 8 && after.jobs == 8 && !after.timeouts, "8 draws: %d PPA jobs submitted, %u ended, %u timed out", s_submitted,
          (unsigned) after.jobs, (unsigned) after.timeouts);
}

static void a_stretched_flush_survives_a_lost_end(void)
{
    SCRIPT(PPA_LOSES);
    stretched(90, 120, RUNS, 6);
    run_until(s_now_us + 2000000);
    SCRIPT(PPA_ENDS, PPA_ENDS, PPA_LOSES);
    stretched(0, 120, RUNS, 6);
}

static void the_timeout_copies_the_jobs_own_source(void)
{
    SCRIPT(PPA_LOSES);
    s_flush.degrees = 270;
    s_flush.count = 1;
    s_flush.strips = false;
    s_flush.rectangles[0] = (rectangle_t) {.x = 0, .y = 15, .width = 120, .height = 20, .stride = 50, .offset = 15};   /* a middle run of a stretched flush */
    flush_run();   /* panel_display.c clears the block's stride after its draws, long before the timeout */
    CHECK(stats().timeouts == 1, "no timeout");
}

static void a_lost_strip_end_does_not_hang(void)
{
    strips_start();
    SCRIPT(PPA_LOSES);
    squeezed(0, 0, STRIPS, 40);
    CHECK(stats().timeouts == 1, "no timeout");
    run_until(s_now_us + 2000000);
    SCRIPT(PPA_ENDS, PPA_LOSES);
    squeezed(180, 2, 6, 40);
    run_until(s_now_us + 5000000);
    squeezed(0, 0, 3, 40);
}

/* Random areas, turns, stretched runs and strips while the PPA loses, delays and fails jobs. */
static void stress(bool strips)
{
    s_lose_percent = 6, s_late_percent = 3, s_fail_percent = 2;
    if (strips) {
        strips_start();
    }
    uint32_t timeouts = 0;
    for (int trial = 0; trial < 4000 && !s_failures; trial++) {
        int degrees = (int) random_below(4) * 90;
        if (strips) {
            int first = (int) random_below(STRIPS), count = 1 + (int) random_below(STRIPS - first);
            squeezed(degrees, first, count, 1 + (int) random_below(60));
        } else if (random_below(5)) {
            int width = 1 + (int) random_below(GLASS_WIDTH), height = 1 + (int) random_below(GLASS_HEIGHT);
            one_area(degrees, width, height, (int) random_below(GLASS_WIDTH - width + 1), (int) random_below(GLASS_HEIGHT - height + 1));
        } else {
            int heights[RECTANGLES_MAX], count = 2 + (int) random_below(RECTANGLES_MAX - 1);
            for (int index = 0; index < count; index++) {
                heights[index] = 1 + (int) random_below(GLASS_HEIGHT / RECTANGLES_MAX);
            }
            stretched(degrees, 1 + (int) random_below(GLASS_WIDTH), heights, count);
        }
        uint32_t now = stats().timeouts;
        run_until(s_now_us + (now != timeouts ? 200000000 : (int64_t) random_below(3000) * 1000));   /* five in ten minutes would latch */
        timeouts = now;
    }
    CHECK(!board_io_dsi_ppa_dead(), "the PPA latched off");
    CHECK(s_submitted > 800 && s_lost > 40 && s_late > 20, "the run proves little: %d jobs, %d lost, %d late", s_submitted, s_lost, s_late);
    printf("stress%s: %d PPA jobs, %d lost, %d late, %d failed, %u timeouts\n", strips ? " strips" : "", s_submitted, s_lost, s_late, s_failed,
           (unsigned) timeouts);
}

static void stress_areas(void) { stress(false); }
static void stress_strips(void) { stress(true); }

/* The jobs of a run without a fault, as a digest to compare two drivers by. */
static void without_a_loss(void)
{
    strips_start();
    for (int trial = 0; trial < 600; trial++) {
        int degrees = (int) random_below(4) * 90;
        if (trial % 4) {
            int width = 1 + (int) random_below(GLASS_WIDTH), height = 1 + (int) random_below(GLASS_HEIGHT);
            one_area(degrees, width, height, (int) random_below(GLASS_WIDTH - width + 1), (int) random_below(GLASS_HEIGHT - height + 1));
        } else {
            int first = (int) random_below(STRIPS), count = 1 + (int) random_below(STRIPS - first);
            squeezed(degrees, first, count, 1 + (int) random_below(60));
        }
    }
    printf("without a loss: %d PPA jobs, %u timeouts, digest %016llx\n", s_submitted, (unsigned) stats().timeouts, (unsigned long long) s_trace);
}

static const struct {
    const char *name;
    void (*run)(void);
} SCENARIOS[] = {
    {"a_lost_end_is_copied_by_the_cpu", a_lost_end_is_copied_by_the_cpu},
    {"a_late_end_reports_once", a_late_end_reports_once},
    {"a_refused_area_arms_nothing", a_refused_area_arms_nothing},
    {"a_squeeze_on_the_cpu_counts_no_part", a_squeeze_on_the_cpu_counts_no_part},
    {"a_refusal_costs_the_cpu_copy", a_refusal_costs_the_cpu_copy},
    {"the_lose_hook_forces_a_timeout", the_lose_hook_forces_a_timeout},
    {"a_lost_shape_is_one_ppa_job", a_lost_shape_is_one_ppa_job},
    {"a_stretched_flush_stays_on_the_ppa", a_stretched_flush_stays_on_the_ppa},
    {"a_stretched_flush_survives_a_lost_end", a_stretched_flush_survives_a_lost_end},
    {"the_timeout_copies_the_jobs_own_source", the_timeout_copies_the_jobs_own_source},
    {"a_lost_strip_end_does_not_hang", a_lost_strip_end_does_not_hang},
    {"without_a_loss", without_a_loss},
    {"stress_areas", stress_areas},
    {"stress_strips", stress_strips},
};

int main(void)
{
    int failed = 0;
    STAILQ_INIT(&s_engine.trans_stailq);
    for (size_t index = 0; index < sizeof SCENARIOS / sizeof SCENARIOS[0]; index++) {
        fflush(stdout);
        pid_t child = fork();
        if (!child) {
            s_scenario = SCENARIOS[index].name;
            const char *path = board_io_dsi_copy_start(NULL, copied, NULL, true);
            CHECK(path && !strcmp(path, "ppa"), "no PPA client");
            SCENARIOS[index].run();
            fflush(stdout);
            _exit(s_failures ? 1 : 0);
        }
        int status = 1;
        waitpid(child, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status)) {
            printf("%s: failed%s\n", SCENARIOS[index].name, WIFEXITED(status) ? "" : " (crashed)");
            failed++;
        }
    }
    return failed;
}
