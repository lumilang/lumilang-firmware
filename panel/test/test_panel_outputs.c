/* @req DEV-42 @req HW-172
 *
 *     cc -Wall -Wextra -Werror -o test_panel_outputs test_panel_outputs.c ../main/panel_outputs.c \
 *        ../../components/board_io/board_io_out.c -I../main -I../../components/board_io/include -I../../plugin/host/shim
 *
 * The boot policy, the commands and the coalesced NVS write of the outputs, against a fake pin driver and a fake NVS.
 * redcheck_outputs.py breaks each rule and expects this to turn red.
 */
#include <stdio.h>
#include <string.h>

#include "esp_system.h"
#include "panel_outputs.h"

static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

typedef enum { E_LEVEL, E_OUTPUT, E_ATTACH, E_DUTY, E_STORE_READ, E_STORE_WRITE, E_BATTERY, E_CHANGED, E_SOUND, E_PIXEL } event_kind_t;
typedef struct {
    event_kind_t kind;
    int          first, second;
    uint32_t     value;
} event_t;

typedef struct {
    event_t  log[256];
    int      length;
    uint8_t  nvs[64];
    size_t   nvs_size;
    bool     nvs_present, nvs_fail;
    int      writes;
    bool     battery_low;
} rig_t;

static void note(rig_t *rig, event_kind_t kind, int first, int second, uint32_t value)
{
    if (rig->length < 256) {
        rig->log[rig->length++] = (event_t) {kind, first, second, value};
    }
}

static void rig_level(void *context, int pin, int level) { note(context, E_LEVEL, pin, level, 0); }
static void rig_output(void *context, int pin) { note(context, E_OUTPUT, pin, 0, 0); }
static bool rig_attach(void *context, int channel, int pin, uint32_t duty) { note(context, E_ATTACH, channel, pin, duty); return true; }
static void rig_duty(void *context, int channel, uint32_t duty) { note(context, E_DUTY, channel, 0, duty); }
static bool rig_read(void *context, void *bytes, size_t size)
{
    rig_t *rig = context;
    note(rig, E_STORE_READ, 0, 0, 0);
    if (!rig->nvs_present || size != rig->nvs_size) {
        return false;
    }
    memcpy(bytes, rig->nvs, size);
    return true;
}
static bool rig_write(void *context, const void *bytes, size_t size)
{
    rig_t *rig = context;
    note(rig, E_STORE_WRITE, 0, 0, 0);
    if (rig->nvs_fail) {
        return false;
    }
    memcpy(rig->nvs, bytes, size);
    rig->nvs_size = size;
    rig->nvs_present = true;
    rig->writes++;
    return true;
}
static bool rig_battery(void *context)
{
    note(context, E_BATTERY, 0, 0, 0);
    return ((rig_t *) context)->battery_low;
}
static void rig_changed(void *context) { note(context, E_CHANGED, 0, 0, 0); }
static bool rig_sound(void *context, int pin, int level, unsigned frequency) { note(context, E_SOUND, pin, level, frequency); return true; }

/* A WS2812's colour, packed 0xRRGGBB into the event's value. */
static bool rig_pixel(void *context, int pin, const uint8_t colour[3])
{
    note(context, E_PIXEL, pin, 0, (uint32_t) colour[0] << 16 | (uint32_t) colour[1] << 8 | colour[2]);
    return true;
}

static panel_outputs_io_t io_of(rig_t *rig)
{
    return (panel_outputs_io_t) {rig, rig_level, rig_output, rig_attach, rig_duty, rig_read, rig_write, rig_battery, rig_changed, rig_sound, rig_pixel};
}

static int count_of(const rig_t *rig, event_kind_t kind)
{
    int count = 0;
    for (int at = 0; at < rig->length; at++) {
        count += rig->log[at].kind == kind;
    }
    return count;
}

static uint32_t last_duty(const rig_t *rig, int channel)
{
    uint32_t duty = 0xffffffffu;
    for (int at = 0; at < rig->length; at++) {
        if (rig->log[at].kind == E_DUTY && rig->log[at].first == channel) {
            duty = rig->log[at].value;
        }
    }
    return duty;
}

static int first_at(const rig_t *rig, event_kind_t kind, int first)
{
    for (int at = 0; at < rig->length; at++) {
        if (rig->log[at].kind == kind && rig->log[at].first == first) {
            return at;
        }
    }
    return -1;
}

