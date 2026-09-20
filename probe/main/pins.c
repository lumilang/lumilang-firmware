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
#include "logic.h"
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
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Watch a pin against one internal pull for long enough to catch something
 * that is driving it *intermittently*.
 *
 * A single sample after a settling delay only ever finds a statically driven
 * pin. A PWM backlight, a clock, or a bus idle between transactions can be
 * caught at one instant and read as free - and a pin that toggles while we
 * hold a pull is the strongest evidence there is that something else owns it.
 * That evidence was being discarded.
 *
 * 24 ms covers roughly 24 cycles of a 1 kHz PWM and two of a 60 Hz refresh,
 * which is the slowest thing likely to be seen here. Sets *moved when the
 * level ever disagrees with itself. */
static int read_with_pull(int gpio, gpio_pull_mode_t pull, bool *moved)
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

    int first = gpio_get_level(gpio);
    for (int i = 0; i < 24; i++) {
        if (gpio_get_level(gpio) != first && moved) {
            *moved = true;
        }
        esp_rom_delay_us(1000);
    }
    return first;
}

/* The one owner of the ADC unit handles for the whole firmware.
 *
 * adc_oneshot_new_unit() refuses a unit already in use, so a second acquirer
 * anywhere reads -1 for the rest of the run; a refusal is remembered and
 * announced once, or a caller in a loop retries per reading. The handles are
 * kept rather than made and destroyed per pin: 49 allocate/free cycles inside
 * a driver is both slow and needless pressure on a call chain that has
 * already overflowed one stack. @req HW-12 */
static adc_oneshot_unit_handle_t s_adc[2];
static bool                      s_adc_refused[2];

bool probe_adc_unit(adc_unit_t unit, adc_oneshot_unit_handle_t *out)
{
    int idx = (unit == ADC_UNIT_1) ? 0 : 1;
    if (!s_adc[idx] && !s_adc_refused[idx]) {
        adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = unit};
        if (adc_oneshot_new_unit(&ucfg, &s_adc[idx]) != ESP_OK) {
            s_adc[idx] = NULL;
            s_adc_refused[idx] = true;
            probe_emitf("{\"t\":\"err\",\"msg\":\"ADC unit %d could not be "
                        "acquired, so every mv column in this run is -1. "
                        "Reported once; not retried\",\"unit\":%d}",
                        idx + 1, idx + 1);
        }
    }
    *out = s_adc[idx];
    return s_adc[idx] != NULL;
}

/* Millivolts, or -1 if this pin has no ADC. */
static int read_mv(int gpio)
{
    adc_unit_t unit;
    adc_channel_t chan;
    adc_oneshot_unit_handle_t h;
    if (adc_oneshot_io_to_channel(gpio, &unit, &chan) != ESP_OK) {
        return -1;
    }
    if (!probe_adc_unit(unit, &h)) {
        return -1;
    }
    adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12,
                                   .bitwidth = ADC_BITWIDTH_DEFAULT};
    int raw = 0, mv = -1;
    if (adc_oneshot_config_channel(h, chan, &ccfg) == ESP_OK &&
        adc_oneshot_read(h, chan, &raw) == ESP_OK) {
        mv = raw * 3100 / 4095;        /* uncalibrated: a level, not a reading */
    }
    return mv;
}

const char *probe_pin_observe(int gpio, int *out_mv)
{
    return probe_pin_observe_ex(gpio, out_mv, NULL);
}

