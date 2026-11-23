/* @req PLG-105
 *
 * cap_uart.c, unchanged, over the loopback port in fake_cap_uart.c: grants and formats are refused as codes, a
 * write takes what the FIFO takes, a read never waits past the clamp, a full ring is counted, a port has one owner,
 * and two granted ports are open at once.
 *
 *     cc -Wall -Wextra -Werror -o test_cap_uart test_cap_uart.c ../caps/cap_uart/cap_uart.c \
 *        ../host/fakes/fake_cap_uart.c -I../caps/cap_uart/include -I../caps/cap_wasm/include -I../host/fakes -I../host/shim
 */
#include <stdio.h>
#include <string.h>

#include "cap_uart.h"
#define CAP_GRANT_ID "modem"
#include "cap_uart_wasm.h"   /* only its argument parsing runs here; test_peripherals_wasm.py drives a module */
#include "fakes.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

const cap_uart_grant_t uart_grants[] = {{"modem", 0, 115200, 256}, {"modem", 1, 9600, 512}};
const size_t uart_grant_count = 2;

static const cap_uart_format_t EIGHT_N_ONE = {115200, 8, 'N', 1};

static void opening(void)
{
    const cap_uart_grant_t *grant = cap_uart_grant_for("modem");
    ok(grant && grant->baud_max == 115200, "a compiled grant is found by plugin id, the first of its grants");
    ok(cap_uart_grant_for_port("modem", 0) == grant && cap_uart_grant_for_port("modem", 1)->baud_max == 9600 &&
           !cap_uart_grant_for_port("modem", 2) && !cap_uart_grant_for_port("other", 0),
       "a grant is found by plugin id and port");
    cap_uart_format_t fast = EIGHT_N_ONE;
    fast.baud = 230400;
    ok(cap_uart_open(grant, &fast) == CAP_UART_ERR_DENIED, "a baud over the grant is denied");
    cap_uart_format_t nine = EIGHT_N_ONE;
    nine.data_bits = 9;
    ok(cap_uart_open(grant, &nine) == CAP_UART_ERR_ARGUMENT, "nine data bits is an argument error");
    cap_uart_format_t mark = EIGHT_N_ONE;
    mark.parity = 'M';
    ok(cap_uart_open(grant, &mark) == CAP_UART_ERR_ARGUMENT, "mark parity is an argument error");
    cap_uart_grant_t huge = *grant;
    huge.rx_ring = CAP_UART_RX_RING_MAX + 1;
    ok(cap_uart_open(&huge, &EIGHT_N_ONE) == CAP_UART_ERR_DENIED, "a ring over 2048 bytes is denied");
    cap_uart_grant_t elsewhere = *grant;
    elsewhere.port = 1;
    ok(cap_uart_open(&elsewhere, &EIGHT_N_ONE) == CAP_UART_ERR_NO_PORT, "a port the board does not expose");
    ok(!fake_uart_open(), "no refusal installed a driver");
    int32_t handle = cap_uart_open(grant, &EIGHT_N_ONE);
    ok(handle > 0 && fake_uart_open() && fake_uart_baud() == 115200, "the granted format opens the port");
    ok(cap_uart_open(grant, &EIGHT_N_ONE) == CAP_UART_ERR_BUSY, "a second open of the port is BUSY");
    ok(cap_uart_owned(handle, "modem") && !cap_uart_owned(handle, "other"), "a handle is owned by its grant");
    ok(cap_uart_close(1) == CAP_UART_ERR_HANDLE && fake_uart_open(), "a guessed handle of generation 0 closes nothing");
    ok(cap_uart_close(handle) == 0 && !fake_uart_open(), "close uninstalls the driver");
    ok(cap_uart_close(handle) == CAP_UART_ERR_HANDLE, "a closed handle is refused");
    ok(fake_uart_lock_depth() == 0, "every lock of the handle table was released");
}