static int start(panel_outputs_t *outputs, rig_t *rig, const char *text, panel_outputs_cause_t cause)
{
    static panel_outputs_io_t io;
    io = io_of(rig);
    rig->length = 0;
    return panel_outputs_start(outputs, &io, text, cause, 3, 0);
}

static int level_events_for(const rig_t *rig, int pin, int *last)
{
    int count = 0;
    for (int at = 0; at < rig->length; at++) {
        if (rig->log[at].kind == E_LEVEL && rig->log[at].first == pin) {
            count++;
            *last = rig->log[at].second;
        }
    }
    return count;
}

/* The pin's level is set, once and finally, before the pin turns to an output: nothing reaches a load in between. */
static void level_before_output(const rig_t *rig, int pin, int level, const char *what)
{
    int last = -1, levels = level_events_for(rig, pin, &last);
    int level_at = first_at(rig, E_LEVEL, pin), output_at = first_at(rig, E_OUTPUT, pin);
    ok(levels == 1 && last == level && level_at >= 0 && output_at > level_at, what);
}

static void test_boot_levels(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    ok(start(&outputs, &rig, "relay:40:1,relay:41:0", PANEL_OUTPUTS_CAUSE_POWER_ON) == 2, "two relays parse");
    level_before_output(&rig, 40, 0, "an active-high relay boots off: low, set before it is an output");
    level_before_output(&rig, 41, 1, "an active-low relay boots off: high, set before it is an output");
    ok(count_of(&rig, E_STORE_READ) == 0 && count_of(&rig, E_BATTERY) == 0 && count_of(&rig, E_STORE_WRITE) == 0,
       "off outputs read no NVS, no battery and write nothing");

    start(&outputs, &rig, "relay:40:1:on,relay:41:0:on", PANEL_OUTPUTS_CAUSE_FAULT);
    level_before_output(&rig, 40, 1, "an active-high relay on boot on drives high, with no off pulse first");
    level_before_output(&rig, 41, 0, "an active-low relay on boot on drives low, with no off pulse first");

    start(&outputs, &rig, "rgb:4:16:17:0", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(count_of(&rig, E_ATTACH) == 3 && count_of(&rig, E_OUTPUT) == 0, "an LED attaches three PWM channels and claims no plain pin");
    ok(rig.log[first_at(&rig, E_ATTACH, 3)].value == PANEL_OUTPUTS_PWM_FULL && rig.log[first_at(&rig, E_ATTACH, 4)].value == PANEL_OUTPUTS_PWM_FULL
       && rig.log[first_at(&rig, E_ATTACH, 5)].value == PANEL_OUTPUTS_PWM_FULL, "an active-low LED boots dark: the duty holds the pin high");
    int last = -1;
    ok(level_events_for(&rig, 4, &last) == 1 && last == 1 && first_at(&rig, E_LEVEL, 4) < first_at(&rig, E_ATTACH, 3),
       "an LED pin is set high before its channel takes it");
    start(&outputs, &rig, "rgb:4:16:17:1", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(rig.log[first_at(&rig, E_ATTACH, 3)].value == 0, "an active-high LED boots dark: duty 0");
    ok(start(&outputs, &rig, "relay:40:2", PANEL_OUTPUTS_CAUSE_POWER_ON) == -1 && rig.length == 0, "a refused line drives nothing");
    ok(start(&outputs, &rig, "", PANEL_OUTPUTS_CAUSE_POWER_ON) == 0 && rig.length == 0, "no outputs drive nothing");
}

/* The image the NVS holds for the line, made by running it once: relay 40 restored on. */
static void nvs_with_relay_on(rig_t *rig, const char *line)
{
    panel_outputs_t outputs;
    rig_t seed = {0};
    start(&outputs, &seed, line, PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 10000);
    panel_outputs_flush(&outputs, 10000);
    memcpy(rig->nvs, seed.nvs, sizeof rig->nvs);
    rig->nvs_size = seed.nvs_size;
    rig->nvs_present = seed.nvs_present;
}

static void test_restore_by_reset_reason(void)
{
    /* every esp_reset_reason_t of the shim, and one nobody defined: restore only after what is listed */
    struct { int reason; bool planned; bool restores; const char *what; } table[] = {
        {ESP_RST_POWERON, false, true, "power-on"}, {ESP_RST_DEEPSLEEP, false, true, "a deep-sleep wake"},
        {ESP_RST_SW, true, true, "a planned restart"}, {ESP_RST_SW, false, false, "a restart nobody planned"},
        {ESP_RST_PANIC, false, false, "a panic"}, {ESP_RST_PANIC, true, false, "a panic with a stale marker"},
        {ESP_RST_INT_WDT, false, false, "the interrupt watchdog"}, {ESP_RST_TASK_WDT, false, false, "the task watchdog"},
        {ESP_RST_WDT, false, false, "another watchdog"}, {ESP_RST_BROWNOUT, false, false, "a brownout"},
        {ESP_RST_EXT, false, false, "the EN pin"}, {ESP_RST_UNKNOWN, false, false, "an unknown reset"},
        {ESP_RST_SDIO, false, false, "SDIO"}, {99, false, false, "a reason no table lists"},
    };
    for (size_t row = 0; row < sizeof table / sizeof table[0]; row++) {
        panel_outputs_t outputs;
        rig_t rig = {0};
        nvs_with_relay_on(&rig, "relay:40:1:restore");
        start(&outputs, &rig, "relay:40:1:restore", panel_outputs_cause(table[row].reason, table[row].planned));
        char text[96];
        snprintf(text, sizeof text, "%s %s", table[row].what, table[row].restores ? "restores the state" : "starts off");
        ok(outputs.output[0].state.on == table[row].restores, text);
        ok(outputs.output[0].start == (table[row].restores ? PANEL_OUTPUTS_START_RESTORED : PANEL_OUTPUTS_START_OFF), text);
        ok(outputs.output[0].why == (table[row].restores ? PANEL_OUTPUTS_WHY_NONE : PANEL_OUTPUTS_WHY_CRASH), text);
        level_before_output(&rig, 40, table[row].restores ? 1 : 0, text);
    }
}

static void test_forced_off_rewrites_the_image(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    nvs_with_relay_on(&rig, "relay:40:1:restore");
    start(&outputs, &rig, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_FAULT);
    int writes_before = rig.writes;
    panel_outputs_poll(&outputs, 100);
    ok(rig.writes == writes_before + 1, "after a fault the off the panel starts in replaces the image that said on");
    start(&outputs, &rig, "relay:40:1:restore", panel_outputs_cause(ESP_RST_SW, true));
    ok(!outputs.output[0].state.on, "so a planned restart afterwards keeps it off");
}

static void test_policy(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "relay:40:1:on", PANEL_OUTPUTS_CAUSE_FAULT);
    ok(outputs.output[0].state.on && outputs.output[0].start == PANEL_OUTPUTS_START_ON, "boot on starts on, even after a fault");
    ok(count_of(&rig, E_STORE_READ) == 0, "boot on reads no NVS");

    rig.battery_low = true;
    start(&outputs, &rig, "relay:40:1:on,relay:41:1:restore,relay:42:1:off", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(!outputs.output[0].state.on && outputs.output[0].why == PANEL_OUTPUTS_WHY_BATTERY, "below the floor boot on starts off, saying battery");
    ok(!outputs.output[1].state.on && outputs.output[1].why == PANEL_OUTPUTS_WHY_BATTERY, "below the floor restore starts off, saying battery");
    ok(outputs.output[2].why == PANEL_OUTPUTS_WHY_NONE, "an off output has nothing to explain");
    rig.battery_low = false;

    start(&outputs, &rig, "relay:40:1:later", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(outputs.count == 1 && !outputs.output[0].state.on && outputs.output[0].why == PANEL_OUTPUTS_WHY_BAD_POLICY
       && outputs.counters.bad_policy == 1, "an unknown boot word starts off, says bad_policy and is counted");
    start(&outputs, &rig, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(!outputs.output[0].state.on && outputs.output[0].start == PANEL_OUTPUTS_START_OFF && outputs.output[0].why == PANEL_OUTPUTS_WHY_NONE,
       "restore with nothing stored starts off without a reason");
    rig.nvs_present = false;
    nvs_with_relay_on(&rig, "relay:40:1:restore");
    start(&outputs, &rig, "relay:39:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(!outputs.output[0].state.on, "an image made for another line is ignored");
}

static void test_restore_keeps_colour(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "rgb:4:16:17:0:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "led", "{\"on\":true,\"rgb\":[255,128,0],\"br\":200}", false, 1000);
    panel_outputs_flush(&outputs, 1000);
    panel_outputs_t again;
    start(&again, &rig, "rgb:4:16:17:0:restore", PANEL_OUTPUTS_CAUSE_PLANNED);
    const panel_outputs_state_t *state = &again.output[0].state;
    ok(state->on && state->red == 255 && state->green == 128 && state->blue == 0 && state->brightness == 200, "colour and brightness are restored");
    /* duties worked out by hand: (c * 200 + 127) / 255 = 200, 100, 0; active low takes 256 minus the duty */
    ok(rig.log[first_at(&rig, E_ATTACH, 3)].value == 56 && rig.log[first_at(&rig, E_ATTACH, 4)].value == 156
       && rig.log[first_at(&rig, E_ATTACH, 5)].value == PANEL_OUTPUTS_PWM_FULL, "the restored LED starts at those duties");
}

static void test_pwm_values(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "rgb:4:16:17:0", PANEL_OUTPUTS_CAUSE_POWER_ON);
    rig.length = 0;
    panel_outputs_command(&outputs, "led", "{\"on\":true}", false, 10);
    ok(rig.log[first_at(&rig, E_DUTY, 3)].value == 0 && rig.log[first_at(&rig, E_DUTY, 5)].value == 0, "full white at an active-low pin holds it low");
    panel_outputs_command(&outputs, "led", "{\"br\":0}", false, 11);
    ok(last_duty(&rig, 3) == PANEL_OUTPUTS_PWM_FULL && last_duty(&rig, 5) == PANEL_OUTPUTS_PWM_FULL, "brightness 0 holds it high");
    panel_outputs_command(&outputs, "led", "{\"br\":128,\"rgb\":[255,0,100]}", false, 12);
    int red = -1, green = -1, blue = -1;
    for (int at = 0; at < rig.length; at++) {
        if (rig.log[at].kind == E_DUTY) {
            (rig.log[at].first == 3 ? &red : rig.log[at].first == 4 ? &green : &blue)[0] = (int) rig.log[at].value;
        }
    }
    /* (255*128+127)/255 = 128; (0*128+127)/255 = 0; (100*128+127)/255 = 50 */
    ok(red == 256 - 128 && green == 256 && blue == 256 - 50, "a mixed colour at half brightness");
    start(&outputs, &rig, "rgb:4:16:17:1", PANEL_OUTPUTS_CAUSE_POWER_ON);
    rig.length = 0;
    panel_outputs_command(&outputs, "led", "{\"on\":true,\"rgb\":[255,128,0],\"br\":200}", false, 10);
    ok(rig.log[first_at(&rig, E_DUTY, 3)].value == 200 && rig.log[first_at(&rig, E_DUTY, 4)].value == 100 && rig.log[first_at(&rig, E_DUTY, 5)].value == 0,
       "an active-high LED takes the duty as it is");
    panel_outputs_command(&outputs, "led", "{\"br\":255}", false, 11);
    ok(last_duty(&rig, 3) == PANEL_OUTPUTS_PWM_FULL, "full brightness of a full colour holds the pin on");
    ok(PANEL_OUTPUTS_PWM_HZ >= 4000, "the PWM runs at 4 kHz or more");
}

static void test_commands(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "relay:40:1,rgb:4:16:17:0", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 1000) == PANEL_OUTPUTS_APPLIED && outputs.output[0].state.on,
       "a relay command applies");
    int last = -1;
    level_events_for(&rig, 40, &last);
    ok(last == 1, "and drives the pin high");
    ok(count_of(&rig, E_CHANGED) == 1, "and says it changed, after the pin moved");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true}", true, 5000) == PANEL_OUTPUTS_RETAINED, "a retained command is ignored");
    ok(panel_outputs_command(&outputs, "relay9", "{\"on\":false}", false, 5000) == PANEL_OUTPUTS_UNKNOWN_NAME, "an undeclared name is ignored");
    ok(outputs.output[0].state.on && outputs.counters.retained == 1 && outputs.counters.unknown_name == 1, "neither changed an output, both were counted");
    const char *bad[] = {"", "on", "{", "{\"on\":1}", "{\"on\":\"true\"}", "{\"on\":tru}", "{}", "{\"x\":1}", "[]", "{\"on\":true}x",
                         "{\"on\":true", "{\"on\" true}", "null"};
    int bad_before = (int) outputs.counters.bad_command;
    for (size_t row = 0; row < sizeof bad / sizeof bad[0]; row++) {
        ok(panel_outputs_command(&outputs, "relay1", bad[row], false, 9000 + (int) row * 1000) == PANEL_OUTPUTS_BAD, bad[row]);
    }
    ok((int) outputs.counters.bad_command == bad_before + (int) (sizeof bad / sizeof bad[0]) && outputs.output[0].state.on,
       "each refusal is counted and changes nothing");
    ok(panel_outputs_command(&outputs, "relay1", " { \"x\" : [1,{\"a\":\"}\"}] , \"on\" : false , \"y\":null } ", false, 30000) == PANEL_OUTPUTS_APPLIED
       && !outputs.output[0].state.on, "unknown members of any shape are skipped, spacing is free");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true,\"rgb\":[1,2,3],\"br\":9}", false, 40000) == PANEL_OUTPUTS_APPLIED
       && outputs.output[0].state.on && outputs.output[0].state.red == 255 && outputs.output[0].state.brightness == 255,
       "a relay ignores the members only a light has");
    const char *bad_light[] = {"{\"rgb\":[1,2]}", "{\"rgb\":[1,2,3,4]}", "{\"rgb\":[256,0,0]}", "{\"rgb\":[-1,0,0]}", "{\"rgb\":\"red\"}",
                               "{\"br\":256}", "{\"br\":1.5}", "{\"br\":\"9\"}", "{\"br\":01}", "{\"on\":true,\"br\":300}"};
    for (size_t row = 0; row < sizeof bad_light / sizeof bad_light[0]; row++) {
        ok(panel_outputs_command(&outputs, "led", bad_light[row], false, 50000) == PANEL_OUTPUTS_BAD, bad_light[row]);
    }
    ok(!outputs.output[1].state.on && outputs.output[1].state.red == 255 && outputs.output[1].state.brightness == 255, "no refused command moved the light");
}

