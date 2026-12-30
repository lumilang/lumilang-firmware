/* @req UI-127. What one more refresh band and one more pixel cost on a board, and so how many pixels LumiLang's join
 * (lumilang_set_join_slack) may add to two dirty areas to draw them as one. Portable C: no ESP-IDF here, so a host test runs it. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* How a board's flushes reach its glass. VIRTUAL is the QEMU bench's panel: a copy with no bus. */
typedef enum {
    BOARD_IO_FLUSH_VIRTUAL = 0,
    BOARD_IO_FLUSH_SPI,
    BOARD_IO_FLUSH_QSPI,
    BOARD_IO_FLUSH_I80,
    BOARD_IO_FLUSH_RGB,
    BOARD_IO_FLUSH_DSI,
    BOARD_IO_FLUSH_SPI_18BIT,   /* @req HW-283: an ILI9488 over SPI, 24 bits a pixel at its own clock */
} board_io_flush_bus_t;

/* The CPU's instruction set: a band and a pixel take about half the instructions on Xtensa (s3) as on RISC-V. */
typedef enum { BOARD_IO_CPU_RISCV = 0, BOARD_IO_CPU_XTENSA } board_io_cpu_t;

typedef struct {
    board_io_flush_bus_t bus;
    int  data_lines;       /* i80: 8 or 16 */
    board_io_cpu_t cpu;
    int  cpu_mhz;
    bool overlapped;       /* two draw buffers and a flush answered by the bus: the wire runs while LVGL renders */
} board_io_flush_board_t;

/* The bus clocks board_io_screen.c opens each bus at, read here for the cost of a pixel on it, and the clocks the probe's
 * picture at the panel firmware's settings runs (HW-8). */
#define BOARD_IO_SPI_PCLK_HZ  (40 * 1000 * 1000)
#define BOARD_IO_SPI_ILI9488_PCLK_HZ (20 * 1000 * 1000)   /* @req HW-283. 4-line SPI write cycle >= 50 ns; some makers run 16-20 */
#define BOARD_IO_QSPI_PCLK_HZ (40 * 1000 * 1000)
#define BOARD_IO_I80_PCLK_HZ  (20 * 1000 * 1000)   /* ILI9488 8080 write cycle >= 40 ns (25 MHz ceiling) */
#define BOARD_IO_EPD_PCLK_HZ  (10 * 1000 * 1000)   /* SSD1683 writes to 20 MHz, UC8179 to 10, IT8951 to 24 */

/* Pixels one refresh band is worth on this board: what the join may add to save one. */
uint32_t board_io_join_slack_px(const board_io_flush_board_t *board);
