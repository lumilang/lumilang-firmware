/* @req AUD-1 @req AUD-3 @req AUD-9 @req AUD-7 @req AUD-10. See board_audio.h. Parameters follow esp-bsp m5stack_tab5 f259a6a bsp_audio.c: DAC standard stereo, ADC TDM, both slaves;
 * the ES8311's follow the vendor BSPs its rows cite: slave, MCLK when the row wires one, 5 V amplifier. */
#include <stdlib.h>
#include <string.h>

#include "board_audio.h"
#include "board_audio_platform.h"
#include "board_audio_privacy.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"

static const char *TAG = "board_audio";

#define CHUNK_MS 20
#define MICROPHONE_GAIN_DECIBELS 30.0f
#define PLAY_FRAMES 512   /* stereo frames per write: 2 KiB on the heap, not the caller's stack */

struct board_audio_state {
    board_audio_wiring_t         wiring;
    board_audio_platform_t       platform;
    board_audio_indicator_t      indicator;
    void                        *indicator_context;
    board_audio_privacy_store_t  store;
    board_audio_privacy_saved_t  choices;
    const audio_codec_ctrl_if_t *codec_control, *adc_control;
    const audio_codec_if_t      *codec_part, *adc_part;
    esp_codec_dev_handle_t       speaker, microphones;
    int16_t                     *frames;      /* one capture chunk, every slot */
    int16_t                     *mono_fast;   /* the chunk's microphones mixed, at the codec's 48 kHz; NULL at 16 kHz */
    size_t                       frames_samples;
    board_audio_downsampler_t    downsampler;
    volatile bool                capturing;
};

static esp_err_t amplifier_set(board_audio_t *audio, bool on)
{
    const board_audio_wiring_t *wiring = &audio->wiring;
    return wiring->amplifier_pin < 0 ? ESP_OK : audio->platform.amplifier_set(audio->platform.context, on);
}

/* The microphone's power switch, where the board has one: off outside capture, so nothing can listen while the layer does not. */
static esp_err_t microphone_power_set(board_audio_t *audio, bool on)
{
    return audio->wiring.microphone_power_pin < 0 ? ESP_OK : audio->platform.microphone_power_set(audio->platform.context, on);
}

/* A device over `part`; a NULL part is a PDM microphone, whose samples need no register writes. */
static esp_codec_dev_handle_t device_new(board_audio_t *audio, esp_codec_dev_type_t type, const audio_codec_if_t *part)
{
    esp_codec_dev_cfg_t config = {.dev_type = type, .codec_if = part, .data_if = audio->platform.data};
    return esp_codec_dev_new(&config);
}

/* The ES8311 plays and records through one part: a row whose microphone is the codec's own ADC opens it once, for both. */
static bool es8311_shared(const board_audio_wiring_t *wiring)
{
    return !strcmp(wiring->codec, "es8311") && !strcmp(wiring->microphone, "es8311") && wiring->codec_address == wiring->microphone_address;
}

static const audio_codec_if_t *es8311_new(const board_audio_wiring_t *wiring, const audio_codec_ctrl_if_t *control, esp_codec_dec_work_mode_t mode)
{
    es8311_codec_cfg_t part = {.ctrl_if = control, .codec_mode = mode, .pa_pin = -1, .master_mode = false, .use_mclk = wiring->i2s[0] >= 0,
                               .no_dac_ref = wiring->slot_reference < 0, .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f}};
    return es8311_codec_new(&part);
}

