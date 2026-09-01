#pragma once
#include "esp_err.h"

/* Start the simulator control channel (line protocol over the console UART). */
esp_err_t sim_control_init(void);

/* Called from the LVGL task between lv_timer_handler() calls. Performs any
 * work that must not race with rendering (currently the widget tree dump). */
void sim_control_service(void);