static void test_relay_interval(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "relay:40:1", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 1000) == PANEL_OUTPUTS_APPLIED, "the first command at rest applies at once");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 1100) == PANEL_OUTPUTS_DEFERRED, "a second within 500 ms waits");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 1200) == PANEL_OUTPUTS_APPLIED || outputs.output[0].state.on,
       "going back to what the pin shows needs no change");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 1300) == PANEL_OUTPUTS_DEFERRED, "another waits");
    ok(outputs.output[0].state.on, "the pin has not moved");
    ok(panel_outputs_poll(&outputs, 1300) == 200, "the next work is due when the interval ends");
    ok(outputs.output[0].state.on, "still on before it ends");
    ok(panel_outputs_poll(&outputs, 1500) <= 0 && !outputs.output[0].state.on, "at 500 ms the last command settles");
    ok(panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 2100) == PANEL_OUTPUTS_APPLIED && outputs.output[0].state.on, "after a rest the next applies at once");
    ok(count_of(&rig, E_LEVEL) == 1 + 3, "the pin was set at boot and changed three times for six commands");
}

static void test_coalescing(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    start(&outputs, &rig, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(panel_outputs_poll(&outputs, 100) == -1 && rig.writes == 0, "nothing changed, nothing written, nothing waiting");
    int64_t now = 1000;
    for (int command = 0; command < 1000; command++, now += 3600000 / 1000) {
        panel_outputs_command(&outputs, "relay1", command % 2 ? "{\"on\":false}" : "{\"on\":true}", false, now);
        panel_outputs_poll(&outputs, now);
        for (int64_t step = 0; step < 3600; step += 100) {
            panel_outputs_poll(&outputs, now + step);
        }
    }
    int hour_writes = rig.writes;
    ok(hour_writes <= 60, "1000 commands in an hour make at most 60 writes");
    ok(hour_writes >= 55, "and the writes are not starved");
    printf("  1000 commands over 3600 s: %d writes\n", hour_writes);

    /* the last state wins: a burst, then the interval */
    rig_t burst = {0};
    start(&outputs, &burst, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 70000);
    panel_outputs_poll(&outputs, 70000);
    ok(burst.writes == 1, "the first change after a rest is written at once");
    panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 71000);
    panel_outputs_poll(&outputs, 71000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 72000);
    panel_outputs_poll(&outputs, 72000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 73000);
    ok(panel_outputs_poll(&outputs, 73000) == 70000 + PANEL_OUTPUTS_WRITE_INTERVAL_MS - 73000, "the next write waits out the minute");
    ok(burst.writes == 1, "nothing more within the minute");
    panel_outputs_poll(&outputs, 130000);
    ok(burst.writes == 2, "then one write");
    panel_outputs_t read_back;
    start(&read_back, &burst, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(!read_back.output[0].state.on, "carrying the last state, off");

    /* a change that returns to the image before the write costs nothing */
    rig_t flip = {0};
    start(&outputs, &flip, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 70000);
    panel_outputs_poll(&outputs, 70000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 71000);
    panel_outputs_poll(&outputs, 71000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 72000);
    ok(panel_outputs_poll(&outputs, 72000) == -1 || flip.writes == 1, "going back to the stored state leaves no write pending");

    /* off and on outputs never write */
    rig_t quiet = {0};
    start(&outputs, &quiet, "relay:40:1:off,relay:41:1:on,rgb:4:16:17:0", PANEL_OUTPUTS_CAUSE_POWER_ON);
    for (int command = 0; command < 20; command++) {
        panel_outputs_command(&outputs, command % 2 ? "relay1" : "relay2", command % 4 < 2 ? "{\"on\":true}" : "{\"on\":false}", false, 1000 + command * 1000);
        panel_outputs_command(&outputs, "led", command % 2 ? "{\"on\":true}" : "{\"on\":false}", false, 1000 + command * 1000);
        panel_outputs_poll(&outputs, 1000 + command * 1000);
    }
    panel_outputs_flush(&outputs, 30000);
    ok(quiet.writes == 0 && count_of(&quiet, E_STORE_WRITE) == 0, "off and on outputs write nothing, flush included");

    /* a failed write is tried again after the interval, not in a loop */
    rig_t failing = {0};
    start(&outputs, &failing, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    failing.nvs_fail = true;
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 70000);
    panel_outputs_poll(&outputs, 70000);
    int attempts = count_of(&failing, E_STORE_WRITE);
    for (int64_t at = 70000; at < 100000; at += 1000) {
        panel_outputs_poll(&outputs, at);
    }
    ok(attempts == 1 && count_of(&failing, E_STORE_WRITE) == 1, "a failed write waits the interval before it tries again");
    failing.nvs_fail = false;
    panel_outputs_poll(&outputs, 130000);
    ok(failing.writes == 1, "and succeeds then");

    /* a planned restart writes now, once */
    rig_t planned = {0};
    start(&outputs, &planned, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 70000);
    panel_outputs_poll(&outputs, 70000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 71000);
    panel_outputs_poll(&outputs, 71000);
    panel_outputs_flush(&outputs, 72000);
    ok(planned.writes == 2, "the flush before a planned restart writes the commanded state inside the interval");
    panel_outputs_flush(&outputs, 72500);
    ok(planned.writes == 2, "and nothing twice");
    start(&read_back, &planned, "relay:40:1:restore", PANEL_OUTPUTS_CAUSE_PLANNED);
    ok(!read_back.output[0].state.on, "carrying that state");
}

static void test_report(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    char text[PANEL_OUTPUTS_REPORT_BYTES];
    start(&outputs, &rig, "relay:40:1:restore,rgb:4:16:17:0", PANEL_OUTPUTS_CAUSE_FAULT);
    ok(panel_outputs_report(&outputs, text, sizeof text) > 0, "the report fits");
    ok(!strcmp(text, "{\"v\":1,\"out\":{\"relay1\":{\"k\":\"relay\",\"on\":false,\"boot\":\"restore\",\"start\":\"off\",\"why\":\"crash\"},"
                     "\"led\":{\"k\":\"rgb\",\"on\":false,\"rgb\":[255,255,255],\"br\":255,\"boot\":\"off\",\"start\":\"off\"}}}"), text);
    panel_outputs_command(&outputs, "led", "{\"on\":true,\"rgb\":[255,128,0],\"br\":200}", false, 1000);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", true, 1000);
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"led\":{\"k\":\"rgb\",\"on\":true,\"rgb\":[255,128,0],\"br\":200,\"boot\":\"off\",\"start\":\"off\"}") != NULL, "the light's colour is in it");
    ok(strstr(text, ",\"ign\":{\"retained\":1,\"name\":0,\"bad\":0,\"rate\":0,\"policy\":0}}") != NULL, "so are the counts, once there is one");
    ok(panel_outputs_report(&outputs, text, 20) == -1, "a short buffer says so");
    start(&outputs, &rig, "relay:40:1:on,relay:41:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"boot\":\"on\",\"start\":\"on\"}") != NULL, "start on is said");
    nvs_with_relay_on(&rig, "relay:40:1:on,relay:41:1:restore");
    start(&outputs, &rig, "relay:40:1:later,relay:41:1:restore", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"boot\":\"off\",\"start\":\"off\",\"why\":\"bad_policy\"}") != NULL, "a bad policy says so");
    start(&outputs, &rig, "", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(panel_outputs_report(&outputs, text, sizeof text) == -1, "a panel with no output reports nothing");
    rig.battery_low = true;
    start(&outputs, &rig, "relay:40:1:on", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"why\":\"battery\"") != NULL, "the battery reason is said");
    rig.battery_low = false;
    start(&outputs, &rig, "relay:40:1:on", PANEL_OUTPUTS_CAUSE_POWER_ON);
    panel_outputs_command(&outputs, "relay1", "{\"on\":false}", false, 0);
    panel_outputs_command(&outputs, "relay1", "{\"on\":true}", false, 100);
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"rate\":1") != NULL, "a deferred relay command is counted");
}

