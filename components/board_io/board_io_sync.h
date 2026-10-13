/* @req HW-64. The esp_lcd timing fields RGB and DPI share, from one board_io_sync_t. */
#pragma once

#define BOARD_IO_SYNC_FIELDS(sync)                                                                  \
    .hsync_pulse_width = (uint32_t) (sync).hsync_pulse, .hsync_back_porch = (uint32_t) (sync).hsync_back, \
    .hsync_front_porch = (uint32_t) (sync).hsync_front, .vsync_pulse_width = (uint32_t) (sync).vsync_pulse, \
    .vsync_back_porch = (uint32_t) (sync).vsync_back, .vsync_front_porch = (uint32_t) (sync).vsync_front
