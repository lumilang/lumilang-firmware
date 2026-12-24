/* @req AUD-1 @req AUD-3 @req AUD-9 @req AUD-7 @req AUD-10. board_audio over esp_codec_dev's own ES8388, ES8311 and ES7210 drivers, and a PDM microphone, on a recorded bus
 * and fake port; `trace` prints the logs held to golden/. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_audio_platform.h"
#include "test_board_audio.h"

esp_log_level_t host_log_level = ESP_LOG_NONE;
void esp_log_level_set(const char *tag, esp_log_level_t level) { (void) tag; host_log_level = level; }
const char *esp_err_to_name(esp_err_t code) { (void) code; return "error"; }

#define TRACE_MAX 65536
static char trace[TRACE_MAX];
static size_t trace_length;

static void note(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    trace_length += (size_t) vsnprintf(trace + trace_length, TRACE_MAX - trace_length, format, arguments);
    va_end(arguments);
    trace[trace_length++] = '\n';
    trace[trace_length] = '\0';
}

/* The offset of the first line equal to `text` at or after `from`, or SIZE_MAX. */
static size_t line_find(const char *text, size_t from)
{
    size_t length = strlen(text);
    for (const char *at = trace + from; (at = strstr(at, text)); at++) {
        if ((at == trace || at[-1] == '\n') && at[length] == '\n') {
            return (size_t) (at - trace);
        }
    }
    return SIZE_MAX;
}

/* The value of the last line that starts with `prefix`, or -1. */
static int last_register_value(const char *prefix)
{
    int value = -1;
    for (const char *at = trace; (at = strstr(at, prefix)); at++) {
        value = (int) strtol(at + strlen(prefix), NULL, 16);
    }
    return value;
}

static int line_count(const char *text)
{
    int count = 0;
    for (size_t at = line_find(text, 0); at != SIZE_MAX; at = line_find(text, at + 1)) {
        count++;
    }
    return count;
}

/* The bus: a register file per part, every write logged in order. */
typedef struct {
    audio_codec_ctrl_if_t base;
    int                   address;
    uint8_t               registers[256];
} fake_control_t;

static int control_open(const audio_codec_ctrl_if_t *control, void *config, int size) { (void) control; (void) config; (void) size; return 0; }
static bool control_is_open(const audio_codec_ctrl_if_t *control) { (void) control; return true; }
static int control_close(const audio_codec_ctrl_if_t *control) { (void) control; return 0; }

static int control_read(const audio_codec_ctrl_if_t *control, int register_address, int register_length, void *data, int data_length)
{
    (void) register_length;
    *(uint8_t *) data = ((const fake_control_t *) control)->registers[register_address & 0xFF];
    return data_length == 1 ? 0 : -1;
}

static int control_write(const audio_codec_ctrl_if_t *control, int register_address, int register_length, void *data, int data_length)
{
    (void) register_length;
    fake_control_t *fake = (fake_control_t *) control;
    fake->registers[register_address & 0xFF] = *(uint8_t *) data;
    note("i2c 0x%02x write 0x%02x = 0x%02x", fake->address, register_address & 0xFF, *(uint8_t *) data);
    return data_length == 1 ? 0 : -1;
}

/* The I2S port: transmit logs its first write after each enable, receive hands out slot s of frame f as (s + 1) * 1000 + (f & 7). */
typedef struct {
    audio_codec_data_if_t base;
    bool                  receive_fresh, transmit_fresh;
    unsigned              frame;
    int                   receive_slots;   /* the channels the last receive format named */
} fake_data_t;

static int data_open(const audio_codec_data_if_t *interface, void *config, int size) { (void) interface; (void) config; (void) size; return 0; }
static bool data_is_open(const audio_codec_data_if_t *interface) { (void) interface; return true; }
static int data_close(const audio_codec_data_if_t *interface) { (void) interface; return 0; }

static int data_enable(const audio_codec_data_if_t *interface, esp_codec_dev_type_t type, bool enable)
{
    fake_data_t *fake = (fake_data_t *) interface;
    bool receive = type == ESP_CODEC_DEV_TYPE_IN;
    note("i2s %s %s", receive ? "receive" : "transmit", enable ? "on" : "off");
    if (receive) {
        fake->receive_fresh = enable;
    } else {
        fake->transmit_fresh = enable;
    }
    fake->frame = receive && enable ? 0 : fake->frame;
    return 0;
}

