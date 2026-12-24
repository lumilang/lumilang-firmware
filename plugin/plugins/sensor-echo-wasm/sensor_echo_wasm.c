/*
 * The sensor-and-echo example, hosted: the translation between plug_api_t and the module's exports, and the import
 * table, which is plug.h's outward half, `i2c`, `uart` and `reading` - each from its capability's own wasm header. Nothing here
 * reads a bus: the module does, through cap_i2c.h and cap_uart.h, under this plugin's manifest grant (CAP_GRANT_ID,
 * CMakeLists.txt). Closing the module, or its trapping, closes the handles it opened (cap_wasm_track).
 */
/* @req PLG-104 */
/* @req PLG-105 */
/* @req PLG-184 */
#include <stdint.h>
#include <stdio.h>

#include "cap_i2c_wasm.h"
#include "cap_reading_wasm.h"
#include "cap_uart_wasm.h"
#include "cap_wasm.h"
#include "esp_log.h"
#include "plug.h"

static const char *TAG = "sensor.wasm";

extern const uint8_t sensor_wasm_start[] asm("_binary_sensor_wasm_start");
extern const uint8_t sensor_wasm_end[] asm("_binary_sensor_wasm_end");

/* clock-face-wasm's interpreter stack: this module's deepest call is plug_tick through two imports, no recursion. */
#define MODULE_STACK 1024
#define MODULE_HEAP 0

static cap_wasm_app_t *s_app;
static bool s_broken, s_armed, s_want_refresh;
static char s_note[192];   /* sensor.c's s_state */

static void on_refresh(const char *state_json)
{
    snprintf(s_note, sizeof s_note, "%s", state_json ? state_json : "");
    s_want_refresh = true;
}

static const cap_wasm_host_t HOSTS[] = {
    { "plug_refresh", CAP_WASM_HOST_S, (void *) on_refresh },
    CAP_I2C_WASM_HOSTS,
    CAP_UART_WASM_HOSTS,
    CAP_READING_WASM_HOSTS,
};

static const char BROKEN_VIEW[] =
    "{\"lumilang\":1,\"id\":\"sensor_echo_stopped\",\"root\":{\"type\":\"col\",\"width\":\"fill\",\"height\":\"fill\","
    "\"justify\":\"center\",\"align\":\"center\",\"children\":[{\"type\":\"label\",\"id\":\"sensor_echo_stopped_title\","
    "\"text\":\"sensor stopped\"}]}}";

static void flush(void)
{
    if (s_want_refresh) {
        s_want_refresh = false;
        plug_refresh(s_note);
    }
}

static void drop(void)
{
    if (s_app) {
        cap_wasm_close(s_app);   /* releases the module's i2c and uart handles */
        s_app = NULL;
    }
    cap_reading_clear("temp_c");   /* a closed or trapped module measures nothing: the server gets no stale reading */
    cap_reading_clear("rh");
}

/* Registered here rather than in init(): cap_wasm_host() replaces the table, so another hosted plugin's would win. */
static bool ensure(void)
{
    if (s_broken) return false;
    if (s_app && !cap_wasm_faulted(s_app)) return true;
    if (s_app) {
        ESP_LOGE(TAG, "the module faulted");
        drop();
        s_broken = true;
        return false;
    }
    bool called = false;
    if (cap_wasm_host(HOSTS, sizeof HOSTS / sizeof HOSTS[0]) == ESP_OK)
        s_app = cap_wasm_open(sensor_wasm_start, (size_t) (sensor_wasm_end - sensor_wasm_start), MODULE_STACK,
                              MODULE_HEAP);
    int32_t result = s_app ? cap_wasm_call_int(s_app, "plug_init", &called) : -1;
    if (!s_app || !called || result != 0) {
        ESP_LOGE(TAG, "the module would not start");
        drop();
        s_broken = true;
        return false;
    }
    return true;
}

static esp_err_t init(void) { return ESP_OK; }

static const char *view(void)
{
    if (!ensure()) return BROKEN_VIEW;
    plug_doc_reader_t *reader = plug_view_read_begin();
    bool called = cap_wasm_call_bytes(s_app, "plug_view", plug_doc_sink, reader);
    const char *doc = plug_view_read(reader);
    return called && doc ? doc : BROKEN_VIEW;
}

static void event(const char *verb)
{
    if (!ensure()) return;
    cap_wasm_call_with_text(s_app, "plug_event", verb);
    flush();
}

static void tick(void)
{
    if (!s_armed) {
        s_armed = true;
        plug_every(1000);   /* an SHT3x measurement needs 15 ms; one tick starts it, the next reads it */
    }
    if (!ensure()) return;
    cap_wasm_call_void(s_app, "plug_tick");
    flush();
}

static void stop(void)
{
    if (s_app) cap_wasm_call_void(s_app, "plug_stop");
    drop();
    s_armed = false;
}

const plug_api_t sensor_echo_wasm_api = {
    .init = init,
    .view = view,
    .event = event,
    .stop = stop,
    .tick = tick,
};
