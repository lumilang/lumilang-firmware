/* @req UI-127. The join's slack: one refresh band's cost over one pixel's, each the CPU's part plus the bus's. */
#include "board_io_flush_cost.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* The CPU's part, in instructions, fitted on QEMU -icount over join slacks 0..4000 (sprinklers flows,
 * turntable_house_3d): a band walks the tree from the screen, finds its top object and dispatches the draw tasks of
 * every node it crosses; a pixel more is the fills and discs drawn into it. c3 fits 154-190 k a band and 121-176 a
 * pixel, s3 77-102 k and 57-119; each pair is the 1000 px both chips draw fastest at with no bus. */
static const uint32_t BAND_INSTRUCTIONS[] = {[BOARD_IO_CPU_RISCV] = 150000, [BOARD_IO_CPU_XTENSA] = 85000};
static const uint32_t PIXEL_INSTRUCTIONS[] = {[BOARD_IO_CPU_RISCV] = 150, [BOARD_IO_CPU_XTENSA] = 85};

typedef struct {
    uint32_t flush_ns;   /* what one more flush blocks the CPU for: its commands, a copy job's setup */
    uint32_t pixel_ns;   /* one RGB565 pixel on the wire, or copied into a framebuffer */
} bus_cost_t;

/* Command costs are not measured on glass yet: esp_lcd sends CASET and RASET as polled transactions that each
 * drain the queue, about 12 us apiece with RAMWR's setup (SPI, QSPI), 10 us on i80; an rgb flush is a memcpy into
 * the PSRAM framebuffer, a DSI one a PPA job. */
static bus_cost_t bus_cost(const board_io_flush_board_t *board)
{
    switch (board->bus) {
    case BOARD_IO_FLUSH_SPI:
        return (bus_cost_t) {36000, 16000u / (BOARD_IO_SPI_PCLK_HZ / 1000000)};
#if !defined(ESP_PLATFORM) || CONFIG_BOARD_IO_DRIVER_ILI9488_SPI
    case BOARD_IO_FLUSH_SPI_18BIT:
        return (bus_cost_t) {36000, 24000u / (BOARD_IO_SPI_ILI9488_PCLK_HZ / 1000000)};
#endif
    case BOARD_IO_FLUSH_QSPI:
        return (bus_cost_t) {36000, 16000u / (4u * (BOARD_IO_QSPI_PCLK_HZ / 1000000))};
    case BOARD_IO_FLUSH_I80: {
        uint32_t lines = board->data_lines > 0 ? (uint32_t) board->data_lines : 8u;
        return (bus_cost_t) {30000, 16000u / (lines * (BOARD_IO_I80_PCLK_HZ / 1000000))};
    }
    case BOARD_IO_FLUSH_RGB:
        return (bus_cost_t) {5000, 40};
    case BOARD_IO_FLUSH_DSI:
        return (bus_cost_t) {20000, 5};
    case BOARD_IO_FLUSH_VIRTUAL:
    default:
        return (bus_cost_t) {0, 0};
    }
}

uint32_t board_io_join_slack_px(const board_io_flush_board_t *board)
{
    uint32_t mhz = board->cpu_mhz > 0 ? (uint32_t) board->cpu_mhz : 160u;
    bus_cost_t bus = bus_cost(board);
    board_io_cpu_t cpu = board->cpu == BOARD_IO_CPU_XTENSA ? BOARD_IO_CPU_XTENSA : BOARD_IO_CPU_RISCV;
    uint32_t band_ns = BAND_INSTRUCTIONS[cpu] * 1000u / mhz + bus.flush_ns;
    uint32_t cpu_pixel_ns = PIXEL_INSTRUCTIONS[cpu] * 1000u / mhz;
    /* Overlapped, a pixel costs its slower stage (the wire sends the last band while the CPU draws this one);
     * else both, one after the other. */
    uint32_t pixel_ns = board->overlapped ? (cpu_pixel_ns > bus.pixel_ns ? cpu_pixel_ns : bus.pixel_ns)
                                          : cpu_pixel_ns + bus.pixel_ns;
    return pixel_ns ? band_ns / pixel_ns : 0;
}