static int data_format(const audio_codec_data_if_t *interface, esp_codec_dev_type_t type, esp_codec_dev_sample_info_t *format)
{
    if (type == ESP_CODEC_DEV_TYPE_IN) {
        ((fake_data_t *) interface)->receive_slots = format->channel;
    }
    note("i2s %s format %u bit %u channels mask 0x%x %u Hz mclk x%d", type == ESP_CODEC_DEV_TYPE_IN ? "receive" : "transmit", format->bits_per_sample,
         format->channel, format->channel_mask, (unsigned) format->sample_rate, format->mclk_multiple);
    return 0;
}

static bool amplifier_is_on, microphone_powered;

static int data_read(const audio_codec_data_if_t *interface, uint8_t *data, int size)
{
    fake_data_t *fake = (fake_data_t *) interface;
    int16_t *samples = (int16_t *) data;
    int slots = fake->receive_slots;
    if (fake->receive_fresh) {
        note("i2s receive first read");
        fake->receive_fresh = false;
    }
    for (int frame = 0; frame < size / (int) sizeof(int16_t) / slots; frame++, fake->frame++) {
        for (int slot = 0; slot < slots; slot++) {
            samples[frame * slots + slot] = (int16_t) ((slot + 1) * 1000 + (int) (fake->frame & 7));
        }
    }
    return 0;
}

static int written_peak;   /* the loudest sample any write carried */

static int data_write(const audio_codec_data_if_t *interface, uint8_t *data, int size)
{
    fake_data_t *fake = (fake_data_t *) interface;
    const int16_t *samples = (const int16_t *) data;
    for (int sample = 0; sample < size / (int) sizeof(int16_t); sample++) {
        written_peak = abs(samples[sample]) > written_peak ? abs(samples[sample]) : written_peak;
    }
    if (fake->transmit_fresh) {
        note("i2s transmit first write, amplifier %s", amplifier_is_on ? "on" : "off");
        fake->transmit_fresh = false;
    }
    return 0;
}

/* The platform: every part answers unless `absent` names its address. */
static int absent_address, closed_count, lock_depth, lock_deepest, controls_opened;

static const audio_codec_ctrl_if_t *platform_control_open(void *context, int address)
{
    (void) context;
    controls_opened++;
    if (address == absent_address) {
        note("i2c 0x%02x no answer", address);
        return NULL;
    }
    fake_control_t *fake = calloc(1, sizeof *fake);
    fake->base = (audio_codec_ctrl_if_t) {control_open, control_is_open, control_read, control_write, control_close};
    fake->address = address;
    return &fake->base;
}

static esp_err_t platform_amplifier_set(void *context, bool on)
{
    (void) context;
    amplifier_is_on = on;
    note("amplifier %s", on ? "on" : "off");
    return ESP_OK;
}

static esp_err_t platform_microphone_power_set(void *context, bool on)
{
    (void) context;
    microphone_powered = on;
    note("microphone power %s", on ? "on" : "off");
    return ESP_OK;
}

static void platform_lock(void *context)
{
    (void) context;
    lock_deepest = ++lock_depth > lock_deepest ? lock_depth : lock_deepest;
}

static void platform_unlock(void *context) { (void) context; lock_depth--; }
static void platform_close(void *context) { (void) context; closed_count++; note("platform closed"); }

static board_audio_platform_t platform_new(void)
{
    fake_data_t *data = calloc(1, sizeof *data);
    data->base = (audio_codec_data_if_t) {data_open, data_is_open, data_enable, data_format, data_read, data_write, data_close};
    return (board_audio_platform_t) {.control_open = platform_control_open, .data = &data->base, .amplifier_set = platform_amplifier_set,
                                     .microphone_power_set = platform_microphone_power_set, .lock = platform_lock, .unlock = platform_unlock,
                                     .close = platform_close};
}

static void indicator(void *context, bool capturing)
{
    (void) context;
    note("indicator %s", capturing ? "on" : "off");
}

static void reset(void)
{
    trace[0] = '\0';
    trace_length = 0;
    absent_address = closed_count = lock_depth = lock_deepest = controls_opened = written_peak = 0;
    amplifier_is_on = false;
    microphone_powered = true;   /* as a board may come up: the layer must switch it off */
}

static board_audio_t *open_with_store(const board_audio_wiring_t *wiring, const board_audio_privacy_store_t *store, esp_err_t *result)
{
    board_audio_config_t config = {.wiring = wiring, .indicator = indicator, .store = store};
    board_audio_platform_t platform = platform_new();
    board_audio_t *audio = NULL;
    *result = board_audio_open_on(&config, &platform, &audio);
    return audio;
}