const char *probe_pin_observe_ex(int gpio, int *out_mv,
                                 probe_pin_reading_t *out)
{
    if (out) {
        out->digital_up = out->digital_dn = -1;
        out->mv_up = out->mv_dn = -1;
        out->moved = false;
    }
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
    /* Measure under *both* pulls, not one. A single reading cannot separate a
     * 10k bus pull-up (~2700 mV against our pull-down) from a resistor divider
     * (GPIO17 on the 3.5" board measured 2683) - the numbers genuinely
     * overlap. Two readings can: a line held up by a pull-up returns to the
     * rail when we pull up too, and a divider cannot, because it is tied to
     * both rails and neither internal pull can win. */
    bool moved = false;
    int pu = read_with_pull(gpio, GPIO_PULLUP_ONLY, &moved);
    int mv_pu = read_mv(gpio);
    int pd = read_with_pull(gpio, GPIO_PULLDOWN_ONLY, &moved);
    int mv = read_mv(gpio);
    if (out_mv) {
        *out_mv = mv;
    }
    if (out) {
        out->digital_up = pu;
        out->digital_dn = pd;
        out->mv_up = mv_pu;
        out->mv_dn = mv;
        out->moved = moved;
    }
    /* Leave it as a plain input so observing costs nothing afterwards. */
    probe_release_one(gpio);

    if (pu < 0 || pd < 0) {
        return "unusable";
    }
    /* Anything that changed under a held pull is being driven by something,
     * and nothing else here can tell us that. It outranks every other
     * classification because it is the one that says "do not drive this". */
    if (moved) {
        return "active";
    }
    if (pu == 0 && pd == 0) {
        return "held_low";          /* grounded, or driven low */
    }
    /* Mid-rail beats the digital result: a divider reads as a clean level but
     * is not one, and nothing that has to swing full-rail can live there. The
     * two windows, and the rule that a reading the probe could not take is
     * never one of them, are pl_mv_says_analog's - host-tested there because
     * this verdict is what pl_measured_loaded turns into `loaded`. */
    if (pl_mv_says_analog(mv, mv_pu)) {
        return "analog";
    }
    if (pu == 1 && pd == 0) {
        return "free";              /* followed the internal pull both ways */
    }
    if (pu == 1 && pd == 1) {
        return "held_high";         /* external pull-up, or driven high */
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
        const char *care = probe_pin_caution(p);
        if (mv >= 0) {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\",\"mv\":%d%s%s%s}",
                        p, state, mv, care ? ",\"caution\":\"" : "",
                        care ? care : "", care ? "\"" : "");
        } else {
            probe_emitf("{\"t\":\"observe\",\"pin\":%d,\"state\":\"%s\"%s%s%s}",
                        p, state, care ? ",\"caution\":\"" : "",
                        care ? care : "", care ? "\"" : "");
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


/* ---- finding a touch bus nobody wrote down ------------------------------ */

/*
 * An I2C bus is externally pulled up - 4.7k is the usual value, and the 7"
 * board file records exactly that. Against the chip's ~45k internal pull-down
 * a 4.7k pull-up holds the pin near 2.99 V, so it never follows the pull down
 * and the voltage estimates the resistor:
 *
 *     R_ext = R_pulldown * (VDD - V) / V
 *
 * That is enough to tell a bus line from a pin merely driven high, and it
 * turns a 40-pin guessing game into a handful of candidates. It is not proof
 * - a reset line with a pull-up looks identical - so the candidates are then
 * *scanned*, and only an address that answers is reported. Narrow by
 * measurement, confirm by transaction.
 */
#define R_PULLDOWN_OHMS 45000
#define VDD_MV          3300

/* Coarse on purpose: the ADC is uncalibrated and saturates near 3100 mV, so
 * anything stronger than about 2k is indistinguishable from a driven pin. */
static int pullup_ohms(int mv)
{
    if (mv <= 0 || mv >= VDD_MV) {
        return 0;                       /* unknown / saturated */
    }
    return (int) ((int64_t) R_PULLDOWN_OHMS * (VDD_MV - mv) / mv);
}

typedef struct { int sda, scl; uint8_t addr; } i2c_hit_t;

/* One raw read. No register pointer is set, because the controllers differ on
 * how that is addressed and every one of them returns *something* that moves
 * when a finger lands - which is all this needs. */
static bool i2c_peek(int sda, int scl, uint8_t addr, uint8_t *buf, size_t n)
{
    i2c_master_bus_config_t bcfg = {
        .i2c_port = -1,
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bcfg, &bus) != ESP_OK) {
        return false;
    }
    i2c_device_config_t dcfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t dev;
    bool ok = false;
    if (i2c_master_bus_add_device(bus, &dcfg, &dev) == ESP_OK) {
        ok = i2c_master_receive(dev, buf, n, 100) == ESP_OK;
        i2c_master_bus_rm_device(dev);
    }
    i2c_del_master_bus(bus);
    return ok;
}

/*
 * An ACK proves a line answered, not that a touch controller is on it - a
 * stuck line ACKs everything, which is how GPIO17 impersonated eight devices
 * at once. What a stuck line cannot do is *change* when a finger lands.
 *
 * So: read each candidate with the panel untouched, read it again while it is
 * being touched, and keep only the ones whose data moved. That is the same
 * argument as the post-render report - do not believe a thing answered,
 * check that it answered differently when the world was different.
 */
static void confirm_by_touching(const i2c_hit_t *hit, int nh)
{
    uint8_t base[6][8];
    bool alive[6] = {false};

    /* Never one option: with nothing else to pick, someone who cannot comply
     * has no way to say so and waits out the timeout. */
    static const probe_option_t HANDS_OFF[] = {
        {"ready", "Nothing is touching it"},
        {"skip",  "Skip this test"},
    };
    if (probe_ask("touch.baseline",
                  "Take your hands off the panel, then confirm",
                  PROBE_UI_BUTTONS, HANDS_OFF, 2, 60000) != 0) {
        return;
    }
    for (int i = 0; i < nh; i++) {
        alive[i] = i2c_peek(hit[i].sda, hit[i].scl, hit[i].addr, base[i], 8);
    }

    static const probe_option_t TOUCHING[] = {
        {"ready", "I am touching it now"},
        {"skip",  "Skip this test"},
    };
    if (probe_ask("touch.press",
                  "Now press and HOLD a finger on the panel, and keep it there",
                  PROBE_UI_BUTTONS, TOUCHING, 2, 60000) != 0) {
        return;
    }

    int changed[6] = {0};
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(4000);
    while (xTaskGetTickCount() < end) {
        for (int i = 0; i < nh; i++) {
            uint8_t now[8];
            if (!alive[i] || !i2c_peek(hit[i].sda, hit[i].scl, hit[i].addr, now, 8)) {
                continue;
            }
            if (memcmp(now, base[i], 8) != 0) {
                changed[i]++;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(60));
    }

    int confirmed = 0;
    for (int i = 0; i < nh; i++) {
        if (changed[i] > 0) {
            confirmed++;
            probe_emitf("{\"t\":\"touchbus\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\","
                        "\"samples_changed\":%d,\"verdict\":\"this is the touch "
                        "controller - its data moved while the panel was held\"}",
                        hit[i].sda, hit[i].scl, hit[i].addr, changed[i]);
        } else {
            probe_emitf("{\"t\":\"touchbus\",\"sda\":%d,\"scl\":%d,\"addr\":\"0x%02X\","
                        "\"samples_changed\":0,\"verdict\":\"answered but never "
                        "moved - not a touch controller, or not the one you "
                        "touched\"}", hit[i].sda, hit[i].scl, hit[i].addr);
        }
    }
    probe_emitf("{\"t\":\"done\",\"confirmed\":%d,\"of\":%d,\"note\":\"an ACK says "
                "a line answered; only changing data says a controller is "
                "there\"}", confirmed, nh);
}

void probe_find_touch_bus(void)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is up - run: panel off\"}");
        return;
    }

    int cand[16];
    size_t n = 0;

    for (int p = 0; p < 49 && n < sizeof(cand) / sizeof(cand[0]); p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        int mv = -1;
        const char *state = probe_pin_observe(p, &mv);
        if (strcmp(state, "held_high") != 0) {
            continue;
        }
        int r = pullup_ohms(mv);
        /* A bus pull-up is a few k. A 100k pull-up parks the pin low enough
         * that it reads analog instead, and is not a bus. */
        bool bus_like = (r == 0) || (r >= 1000 && r <= 20000);
        probe_emitf("{\"t\":\"pullup\",\"pin\":%d,\"mv\":%d,\"ohms\":%d,"
                    "\"bus_like\":%s}", p, mv, r, bus_like ? "true" : "false");
        if (bus_like) {
            cand[n++] = p;
        }
    }

    if (n < 2) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"fewer than two pulled-up pins - no "
                    "I2C bus is idling on this board, so any touch controller is "
                    "either unpowered or not on I2C (a resistive panel on SPI "
                    "looks like nothing at all here)\",\"candidates\":%d}", (int) n);
        return;
    }

    probe_emitf("{\"t\":\"scan\",\"note\":\"pulled-up pins found; scanning the "
                "pairs for a controller that answers\",\"candidates\":%d}", (int) n);

    /* Both orders: which line is SDA and which is SCL is not observable. */
    i2c_hit_t hit[6];
    int tried = 0, found = 0, nh = 0;
    for (size_t i = 0; i < n && tried < 60; i++) {
        for (size_t j = 0; j < n && tried < 60; j++) {
            if (i == j) {
                continue;
            }
            tried++;
            uint8_t addrs[4];
            int hits = probe_scan_i2c_pins_collect(cand[i], cand[j], addrs, 4);
            for (int k = 0; k < hits && k < 4 && nh < 6; k++) {
                hit[nh].sda = cand[i];
                hit[nh].scl = cand[j];
                hit[nh].addr = addrs[k];
                nh++;
            }
            found += hits > 0 ? hits : 0;
        }
    }
    probe_emitf("{\"t\":\"done\",\"pairs_tried\":%d,\"answered\":%d,"
                "\"note\":\"a pulled-up pair that answers nothing is most likely "
                "a reset or enable line, not a bus\"}", tried, found);

    if (nh) {
        confirm_by_touching(hit, nh);
    }
}

