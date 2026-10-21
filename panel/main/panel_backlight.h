/* @req UI-120 @req HW-180 @req DEV-47. The panel's one backlight level (panel_brightness.h) on a board that dims, wired to the
 * display, flash and the presence watcher. Everything is inert on a board that does not. */
#pragma once

#include <stdbool.h>

/* Before the first frame: the level flash holds, shown. Once the display is up and its backlight dark. */
void panel_backlight_boot(void);
/* Whether this board dims, and the person's level (1-100), -1 where it does not. Any task. */
bool panel_backlight_dims(void);
int  panel_backlight_level(void);
/* Another task asks for a level; the UI task applies it on its next pass. False for a level outside 1-100 or a board that does not dim. */
bool panel_backlight_ask(int level);
/* UI task: the level at once. */
bool panel_backlight_set(int level);
/* UI task: the panel is dim (a third of the level) or not. */
void panel_backlight_dim(bool dim);
/* UI task, every pass: applies an asked level and writes the stored one when it is due. */
void panel_backlight_service(void);
/* Before a restart the panel planned. */
void panel_backlight_flush(void);