static board_audio_t *open_with(const board_audio_wiring_t *wiring, esp_err_t *result)
{
    return open_with_store(wiring, NULL, result);
}

/* The Tab5 as a user who turned microphones on has it; the row alone leaves them off. */
static board_audio_wiring_t allowed_row(void)
{
    board_audio_wiring_t wiring = *board_audio_for_board("m5stack-tab5");
    wiring.allowed_at_start = 1;
    return wiring;
}

static board_audio_t *open_tab5(void)
{
    esp_err_t result;
    board_audio_wiring_t wiring = allowed_row();
    board_audio_t *audio = open_with(&wiring, &result);
    CHECK(result == ESP_OK && audio, "the Tab5 opens on the fakes");
    return audio;
}

/* Each golden file's board: the Tab5, one ES8311 for speaker and microphone, an ES8311 beside an ES7210. */
static const struct {
    const char *name, *board;
} SCENARIOS[] = {{"tab5", "m5stack-tab5"}, {"es8311", "jc8012p4a1"}, {"es8311_es7210", "waveshare_esp32_p4_wifi6_touch_lcd_10_1"}};

bool core_trace(const char *name)
{
    const char *board = NULL;
    for (size_t scenario = 0; scenario < sizeof SCENARIOS / sizeof SCENARIOS[0]; scenario++) {
        board = strcmp(SCENARIOS[scenario].name, name) ? board : SCENARIOS[scenario].board;
    }
    if (!board) {
        return false;
    }
    reset();
    esp_err_t result;
    board_audio_t *audio = open_with(board_audio_for_board(board), &result);
    note("start before allowed refused: %d", board_audio_capture_start(audio) == ESP_ERR_NOT_ALLOWED);
    board_audio_microphone_allow(audio, true);
    note("-- tone");
    board_audio_play_tone(audio, 440, 40, 40);
    note("-- capture");
    board_audio_capture_start(audio);
    int16_t block[320];
    board_audio_capture_read(audio, block, 320);
    note("-- chime while capturing");
    board_audio_play_chime(audio, 40);
    note("-- mute");
    board_audio_microphone_mute(audio, true);
    note("start refused: %d", board_audio_capture_start(audio) == ESP_ERR_NOT_ALLOWED);
    board_audio_microphone_mute(audio, false);
    note("-- close");
    board_audio_close(audio);
    fputs(trace, stdout);
    return true;
}

static void order_cases(void)
{
    reset();
    board_audio_t *audio = open_tab5();
    CHECK(!strncmp(trace, "amplifier off\n", 14), "the amplifier is driven off before any part is touched");
    CHECK(line_find("indicator on", 0) == SIZE_MAX && line_find("i2s receive first read", 0) == SIZE_MAX, "nothing is read and no sign is lit after open");
    CHECK(last_register_value("i2c 0x40 write 0x06 = ") == 0x07, "the ADC ends open in the driver's own stop state");
    board_audio_play_tone(audio, 440, 40, 40);
    size_t on = line_find("amplifier on", 0), first = line_find("i2s transmit first write, amplifier on", 0);
    size_t off = line_find("amplifier off", on == SIZE_MAX ? 0 : on);
    CHECK(on != SIZE_MAX && first != SIZE_MAX && on < first, "the amplifier is on before the first sample is written");
    CHECK(off != SIZE_MAX && line_find("i2s transmit off", 0) < off, "the DAC stops before the amplifier is cut");
    CHECK(!amplifier_is_on, "the amplifier is off after a play");
    board_audio_close(audio);
    CHECK(closed_count == 1 && !amplifier_is_on && lock_depth == 0 && lock_deepest == 1, "close: the platform once, the amplifier off, the lock never nested");
}