/* ---- what moves when you touch the panel -------------------------------- */

/*
 * A finger is an instrument. Any pin whose level changes while the panel is
 * held is wired to the touch subsystem, and therefore is not a display pin -
 * which makes this an elimination as well as an identification, and a free
 * one, since the operator is already there.
 *
 * The signal is real but narrow, and the limits matter more than the trick:
 *
 *  - A capacitive panel behind its own controller only moves its INT line, so
 *    at best this claims one pin.
 *  - If INT is not routed to the MCU, nothing moves at all. That is not a
 *    failure and must not be reported as one: this project's own 3.5" board
 *    reaches GPIO0 only through a resistor that is not populated.
 *  - A resistive panel wired straight to GPIOs is the rich case - touching it
 *    shorts two layers through 300-500 ohms of sheet resistance, which is
 *    detectable between pins with no controller involved at all. That is what
 *    MCUFRIEND's diagnose_Touchpins does, and it is the only other real pin
 *    discovery on a display board found anywhere. Not implemented here yet;
 *    it needs a drive-one-read-the-rest sweep, which is a different shape
 *    from this one.
 */
int probe_touch_moved(uint64_t *moved, int seconds)
{
    static int pins[32], base[32];
    size_t n = 0;
    *moved = 0;

    for (int p = 0; p < 49 && n < sizeof(pins) / sizeof(pins[0]); p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        const char *st = probe_pin_observe(p, NULL);
        if (strcmp(st, "held_high") != 0 && strcmp(st, "free") != 0) {
            continue;
        }
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << p,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        gpio_config(&cfg);
        pins[n] = p;
        base[n] = gpio_get_level(p);
        n++;
    }

    static const probe_option_t GO[] = {
        {"ready", "I am touching it now"},
        {"skip",  "Skip this"},
    };
    probe_emitf("{\"t\":\"note\",\"msg\":\"watching %d pins. Press and HOLD a "
                "finger anywhere on the panel, then confirm.\"}", (int) n);
    if (probe_ask("touch.hold", "Hold a finger on the panel and confirm",
                  PROBE_UI_BUTTONS, GO, 2, 60000) != 0) {
        return -1;
    }

    int count = 0;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000);
    while (xTaskGetTickCount() < end) {
        for (size_t i = 0; i < n; i++) {
            if (gpio_get_level(pins[i]) != base[i]) {
                if (!(*moved >> pins[i] & 1ULL)) {
                    probe_emitf("{\"t\":\"activity\",\"pin\":%d,\"idle\":%d,"
                                "\"note\":\"moved under a finger - wired to touch, "
                                "so not a display pin\"}", pins[i], base[i]);
                    count++;
                }
                *moved |= 1ULL << pins[i];
                base[i] = !base[i];
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return count;
}

/* ---- the pin that moves when you touch the panel ------------------------ */

/*
 * A touch INT line idles high and pulses low on contact. Nothing measurable
 * distinguishes it from any other pulled-up pin while the panel is untouched -
 * so this is a genuine fork: the probe cannot proceed without a finger.
 */
void probe_find_touch_int(int seconds)
{
    if (probe_panel_is_up()) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"a panel is up - run: panel off\"}");
        return;
    }

    static int pins[24], base[24];
    size_t n = 0;
    for (int p = 0; p < 49 && n < sizeof(pins) / sizeof(pins[0]); p++) {
        if (probe_pin_is_dangerous(p)) {
            continue;
        }
        const char *st = probe_pin_observe(p, NULL);
        if (strcmp(st, "held_high") != 0 && strcmp(st, "free") != 0) {
            continue;
        }
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << p,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        gpio_config(&cfg);
        pins[n] = p;
        base[n] = gpio_get_level(p);
        n++;
    }

    static const probe_option_t GO[] = {
        {"ready", "I am touching it now"},
        {"skip",  "Skip this test"},
    };
    probe_emitf("{\"t\":\"note\",\"msg\":\"watching %d pins. Press and HOLD a "
                "finger on the panel, then answer.\"}", (int) n);
    if (probe_ask("touch.hold", "Hold a finger on the panel and confirm",
                  PROBE_UI_BUTTONS, GO, 2, 60000) != 0) {
        return;
    }

    int moved = 0;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(seconds * 1000);
    while (xTaskGetTickCount() < end) {
        for (size_t i = 0; i < n; i++) {
            if (gpio_get_level(pins[i]) != base[i]) {
                probe_emitf("{\"t\":\"activity\",\"pin\":%d,\"idle\":%d,\"now\":%d,"
                            "\"likely\":\"touch INT - it moved while the panel was "
                            "held\"}", pins[i], base[i], !base[i]);
                base[i] = !base[i];
                moved++;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!moved) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"nothing moved. Either the INT line "
                    "is not wired to the MCU - which the 3.5\\\" board file records "
                    "as the case there - or the controller needs its I2C bus "
                    "initialised before it will assert it.\"}");
    }
}


