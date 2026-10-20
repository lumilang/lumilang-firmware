/* @req AUD-2 @req AUD-3 @req AUD-4. See board_wakeword_listener.h. */
#include "board_wakeword_listener.h"

esp_err_t board_wakeword_listener_step(const board_wakeword_listener_t *listener, int16_t *block, size_t count)
{
    esp_err_t error = listener->read(listener->context, block, count);
    board_wakeword_event_t event;
    if (error != ESP_OK || !listener->detect(listener->context, block, count, &event)) {
        return error;
    }
    if (board_audio_privacy_event_allowed(listener->state(listener->context))) {
        listener->on_wake(listener->context, &event);
    }
    listener->reset(listener->context);   /* the callback may play the chime, and the engine must not hear it as a word */
    return ESP_OK;
}