/* A speaker with no part to address, the chip's DAC or an I2S amplifier: esp_codec_dev scales the volume in software. */
static esp_err_t software_speaker_open(board_audio_t *audio, bool dac)
{
    esp_codec_dev_cfg_t config = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .data_if = audio->platform.data};
    audio->speaker = esp_codec_dev_new(&config);
    if (!audio->speaker || !dac) {
        return audio->speaker ? ESP_OK : ESP_ERR_NO_MEM;   /* a 16-bit amplifier keeps the default 50 dB span */
    }
    /* 0 to 100 spans 30 dB, not the default 50: an 8-bit DAC has about 48 dB, and 50 would leave volume 40 two codes high. */
    esp_codec_dev_vol_map_t points[] = {{.vol = 0, .db_value = -30.0f}, {.vol = 100, .db_value = 0.0f}};
    esp_codec_dev_vol_curve_t curve = {.vol_map = points, .count = 2};
    return esp_codec_dev_set_vol_curve(audio->speaker, &curve) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t speaker_open(board_audio_t *audio)
{
    const board_audio_wiring_t *wiring = &audio->wiring;
    if (!wiring->codec[0] && !wiring->dac_pin) {
        return ESP_OK;   /* no speaker */
    }
    bool dac = wiring->dac_pin > 0, plain = !strcmp(wiring->codec, BOARD_AUDIO_PLAIN_I2S);
    if (dac || plain) {
        return software_speaker_open(audio, dac);
    }
    bool es8388 = !strcmp(wiring->codec, "es8388"), es8311 = !strcmp(wiring->codec, "es8311");
    if (!es8388 && !es8311) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    audio->codec_control = audio->platform.control_open(audio->platform.context, wiring->codec_address);
    es8388_codec_cfg_t part = {.ctrl_if = audio->codec_control, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC, .master_mode = false, .pa_pin = -1,
                               .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f}};
    if (audio->codec_control) {
        audio->codec_part = es8388 ? es8388_codec_new(&part)
                                   : es8311_new(wiring, audio->codec_control, es8311_shared(wiring) ? ESP_CODEC_DEV_WORK_MODE_BOTH : ESP_CODEC_DEV_WORK_MODE_DAC);
    }
    audio->speaker = audio->codec_part ? device_new(audio, ESP_CODEC_DEV_TYPE_OUT, audio->codec_part) : NULL;
    return audio->speaker ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_codec_dev_sample_info_t capture_format(const board_audio_t *audio)
{
    int slots = audio->wiring.microphone_slots;
    /* The mask matters: with it 0 no TDM slot is configured. */
    return (esp_codec_dev_sample_info_t) {.bits_per_sample = 16, .channel = (uint8_t) slots, .channel_mask = (uint16_t) ((1u << slots) - 1u),
                                          .sample_rate = (uint32_t) audio->wiring.rate_hz};
}