/* ---- naming the board from what answered ------------------------------- */

/*
 * A touch bus is the most identifying thing the probe can learn without
 * driving a panel, and the reference set knows which boards use which.
 *
 * The aliases are the point. One wiring ships under many names - the CYD
 * alone answers to seven - so naming all of them is more useful, and more
 * honest, than picking whichever one sorted first. A match narrows the board
 * to a family; it does not identify a unit.
 */
void probe_match_boards(int sda, int scl)
{
    int n = 0;

    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        const probe_board_t *b = &PROBE_BOARDS[i];
        if (b->touch[0] == sda && b->touch[1] == scl) {
            probe_emitf("{\"t\":\"match\",\"source\":\"board file\",\"id\":\"%s\","
                        "\"panel\":\"%dx%d\",\"controller\":\"%s\",\"pins_known\":%s}",
                        b->id, b->width, b->height, b->controller,
                        b->sig[0] == PIN_UNKNOWN ? "false" : "true");
            n++;
        }
    }

    for (size_t i = 0; i < PROBE_REF_COUNT; i++) {
        const probe_ref_board_t *r = &PROBE_REF[i];
        if (r->sda != sda || r->scl != scl) {
            continue;
        }
        probe_emitf("{\"t\":\"match\",\"source\":\"reference\",\"id\":\"%s\","
                    "\"mcu\":\"%s\",\"touch\":\"%s\",\"also_known_as\":\"%s\"}",
                    r->id, r->mcu, r->touch, r->aliases);
        n++;
    }

    if (!n) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no board on file uses this touch bus. "
                    "That is a finding, not a failure - it means this wiring is "
                    "not in the reference set and is worth writing down.\","
                    "\"sda\":%d,\"scl\":%d}", sda, scl);
    } else {
        probe_emitf("{\"t\":\"done\",\"matched\":%d,\"of\":%d,\"note\":\"a shared "
                    "wiring names a family, not a unit - these boards are sold "
                    "under different names and are wired the same\"}",
                    n, (int) (PROBE_BOARD_COUNT + PROBE_REF_COUNT));
    }
}


