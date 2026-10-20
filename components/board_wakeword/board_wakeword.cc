/* @req AUD-2 @req AUD-3. See board_wakeword.h. The tensor contract and front-end settings are microWakeWord's own: a change here is a front end no model was trained on. */
extern "C" {
#include "board_wakeword.h"
}

#include <new>
#include <string.h>

extern "C" {
#include "frontend.h"
#include "frontend_util.h"
}
#include "tensorflow/lite/micro/micro_allocator.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace {

constexpr int kFeatureCount = 40;
constexpr int kVariableArenaBytes = 2048;   /* the table of resource variables is 20 x 40 B; the states themselves are in the model arena */
constexpr int kVariableCount = 20;
constexpr int kWarmupSteps = 33;   /* about a second: the front end's noise estimate and the model's streaming state settle */

/* Front-end output, about 0..670, to the model's int8 input: (x / 25.6 / 26 * 256) - 128. */
int8_t quantize(uint16_t feature)
{
    int32_t value = ((int32_t) feature * 256 + 333) / 666 - 128;
    return (int8_t) (value < -128 ? -128 : value > 127 ? 127 : value);
}

}  // namespace

struct board_wakeword {
    FrontendState frontend;
    alignas(16) uint8_t variable_arena[kVariableArenaBytes];
    tflite::MicroMutableOpResolver<20> resolver;
    tflite::MicroAllocator *allocator;
    tflite::MicroResourceVariables *variables;
    tflite::MicroInterpreter *interpreter;
    size_t arena_used;
    int stride, filled, window, score_next, warmup_left, quiet_left, quiet_steps;
    uint8_t cutoff, peak;
    uint8_t scores[BOARD_WAKEWORD_WINDOW_MAX];
};

static bool ops_add(tflite::MicroMutableOpResolver<20> &resolver)
{
    return resolver.AddCallOnce() == kTfLiteOk && resolver.AddVarHandle() == kTfLiteOk && resolver.AddReshape() == kTfLiteOk
           && resolver.AddReadVariable() == kTfLiteOk && resolver.AddStridedSlice() == kTfLiteOk
           && resolver.AddConcatenation() == kTfLiteOk && resolver.AddAssignVariable() == kTfLiteOk
           && resolver.AddConv2D() == kTfLiteOk && resolver.AddMul() == kTfLiteOk && resolver.AddAdd() == kTfLiteOk
           && resolver.AddMean() == kTfLiteOk && resolver.AddFullyConnected() == kTfLiteOk
           && resolver.AddLogistic() == kTfLiteOk && resolver.AddQuantize() == kTfLiteOk
           && resolver.AddDepthwiseConv2D() == kTfLiteOk && resolver.AddAveragePool2D() == kTfLiteOk
           && resolver.AddMaxPool2D() == kTfLiteOk && resolver.AddPad() == kTfLiteOk && resolver.AddPack() == kTfLiteOk
           && resolver.AddSplitV() == kTfLiteOk;
}

static bool frontend_start(FrontendState *state)
{
    FrontendConfig config;
    FrontendFillConfigWithDefaults(&config);
    config.window.size_ms = 30;
    config.window.step_size_ms = 10;
    config.filterbank.num_channels = kFeatureCount;
    config.filterbank.lower_band_limit = 125.0f;
    config.filterbank.upper_band_limit = 7500.0f;
    config.noise_reduction.smoothing_bits = 10;
    config.noise_reduction.even_smoothing = 0.025f;
    config.noise_reduction.odd_smoothing = 0.06f;
    config.noise_reduction.min_signal_remaining = 0.05f;
    config.pcan_gain_control.enable_pcan = 1;
    config.pcan_gain_control.strength = 0.95f;
    config.pcan_gain_control.offset = 80.0f;
    config.pcan_gain_control.gain_bits = 21;
    config.log_scale.enable_log = 1;
    config.log_scale.scale_shift = 6;
    return FrontendPopulateState(&config, state, BOARD_WAKEWORD_RATE_HZ) != 0;
}

void board_wakeword_reset(board_wakeword_t *engine)
{
    FrontendReset(&engine->frontend);
    memset(engine->scores, 0, sizeof engine->scores);
    engine->score_next = engine->filled = engine->quiet_left = 0;
    engine->warmup_left = kWarmupSteps;
    engine->peak = 0;
    TfLiteTensor *input = engine->interpreter->input(0);
    memset(input->data.int8, -128, (size_t) input->bytes);
    engine->variables->ResetAll();
}