/* The last tone the buzzer was given, or -1 when it was given none. */
static int last_sound(const rig_t *rig)
{
    int frequency = -1;
    for (int at = 0; at < rig->length; at++) {
        frequency = rig->log[at].kind == E_SOUND ? (int) rig->log[at].value : frequency;
    }
    return frequency;
}

/* @req HW-226: a buzzer starts silent, sounds a command's tone for its length and no longer, and touches no NVS. */
static void test_buzzer(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    char text[PANEL_OUTPUTS_REPORT_BYTES];
    ok(start(&outputs, &rig, "relay:40:1,buzzer:45:1", PANEL_OUTPUTS_CAUSE_POWER_ON) == 2, "a relay and a buzzer parse");
    ok(count_of(&rig, E_SOUND) == 1 && last_sound(&rig) == 0 && rig.log[first_at(&rig, E_SOUND, 45)].second == 1,
       "the buzzer starts silent, told its active level once");
    ok(count_of(&rig, E_ATTACH) == 0 && first_at(&rig, E_LEVEL, 45) < 0 && first_at(&rig, E_OUTPUT, 45) < 0,
       "its pin takes no plain level and none of the LED's channels");
    ok(panel_outputs_command(&outputs, "buzzer", "{\"hz\":4000,\"ms\":150}", false, 1000) == PANEL_OUTPUTS_APPLIED
       && last_sound(&rig) == 4000, "a command sounds its tone at once");
    ok(panel_outputs_poll(&outputs, 1100) == 50 && last_sound(&rig) == 4000, "the poll waits out the length");
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"buzzer\":{\"k\":\"buzzer\",\"on\":true,\"boot\":\"off\",\"start\":\"off\"}") != NULL, text);
    ok(panel_outputs_poll(&outputs, 1150) == -1 && last_sound(&rig) == 0, "and silences it when the length is spent");
    ok(rig.log[rig.length - 1].kind == E_CHANGED, "which it says");
    panel_outputs_command(&outputs, "buzzer", "{\"on\":true}", false, 2000);
    ok(last_sound(&rig) == PANEL_OUTPUTS_TONE_HZ && panel_outputs_poll(&outputs, 2000) == PANEL_OUTPUTS_TONE_MS,
       "a bare on sounds the default tone for the default length");
    panel_outputs_command(&outputs, "buzzer", "{\"on\":false}", false, 2010);
    ok(last_sound(&rig) == 0 && panel_outputs_poll(&outputs, 2010) == -1, "off silences it at once");
    const char *refused[] = {"{\"hz\":99}", "{\"hz\":10001}", "{\"ms\":0}", "{\"ms\":10001}", "{\"hz\":0400}",
                             "{\"hz\":-1}", "{\"hz\":4000.5}", "{\"hz\":\"4000\"}", "{\"ms\":123456}", "{\"rgb\":[1,2,3]}"};
    for (size_t at = 0; at < sizeof refused / sizeof refused[0]; at++) {
        ok(panel_outputs_command(&outputs, "buzzer", refused[at], false, 3000) == PANEL_OUTPUTS_BAD, refused[at]);
    }
    ok(last_sound(&rig) == 0, "a refused command sounds nothing");
    ok(panel_outputs_command(&outputs, "relay1", "{\"hz\":4000}", false, 3000) == PANEL_OUTPUTS_BAD, "a relay takes no tone");
    ok(count_of(&rig, E_STORE_READ) == 0 && count_of(&rig, E_STORE_WRITE) == 0 && count_of(&rig, E_BATTERY) == 0,
       "a buzzer reads and writes no NVS and asks for no battery");
    ok(start(&outputs, &rig, "buzzer:45:0", PANEL_OUTPUTS_CAUSE_POWER_ON) == 1 && rig.log[first_at(&rig, E_SOUND, 45)].second == 0,
       "an active-low buzzer is told so");
    ok(start(&outputs, &rig, "buzzer:45:1:on", PANEL_OUTPUTS_CAUSE_POWER_ON) == -1 && rig.length == 0,
       "a buzzer with a boot word is refused and drives nothing");
}