static void capture_cases(void)
{
    reset();
    board_audio_t *audio = open_tab5();
    int16_t block[320];
    CHECK(board_audio_capture_read(audio, block, 320) == ESP_ERR_INVALID_STATE, "no samples before capture starts");
    size_t opened = trace_length;
    CHECK(board_audio_capture_start(audio) == ESP_OK && board_audio_capture_active(audio), "capture starts");
    size_t indicated = line_find("indicator on", opened), running = line_find("i2s receive on", opened);
    CHECK(indicated != SIZE_MAX && running != SIZE_MAX && indicated < running, "the indicator is on before the ADC runs");
    CHECK(board_audio_capture_read(audio, block, 320) == ESP_OK, "320 samples");
    CHECK(block[0] == 2000 && block[7] == 2007 && block[8] == 2000 && block[319] == 2007, "the mean of slots 0 and 2, 16 kHz as it comes");
    board_audio_capture_stop(audio);
    CHECK(line_find("indicator off", indicated) > line_find("i2s receive off", indicated), "the indicator goes off after the ADC stopped");
    CHECK(last_register_value("i2c 0x40 write 0x06 = ") == 0x07, "stopping leaves the ADC in the driver's stop state");
    board_audio_close(audio);
}

static void mute_cases(void)
{
    reset();
    board_audio_t *audio = open_tab5();
    board_audio_capture_start(audio);
    board_audio_microphone_mute(audio, true);
    CHECK(!board_audio_capture_active(audio) && board_audio_microphone_muted(audio), "mute stops capture");
    CHECK(line_find("indicator off", 0) != SIZE_MAX, "mute puts the indicator off");
    int starts = line_count("i2s receive on");
    CHECK(board_audio_capture_start(audio) == ESP_ERR_NOT_ALLOWED && !board_audio_capture_active(audio), "a muted board refuses to start");
    board_audio_play_tone(audio, 440, 20, 40);
    CHECK(line_count("i2s receive on") == starts && line_count("indicator on") == 1, "a play while muted does not bring the microphones back");
    board_audio_microphone_mute(audio, false);
    CHECK(!board_audio_capture_active(audio), "lifting the mute does not start capture by itself");
    CHECK(board_audio_capture_start(audio) == ESP_OK, "it starts after the mute is lifted");
    board_audio_close(audio);
}

static void play_pause_cases(void)
{
    reset();
    board_audio_t *audio = open_tab5();
    board_audio_capture_start(audio);
    size_t running = trace_length;
    board_audio_play_tone(audio, 440, 20, 40);
    CHECK(board_audio_capture_active(audio), "capture resumes after a play");
    size_t paused = line_find("i2s receive off", running), played = line_find("i2s transmit on", running), resumed = line_find("i2s receive on", paused == SIZE_MAX ? 0 : paused);
    CHECK(paused != SIZE_MAX && played != SIZE_MAX && resumed != SIZE_MAX && paused < played && played < resumed, "the ADC is off for the play and on again after it");
    CHECK(line_count("indicator on") == 2 && line_count("indicator off") == 1, "the indicator follows the ADC through the pause");
    board_audio_capture_stop(audio);
    board_audio_play_tone(audio, 440, 20, 40);
    CHECK(!board_audio_capture_active(audio), "a play does not start capture that was not running");
    board_audio_close(audio);
}

static void downsample_cases(void)
{
    board_audio_wiring_t wiring = allowed_row();
    wiring.rate_hz = 48000;
    reset();
    esp_err_t result;
    board_audio_t *audio = open_with(&wiring, &result);
    CHECK(result == ESP_OK, "48 kHz opens");
    int16_t block[320];
    CHECK(board_audio_capture_start(audio) == ESP_OK && board_audio_capture_read(audio, block, 320) == ESP_OK, "16 kHz out of a 48 kHz codec");
    CHECK(block[319] > 2000 && block[319] < 2010, "the mean of slots 0 and 2 survives the low-pass");
    CHECK(line_find("i2s receive format 16 bit 4 channels mask 0xf 48000 Hz mclk x0", 0) != SIZE_MAX, "the ADC runs at 48 kHz in four slots");
    board_audio_close(audio);
    wiring.rate_hz = 8000;
    reset();
    open_with(&wiring, &result);
    CHECK(result == ESP_ERR_NOT_SUPPORTED && closed_count == 1, "a capture rate that is neither 16 nor 48 kHz is refused and the platform closed");
}

static void absent_cases(void)
{
    esp_err_t result;
    for (int address = 0x10; address <= 0x40; address += 0x30) {
        reset();
        absent_address = address;
        CHECK(!open_with(board_audio_for_board("m5stack-tab5"), &result) && result == ESP_ERR_NOT_FOUND, "a part that does not answer fails the open");
        CHECK(closed_count == 1 && line_find("amplifier on", 0) == SIZE_MAX && line_find("i2s receive on", 0) == SIZE_MAX, "the platform closed once, nothing switched on");
    }
    reset();
    board_audio_platform_t platform = platform_new();
    board_audio_config_t config = {.wiring = board_audio_for_board("m5stack-tab5")};
    board_audio_t *audio;
    CHECK(board_audio_open_on(NULL, &platform, &audio) == ESP_ERR_INVALID_ARG && board_audio_open_on(&config, NULL, &audio) == ESP_ERR_INVALID_ARG
          && board_audio_open_on(&config, &platform, NULL) == ESP_ERR_INVALID_ARG && closed_count == 0, "a bad argument leaves the platform with the caller");
    audio_codec_delete_data_if(platform.data);
}