static void two_ports(void)
{
    fake_uart_expose(2, 128, true);
    const cap_uart_format_t slow = {9600, 8, 'N', 1};
    int32_t first = cap_uart_open(cap_uart_grant_for_port("modem", 0), &EIGHT_N_ONE);
    int32_t second = cap_uart_open(cap_uart_grant_for_port("modem", 1), &slow);
    ok(first > 0 && second > 0 && first != second && fake_uart_open_port(0) && fake_uart_open_port(1),
       "both granted ports are open at once");
    uint8_t line[8];
    ok(cap_uart_write(first, (const uint8_t *) "one", 3, 0) == 3 && cap_uart_write(second, (const uint8_t *) "two!", 4, 0) == 4,
       "each takes its own write");
    ok(cap_uart_available(first) == 3 && cap_uart_available(second) == 4, "each echo lands in its own ring");
    ok(cap_uart_read(second, line, sizeof line, 0) == 4 && !memcmp(line, "two!", 4), "the second port reads its own bytes");
    uint8_t overflow[600];
    memset(overflow, 'z', sizeof overflow);
    fake_uart_inject_port(1, overflow, sizeof overflow);
    ok(cap_uart_dropped(second) == 1 && cap_uart_dropped(first) == 0, "a loss is counted on its port only");
    ok(cap_uart_close(second) == 0 && fake_uart_open_port(0) && !fake_uart_open_port(1), "closing one leaves the other");
    ok(cap_uart_close_owner("modem") == 1 && !fake_uart_open_port(0), "the owner's last port closes");
    fake_uart_expose(1, 128, true);
}

static void wasm_arguments(void)
{
    int32_t field[5];
    ok(cap_uart_wasm_fields("115200 8 0 1", field) && field[4] == -1, "a module's open without a port takes the first grant");
    ok(cap_uart_wasm_fields("9600 8 0 1 1", field) && field[4] == 1, "a fifth number names the port");
    ok(!cap_uart_wasm_fields("9600 8 0 1 256", field) && !cap_uart_wasm_fields("9600 8 0", field) &&
           !cap_uart_wasm_fields("9600 8 3 1", field),
       "a port past 255, three numbers and parity 3 are refused");
}

static void loopback(void)
{
    int32_t handle = cap_uart_open(cap_uart_grant_for("modem"), &EIGHT_N_ONE);
    uint8_t line[CAP_UART_READ_MAX + 8];
    ok(cap_uart_read(handle, line, sizeof line, 0) == 0, "an empty ring reads 0 at once");
    ok(cap_uart_write(handle, (const uint8_t *) "ping\n", 5, 0) == 5, "a short write is taken whole");
    ok(cap_uart_available(handle) == 5, "it looped back into the ring");
    ok(cap_uart_read(handle, line, sizeof line, 500) == 5 && !memcmp(line, "ping\n", 5) &&
           fake_uart_last_timeout() == CAP_UART_TIMEOUT_MAX_MS,
       "the echo reads back; a 500 ms wait is clamped to 25");
    uint8_t block[CAP_UART_WRITE_MAX + 1];
    memset(block, 'x', sizeof block);
    ok(cap_uart_write(handle, block, sizeof block, 0) == CAP_UART_ERR_SIZE, "129 bytes is SIZE");
    fake_uart_expose(1, 16, true);
    ok(cap_uart_write(handle, block, 100, 0) == 16, "a full FIFO takes what fits and says how much");
    uint8_t overflow[300];
    memset(overflow, 'y', sizeof overflow);
    fake_uart_inject(overflow, sizeof overflow);
    ok(cap_uart_dropped(handle) == 1 && cap_uart_available(handle) == 256, "the overflow is counted, the ring full");
    ok(cap_uart_read(handle, line, sizeof line, 0) == CAP_UART_READ_MAX, "one read takes at most 256");
    ok(cap_uart_close_owner("modem") == 1 && !fake_uart_open(), "closing the owner closes its port");
    ok(!strcmp(cap_uart_error_name(CAP_UART_ERR_BUSY), "busy") && !strcmp(cap_uart_error_name(0), "ok"),
       "every code has a name");
}

int main(void)
{
    fake_uart_reset();
    opening();
    two_ports();
    wasm_arguments();
    loopback();
    printf("test_cap_uart: %d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
