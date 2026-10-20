/* @req AUD-3. See board_audio_privacy.h. */
#include "board_audio_privacy.h"

board_audio_privacy_saved_t board_audio_privacy_initial(board_audio_privacy_load_t loaded, board_audio_privacy_saved_t stored, bool allowed_at_start)
{
    switch (loaded) {
    case BOARD_AUDIO_PRIVACY_STORED:
        return stored;
    case BOARD_AUDIO_PRIVACY_NOTHING_STORED:
        return (board_audio_privacy_saved_t) {.allowed = allowed_at_start, .muted = false};
    default:
        return (board_audio_privacy_saved_t) {.allowed = false, .muted = true};
    }
}

board_audio_privacy_state_t board_audio_privacy_state_of(board_audio_privacy_saved_t choices, bool capturing)
{
    if (!choices.allowed) {
        return BOARD_AUDIO_PRIVACY_OFF;
    }
    if (choices.muted) {
        return BOARD_AUDIO_PRIVACY_MUTED;
    }
    return capturing ? BOARD_AUDIO_PRIVACY_LISTENING : BOARD_AUDIO_PRIVACY_IDLE;
}

const char *board_audio_privacy_state_name(board_audio_privacy_state_t state)
{
    static const char *const NAMES[] = {"off", "muted", "idle", "listening"};
    return (unsigned) state < sizeof NAMES / sizeof NAMES[0] ? NAMES[state] : "off";
}

bool board_audio_privacy_event_allowed(board_audio_privacy_state_t state)
{
    return state == BOARD_AUDIO_PRIVACY_IDLE || state == BOARD_AUDIO_PRIVACY_LISTENING;
}