/* A store held in memory: what `save` was given and what `load` will say. */
static struct {
    board_audio_privacy_load_t loaded;
    board_audio_privacy_saved_t saved;
    int saves;
} store_memory;

static board_audio_privacy_load_t store_load(void *context, board_audio_privacy_saved_t *saved)
{
    (void) context;
    *saved = store_memory.saved;
    return store_memory.loaded;
}

static void store_save(void *context, const board_audio_privacy_saved_t *saved)
{
    (void) context;
    store_memory.saved = *saved;
    store_memory.loaded = BOARD_AUDIO_PRIVACY_STORED;
    store_memory.saves++;
}

static void privacy_cases(void)
{
    const board_audio_privacy_store_t store = {.load = store_load, .save = store_save};
    esp_err_t result;
    reset();
    store_memory.loaded = BOARD_AUDIO_PRIVACY_NOTHING_STORED;
    store_memory.saves = 0;
    board_audio_t *audio = open_with_store(board_audio_for_board("m5stack-tab5"), &store, &result);
    CHECK(board_audio_privacy_state(audio) == BOARD_AUDIO_PRIVACY_OFF && !board_audio_microphone_allowed(audio), "microphones are off until the user allows them");
    CHECK(board_audio_capture_start(audio) == ESP_ERR_NOT_ALLOWED && line_count("indicator on") == 0, "a board not allowed refuses to start and lights nothing");
    board_audio_microphone_allow(audio, true);
    CHECK(board_audio_privacy_state(audio) == BOARD_AUDIO_PRIVACY_IDLE && store_memory.saves == 1 && store_memory.saved.allowed, "allowing is saved once");
    board_audio_microphone_allow(audio, true);
    CHECK(store_memory.saves == 1, "an unchanged choice is not saved again");
    board_audio_capture_start(audio);
    CHECK(board_audio_privacy_state(audio) == BOARD_AUDIO_PRIVACY_LISTENING, "the sign says listening while the ADC runs");
    board_audio_microphone_mute(audio, true);
    CHECK(board_audio_privacy_state(audio) == BOARD_AUDIO_PRIVACY_MUTED && !board_audio_capture_active(audio) && store_memory.saved.muted, "muting stops capture and is saved");
    board_audio_close(audio);
    audio = open_with_store(board_audio_for_board("m5stack-tab5"), &store, &result);
    CHECK(board_audio_microphone_muted(audio) && board_audio_microphone_allowed(audio) && board_audio_capture_start(audio) == ESP_ERR_NOT_ALLOWED,
          "after a reboot the mute holds");
    board_audio_microphone_mute(audio, false);
    board_audio_microphone_allow(audio, false);
    CHECK(board_audio_privacy_state(audio) == BOARD_AUDIO_PRIVACY_OFF && !board_audio_capture_active(audio), "switching microphones off ends capture");
    board_audio_close(audio);
    store_memory.loaded = BOARD_AUDIO_PRIVACY_UNREADABLE;
    store_memory.saved = (board_audio_privacy_saved_t) {.allowed = true, .muted = false};
    audio = open_with_store(board_audio_for_board("m5stack-tab5"), &store, &result);
    CHECK(!board_audio_microphone_allowed(audio) && board_audio_microphone_muted(audio), "what cannot be read leaves them off and muted");
    board_audio_close(audio);
}

