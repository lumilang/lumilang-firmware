/* @req DEV-67. The readings: one per source of a kind, its `_2`, every form up/env writes, and what is left when they go.
 *
 *     cc -Wall -Wextra -Werror -o test_reading test_reading.c ../components/reading/reading.c -I../components/reading/include && ./test_reading
 */
#include "reading_check.h"

static void test_forms(void)
{
    static const struct {
        const reading_kind_t *kind;
        int32_t value;
        const char *json;
    } CASES[] = {
        {&READING_TEMPERATURE, -5, "{\"temp_c\":-0.05}"},
        {&READING_TEMPERATURE, -4000, "{\"temp_c\":-40.00}"},
        {&READING_HUMIDITY, 4120, "{\"rh\":41.20}"},
        {&READING_ILLUMINANCE, 12000000, "{\"lux\":120000.00}"},
        {&READING_LIGHT_PERCENT, 37, "{\"light_pct\":37}"},
        {&READING_PRESSURE, 101325, "{\"hpa\":1013.25}"},
        {&READING_CARBON_DIOXIDE, 812, "{\"co2_ppm\":812}"},
        {&READING_VOC_INDEX, 1, "{\"voc_index\":1}"},
        {&READING_DISTANCE, 60000, "{\"distance_cm\":60000}"},
        {&READING_PRESENCE, 1, "{\"presence\":true}"},
        {&READING_MOVED, 0, "{\"moved\":false}"},
        {&READING_ORIENTATION, READING_LANDSCAPE_FLIPPED, "{\"orientation\":\"landscape_flipped\"}"},
        {&READING_ORIENTATION, READING_FACE_DOWN, "{\"orientation\":\"face_down\"}"},
    };
    reading_t *readings[sizeof CASES / sizeof CASES[0]];
    ok(!strcmp(env(), ""), "before any claim there is nothing to publish");
    readings[0] = reading_claim(CASES[0].kind);
    ok(!strcmp(env(), ""), "a claimed reading with no value publishes nothing");
    reading_release(readings[0]);
    for (size_t index = 0; index < sizeof CASES / sizeof CASES[0]; index++) {
        readings[index] = reading_claim(CASES[index].kind);
        reading_store(readings[index], CASES[index].value);
        ok(!strcmp(env(), CASES[index].json), CASES[index].json);
        reading_release(readings[index]);
        ok(!strcmp(env(), "{}"), "the last reading gone is said once more, as an empty object");
        reading_store(readings[index], CASES[index].value);
        ok(!strcmp(env(), "{}"), "a store after the release says nothing");
    }
    reading_store(NULL, 5);
    reading_release(NULL);
}

static void test_sources(void)
{
    reading_t *readings[4];
    for (int source = 0; source < 4; source++) readings[source] = reading_claim(&READING_CARBON_DIOXIDE);
    ok(!reading_claim(&READING_CARBON_DIOXIDE), "a kind's fifth source finds none");
    reading_store(readings[0], 420);
    reading_store(readings[1], 900);
    reading_store(readings[3], 1);
    ok(!strcmp(env(), "{\"co2_ppm\":420,\"co2_ppm_2\":900,\"co2_ppm_4\":1}"), "sources by number, the second as `_2`");
    reading_release(readings[0]);
    ok(!strcmp(env(), "{\"co2_ppm_2\":900,\"co2_ppm_4\":1}"), "the others keep their names when the first detaches");
    ok(reading_claim(&READING_CARBON_DIOXIDE) == readings[0], "a freed source is the next claim's");
    ok(!strcmp(env(), "{\"co2_ppm_2\":900,\"co2_ppm_4\":1}"), "without the last holder's value");
    reading_store(readings[0], 500);
    ok(!strcmp(env(), "{\"co2_ppm\":500,\"co2_ppm_2\":900,\"co2_ppm_4\":1}"), "and goes by its name");
    for (int source = 0; source < 4; source++) reading_release(readings[source]);
}

static void test_room(void)
{
    char small[8], exact[sizeof "{\"rh\":1.00}"];
    reading_t *humidity = reading_claim(&READING_HUMIDITY);
    reading_store(humidity, 100);
    ok(!reading_env_json(small, sizeof small), "a buffer too short refuses whole");
    ok(!reading_env_json(exact, sizeof exact - 1) && reading_env_json(exact, sizeof exact) && !strcmp(exact, "{\"rh\":1.00}"),
       "the object and its terminator just fit");
    reading_t *humid = reading_claim(&READING_HUMIDITY);
    reading_store(humid, 200);
    ok(!reading_env_json(exact, sizeof exact), "a second member that does not fit refuses whole");
    reading_release(humidity);
    reading_release(humid);
}

int main(void)
{
    test_forms();
    test_sources();
    test_room();
    printf("reading: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
