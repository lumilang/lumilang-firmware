/*
 * Suggesting a pin the board file does not know.
 *
 * The method is elimination first, popularity second, in that order. Every
 * board file records what each pin is already doing, and the chip itself rules
 * out its flash, PSRAM, unbonded and console pins — so the honest answer to
 * "which pin is the backlight on" starts by removing everything it cannot be.
 * Only then does frequency get a say, and only over what survived.
 *
 * The evidence is thin and the probe says so: the counts come from the board
 * files in this repo, and the sample size travels with every suggestion. A
 * suggestion is a place to point a multimeter, not a fact — the board file
 * stays `unknown` until something measures it.
 */
/* @req HW-4 */
#include <string.h>

#include "board_profiles.h"
#include "probe.h"

static uint64_t used_mask(const probe_board_t *b)
{
    uint64_t m = 0;
    for (int i = 0; i < b->in_use_n; i++) {
        int p = b->in_use[i];
        if (p >= 0 && p < 64) {
            m |= 1ULL << p;
        }
    }
    return m;
}

void probe_pins_suggest(const char *role, const probe_board_t *b)
{
    uint64_t used = b ? used_mask(b) : 0;
    int eliminated_used = 0, eliminated_chip = 0, eliminated_measured = 0, offered = 0;

    probe_emitf("{\"t\":\"pins\",\"role\":\"%s\",\"board\":\"%s\","
                "\"known_pins\":%d,\"sample_boards\":%d}",
                role, b ? b->id : "-", b ? b->in_use_n : 0, PROBE_BOARD_SAMPLE);

    for (size_t i = 0; i < PROBE_PIN_FREQ_COUNT; i++) {
        const probe_pin_freq_t *f = &PROBE_PIN_FREQ[i];
        if (strcmp(f->role, role) != 0) {
            continue;
        }
        if (probe_pin_is_dangerous(f->pin)) {
            eliminated_chip++;
            continue;
        }
        if (used >> f->pin & 1ULL) {
            eliminated_used++;
            continue;
        }
        /* The board file is a claim; the pin is evidence. Anything already
         * held cannot be driven full-rail by a display bus, whatever the
         * frequency table says. */
        int mv = -1;
        const char *state = probe_pin_observe(f->pin, &mv);
        if (strcmp(state, "free") != 0) {
            eliminated_measured++;
            probe_emitf("{\"t\":\"rejected\",\"role\":\"%s\",\"pin\":%d,"
                        "\"state\":\"%s\",\"mv\":%d,\"why\":\"measured as not "
                        "free - something is already holding this pin\"}",
                        role, f->pin, state, mv);
            continue;
        }
        probe_emitf("{\"t\":\"suggest\",\"role\":\"%s\",\"pin\":%d,\"seen_on\":%d,"
                    "\"of\":%d,\"state\":\"free\",\"rank\":%d}",
                    role, f->pin, f->count, PROBE_BOARD_SAMPLE, ++offered);
    }

    if (!offered) {
        /* Nothing this role has ever been seen on survives. Fall back to what
         * is merely free - much weaker, and labelled as such. */
        int listed = 0;
        for (int p = 0; p < 49 && listed < 8; p++) {
            if (probe_pin_is_dangerous(p) || (used >> p & 1ULL)) {
                continue;
            }
            if (strcmp(probe_pin_observe(p, NULL), "free") != 0) {
                continue;
            }
            probe_emitf("{\"t\":\"suggest\",\"role\":\"%s\",\"pin\":%d,"
                        "\"basis\":\"free only - this role has never been seen "
                        "on a surviving pin\",\"rank\":%d}", role, p, ++listed);
        }
        if (!listed) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"no pin is both free and safe "
                        "on this chip\"}");
        }
    }

    probe_emitf("{\"t\":\"pins\",\"role\":\"%s\",\"eliminated_in_use\":%d,"
                "\"eliminated_by_chip\":%d,\"eliminated_measured\":%d,"
                "\"offered\":%d,\"note\":\"eliminated first, ranked second. A "
                "suggestion is where to point a probe, not a fact - the board "
                "file stays unknown until something measures it\"}",
                role, eliminated_used, eliminated_chip, eliminated_measured, offered);
}

/* ---- observing what a pin is actually doing ----------------------------- */

