/* @req DEV-70. Built only with CONFIG_BOARD_IO_COPROCESSOR_LINK (CMakeLists.txt). Each reading packet type is one source of
 * its key: a second sensor of one kind (the board's own and one on its Grove port) reports as `<key>_2`, in the order their
 * first values arrive. */
#include "coprocessor_readings.h"

#include "board_io_coprocessor.h"
#include "reading.h"

typedef struct {
    const reading_kind_t *kind;
    uint8_t type;      /* board_io_coprocessor_type_t */
    uint8_t scale;     /* 100 for a kind the list keeps in hundredths */
    int32_t low, high; /* the sensor's range; a value outside it, or not a number, is no reading */
} source_t;

/* The SCD41's CO2 reads 0 until its first measurement and the VOC index 0 while its algorithm learns: both are no value. */
static const source_t SOURCES[] = {
    {&READING_TEMPERATURE, BOARD_IO_COPROCESSOR_CO2_TEMPERATURE, 100, -40, 85},
    {&READING_HUMIDITY, BOARD_IO_COPROCESSOR_CO2_HUMIDITY, 100, 0, 100},
    {&READING_CARBON_DIOXIDE, BOARD_IO_COPROCESSOR_CO2_PPM, 1, 1, 40000},
    {&READING_TEMPERATURE, BOARD_IO_COPROCESSOR_TEMPERATURE, 100, -40, 85},
    {&READING_HUMIDITY, BOARD_IO_COPROCESSOR_HUMIDITY, 100, 0, 100},
    {&READING_VOC_INDEX, BOARD_IO_COPROCESSOR_VOC_INDEX, 1, 1, 500},
};
#define SOURCE_COUNT (sizeof SOURCES / sizeof SOURCES[0])

static reading_t *s_readings[SOURCE_COUNT];   /* claimed with the source's first value, never released */
static uint32_t s_renewed_ms[SOURCE_COUNT];

bool coprocessor_readings_take(const uint8_t *packet, size_t length, uint32_t now_ms)
{
    board_io_coprocessor_type_t type;
    float value;
    if (!board_io_coprocessor_reading(packet, length, &type, &value)) {
        return false;
    }
    for (size_t source = 0; source < SOURCE_COUNT; source++) {
        const source_t *row = &SOURCES[source];
        if (row->type != type) {
            continue;
        }
        if (!(value >= (float) row->low && value <= (float) row->high)) {   /* a NaN fails both */
            return false;
        }
        if (!s_readings[source] && !(s_readings[source] = reading_claim(row->kind))) {
            return false;
        }
        float scaled = value * (float) row->scale;
        reading_store(s_readings[source], (int32_t) (scaled + (scaled < 0 ? -0.5f : 0.5f)));
        s_renewed_ms[source] = now_ms;
        return true;
    }
    return false;
}

void coprocessor_readings_expire(uint32_t now_ms)
{
    for (size_t source = 0; source < SOURCE_COUNT; source++) {
        if (now_ms - s_renewed_ms[source] > READING_STALE_MS) {
            reading_store(s_readings[source], READING_NONE);   /* NULL, a source never heard, is ignored */
        }
    }
}

#if defined(ESP_PLATFORM) && !PANEL_SIM
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "soc/soc_caps.h"

#define LINK_PORT (SOC_UART_HP_NUM - 1)   /* plugins' ports count up from UART1 (HW-58), the console is UART0 */
#define LINK_BAUD 115200
#define EXPIRE_PERIOD_US (10 * 1000 * 1000)

/* A value renewed while it expires is never cleared after; a mutex, not a spinlock, since a source's first value allocates. */
static SemaphoreHandle_t s_lock;

static uint32_t now_ms(void)
{
    return (uint32_t) (esp_timer_get_time() / 1000);
}

static void deliver(void *context, const uint8_t *packet, size_t length)
{
    (void) context;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    coprocessor_readings_take(packet, length, now_ms());
    xSemaphoreGive(s_lock);
}

static void expire(void *argument)
{
    (void) argument;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    coprocessor_readings_expire(now_ms());
    xSemaphoreGive(s_lock);
}

void coprocessor_readings_start(const int uart_pins[2])
{
    if (uart_pins[0] < 0 || uart_pins[1] < 0 || !(s_lock = xSemaphoreCreateMutex())) {
        return;
    }
    const board_io_coprocessor_pins_t pins = {.port = LINK_PORT, .tx = uart_pins[0], .rx = uart_pins[1], .baud = LINK_BAUD};
    esp_timer_handle_t timer;
    const esp_timer_create_args_t arguments = {.callback = expire, .name = "colink"};
    if (!board_io_coprocessor_open(&pins, deliver, NULL)) {
        return;   /* board_io logged the port, pins and cause */
    }
    if (esp_timer_create(&arguments, &timer) != ESP_OK || esp_timer_start_periodic(timer, EXPIRE_PERIOD_US) != ESP_OK) {
        ESP_LOGW("colink", "no expiry timer: a value stays after its sensor stops");
    }
}
#endif