/* @req HW-172: a WS2812 boots dark, takes no PWM channel and no plain pin, shows colour times brightness, and reports as rgb. */
static void test_pixel(void)
{
    panel_outputs_t outputs;
    rig_t rig = {0};
    char text[PANEL_OUTPUTS_REPORT_BYTES];
    ok(start(&outputs, &rig, "relay:40:1,ws2812:26", PANEL_OUTPUTS_CAUSE_POWER_ON) == 2, "a relay and a WS2812 parse");
    ok(count_of(&rig, E_PIXEL) == 1 && rig.log[first_at(&rig, E_PIXEL, 26)].value == 0, "the WS2812 boots dark, written once");
    ok(count_of(&rig, E_ATTACH) == 0 && first_at(&rig, E_LEVEL, 26) < 0 && first_at(&rig, E_OUTPUT, 26) < 0,
       "the WS2812 takes no PWM channel and its data pin no plain level");
    ok(panel_outputs_command(&outputs, "led", "{\"on\":true,\"rgb\":[255,128,0],\"br\":128}", false, 0) == PANEL_OUTPUTS_APPLIED,
       "the LED takes a colour command at once");
    uint32_t shown = rig.log[rig.length - 2].value;   /* the pixel write, then the change */
    ok(rig.log[rig.length - 2].kind == E_PIXEL && shown == (128u << 16 | 64u << 8 | 0u), "it shows colour times brightness, rounded");
    ok(rig.log[rig.length - 1].kind == E_CHANGED, "and says that it changed");
    panel_outputs_command(&outputs, "led", "{\"on\":false}", false, 10);
    ok(rig.log[rig.length - 2].kind == E_PIXEL && rig.log[rig.length - 2].value == 0, "off writes black, with no relay interval");
    panel_outputs_report(&outputs, text, sizeof text);
    ok(strstr(text, "\"led\":{\"k\":\"rgb\",\"on\":false,\"rgb\":[255,128,0],\"br\":128") != NULL, "the server sees an rgb LED");
    ok(start(&outputs, &rig, "rgb:4:16:17:0,ws2812:26", PANEL_OUTPUTS_CAUSE_POWER_ON) == -1 && rig.length == 0,
       "a line with two LEDs is refused and drives nothing");
    nvs_with_relay_on(&rig, "relay:40:1:restore,ws2812:26:on");
    start(&outputs, &rig, "relay:40:1:restore,ws2812:26:on", PANEL_OUTPUTS_CAUSE_POWER_ON);
    ok(rig.log[first_at(&rig, E_PIXEL, 26)].value == 0xffffffu, "boot on lights it white at full brightness");
}

int main(void)
{
    test_boot_levels();
    test_restore_by_reset_reason();
    test_forced_off_rewrites_the_image();
    test_policy();
    test_restore_keeps_colour();
    test_pwm_values();
    test_commands();
    test_relay_interval();
    test_coalescing();
    test_report();
    test_buzzer();
    test_pixel();
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