/*
 * A board file says what a pin is for. The pin itself says whether anything is
 * already holding it, which is a different and more trustworthy question.
 *
 * Read it twice, once against an internal pull-up and once against a
 * pull-down. A pin with nothing on it follows the internal pull both times; a
 * pin that refuses to follow is being held by something stronger, and a pin
 * that a display driver would have to swing full-rail cannot be one of those.
 *
 * Then, where the chip has an ADC on the pin, measure it. That catches the
 * case the digital test reads as an ordinary logic level but is not one: a
 * resistor divider parks the pin at mid-rail. That is exactly what GPIO17 on
 * the 3.5" board is - a battery sense divider - and it is why an I2C scan
 * there returned a confident, repeatable, entirely false ACK.
 */
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static int read_with_pull(int gpio, gpio_pull_mode_t pull)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en   = (pull == GPIO_PULLUP_ONLY)   ? GPIO_PULLUP_ENABLE   : GPIO_PULLUP_DISABLE,
        .pull_down_en = (pull == GPIO_PULLDOWN_ONLY) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
    };
    if (gpio_config(&cfg) != ESP_OK) {
        return -1;
    }
    vTaskDelay(pdMS_TO_TICKS(3));      /* let the pull win against stray C */
    return gpio_get_level(gpio);
}

/* Millivolts, or -1 if this pin has no ADC. */
static int read_mv(int gpio)
{
    adc_unit_t unit;
    adc_channel_t chan;
    if (adc_oneshot_io_to_channel(gpio, &unit, &chan) != ESP_OK) {
        return -1;
    }
    adc_oneshot_unit_handle_t h = NULL;
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = unit};
    if (adc_oneshot_new_unit(&ucfg, &h) != ESP_OK) {
        return -1;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    int raw = 0, mv = -1;
    if (adc_oneshot_config_channel(h, chan, &ccfg) == ESP_OK &&
        adc_oneshot_read(h, chan, &raw) == ESP_OK) {
        mv = raw * 3100 / 4095;        /* uncalibrated: a level, not a reading */
    }
    adc_oneshot_del_unit(h);
    return mv;
}

const char *probe_pin_observe(int gpio, int *out_mv)
{
    if (probe_pin_is_dangerous(gpio)) {
        return "reserved";
    }
    /* Reading is high-impedance and the internal pulls are ~45k, so nothing
     * here can damage a pin or whatever is on it. What it *does* do is
     * reconfigure the pin - which floats it if it was an output, and corrupts
     * any transfer in flight. So it is refused while a panel is being driven,
     * where a data line or the pixel clock would be pulled out from under it. */
    if (probe_panel_is_up()) {
        return "busy";
    }
    int pu = read_with_pull(gpio, GPIO_PULLUP_ONLY);
    int pd = read_with_pull(gpio, GPIO_PULLDOWN_ONLY);
    int mv = read_mv(gpio);
    if (out_mv) {
        *out_mv = mv;
    }
    /* Leave it as a plain input so observing costs nothing afterwards. */
    gpio_config_t off = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT};
    gpio_config(&off);

    if (pu < 0 || pd < 0) {
        return "unusable";
    }
    /* Mid-rail beats the digital result: a divider reads as a clean level but
     * is not one, and nothing that has to swing full-rail can live there. */
    if (mv >= 700 && mv <= 2400) {
        return "analog";
    }
    if (pu == 1 && pd == 0) {
        return "free";              /* followed the internal pull both ways */
    }
    if (pu == 1 && pd == 1) {
        return "held_high";         /* external pull-up, or driven high */
    }
    if (pu == 0 && pd == 0) {
        return "held_low";          /* grounded, or driven low */
    }
    return "unstable";              /* inverted - something is driving it */
}

void probe_pins_observe_all(void)
{
    int free_n = 0;
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is being driven - "
                    "observing would reconfigure its data lines mid-transfer. "
                    "Run: panel off\"}");
        return;
    }
    for (int p = 0; p < 49; p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        int mv = -1;
        const char *state = probe_pin_observe(p, &mv);
        if (mv >= 0) {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\",\"mv\":%d}",
                        p, state, mv);
        } else {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\"}", p, state);
        }
        if (!strcmp(state, "free")) {
            free_n++;
        }
    }
    probe_emitf("{\"t\":\"observe\",\"free\":%d,\"note\":\"free means the pin "
                "followed an internal pull both ways, so nothing external is "
                "holding it. analog means it sits at mid-rail - a divider, "
                "which reads as a clean logic level and is not one.\"}", free_n);
}