/* Start and stop on an open PDM board: the sign, then power, then the decoder in one 16 kHz slot; off in the reverse order. */
static void pdm_capture_order_check(board_audio_t *audio)
{
    size_t opened = trace_length;
    CHECK(board_audio_capture_start(audio) == ESP_OK && microphone_powered, "capture powers the microphone");
    size_t indicated = line_find("indicator on", opened), powered = line_find("microphone power on", opened), running = line_find("i2s receive on", opened);
    CHECK(indicated < powered && powered < running && running != SIZE_MAX, "the sign, then power, then the decoder");
    CHECK(line_find("i2s receive format 16 bit 1 channels mask 0x1 16000 Hz mclk x0", opened) != SIZE_MAX, "one 16 kHz slot");
    int16_t block[320];
    CHECK(board_audio_capture_read(audio, block, 320) == ESP_OK && block[0] == 1000 && block[7] == 1007 && block[319] == 1007, "the one slot as it comes");
    size_t stopping = trace_length;
    board_audio_capture_stop(audio);
    size_t stopped = line_find("i2s receive off", stopping), unpowered = line_find("microphone power off", stopping), dark = line_find("indicator off", stopping);
    CHECK(stopped < unpowered && unpowered < dark && dark != SIZE_MAX && !microphone_powered, "the decoder, then power, then the sign go off");
}

/* The reTerminal Sticky's PDM microphone behind its power switch, allowed: power and the decoder follow capture. */
static void pdm_switched_cases(void)
{
    board_audio_wiring_t wiring = *board_audio_for_board("seeed_reterminal_sticky");
    wiring.allowed_at_start = 1;
    reset();
    esp_err_t result;
    board_audio_t *audio = open_with(&wiring, &result);
    CHECK(result == ESP_OK && audio, "the PDM microphone opens with no register bus");
    if (!audio) {
        return;
    }
    CHECK(!microphone_powered && !strncmp(trace, "microphone power off\n", 21), "the microphone is unpowered first thing after open");
    CHECK(!strstr(trace, "i2c ") && !strstr(trace, "amplifier") && !strstr(trace, "i2s receive on"), "no bus, no amplifier, no decoder after open");
    pdm_capture_order_check(audio);
    CHECK(board_audio_play_tone(audio, 440, 20, 40) == ESP_ERR_NOT_SUPPORTED && !microphone_powered, "no speaker to play on, and the microphone stays off");
    board_audio_capture_start(audio);
    board_audio_microphone_mute(audio, true);
    CHECK(!microphone_powered && !board_audio_capture_active(audio), "mute cuts the microphone's power");
    board_audio_microphone_mute(audio, false);
    board_audio_capture_start(audio);
    board_audio_close(audio);
    CHECK(!microphone_powered && closed_count == 1, "close leaves the microphone unpowered");
}

/* A PDM microphone with no switch: the layer must never call one. */
static void pdm_unswitched_cases(void)
{
    reset();
    board_audio_platform_t platform = platform_new();
    platform.microphone_power_set = NULL;
    board_audio_wiring_t wiring = *board_audio_for_board("seeed_reterminal_sticky");
    wiring.allowed_at_start = 1, wiring.microphone_power_pin = -1;
    board_audio_config_t config = {.wiring = &wiring, .indicator = indicator};
    board_audio_t *audio = NULL;
    int16_t block[320];
    CHECK(board_audio_open_on(&config, &platform, &audio) == ESP_OK && board_audio_capture_start(audio) == ESP_OK
          && board_audio_capture_read(audio, block, 320) == ESP_OK, "a PDM microphone with no switch captures");
    board_audio_close(audio);
    CHECK(!strstr(trace, "microphone power"), "and no switch is touched");
}

/* The E32R40T: the chip's DAC is the data path, no part is addressed, the volume is esp_codec_dev's software scale. */
static void dac_cases(void)
{
    reset();
    esp_err_t result;
    board_audio_t *audio = open_with(board_audio_for_board("hosyond_esp32_32e_e32r40t"), &result);
    CHECK(result == ESP_OK && audio, "a DAC speaker opens with no part on a bus");
    CHECK(!strcmp(trace, "amplifier off\n") && controls_opened == 0, "open drives the amplifier off and addresses nothing");
    CHECK(board_audio_capture_start(audio) == ESP_ERR_NOT_SUPPORTED && line_count("indicator on") == 0, "no microphones, no sign");
    CHECK(board_audio_play_tone(audio, 1000, 40, 100) == ESP_OK, "a tone plays");
    size_t on = line_find("amplifier on", 0), first = line_find("i2s transmit first write, amplifier on", 0);
    CHECK(line_find("i2s transmit format 16 bit 2 channels mask 0x0 16000 Hz mclk x0", 0) != SIZE_MAX, "16-bit stereo at the row's 16 kHz");
    CHECK(on != SIZE_MAX && first != SIZE_MAX && on < first, "the amplifier is on before the first sample");
    CHECK(line_find("i2s transmit off", 0) < line_find("amplifier off", on == SIZE_MAX ? 0 : on) && !amplifier_is_on, "the DAC stops before the amplifier is cut");
    board_audio_close(audio);
    CHECK(closed_count == 1 && !amplifier_is_on && lock_depth == 0, "close: the platform once, the amplifier off");
    int peak[2];
    for (int volume_index = 0; volume_index < 2; volume_index++) {   /* each on a fresh open: a volume change ramps over 50 ms */
        audio = open_with(board_audio_for_board("hosyond_esp32_32e_e32r40t"), &result);
        written_peak = 0;
        board_audio_play_tone(audio, 1000, 400, volume_index ? 100 : 40);
        peak[volume_index] = written_peak;
        board_audio_close(audio);
    }
    CHECK(peak[1] > 15000 && peak[0] > peak[1] / 10 && peak[0] < peak[1] / 6, "volume 40 is 18 dB under 100: the 30 dB software scale");
}

