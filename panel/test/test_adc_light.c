/* @req DEV-69. A light sensor on an ADC pin: the line's numbers, volts to lux and to a percent, the averaged step with a
 * switched rail and an ADC that fails some reads, and what reaches up/env.
 *
 *     cc -Wall -Wextra -Werror -o test_adc_light test_adc_light.c ../main/adc_light.c ../components/reading/reading.c \
 *        -I../components/reading/include -I../main && ./test_adc_light
 */
#include "adc_light.h"
#include "reading_check.h"

/* The Sunton boards' divider: 1 MOhm from 3.3 V, 1 MOhm and the photoresistor to ground. The FunHouse's ALS-PT19 over 10 kOhm. */
static const int DIVIDER[ADC_LIGHT_FIELDS] = {34, ADC_LIGHT_PHOTORESISTOR, 1000000, 1000000, -1, -1};
static const int SWITCHED[ADC_LIGHT_FIELDS] = {3, ADC_LIGHT_PHOTOTRANSISTOR, 10000, -1, 21, 0};

static void test_config(void)
{
    adc_light_config_t config;
    ok(adc_light_config(DIVIDER, &config) && config.pin == 34 && config.power == -1 && adc_light_key(&config) == &READING_LIGHT_PERCENT,
       "a photoresistor divider is a light percent with no rail");
    ok(adc_light_config(SWITCHED, &config) && config.power == 21 && config.power_level == 0 && adc_light_key(&config) == &READING_ILLUMINANCE,
       "a switched phototransistor is lux with its rail low");
    const int none[ADC_LIGHT_FIELDS] = {-1, -1, -1, -1, -1, -1};
    ok(!adc_light_config(none, &config), "an absent light= names no sensor");
    int fields[ADC_LIGHT_FIELDS];
    memcpy(fields, SWITCHED, sizeof fields);
    fields[ADC_LIGHT_LOAD_OHMS] = -1;
    ok(!adc_light_config(fields, &config), "a phototransistor without its load has no lux scale");
    memcpy(fields, DIVIDER, sizeof fields);
    fields[ADC_LIGHT_PULL_UP_OHMS] = 0;
    ok(!adc_light_config(fields, &config), "a photoresistor without its pull-up has no scale");
    fields[ADC_LIGHT_PULL_UP_OHMS] = 1000000;
    fields[ADC_LIGHT_KIND] = 3;
    ok(!adc_light_config(fields, &config), "a kind this build does not know is no sensor");
    memcpy(fields, SWITCHED, sizeof fields);
    fields[ADC_LIGHT_POWER_LEVEL] = 2;
    ok(adc_light_config(fields, &config) && config.power == -1, "a rail without a level 0 or 1 is not switched");
    fields[ADC_LIGHT_POWER] = fields[ADC_LIGHT_PIN];
    fields[ADC_LIGHT_POWER_LEVEL] = 1;
    ok(!adc_light_config(fields, &config), "a rail on the ADC pin itself is refused");
}

