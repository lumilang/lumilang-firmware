/*
 * An SHT3x over I2C and a line echoed over UART, as a WebAssembly module: the example for PLG-104 and PLG-105.
 * Everything it reaches is an import from cap_i2c_wasm.h, cap_uart_wasm.h or cap_reading_wasm.h; it never names a
 * plugin id or a bus pin, and it never waits: the measurement is started on one tick and read on the next, and the UART
 * is polled. Each reading is also published as temp_c and rh, so it reaches the server like a board's own sensor.
 * -nostdlib for wasm32, so there is no libc here.
 */
/* @req PLG-104 */
/* @req PLG-105 */
/* @req PLG-184 */
#include "sensor_doc.h"

#define IMPORT(name) __attribute__((import_module("env"), import_name(name)))

IMPORT("plug_refresh") extern void host_refresh(const char *state_json);
IMPORT("cap_wasm_text") extern int host_text(char *bytes, int room);
IMPORT("cap_i2c_open") extern int i2c_open(void);
IMPORT("cap_i2c_stage") extern int i2c_stage(const char *bytes, int length);
IMPORT("cap_i2c_transfer") extern int i2c_transfer(const char *arguments);
IMPORT("cap_i2c_scan") extern int i2c_scan(const char *arguments);
IMPORT("cap_i2c_take") extern int i2c_take(char *bytes, int room);
IMPORT("cap_i2c_close") extern int i2c_close(const char *arguments);
IMPORT("cap_uart_open") extern int uart_open(const char *arguments);
IMPORT("cap_uart_stage") extern int uart_stage(const char *bytes, int length);
IMPORT("cap_uart_send") extern int uart_send(const char *arguments);
IMPORT("cap_uart_poll") extern int uart_poll(const char *arguments);
IMPORT("cap_uart_take") extern int uart_take(char *bytes, int room);
IMPORT("cap_uart_dropped") extern int uart_dropped(const char *arguments);
IMPORT("cap_uart_close") extern int uart_close(const char *arguments);
IMPORT("cap_reading_set") extern int reading_set(const char *arguments);

#define SENSOR_ADDRESS 0x44   /* an SHT3x */

/* ------------------------------------------------------- the missing libc */

static int put_text(char *out, const char *text)
{
    int written = 0;
    while (*text) out[written++] = *text++;
    return written;
}

static int put_number(char *out, int value)
{
    char digits[12];
    int count = 0, written = 0;
    unsigned magnitude = value < 0 ? 0u - (unsigned) value : (unsigned) value;
    if (value < 0) out[written++] = '-';
    do digits[count++] = (char) ('0' + magnitude % 10u); while ((magnitude /= 10u) && count < 11);
    while (count) out[written++] = digits[--count];
    return written;
}

/* Hundredths as "23.41". */
static int put_hundredths(char *out, int hundredths)
{
    int written = 0;
    if (hundredths < 0) {
        out[written++] = '-';
        hundredths = -hundredths;
    }
    written += put_number(out + written, hundredths / 100);
    out[written++] = '.';
    out[written++] = (char) ('0' + hundredths / 10 % 10);
    out[written++] = (char) ('0' + hundredths % 10);
    return written;
}

/* "temp_c 2341" to the reading capability; the key alone clears it, and so does a value the capability refuses. */
static void publish(const char *key, int hundredths, int valid)
{
    char arguments[24];
    int written = put_text(arguments, key);
    if (valid) {
        arguments[written] = ' ';
        arguments[written + 1 + put_number(arguments + written + 1, hundredths)] = '\0';
        if (reading_set(arguments) == 1) return;
    }
    arguments[written] = '\0';
    reading_set(arguments);
}

/* A failed measurement: the server gets no stale reading. */
static void forget(void)
{
    publish("temp_c", 0, 0);
    publish("rh", 0, 0);
}

static int same(const char *left, const char *right)
{
    while (*left && *left == *right) left++, right++;
    return *left == *right;
}