static esp_err_t microphones_open(board_audio_t *audio)
{
    const board_audio_wiring_t *wiring = &audio->wiring;
    if (board_audio_microphone_is_pdm(wiring)) {
        audio->microphones = device_new(audio, ESP_CODEC_DEV_TYPE_IN, NULL);
        return audio->microphones ? ESP_OK : ESP_ERR_NO_MEM;
    }
    bool es7210 = !strcmp(wiring->microphone, "es7210"), es8311 = !strcmp(wiring->microphone, "es8311");
    if (!es7210 && !es8311) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (es8311_shared(wiring)) {
        audio->adc_part = audio->codec_part;   /* deleted once, as the codec's */
    } else {
        audio->adc_control = audio->platform.control_open(audio->platform.context, wiring->microphone_address);
        es7210_codec_cfg_t part = {.ctrl_if = audio->adc_control, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4};
        if (audio->adc_control) {
            audio->adc_part = es7210 ? es7210_codec_new(&part) : es8311_new(wiring, audio->adc_control, ESP_CODEC_DEV_WORK_MODE_ADC);
        }
    }
    audio->microphones = audio->adc_part ? device_new(audio, ESP_CODEC_DEV_TYPE_IN, audio->adc_part) : NULL;
    esp_codec_dev_sample_info_t format = capture_format(audio);
    /* The driver leaves the ADC configured after creation: one open and close runs its stop sequence, so "off after open" is "off after stop". */
    if (audio->microphones && esp_codec_dev_open(audio->microphones, &format) == ESP_CODEC_DEV_OK) {
        esp_codec_dev_close(audio->microphones);
    } else if (audio->microphones) {
        ESP_LOGW(TAG, "the ADC did not take its stop sequence at open");
    }
    return audio->microphones ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* The capture buffers: one chunk of every slot, and at 48 kHz the mixed chunk the downsampler reads. */
static esp_err_t buffers_allocate(board_audio_t *audio)
{
    const board_audio_wiring_t *wiring = &audio->wiring;
    bool downsampled = wiring->rate_hz == 3 * BOARD_AUDIO_CAPTURE_HZ;
    if (wiring->rate_hz != BOARD_AUDIO_CAPTURE_HZ && !downsampled) {
        return ESP_ERR_NOT_SUPPORTED;   /* capture_read promises 16 kHz and only these two rates reach it */
    }
    size_t chunk_frames = (size_t) wiring->rate_hz * CHUNK_MS / 1000;
    audio->frames_samples = chunk_frames * (size_t) wiring->microphone_slots;
    audio->frames = malloc(audio->frames_samples * sizeof(int16_t));
    audio->mono_fast = downsampled ? malloc(chunk_frames * sizeof(int16_t)) : NULL;
    return audio->frames && (!downsampled || audio->mono_fast) ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t board_audio_open_on(const board_audio_config_t *config, const board_audio_platform_t *platform, board_audio_t **out)
{
    if (!config || !config->wiring || !platform || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    board_audio_t *audio = calloc(1, sizeof *audio);
    if (!audio) {
        audio_codec_delete_data_if(platform->data);
        platform->close(platform->context);
        return ESP_ERR_NO_MEM;
    }
    audio->wiring = *config->wiring;
    audio->platform = *platform;
    audio->indicator = config->indicator;
    audio->indicator_context = config->indicator_context;
    board_audio_privacy_saved_t stored = {0};
    board_audio_privacy_load_t loaded = BOARD_AUDIO_PRIVACY_NOTHING_STORED;
    if (config->store) {
        audio->store = *config->store;
        loaded = audio->store.load(audio->store.context, &stored);
    }
    audio->choices = board_audio_privacy_initial(loaded, stored, audio->wiring.allowed_at_start);
    esp_err_t error = amplifier_set(audio, false);   /* the vendor's own init leaves the amplifier on from boot; here it is off until something plays */
    error = error != ESP_OK ? error : microphone_power_set(audio, false);
    error = error != ESP_OK ? error : speaker_open(audio);
    error = error != ESP_OK || !audio->wiring.microphone[0] ? error : microphones_open(audio);
    error = error != ESP_OK || !audio->wiring.microphone[0] ? error : buffers_allocate(audio);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "audio did not open: %s", esp_err_to_name(error));
        board_audio_close(audio);
        return error;
    }
    *out = audio;
    return ESP_OK;
}

void board_audio_close(board_audio_t *audio)
{
    if (!audio) {
        return;
    }
    board_audio_capture_stop(audio);
    amplifier_set(audio, false);
    microphone_power_set(audio, false);
    esp_codec_dev_delete(audio->speaker);
    esp_codec_dev_delete(audio->microphones);
    audio_codec_delete_codec_if(audio->codec_part);
    if (audio->adc_part != audio->codec_part) {
        audio_codec_delete_codec_if(audio->adc_part);
    }
    audio_codec_delete_ctrl_if(audio->codec_control);
    audio_codec_delete_ctrl_if(audio->adc_control);
    audio_codec_delete_data_if(audio->platform.data);
    audio->platform.close(audio->platform.context);
    free(audio->mono_fast);
    free(audio->frames);
    free(audio);
}

static void indicate(board_audio_t *audio, bool capturing)
{
    if (audio->indicator) {
        audio->indicator(audio->indicator_context, capturing);
    }
}

esp_err_t board_audio_capture_start(board_audio_t *audio)
{
    if (!audio->microphones) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    audio->platform.lock(audio->platform.context);
    esp_err_t error = ESP_OK;
    if (!audio->choices.allowed || audio->choices.muted) {
        error = ESP_ERR_NOT_ALLOWED;
    } else if (!audio->capturing) {
        esp_codec_dev_sample_info_t format = capture_format(audio);
        board_audio_downsampler_reset(&audio->downsampler);
        indicate(audio, true);   /* before the ADC runs, so the screen never lags the microphones */
        error = microphone_power_set(audio, true);
        error = error != ESP_OK ? error : esp_codec_dev_open(audio->microphones, &format) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
        if (error == ESP_OK) {
            esp_codec_dev_set_in_gain(audio->microphones, MICROPHONE_GAIN_DECIBELS);   /* a PDM microphone has no gain to set: refused, ignored */
            audio->capturing = true;
        } else {
            microphone_power_set(audio, false);
            indicate(audio, false);
        }
    }
    audio->platform.unlock(audio->platform.context);
    return error;
}

void board_audio_capture_stop(board_audio_t *audio)
{
    if (!audio->microphones) {
        return;
    }
    audio->platform.lock(audio->platform.context);
    if (audio->capturing) {
        audio->capturing = false;
        esp_codec_dev_close(audio->microphones);
        microphone_power_set(audio, false);
        indicate(audio, false);
    }
    audio->platform.unlock(audio->platform.context);
}

bool board_audio_capture_active(const board_audio_t *audio)
{
    return audio->capturing;
}

esp_err_t board_audio_capture_read(board_audio_t *audio, int16_t *mono, size_t count)
{
    const board_audio_wiring_t *wiring = &audio->wiring;
    size_t ratio = audio->mono_fast ? 3 : 1;
    size_t chunk = audio->frames_samples / (size_t) wiring->microphone_slots / ratio;   /* output samples per read */
    for (size_t done = 0; done < count;) {
        size_t now = count - done < chunk ? count - done : chunk, frames = now * ratio;
        if (!audio->capturing) {
            return ESP_ERR_INVALID_STATE;
        }
        if (esp_codec_dev_read(audio->microphones, audio->frames, (int) (frames * (size_t) wiring->microphone_slots * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
            return ESP_FAIL;
        }
        int16_t *mixed = audio->mono_fast ? audio->mono_fast : mono + done;
        board_audio_tdm_mix(audio->frames, frames, wiring->microphone_slots, wiring->slot_left, wiring->slot_right, mixed);
        if (audio->mono_fast) {
            board_audio_downsample_three(&audio->downsampler, mixed, frames, mono + done);
        }
        done += now;
    }
    return ESP_OK;
}

/* Takes a choice, saves it when it changed, and stops capture the new choice forbids. */
static void choices_set(board_audio_t *audio, board_audio_privacy_saved_t choices)
{
    bool changed = choices.allowed != audio->choices.allowed || choices.muted != audio->choices.muted;
    audio->choices = choices;
    if (!choices.allowed || choices.muted) {
        board_audio_capture_stop(audio);
    }
    if (changed && audio->store.save) {
        audio->store.save(audio->store.context, &choices);
    }
}

void board_audio_microphone_mute(board_audio_t *audio, bool muted)
{
    choices_set(audio, (board_audio_privacy_saved_t) {.allowed = audio->choices.allowed, .muted = muted});
}

bool board_audio_microphone_muted(const board_audio_t *audio)
{
    return audio->choices.muted;
}

void board_audio_microphone_allow(board_audio_t *audio, bool allowed)
{
    choices_set(audio, (board_audio_privacy_saved_t) {.allowed = allowed, .muted = audio->choices.muted});
}

bool board_audio_microphone_allowed(const board_audio_t *audio)
{
    return audio->choices.allowed;
}

board_audio_privacy_state_t board_audio_privacy_state(const board_audio_t *audio)
{
    return board_audio_privacy_state_of(audio->choices, audio->capturing);
}

/* The speaker's samples written in PLAY_FRAMES pieces; the first failure ends it. */
static esp_err_t play_write(board_audio_t *audio, const int16_t *mono, size_t count, int16_t *stereo)
{
    for (size_t done = 0; done < count; done += PLAY_FRAMES) {
        size_t now = count - done < PLAY_FRAMES ? count - done : PLAY_FRAMES;
        board_audio_to_stereo(mono + done, now, stereo);   /* both channels: the Tab5's amplifier hears the left only, other boards both */
        if (esp_codec_dev_write(audio->speaker, stereo, (int) (now * 2 * sizeof(int16_t))) != ESP_CODEC_DEV_OK) {
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t board_audio_play(board_audio_t *audio, const int16_t *mono, size_t count, int volume)
{
    if (!audio->speaker) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    int16_t *stereo = malloc(PLAY_FRAMES * 2 * sizeof(int16_t));
    if (!stereo) {
        return ESP_ERR_NO_MEM;
    }
    /* One I2S port, one pair of clock pins: the DAC's 2-slot clock and the ADC's 4-slot clock cannot both run, so capture pauses for a play. */
    bool resume = audio->capturing;
    board_audio_capture_stop(audio);
    audio->platform.lock(audio->platform.context);
    esp_codec_dev_sample_info_t format = {.bits_per_sample = 16, .channel = 2, .sample_rate = (uint32_t) audio->wiring.rate_hz};
    esp_err_t error = esp_codec_dev_open(audio->speaker, &format) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
    if (error == ESP_OK) {
        esp_codec_dev_set_out_vol(audio->speaker, volume);
        error = amplifier_set(audio, true);
        error = error != ESP_OK ? error : play_write(audio, mono, count, stereo);
    }
    esp_codec_dev_close(audio->speaker);   /* the DAC mutes before the amplifier is cut */
    amplifier_set(audio, false);
    audio->platform.unlock(audio->platform.context);
    free(stereo);
    if (resume) {
        board_audio_capture_start(audio);
    }
    return error;
}

esp_err_t board_audio_play_tone(board_audio_t *audio, unsigned hz, unsigned milliseconds, int volume)
{
    size_t total = (size_t) audio->wiring.rate_hz * milliseconds / 1000;
    int16_t *tone = malloc(total * sizeof(int16_t));
    if (!tone) {
        return ESP_ERR_NO_MEM;
    }
    board_audio_tone_fill(tone, 0, total, total, (unsigned) audio->wiring.rate_hz, hz, 16000);
    esp_err_t error = board_audio_play(audio, tone, total, volume);
    free(tone);
    return error;
}

esp_err_t board_audio_play_chime(board_audio_t *audio, int volume)
{
    size_t total = board_audio_chime_length((unsigned) audio->wiring.rate_hz);
    int16_t *chime = malloc(total * sizeof(int16_t));
    if (!chime) {
        return ESP_ERR_NO_MEM;
    }
    board_audio_chime_fill(chime, 0, total, (unsigned) audio->wiring.rate_hz);
    esp_err_t error = board_audio_play(audio, chime, total, volume);
    free(chime);
    return error;
}