/* ---- naming the board from what is wired, when nothing answered -------- */

/*
 * Matching by touch bus alone misses a resistive-touch board (e.g. the
 * 2.4" board's XPT2046, `sda: none`). Fallback: ask the chip what's on
 * each pin a board file claims. A file claiming a pin the chip reserves
 * or lacks is impossible - disqualified outright; a file whose every
 * claimed pin measures connected is only *consistent with* this board, so
 * it orders the trial first and cannot refuse or withhold a verdict
 * (HW-5 still rests only on a touch-bus match).
 *
 * @req HW-4
 */

/* Anything not following our internal pull is connected to something, which
 * is what a pin wired to a panel looks like. Kept in the same words as
 * discover.c's copy on purpose - they are the same statement about a
 * measurement, and they must not drift apart. */
static bool pin_is_loaded(const char *state)
{
    return strcmp(state, "free") != 0 && strcmp(state, "reserved") != 0
        && strcmp(state, "unusable") != 0;
}

static const probe_board_t *s_pin_matched;
static const probe_board_t *s_pin_matched_list[PROBE_BOARD_COUNT];
static int s_pin_matched_n;
/* Of those, the ones that agreed on every claimed pin - see the note in
 * probe_match_boards_by_pins() about why the list is wider than this. */
static const probe_board_t *s_pin_agreed;
static int s_pin_agreed_n;

const probe_board_t *probe_pin_matched_file(void)
{
    return s_pin_matched;
}

/* How many board files earn a trial ahead of the harvested corpus - see
 * probe_match_boards_by_pins(). Can be more than one; that is what makes it
 * different from probe_pin_matched_file() above, which only ever names one
 * and goes NULL rather than guess between two. */
int probe_pin_matched_count(void)
{
    return s_pin_matched_n;
}

/* The n-th such file, 0 <= n < probe_pin_matched_count(). */
const probe_board_t *probe_pin_matched_at(int n)
{
    return (n >= 0 && n < s_pin_matched_n) ? s_pin_matched_list[n] : NULL;
}

/* The three shapes probe_match_boards_by_pins() can end in: nobody agreed,
 * exactly one did (s_pin_matched names it, as before), or two-or-more did
 * (s_pin_matched stays NULL - not a single name to hand back, but every one
 * of them still earns a trial ahead of the corpus via
 * probe_pin_matched_count()/_at()). */
