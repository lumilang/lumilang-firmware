/* @req UI-17 @req UI-90. What panel_display.c calls in panel_input.c: the touch sampler's start and the flush and refresh hooks. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_lcd_touch.h"
#include "lvgl.h"

/* The pointer read on LumiLang's clock and the sampling task, once the touch controller is open; `bus` is the I2C bus it
 * sits on, NULL on SPI. */
void panel_input_start(esp_lcd_touch_handle_t touch, i2c_master_bus_handle_t bus, bool resistive);

void panel_input_note_flush(void);   /* from the transfer ISR */
void panel_input_flush_stamp(void);   /* a whole flush is on the glass; the caller then hands LVGL its buffer */
void panel_input_flush_counts(uint32_t *sent, uint32_t *done);   /* flushes started and finished, for the stall watch */
void panel_input_flush_begin(lv_display_t *display);   /* every flush, LVGL task, before anything is queued */
void panel_input_refresh_start(lv_event_t *event);
void panel_input_refresh_ready(lv_event_t *event);
