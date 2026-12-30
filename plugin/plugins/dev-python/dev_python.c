/* The dev Python session's transport (DEV-49): PY* lines from the control channel into cap_python, its events out
 * as up/py at QoS 1, and the UI task's tick that sends what is due and applies a script's lumilang.* calls. Composed only
 * into a PANEL_DEV_PYTHON=1 image. Experimental. @req DEV-49 */
#include "plug.h"
#include "cap_control.h"
#include "cap_mqtt.h"
#include "cap_python_dev.h"
#include "cap_secret.h"

#include <stdio.h>

#define TICK_MS 20u

static bool publish(const char *json, size_t length) { return cap_mqtt_publish("py", json, length, 1, false); }

/* A rendered document keeps the screen: the app in front would draw over it on its next refresh. */
static const cap_python_dev_host_t TRANSPORT = { publish, plug_leave_front };

static bool handle(const char *line) { return cap_python_dev_line(line); }

/* SECRETS: which app has a secret of which name for where; the values are cap_secret's to keep. @req SEC-67 */
static bool list_secrets(const char *line)
{
    (void) line;
    unsigned count = 0;
    cap_secret_row_t row;
    for (size_t index = 0; index < CAP_SECRET_ROWS; index++) {
        if (!cap_secret_row(index, &row)) continue;
        printf("@@SECRET {\"app\":\"%s\",\"name\":\"%s\",\"origin\":\"%s\"}\n", row.app, row.name, row.origin);
        count++;
    }
    printf("@@SECRETS_END {\"count\":%u}\n", count);
    fflush(stdout);
    return true;
}

static esp_err_t init(void)
{
    if (!cap_control_register("SECRETS", list_secrets)) return ESP_ERR_INVALID_STATE;
    static const char *const VERBS[] = {"PYRUN", "PYSRC", "PYGO", "PYIN", "PYEOF", "PYACK", "PYSTOP", "PYSTATE", "PYARM"};
    for (size_t index = 0; index < sizeof VERBS / sizeof VERBS[0]; index++)
        if (!cap_control_register(VERBS[index], handle)) return ESP_ERR_INVALID_STATE;   /* cap_control said why */
    if (!cap_python_dev_up(&TRANSPORT)) {
        printf("@@ERR dev-python: no PSRAM for the session\n");
        return ESP_ERR_NO_MEM;
    }
    plug_every(TICK_MS);
    return ESP_OK;
}

static bool s_link;

static void tick(void)
{
    bool link = cap_mqtt_connected();
    if (link != s_link) cap_python_dev_link(link);
    s_link = link;
    cap_python_dev_tick();
}

const plug_api_t dev_python_api = {
    .init = init,
    .tick = tick,
};
