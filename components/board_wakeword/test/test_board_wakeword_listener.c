/* @req AUD-2 @req AUD-3 @req AUD-4. The listener over fakes: when a block's detection reaches the wake callback, when it is dropped, and that the detector is reset after either. */
#include <stdio.h>
#include <string.h>

#include "board_wakeword_listener.h"

static int failures;
#define CHECK(condition, what) do { if (!(condition)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, what); failures++; } } while (0)

static struct {
    esp_err_t read_result;
    bool detects;
    board_audio_privacy_state_t state;
    int reads, detects_called, resets, wakes;
    uint8_t last_mean;
} fake;

static esp_err_t fake_read(void *context, int16_t *mono, size_t count)
{
    (void) context;
    memset(mono, 0, count * sizeof *mono);
    fake.reads++;
    return fake.read_result;
}

static bool fake_detect(void *context, const int16_t *mono, size_t count, board_wakeword_event_t *event)
{
    (void) context; (void) mono; (void) count;
    fake.detects_called++;
    event->score_mean = 250;
    event->score_peak = 255;
    return fake.detects;
}

static void fake_reset(void *context) { (void) context; fake.resets++; }
static board_audio_privacy_state_t fake_state(void *context) { (void) context; return fake.state; }
static void fake_on_wake(void *context, const board_wakeword_event_t *event) { (void) context; fake.wakes++; fake.last_mean = event->score_mean; }

static esp_err_t step(esp_err_t read_result, bool detects, board_audio_privacy_state_t state)
{
    const board_wakeword_listener_t listener = {.read = fake_read, .detect = fake_detect, .reset = fake_reset, .state = fake_state, .on_wake = fake_on_wake};
    int16_t block[8];
    memset(&fake, 0, sizeof fake);
    fake.read_result = read_result;
    fake.detects = detects;
    fake.state = state;
    return board_wakeword_listener_step(&listener, block, 8);
}

int main(void)
{
    CHECK(step(ESP_OK, true, BOARD_AUDIO_PRIVACY_LISTENING) == ESP_OK && fake.wakes == 1 && fake.last_mean == 250 && fake.resets == 1, "a detection while listening wakes once and resets");
    CHECK(step(ESP_OK, true, BOARD_AUDIO_PRIVACY_IDLE) == ESP_OK && fake.wakes == 1, "a detection in idle also wakes");
    CHECK(step(ESP_OK, true, BOARD_AUDIO_PRIVACY_MUTED) == ESP_OK && fake.wakes == 0 && fake.resets == 1, "a detection while muted is dropped, and the detector forgets");
    CHECK(step(ESP_OK, true, BOARD_AUDIO_PRIVACY_OFF) == ESP_OK && fake.wakes == 0 && fake.resets == 1, "a detection while microphones are off is dropped");
    CHECK(step(ESP_OK, false, BOARD_AUDIO_PRIVACY_LISTENING) == ESP_OK && fake.wakes == 0 && fake.resets == 0 && fake.detects_called == 1, "no detection, nothing happens");
    CHECK(step(ESP_ERR_INVALID_STATE, true, BOARD_AUDIO_PRIVACY_LISTENING) == ESP_ERR_INVALID_STATE && fake.detects_called == 0 && fake.wakes == 0,
          "a failed read feeds nothing to the detector and says why");
    printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures != 0;
}