static void report_pin_match_outcome(int possible)
{
    /* Named, and going ahead of the corpus on that alone. Said as its own
     * line because the one below is about agreement and this is not: the old
     * "none agrees closely enough to be tried first, the corpus ranking
     * decides the order" was true about the test and false about what
     * happened next, and the false half cost the 2026-09-19 session. */
    int named = s_pin_matched_n - s_pin_agreed_n;
    if (named > 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d board file(s) state a map too "
                    "sparse for the agreement test below to mean anything - a "
                    "panel's inputs are high-impedance, so a few pins reading "
                    "free is what a correct map looks like too. They were named "
                    "above, and each is tried before the harvested corpus "
                    "rather than ranked inside it.\",\"named\":%d}", named, named);
    }
    if (s_pin_agreed_n == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"%d board file(s) are possible on "
                    "this chip and none of them agrees with the measured pins "
                    "closely enough to be promoted on agreement.\","
                    "\"possible\":%d}", possible, possible);
        return;
    }
    if (s_pin_agreed_n == 1) {
        s_pin_matched = s_pin_agreed;
        probe_emitf("{\"t\":\"note\",\"msg\":\"%s is the only board file this chip "
                    "could be running, and every pin it claims measures as wired to "
                    "something - including its declared backlight on GPIO %d. That "
                    "is not proof, so it does not withhold anything or refuse "
                    "anything; it means this map is worth one trial before 154 "
                    "harvested ones.\",\"id\":\"%s\"}",
                    s_pin_matched->id,
                    s_pin_matched->sig[pl_backlight_slot((pl_bus_t) s_pin_matched->bus)],
                    s_pin_matched->id);
        return;
    }
    probe_emitf("{\"t\":\"note\",\"msg\":\"%d board files this chip could be "
                "running each have every claimed pin measuring as wired to "
                "something. That is not proof for any one of them, so none is "
                "named - but each is worth a trial before 154 harvested "
                "ones.\",\"count\":%d}", s_pin_agreed_n, s_pin_agreed_n);
}

/* Does this board file earn a trial ahead of the harvested corpus, and did it
 * earn it by agreeing? Agreement is every claimed pin wired and a backlight
 * the tier check accepts; anything less is a score, and PROBING.md section 4
 * forbids scoring board files against each other. */
/* @req HW-4. The list is wider than that test, because the test cannot judge
 * every map it is handed: it is a fraction, and a panel's inputs are
 * high-impedance, so a sparse map reads mostly free however right it is.
 * Where pl_inventory_decides() says the fraction carries nothing, the file's
 * name is what it is tried on - and a trial is all membership ever buys. */
static void keep_board_file(const probe_board_t *b, int loaded, int claimed,
                            pl_bl_tier_t bl_tier)
{
    bool agreed = (loaded == claimed && bl_tier != PL_BL_NEVER);
    if (agreed) {
        s_pin_agreed = b;
        s_pin_agreed_n++;
    }
    if ((agreed || !pl_inventory_decides(claimed))
        && s_pin_matched_n < (int) (sizeof(s_pin_matched_list)
                                    / sizeof(s_pin_matched_list[0]))) {
        s_pin_matched_list[s_pin_matched_n++] = b;
    }
}

/* Every pin a board file claims, signal pins then data pins, into `pins`;
 * returns how many fitted. Lifted out of the loop below so that what is
 * measured reads apart from how the list of it was built. */
static int board_claimed_pins(const probe_board_t *b, int *pins, int max)
{
    int np = 0;
    for (int k = 0; k < 8 + b->data_width && np < max; k++) {
        int p = (k < 8) ? b->sig[k] : b->data[k - 8];
        if (p >= 0) {
            pins[np++] = p;
        }
    }
    return np;
}

void probe_match_boards_by_pins(void)
{
    s_pin_matched = NULL;
    s_pin_matched_n = 0;
    s_pin_agreed = NULL;
    s_pin_agreed_n = 0;
    int possible = 0;

    for (size_t i = 0; i < PROBE_BOARD_COUNT; i++) {
        const probe_board_t *b = &PROBE_BOARDS[i];
        if (b->sig[0] == PIN_UNKNOWN) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"%s states no pin map, so "
                        "there is nothing here to measure it against\","
                        "\"id\":\"%s\"}", b->id, b->id);
            continue;
        }

        int claimed = 0, loaded = 0, impossible = 0, first_bad = -1;
        int pins[24];
        int np = board_claimed_pins(b, pins,
                                    (int) (sizeof(pins) / sizeof(pins[0])));
        for (int k = 0; k < np; k++) {
            const char *st = probe_pin_observe(pins[k], NULL);
            claimed++;
            if (!strcmp(st, "reserved") || !strcmp(st, "unusable")) {
                impossible++;
                if (first_bad < 0) {
                    first_bad = pins[k];
                }
            } else if (pin_is_loaded(st)) {
                loaded++;
            }
        }

        int bl = b->sig[pl_backlight_slot((pl_bus_t) b->bus)];
        int bl_mv = -1;
        probe_pin_reading_t r;
        const char *bl_state = (bl >= 0) ? probe_pin_observe_ex(bl, &bl_mv, &r)
                                         : "unusable";
        pl_bl_tier_t bl_tier = (bl >= 0)
            ? pl_backlight_tier(bl_state, bl_mv, r.mv_up) : PL_BL_NEVER;

        if (impossible) {
            probe_emitf("{\"t\":\"ruled_out\",\"source\":\"pin inventory\","
                        "\"id\":\"%s\",\"by\":\"a pin this chip does not "
                        "provide\",\"pin\":%d,\"pins\":%d,\"of\":%d,\"note\":\"the "
                        "board file claims pins this silicon reserves or does "
                        "not have, so whatever is on this desk, it is not "
                        "that\"}", b->id, first_bad, impossible, claimed);
            continue;
        }

        possible++;
        probe_emitf("{\"t\":\"match\",\"source\":\"pin inventory\",\"id\":\"%s\","
                    "\"panel\":\"%dx%d\",\"controller\":\"%s\",\"bus\":\"%s\","
                    "\"pins_known\":true,\"loaded\":%d,\"of\":%d,"
                    "\"backlight\":%d,\"bl_tier\":\"%s\"}",
                    b->id, b->width, b->height, b->controller,
                    pl_bus_name((pl_bus_t) b->bus), loaded, claimed, bl,
                    pl_backlight_tier_name(bl_tier));

        keep_board_file(b, loaded, claimed, bl_tier);
    }

    report_pin_match_outcome(possible);
}