/* cap_i2c.h's and cap_uart.h's codes, as the glass says them; the two share -1..-6. */
static const char *code_name(int code, int uart)
{
    static const char *const shared[] = {"argument", "no port", "denied", "full", "handle", "size"};
    if (code >= -6) return shared[-code - 1];
    if (uart) return code == -7 ? "busy" : "io";
    return code == -7 ? "nack" : code == -8 ? "timeout" : "io";
}

/* ------------------------------------------------------------ the plugin */

static int s_i2c, s_uart;           /* a handle, or the code its open answered */
static int s_measuring;             /* a measurement was started on the last tick */
static int s_present;               /* the last scan found the sensor */
static int s_lost;                  /* the UART's dropped count last shown */
static char s_temperature[16], s_rh[16], s_line[33], s_status[40];
static char s_partial[33];           /* the line still arriving; s_line is the last whole one */
static int s_partial_length;
static char s_state[192], s_drawn[192];

static void say(const char *what, int code, int uart)
{
    int written = put_text(s_status, what);
    written += put_text(s_status + written, ": ");
    s_status[written + put_text(s_status + written, code_name(code, uart))] = '\0';
}

/* Sensirion's CRC-8 over one word: polynomial 0x31, initial 0xFF. */
static int word_ok(const unsigned char *word)
{
    unsigned crc = 0xFF;
    for (int index = 0; index < 2; index++) {
        crc ^= word[index];
        for (int bit = 0; bit < 8; bit++) crc = crc & 0x80 ? ((crc << 1) ^ 0x31) & 0xFF : (crc << 1) & 0xFF;
    }
    return crc == word[2];
}

/* "<handle> 0x44 <read length> 25" */
static void transfer_arguments(char *out, int read_length)
{
    int written = put_number(out, s_i2c);
    written += put_text(out + written, " 0x44 ");
    written += put_number(out + written, read_length);
    out[written + put_text(out + written, " 25")] = '\0';
}

/* Whether the sensor answers its address: a scan probes only what the grant names. */
static int find_sensor(void)
{
    char handle[12];
    unsigned char found[8];
    handle[put_number(handle, s_i2c)] = '\0';
    int count = i2c_scan(handle);
    if (count < 0) {
        say("I2C", count, 0);
        return 0;
    }
    if (count == 0 || i2c_take((char *) found, (int) sizeof found) < 1 || found[0] != SENSOR_ADDRESS) {
        s_status[put_text(s_status, "I2C: no sensor at 0x44")] = '\0';
        return 0;
    }
    s_status[0] = '\0';
    return 1;
}

static void measure(void)
{
    char arguments[32];
    unsigned char frame[6];
    s_present = s_present || find_sensor();
    if (!s_present) {
        forget();
        return;
    }
    if (!s_measuring) {
        static const char command[2] = {0x24, 0x00};   /* single shot, high repeatability, no clock stretching */
        i2c_stage(command, 2);
        transfer_arguments(arguments, 0);
        int sent = i2c_transfer(arguments);
        s_measuring = sent == 2;
        if (sent < 0) {
            say("I2C", sent, 0);
            s_present = 0;
        }
        return;
    }
    s_measuring = 0;
    transfer_arguments(arguments, 6);
    int got = i2c_transfer(arguments);
    if (got != 6 || i2c_take((char *) frame, 6) != 6) {
        say("I2C", got < 0 ? got : -9, 0);
        forget();
        return;
    }
    if (!word_ok(frame) || !word_ok(frame + 3)) {
        s_status[put_text(s_status, "I2C: checksum")] = '\0';
        forget();
        return;
    }
    int raw_temperature = frame[0] << 8 | frame[1], raw_humidity = frame[3] << 8 | frame[4];
    int temperature = -4500 + 17500 * raw_temperature / 65535, humidity = 10000 * raw_humidity / 65535;
    int written = put_hundredths(s_temperature, temperature);
    s_temperature[written + put_text(s_temperature + written, " C")] = '\0';
    written = put_hundredths(s_rh, humidity);
    s_rh[written + put_text(s_rh + written, " %RH")] = '\0';
    s_status[0] = '\0';
    publish("temp_c", temperature, 1);
    publish("rh", humidity, 1);
}

