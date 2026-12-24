/* @req DEV-71 @req PWR-9. The presence sensor the wake= line's presence row names, on its GPIO: an interrupt latches each
 * active edge, so a pulse that ends while the UI task is busy (an e-paper refresh) still counts, and the UI task steps it on
 * every pass. Its state is allocated when a row names one: a panel without one holds a pointer. */
#include "panel.h"

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "sdkconfig.h"

#if CONFIG_PANEL_SENSOR_PRESENCE
#include <stdlib.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "panel_gesture.h"
#include "presence.h"

static const char *TAG = "presence";

static presence_t *s_presence;
static volatile bool s_edge;

static void IRAM_ATTR on_edge(void *argument)
{
    (void) argument;
    s_edge = true;
}

static bool sensed_now(const presence_t *presence)
{
    return gpio_get_level(presence->pin) == (presence->active_level != WAKE_LEVEL_LOW);
}

void presence_sensor_open(const panel_config_t *config)
{
    presence_t found;
    if (!presence_find(config->wake, &found)) return;
    gpio_config_t input = {
        .pin_bit_mask = 1ULL << found.pin, .mode = GPIO_MODE_INPUT,
        .pull_up_en = found.pull == WAKE_PULL_UP ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,   /* none where the board has its own */
        .pull_down_en = found.pull == WAKE_PULL_DOWN ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = found.active_level == WAKE_LEVEL_LOW ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE,
    };
    esp_err_t service = gpio_install_isr_service(0);   /* another driver may have installed it already */
    presence_t *presence = malloc(sizeof *presence);
    if (!presence || !GPIO_IS_VALID_GPIO(found.pin) || gpio_config(&input) != ESP_OK || (service != ESP_OK && service != ESP_ERR_INVALID_STATE)
        || gpio_isr_handler_add(found.pin, on_edge, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "GPIO %d cannot be read as a presence sensor", found.pin);
        free(presence);
        return;
    }
    *presence = found;
    presence_start(presence, sensed_now(presence), (uint32_t) (esp_timer_get_time() / 1000));
    s_presence = presence;
    ESP_LOGI(TAG, "presence sensor on GPIO %d, active %s: reported as configured, a missing sensor reads as nobody there", found.pin,
             found.active_level == WAKE_LEVEL_LOW ? "low" : "high");
}

void presence_sensor_service(wake_t *machine, uint32_t ms)
{
    presence_t *presence = s_presence;
    if (!presence) return;
    bool edge = s_edge;
    s_edge = false;
    unsigned step = presence_step(presence, sensed_now(presence), edge, ms);
    presence_wake(machine, step, presence->action, ms);
    if (step & PRESENCE_CHANGED) panel_gesture_notify();   /* the transport publishes up/env now */
}
#endif
#endif
