/* @req HW-201. An ST7701 init bus with CS on an expander pin and SCK, SDA on GPIOs, through board_io_expander_lines:
 * the lines' changes are decoded back into 9-bit words and held to the stream board_io_st7701_send() makes on a plain
 * port. Prints the sequence as "cmd count delay bytes" lines for test_board_io.py's digest, then "same", "differs" or
 * "no port". Arguments: board cs_pin sck_pin sda_pin cs_gpio sck_gpio sda_gpio, an expander pin or a GPIO -1 when unused. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_expander_lines.h"
#include "board_io_i2c.h"
#include "board_io_st7701.h"

enum { WORDS_MAX = 1024 };

typedef struct {
    int levels[3];           /* cs, sck, sda as the controller sees them */
    int bits, word;
    int words[WORDS_MAX];
    int count;
    bool torn;               /* CS rose inside a word */
} decoder_t;

static decoder_t s_bus, s_reference;
static board_io_expander_wiring_t s_wiring;
static uint64_t s_outputs, s_reset;
static int s_stray;          /* a GPIO written that is no init line or not an output */

static void decoder_line(decoder_t *decoder, int which, int level)
{
    int was = decoder->levels[which];
    decoder->levels[which] = level;
    if (which == 0 && level && !was && decoder->bits) {
        decoder->torn = true;
        decoder->bits = decoder->word = 0;
    }
    if (which == 1 && level && !was && !decoder->levels[0]) {
        decoder->word = decoder->word << 1 | decoder->levels[2];
        if (++decoder->bits == 9 && decoder->count < WORDS_MAX) {
            decoder->words[decoder->count++] = decoder->word;
            decoder->bits = decoder->word = 0;
        }
    }
}

static void reference_pin(void *context, int which, int level)
{
    (void) context;
    decoder_line(&s_reference, which, level);
}

static void reference_wait(void *context, int ms)
{
    (void) context, (void) ms;
}

/* ---- the expander and the GPIOs the lines module drives ---- */

esp_err_t board_io_expander_open(i2c_master_bus_handle_t bus, board_io_expander_kind_t kind, uint8_t address,
                                 board_io_expander_handle_t *out)
{
    (void) bus, (void) kind, (void) address;
    *out = (board_io_expander_handle_t) &s_wiring;
    return ESP_OK;
}

void board_io_expander_close(board_io_expander_handle_t expander)
{
    (void) expander;
}

esp_err_t board_io_expander_set(board_io_expander_handle_t expander, int pin, bool level)
{
    (void) expander;
    for (int which = 0; which < 3; which++) {
        if (pin >= 0 && pin == s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS + which]) {
            decoder_line(&s_bus, which, level);
        }
    }
    return ESP_OK;
}

esp_err_t board_io_expander_release(board_io_expander_handle_t expander, int pin)
{
    return board_io_expander_set(expander, pin, true);
}

esp_err_t board_io_expander_dim(board_io_expander_handle_t expander, int pin, int level)
{
    (void) expander, (void) pin, (void) level;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    s_outputs |= config->mode == GPIO_MODE_OUTPUT ? config->pin_bit_mask : 0;
    return ESP_OK;
}

esp_err_t gpio_set_level(int pin, uint32_t level)
{
    int which = -1;
#if BOARD_IO_ST7701_MIXED_BUS
    for (int line = 0; line < 3; line++) {
        which = s_wiring.init_gpio[line] == pin && s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS + line] < 0 ? line : which;
    }
#endif
    if (which < 0 || !(s_outputs >> pin & 1)) {
        s_stray++;
        return ESP_OK;
    }
    decoder_line(&s_bus, which, (int) level);
    return ESP_OK;
}

esp_err_t gpio_set_direction(int pin, gpio_mode_t mode)
{
    (void) pin, (void) mode;
    return ESP_OK;
}

esp_err_t gpio_reset_pin(int pin)
{
    s_reset |= 1ULL << pin;
    s_outputs &= ~(1ULL << pin);
    return ESP_OK;
}

void esp_rom_delay_us(uint32_t microseconds)
{
    (void) microseconds;
}

i2c_master_bus_handle_t board_io_i2c_lease(int sda, int scl, uint8_t ignored_pulse_clocks)
{
    (void) sda, (void) scl, (void) ignored_pulse_clocks;
    return (i2c_master_bus_handle_t) &s_wiring;
}

esp_err_t board_io_i2c_release(i2c_master_bus_handle_t bus)
{
    (void) bus;
    return ESP_OK;
}

const char *esp_err_to_name(esp_err_t error)
{
    return error == ESP_OK ? "ESP_OK" : "error";
}

void vTaskDelay(TickType_t ticks)   // namecheck: ok FreeRTOS's name
{
    (void) ticks;
}

static void wiring_from(char **lines)
{
    s_wiring = (board_io_expander_wiring_t) {.address = 0x20, .bus = {39, 40}, .touch_interrupt = -1};
    snprintf(s_wiring.chip, sizeof s_wiring.chip, "PCA9535");
    for (int role = 0; role < BOARD_IO_EXPANDER_ROLE_COUNT; role++) {
        s_wiring.pins[role] = -1;
    }
    for (int line = 0; line < 3; line++) {
        s_wiring.pins[BOARD_IO_EXPANDER_INIT_CS + line] = atoi(lines[line]);
#if BOARD_IO_ST7701_MIXED_BUS
        s_wiring.init_gpio[line] = atoi(lines[3 + line]);
#endif
    }
}

static void sequence_print(const uint8_t *steps, size_t size)
{
    for (const uint8_t *at = steps; at < steps + size;) {
        board_io_step_t step;
        at = board_io_step_read(at, &step);
        printf("%02x %d %d", step.command, step.length, step.pause_ms);
        for (int byte = 0; byte < step.length; byte++) {
            printf(" %02x", step.data[byte]);
        }
        printf("\n");
    }
}

/* The words the expander and GPIO lines carried against a plain port's, then the GPIOs released by stop. */
static int verdict(const uint8_t *steps, size_t size)
{
    const st7701_port_t reference = {.pin = reference_pin, .wait_ms = reference_wait};
    int count = board_io_st7701_send(&reference, steps, size);
    bool same = s_bus.count == s_reference.count && s_bus.count > count && !s_bus.torn && !s_reference.torn && !s_stray
                && memcmp(s_bus.words, s_reference.words, sizeof s_bus.words[0] * (size_t) s_bus.count) == 0;
    uint64_t gpio_lines = s_outputs;
    board_io_expander_lines_stop();
    bool released = (s_reset & gpio_lines) == gpio_lines && !s_outputs;
    printf("%s %d words%s\n", same ? "same" : "differs", s_bus.count, released ? "" : ", GPIOs not released");
    return same && released ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc != 8) {
        fprintf(stderr, "usage: %s board cs_pin sck_pin sda_pin cs_gpio sck_gpio sda_gpio\n", argv[0]);
        return 2;
    }
    wiring_from(&argv[2]);
    s_bus.levels[0] = s_bus.levels[1] = s_bus.levels[2] = s_reference.levels[0] = 1;
    if (board_io_expander_lines_start(&s_wiring) != ESP_OK) {
        printf("not started\n");
        return 1;
    }
    size_t size = 0;
    const uint8_t *steps = board_io_st7701_sequence(argv[1], &size);
    sequence_print(steps, size);
    const st7701_port_t *port = board_io_expander_lines_init_port();
    if (!port) {
        printf("no port\n");
        return s_stray ? 1 : 0;
    }
    board_io_st7701_send_init(port, argv[1], false);
    return verdict(steps, size);
}
