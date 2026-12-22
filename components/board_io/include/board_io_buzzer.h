/* @req HW-226. A buzzer on a GPIO sounded as a square wave on LEDC timer 2, channel 2; linked only with CONFIG_BOARD_IO_BUZZER. */
#pragma once

#include <stdbool.h>

#define BOARD_IO_BUZZER_HZ_MIN 100     /* LEDC's 10-bit divider reaches it from an 80 MHz clock */
#define BOARD_IO_BUZZER_HZ_MAX 10000

/* The buzzer on `pin`, on at `level`, sounds `frequency` (BOARD_IO_BUZZER_HZ_MIN..MAX) at half duty, or is silent for 0; the
 * first call takes the timer and the channel and holds the pin silent first. False when LEDC refuses. */
bool board_io_buzzer_sound(int pin, int level, unsigned frequency);