static void test_values(void)
{
    adc_light_config_t divider, phototransistor;
    adc_light_config(DIVIDER, &divider);
    adc_light_config(SWITCHED, &phototransistor);
    ok(adc_light_value(&phototransistor, 150) == 10000, "150 mV over 10 kOhm is 15 uA: 100.00 lx, the datasheet's typical");
    ok(adc_light_value(&phototransistor, 1500) == 100000, "1.5 V is 1000.00 lx");
    ok(adc_light_value(&phototransistor, 0) == 0, "no volts, no light");
    const int tiny_load[ADC_LIGHT_FIELDS] = {3, ADC_LIGHT_PHOTOTRANSISTOR, 1, -1, -1, -1};
    adc_light_config_t tiny;
    adc_light_config(tiny_load, &tiny);
    ok(adc_light_value(&tiny, 3300) == INT32_MAX, "a reading past the slot's range is held at its top, never wrapped");
    ok(adc_light_value(&divider, 1650) == 0, "half the rail is the fixed divider alone: the sensor is open, dark");
    ok(adc_light_value(&divider, 1700) == 0 && adc_light_value(&divider, 3300) == 0, "above it and at the rail stay dark");
    /* 32 mV: the leg to ground 9,792 Ohm, the sensor 9,889 Ohm: log(1e6 / 9889) / log(1000) = 66.8 %. */
    ok(adc_light_value(&divider, 32) == 67, "a 10 kOhm sensor, room light, reads 67 %");
    /* 100 mV, about the ESP32's lowest calibrated read: the sensor 32,258 Ohm, 49.7 %. */
    ok(adc_light_value(&divider, 100) == 50, "the lowest the ADC reads is half way");
    ok(adc_light_value(&divider, 1) == 100 && adc_light_value(&divider, 0) == 100, "a sensor at 1 kOhm or less is full light");
    int last = 101, falls = 1;
    for (uint32_t millivolts = 1; millivolts <= 1650; millivolts++) {
        int value = adc_light_value(&divider, millivolts);
        falls &= value <= last && value >= 0;
        last = value;
    }
    ok(falls, "the percent never rises as the volts rise, and stays in 0-100");
}

typedef struct {
    int reads, good_every, power_calls;
    bool powered, read_unpowered;
    uint32_t millivolts;
} fake_t;

static bool fake_read(void *context, uint32_t *millivolts)
{
    fake_t *fake = context;
    fake->read_unpowered |= !fake->powered;
    if (fake->good_every && ++fake->reads % fake->good_every) return false;
    *millivolts = fake->millivolts;
    return true;
}

static void fake_power(void *context, bool on)
{
    fake_t *fake = context;
    fake->powered = on;
    fake->power_calls++;
}

static void test_steps(void)
{
    fake_t fake = { .millivolts = 150 };
    adc_light_io_t io = { &fake, fake_read, fake_power };
    adc_light_t light = { .reading = NULL };
    adc_light_config(SWITCHED, &light.config);
    light.reading = reading_claim(adc_light_key(&light.config));
    ok(!strcmp(env(), ""), "nothing is reported before the first step reads");
    ok(adc_light_step(&light, &io) == ADC_LIGHT_SETTLE_MS && fake.powered && fake.reads == 0, "a switched sensor's first step powers it and waits");
    ok(adc_light_step(&light, &io) == ADC_LIGHT_PERIOD_MS - ADC_LIGHT_SETTLE_MS && !fake.powered && !fake.read_unpowered,
       "the next reads it powered, switches it off and waits out the period");
    ok(!strcmp(env(), "{\"lux\":100.00}"), env());
    fake.millivolts = 1500;
    fake.good_every = 3;   /* two good reads of eight: ADC2 lent to Wi-Fi */
    adc_light_step(&light, &io);
    adc_light_step(&light, &io);
    ok(!strcmp(env(), "{\"lux\":100.00}"), "with too few good reads the last value stays");
    fake.good_every = 2;   /* four good reads of eight */
    adc_light_step(&light, &io);
    adc_light_step(&light, &io);
    ok(!strcmp(env(), "{\"lux\":1000.00}"), "four good reads are a reading");
    reading_release(light.reading);

    fake_t steady = { .millivolts = 32 };
    adc_light_io_t steady_io = { &steady, fake_read, fake_power };
    adc_light_t divider = { .reading = NULL };
    adc_light_config(DIVIDER, &divider.config);
    divider.reading = reading_claim(adc_light_key(&divider.config));
    steady.powered = true;   /* an always-on sensor: never switched */
    ok(adc_light_step(&divider, &steady_io) == ADC_LIGHT_PERIOD_MS && steady.power_calls == 0 && !steady.read_unpowered,
       "an always-on sensor reads at once, every period, and its rail is never touched");
    ok(!strcmp(env(), "{\"light_pct\":67}"), env());
    reading_release(divider.reading);
}

int main(void)
{
    test_config();
    test_values();
    test_steps();
    printf("adc_light: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
