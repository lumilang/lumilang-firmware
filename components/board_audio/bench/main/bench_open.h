/* @req AUD-1. The bench apps' shared start. */
#pragma once

#include "board_audio.h"

/* BENCH_BOARD's audio opened with its microphone sign logged (the screen's sign in a product); NULL, said in the log, when it did not open. */
board_audio_t *bench_open_audio(void);
