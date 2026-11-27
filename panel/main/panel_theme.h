#pragma once
/* The person's theme choice on this panel: read at boot, written on a pick, and the local minute handed to the theme
 * as it turns (theme_choice.h decides, plug_view.c wears it). UI task only. @req UI-194 */
#include <stdbool.h>

#include "theme_choice.h"

/* The stored choice worn before the first frame; nothing stored wears nothing new. */
void panel_theme_start(void);
/* Worn at once and stored when it differs from the one held; false when flash refused it, the glass wearing it until the next boot. */
bool panel_theme_pick(const theme_choice_t *choice);
/* Every UI pass: a no-op until the wall clock's minute turns. */
void panel_theme_service(void);