board_wakeword_t *board_wakeword_open(const board_wakeword_config_t *config)
{
    if (!config || !config->model || !config->arena || config->window < 1 || config->window > BOARD_WAKEWORD_WINDOW_MAX) {
        return nullptr;
    }
    const tflite::Model *model = tflite::GetModel(config->model);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        return nullptr;
    }
    board_wakeword_t *engine = new (std::nothrow) board_wakeword_t();
    if (!engine) {
        return nullptr;
    }
    memset(&engine->frontend, 0, sizeof engine->frontend);
    engine->interpreter = nullptr;
    engine->window = config->window;
    engine->cutoff = config->cutoff;
    engine->quiet_steps = config->quiet_after_ms / BOARD_WAKEWORD_STEP_MS;
    engine->allocator = tflite::MicroAllocator::Create(engine->variable_arena, kVariableArenaBytes);
    engine->variables = engine->allocator ? tflite::MicroResourceVariables::Create(engine->allocator, kVariableCount) : nullptr;
    bool ready = engine->variables && ops_add(engine->resolver) && frontend_start(&engine->frontend);
    if (ready) {
        engine->interpreter = new (std::nothrow) tflite::MicroInterpreter(model, engine->resolver, config->arena,
                                                                          config->arena_bytes, engine->variables);
        ready = engine->interpreter && engine->interpreter->AllocateTensors() == kTfLiteOk;
    }
    TfLiteTensor *input = ready ? engine->interpreter->input(0) : nullptr;
    TfLiteTensor *output = ready ? engine->interpreter->output(0) : nullptr;
    ready = ready && input->type == kTfLiteInt8 && input->dims->size == 3 && input->dims->data[0] == 1
            && input->dims->data[2] == kFeatureCount && output->type == kTfLiteUInt8 && output->dims->size == 2
            && output->dims->data[0] == 1 && output->dims->data[1] == 1;
    if (!ready) {
        board_wakeword_close(engine);
        return nullptr;
    }
    engine->stride = input->dims->data[1];
    engine->arena_used = engine->interpreter->arena_used_bytes();
    board_wakeword_reset(engine);
    return engine;
}

void board_wakeword_close(board_wakeword_t *engine)
{
    if (engine) {
        FrontendFreeStateContents(&engine->frontend);
        delete engine->interpreter;
        delete engine;
    }
}

/* One inference's score into the window; true when the window's mean passes the cutoff outside warm-up and the quiet time. */
static bool score_take(board_wakeword_t *engine, uint8_t score, board_wakeword_event_t *event)
{
    engine->scores[engine->score_next] = score;
    engine->score_next = (engine->score_next + 1) % engine->window;
    if (engine->warmup_left > 0) {
        engine->warmup_left--;
        return false;
    }
    unsigned sum = 0;
    uint8_t largest = 0;
    for (int slot = 0; slot < engine->window; slot++) {
        sum += engine->scores[slot];
        largest = engine->scores[slot] > largest ? engine->scores[slot] : largest;
    }
    uint8_t mean = (uint8_t) (sum / (unsigned) engine->window);
    engine->peak = mean > engine->peak ? mean : engine->peak;
    if (engine->quiet_left > 0) {
        engine->quiet_left--;
        return false;
    }
    if (sum <= (unsigned) engine->cutoff * (unsigned) engine->window) {
        return false;
    }
    engine->quiet_left = engine->quiet_steps;
    memset(engine->scores, 0, sizeof engine->scores);
    event->score_mean = mean;
    event->score_peak = largest;
    return true;
}

bool board_wakeword_feed(board_wakeword_t *engine, const int16_t *samples, size_t count, board_wakeword_event_t *event)
{
    TfLiteTensor *input = engine->interpreter->input(0);
    bool detected = false;
    for (size_t offset = 0; offset < count;) {
        size_t consumed = 0;
        FrontendOutput features = FrontendProcessSamples(&engine->frontend, samples + offset, count - offset, &consumed);
        offset += consumed;
        if (features.size != (size_t) kFeatureCount) {
            continue;
        }
        int8_t *slot = input->data.int8 + engine->filled * kFeatureCount;
        for (int channel = 0; channel < kFeatureCount; channel++) {
            slot[channel] = quantize(features.values[channel]);
        }
        if (++engine->filled < engine->stride) {
            continue;
        }
        engine->filled = 0;
        if (engine->interpreter->Invoke() != kTfLiteOk) {
            continue;
        }
        board_wakeword_event_t found;
        if (score_take(engine, engine->interpreter->output(0)->data.uint8[0], &found) && !detected) {
            detected = true;
            *event = found;
        }
    }
    return detected;
}

uint8_t board_wakeword_peak(const board_wakeword_t *engine)
{
    return engine->peak;
}

size_t board_wakeword_arena_used(const board_wakeword_t *engine)
{
    return engine->arena_used;
}
