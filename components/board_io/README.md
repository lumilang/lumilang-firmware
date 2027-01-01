# board_io

Drives the hardware of a board: display, touch, backlight, buttons, power and the other parts. The panel and the probe
both use it. Read `CLAUDE.md` in this directory before changing anything.

## Display drivers that do nearly the same

Nine display controllers share most of their code: send a start table, set the drawing window, send pixels, switch the
display on or off. They differ in the table and in a few habits. Each has its own driver today.

| Controller | Driver today | What differs besides the table |
|---|---|---|
| ILI9341 | espressif/esp_lcd_ili9341 | – |
| ILI9488 | atanisoft/esp_lcd_ili9488 | waits 100 ms after display on and off |
| GC9A01 | espressif/esp_lcd_gc9a01 | – |
| ST7735 | waveshare/esp_lcd_st7735 | keeps its table in RAM |
| ST7789 | part of ESP-IDF | – |
| ST7796 | espressif/esp_lcd_st7796 | – |
| AXS15231B | espressif/esp_lcd_axs15231b | no row window, an extra reset step; its on/off flag means "off" |
| SH8601 | espressif/esp_lcd_sh8601 | no swapped axes, no vertical mirror |
| CO5300 | espressif/esp_lcd_co5300 | – |

All nine have their own reset times. About 225 of the 459 boards in our lists use one of them (1 January 2027): ST7789 87,
ILI9341 46, ST7796 26, GC9A01 20, ST7735 16, CO5300 11, SH8601 8, ILI9488 6, AXS15231B 5.

### What one shared driver would save

Measured on 1 January 2027 against main at 373c2582:

| Image | Flash | Static RAM |
|---|---|---|
| ESP32-C3, 4 MB | 27.9 KB | about 1.4 KB |
| ESP32, 4 MB | 23.1 KB | 1.1 KB |
| ESP32-S3, 4 MB | 25.1 KB | about 1.4 KB |
| ESP32-P4 | 40.7 KB | 2.2 KB |

KB is 1,000 bytes. The RAM figures for C3 and S3 come from a slightly older base; most of it is the ST7735 table.

### Why it is not done

The attempt is in [pull request 179](https://github.com/lumilang/lumilang-firmware/pull/179), closed and not merged. On the host it sends the same commands as the nine drivers for every
board file, but nobody has seen it on a real display, and it changes the start of nine controllers at once. A mistake means
a black screen on many boards. The saving is not needed while the images fit.

If flash gets tight: one controller at a time, and only one that can be tried on a real board.