/* ---- driving, and then checking that it worked --------------------------
 *
 * @req HW-8
 *
 * Every drive in this firmware is at GPIO_DRIVE_CAP_0, about 5 mA. That is
 * why a mistake here is survivable. It is not why it is correct, and the two
 * get confused: a weak drive makes a contest cheap, it does not make it
 * unlikely, and 5 mA into something that is holding the line is 5 mA flowing
 * for as long as nobody looks. A pin measured as free can still be wired to
 * something that drives it - a measurement is one instant and a bus is not.
 *
 * So look. The pad's input path is left enabled while the pin is driven, and
 * the level is read back off the pad rather than off the output register. At
 * this drive strength the readback is a genuine test: 5 mA developed across
 * whatever is holding the line does not reach a logic high, so a pin that
 * loses a contest reads back as the *other* level. A short reads low. That is
 * the whole check, and it costs a couple of hundred microseconds.
 *
 * A pin that fails is released at once and struck off for the rest of the
 * run. Nothing retries at a higher drive strength: winning the contest is the
 * one outcome that could actually damage something, so a pin that cannot be
 * driven gently is not driven at all.
 */
/* How long a pad is given to arrive, how often it is looked at, and the point
 * past which arriving is worth reporting. */
#define DRIVE_SETTLE_US  8000
#define DRIVE_POLL_US      25
#define DRIVE_SLOW_US     500

static unsigned long long s_struck;

bool probe_pin_struck(int gpio)
{
    return gpio >= 0 && gpio < 64 && (s_struck >> gpio & 1ULL) != 0;
}

void probe_release_one(int gpio)
{
    if (gpio < 0 || probe_pin_is_dangerous(gpio)) {
        return;
    }
    /* gpio_reset_pin() first, because putting a pin back to an input does not
     * give back the reservation that making it an output took: ESP-IDF v6.1's
     * gpio_config() calls esp_gpio_reserve() for any output mode and the
     * input path has no matching revoke, so every pin this firmware drove
     * stayed reserved for the rest of the boot. gpio_reset_pin() is the
     * public API that does revoke. It also enables a pull-up and disables the
     * input path, so the plain floating input is re-applied after it rather
     * than in place of it. @req HW-8 */
    gpio_reset_pin(gpio);
    gpio_config_t in = {.pin_bit_mask = 1ULL << gpio, .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
}

/* HW-23: BUSY-gated bring-up. RockBase's own hardware test log measured a
 * 2873ms BUSY-hold during a real NM-EPD-420 refresh (github.com/RockBase-iot/
 * NM-EPD-420, README.md, the "[T1] BUSY self-check" line, fetched
 * 2026-09-18) - this cap is sized off that real figure with real margin, not
 * guessed. This is a PANEL-REFRESH wait on the panel's own clock, and must
 * never be confused with probe_ask()'s 120000ms *human-response* timeout -
 * different waits, on different clocks. Conflating them (an instant-redraw
 * assumption carried over from LCD bring-up) is the exact mistake this
 * requirement exists to correct. */
#define PROBE_BUSY_WAIT_CAP_MS 8000
#define PROBE_BUSY_POLL_MS     20

/* Polls a BUSY pin until it deasserts. Returns true if it deasserted inside
 * the cap; false if the wait was cut short - a false return is diagnostic
 * (the panel may still genuinely be mid-refresh), never silently read as
 * "the panel is broken". busy_gpio < 0 (no busy pin sourced, e.g. an LCD
 * board) is a no-op success - there is nothing to wait on. @req HW-23 */
bool probe_wait_busy_deassert(int busy_gpio, bool active_high)
{
    if (busy_gpio < 0) {
        return true;
    }
    /* Every other gpio_config() call site in this file checks this first;
     * this one did not, and a bad match handing back 19/20 as "busy" would
     * have driven native USB the same way the observation sweep once did. */
    if (probe_pin_is_dangerous(busy_gpio)) {
        return false;
    }
    gpio_config_t in = {.pin_bit_mask = 1ULL << busy_gpio,
                        .mode = GPIO_MODE_INPUT};
    if (gpio_config(&in) != ESP_OK) {
        return false;
    }
    int waited = 0;
    int busy_level = active_high ? 1 : 0;
    while (gpio_get_level(busy_gpio) == busy_level
           && waited < PROBE_BUSY_WAIT_CAP_MS) {
        vTaskDelay(pdMS_TO_TICKS(PROBE_BUSY_POLL_MS));
        waited += PROBE_BUSY_POLL_MS;
    }
    bool deasserted = gpio_get_level(busy_gpio) != busy_level;
    if (!deasserted) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"BUSY (GPIO %d) did not "
                    "deassert within %dms - the panel may still be "
                    "mid-refresh, not necessarily broken\",\"pin\":%d,"
                    "\"waited_ms\":%d}", busy_gpio, PROBE_BUSY_WAIT_CAP_MS,
                    busy_gpio, waited);
    }
    return deasserted;
}