/* A codec-less I2S amplifier: no register written, 16-bit stereo at the row's rate, the enable line around the play, the default 50 dB volume span. */
static void plain_cases(void)
{
    board_audio_wiring_t wiring;
    char reason[BOARD_AUDIO_REASON_MAX];
    CHECK(board_audio_line_parse("acodec=i2s ai2s=-1,22,21,23,-1 aampg=30:0", &wiring, reason, sizeof reason) == 0, "the line parses");
    reset();
    esp_err_t result;
    board_audio_t *audio = open_with(&wiring, &result);
    CHECK(result == ESP_OK && audio, "a plain I2S amplifier opens with nothing on a bus");
    CHECK(!strcmp(trace, "amplifier off\n") && controls_opened == 0, "open drives the switch off and addresses nothing");
    CHECK(board_audio_capture_start(audio) == ESP_ERR_NOT_SUPPORTED && line_count("indicator on") == 0, "no microphones, no sign");
    CHECK(board_audio_play_tone(audio, 440, 40, 40) == ESP_OK, "a tone plays");
    size_t on = line_find("amplifier on", 0), first = line_find("i2s transmit first write, amplifier on", 0);
    CHECK(on != SIZE_MAX && first != SIZE_MAX && on < first, "the switch is on before the first sample");
    CHECK(line_find("i2s transmit format 16 bit 2 channels mask 0x0 16000 Hz mclk x0", 0) != SIZE_MAX, "16-bit stereo at 16 kHz");
    CHECK(line_find("i2s transmit off", 0) < line_find("amplifier off", on == SIZE_MAX ? 0 : on) && !amplifier_is_on, "the lines stop before the switch is cut");
    board_audio_close(audio);
    CHECK(closed_count == 1 && !amplifier_is_on && lock_depth == 0 && controls_opened == 0, "close: the platform once, the switch off, no part ever addressed");
    int peak[2];
    for (int volume_index = 0; volume_index < 2; volume_index++) {   /* each on a fresh open: a volume change ramps over 50 ms */
        reset();
        audio = open_with(board_audio_for_board("esp32_8048s070c"), &result);
        written_peak = 0;
        board_audio_play_tone(audio, 1000, 400, volume_index ? 100 : 40);
        peak[volume_index] = written_peak;
        board_audio_close(audio);
    }
    CHECK(line_count("amplifier on") + line_count("amplifier off") == 0, "a strapped amplifier has no switch to drive");
    CHECK(peak[1] > 15000 && peak[0] > peak[1] / 50 && peak[0] < peak[1] / 20, "volume 40 is 30 dB under 100: esp_codec_dev's default span");
}

/* A board's row with microphones allowed. */
static board_audio_wiring_t allowed(const char *board)
{
    board_audio_wiring_t wiring = *board_audio_for_board(board);
    wiring.allowed_at_start = 1;
    return wiring;
}

