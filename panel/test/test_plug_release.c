/* @req PLG-37
 *
 * A stopped plugin, or one whose init() refused, has its I2C and UART handles, BLE scan and BLE connection closed
 * by the runtime. Real plug.c, cap_i2c.c, cap_uart.c and cap_ble.c over their fakes, and the plug_release_owner()
 * plugc generates for a set composing all three; the plugins here never close anything themselves.
 */
#include <stdio.h>

#include "cap_ble.h"
#include "cap_i2c.h"
#include "cap_uart.h"
#include "fakes.h"
#include "plug.h"

static int failures, checks;

static void check(bool held, const char *what)
{
    checks++;
    if (!held) {
        failures++;
        printf("  FAIL  %s\n", what);
    }
}

static const cap_uart_format_t EIGHT_DATA_NO_PARITY = {115200, 8, 'N', 1};
static const cap_ble_scan_request_t SCAN = {.duration_ms = 5000, .min_rssi = -100};

/* What plugc writes into plugin_set.c for these manifests' hardware.i2c and hardware.uart. */
const cap_i2c_grant_t i2c_grants[] = {
    {"sensor", 0, 1, {0x44}}, {"keeper", 0, 1, {0x44}}, {"viewer", 0, 1, {0x44}}, {"declining", 0, 1, {0x44}},
};
const size_t i2c_grant_count = sizeof i2c_grants / sizeof i2c_grants[0];
const cap_uart_grant_t uart_grants[] = {{"sensor", 0, 115200, 256}};
const size_t uart_grant_count = 1;

/* sensor: a library that opens one of each and closes none. */
static int32_t sensor_i2c, sensor_uart, sensor_scan;
static bool sensor_refuses;

static esp_err_t sensor_init(void)
{
    sensor_i2c = cap_i2c_open(cap_i2c_grant_for("sensor"));
    sensor_uart = cap_uart_open(cap_uart_grant_for("sensor"), &EIGHT_DATA_NO_PARITY);
    sensor_scan = cap_ble_scan_start(&SCAN, "sensor");
    return sensor_refuses ? ESP_FAIL : ESP_OK;
}

static int32_t keeper_i2c, viewer_i2c, declining_i2c;

static esp_err_t keeper_init(void)
{
    keeper_i2c = cap_i2c_open(cap_i2c_grant_for("keeper"));
    return ESP_OK;
}

static esp_err_t viewer_init(void)
{
    viewer_i2c = cap_i2c_open(cap_i2c_grant_for("viewer"));
    return ESP_OK;
}

static esp_err_t declining_init(void)
{
    declining_i2c = cap_i2c_open(cap_i2c_grant_for("declining"));
    return ESP_FAIL;
}

static const char *document(void) { return "{}"; }

static const plug_api_t HOME = {.view = document};
static const plug_api_t SENSOR = {.init = sensor_init};
static const plug_api_t KEEPER = {.init = keeper_init};
static const plug_api_t DECLINING = {.init = declining_init};
static const plug_api_t VIEWER = {.init = viewer_init, .view = document};

const plug_entry_t g_plug_set[] = {
    {.id = "sensor", .version = "1.0.0", .kind = PLUG_LIBRARY, .api = &SENSOR},
    {.id = "keeper", .version = "1.0.0", .kind = PLUG_LIBRARY, .api = &KEEPER},
    {.id = "declining", .version = "1.0.0", .kind = PLUG_LIBRARY, .api = &DECLINING},
    {.id = "home", .version = "1.0.0", .title = "Home", .kind = PLUG_APP, .home = true, .api = &HOME},
    {.id = "viewer", .version = "1.0.0", .title = "Viewer", .kind = PLUG_APP, .api = &VIEWER},
};
const size_t g_plug_count = sizeof g_plug_set / sizeof g_plug_set[0];
const char g_plug_set_id[] = "test";
const char g_plug_set_canon[] = "sensor,keeper,declining,home,viewer";

static const plug_entry_t *entry(const char *id) { return plug_find(id); }

static bool scan_stopped(void)
{
    cap_ble_scan_status_t status;
    return cap_ble_scan_status(&status) == 0 && status.scan == sensor_scan && status.state == CAP_BLE_STATE_ENDED &&
           status.end == CAP_BLE_END_STOPPED;
}

static bool sensor_holds_all(void)
{
    return cap_i2c_owned(sensor_i2c, "sensor") && cap_uart_owned(sensor_uart, "sensor") && sensor_scan > 0 &&
           !scan_stopped();
}

static bool sensor_holds_none(void)
{
    return !cap_i2c_owned(sensor_i2c, "sensor") && !cap_uart_owned(sensor_uart, "sensor") && !fake_uart_open() &&
           scan_stopped();
}

int main(void)
{
    fake_i2c_reset();
    fake_i2c_expose(1, NULL, 0);
    fake_uart_reset();
    fake_ble_reset();

    plug_start_all();
    check(sensor_holds_all(), "sensor opened an I2C handle, the UART and a BLE scan");
    check(plug_state(entry("declining")) == PLUG_FAILED && declining_i2c > 0 && !cap_i2c_owned(declining_i2c, "declining"),
          "a plugin whose init() refused at boot has its handle closed");

    check(plug_stop(entry("sensor")) == ESP_OK && sensor_holds_none(), "stopping closes all three");
    check(cap_i2c_owned(keeper_i2c, "keeper") && cap_i2c_owned(viewer_i2c, "viewer"),
          "another plugin's handles stay open");

    int cycles = 2 * CAP_I2C_HANDLES_MAX + 1, opened = 0;
    for (int cycle = 0; cycle < cycles; cycle++) {
        bool started = plug_start(entry("sensor")) == ESP_OK && sensor_holds_all();
        opened += started && plug_stop(entry("sensor")) == ESP_OK && sensor_holds_none();
    }
    check(opened == cycles, "every one of 2 x CAP_I2C_HANDLES_MAX + 1 stop/start cycles opens everything again");

    sensor_refuses = true;
    check(plug_start(entry("sensor")) == ESP_FAIL && sensor_i2c > 0 && sensor_holds_none(),
          "an init() that refuses on a restart has what it opened closed");
    sensor_refuses = false;

    check(plug_open("viewer") == entry("viewer") && plug_stop(entry("viewer")) == ESP_OK &&
          !cap_i2c_owned(viewer_i2c, "viewer") && plug_at_home(),
          "stopping the app on screen closes its handle too");
    check(cap_i2c_owned(keeper_i2c, "keeper"), "the library nobody stopped still holds its handle");

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