bool probe_drive_checked(int gpio, int level)
{
    if (gpio < 0 || probe_pin_is_dangerous(gpio) || probe_pin_struck(gpio)) {
        return false;
    }
    level = level ? 1 : 0;
    gpio_set_level(gpio, level);                 /* latch before enabling */
    /* INPUT_OUTPUT rather than OUTPUT. The input path is the entire point:
     * without it gpio_get_level() reports what was written, which is never
     * the question. */
    gpio_config_t out = {.pin_bit_mask = 1ULL << gpio,
                         .mode = GPIO_MODE_INPUT_OUTPUT};
    if (gpio_config(&out) != ESP_OK) {
        return false;
    }
    gpio_set_drive_capability(gpio, GPIO_DRIVE_CAP_0);
    gpio_set_level(gpio, level);

    /* A pad does not arrive instantly, and how long it takes is a fact about
     * the board rather than about the pin. A colour line at the far end of a
     * flex, a gate with a snubber on it, an input behind a series resistor -
     * all of them are slower than a read taken a few microseconds later, and
     * a single sample would call every one of them a short. So wait for the
     * level rather than sampling once, and only call it a contest when the
     * level never comes.
     *
     * The budget is milliseconds because that is where the distinction
     * actually lives. A pad this drive can move reaches the rail in
     * microseconds even heavily loaded; a pad something else is holding never
     * reaches it at all. There is very little in between, so a generous
     * budget costs a few milliseconds once and removes a whole class of false
     * accusation. Arriving late is still worth saying out loud - it is the
     * only measurement of load this firmware takes while driving - so a slow
     * pin is reported rather than quietly accepted. */
    int waited = 0, got = gpio_get_level(gpio);
    while (got != level && waited < DRIVE_SETTLE_US) {
        esp_rom_delay_us(DRIVE_POLL_US);
        waited += DRIVE_POLL_US;
        got = gpio_get_level(gpio);
    }
    if (got == level) {
        if (waited >= DRIVE_SLOW_US) {
            probe_emitf("{\"t\":\"drive_slow\",\"pin\":%d,\"level\":%d,"
                        "\"after_us\":%d,\"msg\":\"GPIO %d took %d us to "
                        "follow a 5 mA drive. It got there, so it is not a "
                        "contest - but that is a loaded line, and the load is "
                        "worth knowing about: a long flex, a series resistor "
                        "or a bypass capacitor on the net all look like "
                        "this.\"}", gpio, level, waited, gpio, waited);
        }
        return true;
    }
    probe_release_one(gpio);
    if (gpio < 64) {
        s_struck |= 1ULL << gpio;
    }
    probe_emitf("{\"t\":\"contention\",\"pin\":%d,\"drove\":%d,"
                "\"read\":%d,\"after_us\":%d,\"msg\":\"GPIO %d was "
                "driven %s at the weakest drive strength and the pad still "
                "read %s after %d us, so something else is holding it and the "
                "two were sourcing current at each other. Released, and not "
                "driven again this run. At about 5 mA a pin that loses like "
                "this is into a short or a pull stiffer than the drive, and "
                "the answer to either is never a stronger drive.\"}",
                gpio, level, got, waited, gpio,
                level ? "high" : "low", got ? "high" : "low", waited);
    return false;
}

/* Drive a group low / hand it back. Shared by the reset bisection, which
 * needs to pull candidate pins down without owning the blink machinery. */
void probe_drive_low(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        probe_drive_checked(pins[i], 0);
    }
}

void probe_release(const int *pins, int n)
{
    for (int i = 0; i < n; i++) {
        probe_release_one(pins[i]);
    }
}
