/* @req DEV-70. A co-processor's reading packets into the reading list: the keys a SenseCAP Indicator D1S sends, a second
 * temperature source, values out of range or not a number, packets that are no reading, a value that stops, a full kind.
 *
 *     cc -Wall -Wextra -Werror -o test_coprocessor_readings test_coprocessor_readings.c ../main/coprocessor_readings.c \
 *        ../components/reading/reading.c ../../components/board_io/board_io_coprocessor.c -I../main \
 *        -I../components/reading/include -I../../components/board_io/include
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board_io_coprocessor.h"
#include "coprocessor_readings.h"
#include "reading_check.h"

/* A reading packet as the co-processor sends it: the type, then the float little-endian (this host's order, as the chips'). */
static bool take(uint8_t type, float value, uint32_t now_ms)
{
    uint8_t packet[5] = {type};
    memcpy(packet + 1, &value, sizeof value);
    return coprocessor_readings_take(packet, sizeof packet, now_ms);
}

static void test_stock_stream(void)
{
    ok(!strcmp(env(), ""), "nothing is reported before a packet arrives");
    ok(take(BOARD_IO_COPROCESSOR_CO2_PPM, 612.0f, 1000) && take(BOARD_IO_COPROCESSOR_VOC_INDEX, 103.4f, 1000),
       "CO2 and the VOC index are taken");
    ok(!strcmp(env(), "{\"co2_ppm\":612,\"voc_index\":103}"), "the shipped firmware's two readings, whole");
    ok(take(BOARD_IO_COPROCESSOR_TEMPERATURE, 23.456f, 1000) && take(BOARD_IO_COPROCESSOR_HUMIDITY, 41.0f, 1000),
       "the Grove sensor's temperature and humidity are taken");
    ok(!strcmp(env(), "{\"co2_ppm\":612,\"voc_index\":103,\"temp_c\":23.46,\"rh\":41.00}"), "four keys, in the order first heard");
    ok(take(BOARD_IO_COPROCESSOR_CO2_TEMPERATURE, -5.125f, 1000), "the SCD41's own temperature is taken");
    ok(strstr(env(), "\"temp_c_2\":-5.13") != NULL, "a second temperature source is temp_c_2, rounded half away from zero");
    ok(take(BOARD_IO_COPROCESSOR_CO2_PPM, 655.0f, 1000) && strstr(env(), "\"co2_ppm\":655,") != NULL,
       "a new value replaces the old one in the same slot");
}

static void test_refusals(void)
{
    const char *before = env();
    char kept[256];
    snprintf(kept, sizeof kept, "%s", before);
    ok(!take(BOARD_IO_COPROCESSOR_CO2_PPM, 0.0f, 1000), "CO2 0, before the first measurement, is no reading");
    ok(!take(BOARD_IO_COPROCESSOR_VOC_INDEX, 0.0f, 1000), "VOC index 0, while the algorithm learns, is no reading");
    ok(!take(BOARD_IO_COPROCESSOR_VOC_INDEX, 501.0f, 1000), "a VOC index over 500 is refused");
    ok(!take(BOARD_IO_COPROCESSOR_HUMIDITY, 100.5f, 1000), "humidity over 100 % is refused");
    ok(!take(BOARD_IO_COPROCESSOR_TEMPERATURE, NAN, 1000), "a temperature that is not a number is refused");
    ok(!take(BOARD_IO_COPROCESSOR_CO2_PPM, INFINITY, 1000), "an infinite CO2 is refused");
    ok(!take(BOARD_IO_COPROCESSOR_BEEP_ON, 1.0f, 1000), "a command type is no reading");
    uint8_t short_packet[3] = {BOARD_IO_COPROCESSOR_CO2_PPM, 0, 0};
    ok(!coprocessor_readings_take(short_packet, sizeof short_packet, 1000), "a packet shorter than a float is no reading");
    ok(!strcmp(env(), kept), "a refused packet leaves every reported value as it was");
}

static void test_expiry(void)
{
    coprocessor_readings_expire(1000 + READING_STALE_MS);
    ok(strstr(env(), "\"co2_ppm\":655") != NULL, "a value exactly READING_STALE_MS old stays");
    take(BOARD_IO_COPROCESSOR_VOC_INDEX, 98.0f, 30000);
    coprocessor_readings_expire(1001 + READING_STALE_MS);
    ok(!strcmp(env(), "{\"voc_index\":98}"), "the values not renewed leave up/env; the renewed one stays");
    ok(take(BOARD_IO_COPROCESSOR_CO2_TEMPERATURE, 21.0f, 70000) && strstr(env(), "\"temp_c_2\":21.00") != NULL,
       "a source that comes back keeps its name");
    take(BOARD_IO_COPROCESSOR_CO2_PPM, 700.0f, 0xFFFFFF00u);
    coprocessor_readings_expire(0x100u);
    ok(strstr(env(), "\"co2_ppm\":700") != NULL, "the age counts across the millisecond clock's wrap");
}

static void test_full_kind(void)
{
    reading_t *others[READING_SOURCES];
    int claimed = 0;
    while (claimed < READING_SOURCES && (others[claimed] = reading_claim(&READING_HUMIDITY))) claimed++;
    ok(claimed == READING_SOURCES - 1, "the Grove sensor holds one humidity source, other sensors may claim the rest");
    ok(!take(BOARD_IO_COPROCESSOR_CO2_HUMIDITY, 40.0f, 80000), "with every humidity source held a source never claimed is refused");
    ok(!strcmp(env(), "{\"co2_ppm\":700}"), "and nothing else changes");
    for (int source = 0; source < claimed; source++) reading_release(others[source]);
    ok(take(BOARD_IO_COPROCESSOR_CO2_HUMIDITY, 40.0f, 80000) && strstr(env(), "\"rh_2\":40.00") != NULL,
       "a source another sensor freed is claimed with the next value, as `rh_2`");
}

int main(void)
{
    test_stock_stream();
    test_refusals();
    test_expiry();
    test_full_kind();
    printf("%s: %d of %d checks passed\n", fails ? "FAILED" : "test_coprocessor_readings", checks - fails, checks);
    return fails != 0;
}