/* One ES8311 for speaker and microphone: one bus, the amplifier for plays only, the left slot captured. */
static void es8311_shared_cases(void)
{
    esp_err_t result;
    board_audio_wiring_t wiring = allowed("jc8012p4a1");
    reset();
    board_audio_t *audio = open_with(&wiring, &result);
    CHECK(result == ESP_OK && audio && controls_opened == 1, "one ES8311 for speaker and microphone opens one register bus");
    CHECK(!strncmp(trace, "amplifier off\n", 14), "the amplifier is off before the ES8311 is touched");
    CHECK(last_register_value("i2c 0x18 write 0x44 = ") == 0x08, "no DAC loopback on the right slot: the row names no reference");
    CHECK(line_find("i2c 0x18 write 0x01 = 0x3f", 0) != SIZE_MAX && line_find("i2c 0x18 write 0x01 = 0xbf", 0) == SIZE_MAX, "MCLK is the clock: the row wires one");
    board_audio_play_tone(audio, 440, 40, 40);
    size_t on = line_find("amplifier on", 0), first = line_find("i2s transmit first write, amplifier on", 0);
    CHECK(on != SIZE_MAX && first != SIZE_MAX && on < first && !amplifier_is_on, "the amplifier is on for the play only");
    int16_t block[320];
    CHECK(board_audio_capture_start(audio) == ESP_OK && board_audio_capture_read(audio, block, 320) == ESP_OK, "the ES8311's ADC captures");
    CHECK(line_find("i2s receive format 16 bit 2 channels mask 0x3 16000 Hz mclk x0", 0) != SIZE_MAX, "a two-slot frame at 16 kHz");
    CHECK(block[0] == 1000 && block[7] == 1007 && block[319] == 1007, "the left slot alone, as it comes");
    size_t running = trace_length;
    board_audio_play_chime(audio, 40);
    CHECK(board_audio_capture_active(audio) && line_find("i2s receive on", running) != SIZE_MAX, "a play pauses the shared part's capture and resumes it");
    board_audio_close(audio);
    CHECK(closed_count == 1 && !amplifier_is_on, "close: the platform once (the shared part deleted once), the amplifier off");
}

/* The other ES8311 forms: absent, clocked from BCLK, the microphone alone. */
static void es8311_variant_cases(void)
{
    esp_err_t result;
    board_audio_t *audio;
    board_audio_wiring_t wiring = allowed("jc8012p4a1");
    reset();
    absent_address = 0x18;
    CHECK(!open_with(&wiring, &result) && result == ESP_ERR_NOT_FOUND && closed_count == 1, "an ES8311 that does not answer fails the open");

    board_audio_wiring_t clocked = wiring;
    clocked.i2s[0] = -1;
    reset();
    audio = open_with(&clocked, &result);
    CHECK(audio && line_find("i2c 0x18 write 0x01 = 0xbf", 0) != SIZE_MAX, "no MCLK line: the ES8311 clocks from BCLK");
    board_audio_close(audio);

    board_audio_wiring_t adc_only = wiring;
    adc_only.codec[0] = '\0';
    reset();
    audio = open_with(&adc_only, &result);
    CHECK(audio && controls_opened == 1 && board_audio_play_tone(audio, 440, 20, 40) == ESP_ERR_NOT_SUPPORTED, "an ES8311 for the microphone alone");
    CHECK(board_audio_capture_start(audio) == ESP_OK, "it captures");
    board_audio_close(audio);
}

/* An ES8311 beside an ES7210, and parts with no driver here. */
static void es8311_pair_cases(void)
{
    esp_err_t result;
    int16_t block[320];
    board_audio_wiring_t pair = allowed("waveshare_esp32_p4_wifi6_touch_lcd_10_1");
    reset();
    board_audio_t *audio = open_with(&pair, &result);
    CHECK(audio && controls_opened == 2 && board_audio_capture_start(audio) == ESP_OK && board_audio_capture_read(audio, block, 320) == ESP_OK,
          "an ES8311 beside an ES7210: two parts, four-slot capture");
    CHECK(block[0] == 2000 && block[7] == 2007, "the mean of slots 0 and 2");
    board_audio_close(audio);

    board_audio_wiring_t wiring = allowed("jc8012p4a1"), unknown = wiring;
    strcpy(unknown.codec, "es9999");
    reset();
    CHECK(!open_with(&unknown, &result) && result == ESP_ERR_NOT_SUPPORTED && controls_opened == 0, "a codec with no driver here is refused before the bus is touched");
    unknown = wiring;
    strcpy(unknown.microphone, "es9999");
    strcpy(unknown.codec, "es8388");
    reset();
    CHECK(!open_with(&unknown, &result) && result == ESP_ERR_NOT_SUPPORTED, "so is a microphone part");
}

void core_cases(void)
{
    es8311_shared_cases();
    es8311_variant_cases();
    es8311_pair_cases();
    dac_cases();
    plain_cases();
    order_cases();
    capture_cases();
    mute_cases();
    play_pause_cases();
    downsample_cases();
    absent_cases();
    privacy_cases();
    pdm_switched_cases();
    pdm_unswitched_cases();
}