/* What arrived since the last tick: printable bytes gather into a line, shown once its newline arrives. */
static void listen(void)
{
    char handle[12], received[64];
    handle[put_number(handle, s_uart)] = '\0';
    int polled = uart_poll(handle), lost = uart_dropped(handle);
    if (polled < 0) {
        say("UART", polled, 1);
        return;
    }
    if (lost > s_lost) {   /* cumulative since open: only a new loss is news */
        s_lost = lost;
        int written = put_text(s_status, "UART: ");
        written += put_number(s_status + written, lost);
        s_status[written + put_text(s_status + written, " overflows")] = '\0';
    }
    for (int index = 0, taken = uart_take(received, (int) sizeof received); index < taken; index++) {
        char byte = received[index];
        if (byte == '\n') {
            s_line[put_text(s_line, s_partial)] = '\0';
            s_partial_length = 0;
        } else if (byte >= ' ' && byte <= '~' && byte != '"' && byte != '\\' &&
                   s_partial_length < (int) sizeof s_partial - 1) {
            s_partial[s_partial_length++] = byte;
        }
        s_partial[s_partial_length] = '\0';
    }
}

static void build(void)
{
    int written = put_text(s_state, "{\"temp\":\"");
    written += put_text(s_state + written, s_temperature);
    written += put_text(s_state + written, "\",\"rh\":\"");
    written += put_text(s_state + written, s_rh);
    written += put_text(s_state + written, "\",\"uart\":\"");
    written += put_text(s_state + written, s_line);
    written += put_text(s_state + written, "\",\"status\":\"");
    written += put_text(s_state + written, s_status);
    s_state[written + put_text(s_state + written, "\"}")] = '\0';
}

__attribute__((export_name("plug_init")))
int plug_init(void)
{
    s_temperature[put_text(s_temperature, "--")] = '\0';
    s_rh[put_text(s_rh, "--")] = '\0';
    s_line[0] = s_status[0] = s_drawn[0] = '\0';
    s_partial[0] = '\0';
    s_partial_length = 0;
    s_measuring = s_present = s_lost = 0;
    s_i2c = i2c_open();
    s_uart = uart_open("115200 8 0 1");
    if (s_i2c < 0) say("I2C", s_i2c, 0);
    else if (s_uart < 0) say("UART", s_uart, 1);
    return 0;
}

__attribute__((export_name("plug_view")))
unsigned long long plug_view(void)
{
    unsigned int offset = (unsigned int) (unsigned long) SENSOR_DOC;
    return ((unsigned long long) offset << 32) | (unsigned long long) (sizeof(SENSOR_DOC) - 1);
}

__attribute__((export_name("plug_event")))
void plug_event(void)
{
    char verb[16], handle[12];
    if (host_text(verb, (int) sizeof verb) <= 0 || !same(verb, "ping") || s_uart <= 0) return;
    handle[put_number(handle, s_uart)] = '\0';
    uart_stage("ping\n", 5);
    int sent = uart_send(handle);
    if (sent != 5) say("UART", sent < 0 ? sent : -6, 1);
}

__attribute__((export_name("plug_tick")))
void plug_tick(void)
{
    if (s_i2c > 0) measure();
    if (s_uart > 0) listen();
    build();
    if (!same(s_state, s_drawn)) {
        s_drawn[put_text(s_drawn, s_state)] = '\0';
        host_refresh(s_state);
    }
}

__attribute__((export_name("plug_stop")))
void plug_stop(void)
{
    char handle[12];
    if (s_i2c > 0) {
        handle[put_number(handle, s_i2c)] = '\0';
        i2c_close(handle);
    }
    if (s_uart > 0) {
        handle[put_number(handle, s_uart)] = '\0';
        uart_close(handle);
    }
    s_i2c = s_uart = 0;
    s_drawn[0] = '\0';
}
