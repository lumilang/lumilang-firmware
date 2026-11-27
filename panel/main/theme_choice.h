#pragma once
/* @req UI-194
 *
 * Which look the panel wears and whether it is light or dark: by the server, by hand, by the sun or by a schedule.
 * Pure: no clock, flash or LumiLang call, so the host test drives every boundary. plug_view.c applies the answer.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lumilang_theme.h"

typedef enum {
    THEME_BY_SERVER = 0,   /* the server's mode, else the panel's own: what a panel did before the picker */
    THEME_LIGHT,
    THEME_DARK,
    THEME_BY_SUN,          /* light from the sun's rise to its set */
    THEME_BY_SCHEDULE,     /* dark from `dark_from` to `light_from` */
} theme_mode_t;

#define THEME_NO_MINUTE 0xFFFFu   /* a time not known: no sun times yet, or no clock */
#define THEME_LOOK_MAX 16         /* lumilang_theme_cfg_t's direction */
#define THEME_TEXT_MAX 40         /* the stored line at its longest: look, mode, two times */

typedef struct {
    char look[THEME_LOOK_MAX];   /* a direction of lumilang/theme.json, "" for the panel's own */
    theme_mode_t mode;
    uint16_t dark_from, light_from;   /* minutes after midnight, local time */
} theme_choice_t;

/* What the last theme message from the server said about the mode. */
typedef struct {
    bool has_mode;
    lumilang_mode_t mode;
    uint16_t sunrise, sunset;   /* THEME_NO_MINUTE until a message carried `sun` */
} theme_server_t;

/* The choice nothing stored: the server's mode, the panel's own look, dark from 22:00 to 07:00 when scheduled. */
theme_choice_t theme_choice_default(void);

/* The mode to show at `minute` (0..1439, or THEME_NO_MINUTE with no clock): `own` is the panel's own mode, `current`
 * the one on the glass, kept while the choice cannot be decided. */
lumilang_mode_t theme_choice_mode(const theme_choice_t *choice, const theme_server_t *server, uint16_t minute,
                               lumilang_mode_t own, lumilang_mode_t current);

/* Whether the server's colours fit the mode on the glass: they were chosen for the mode it named, if it named one. */
bool theme_server_colours_fit(const theme_server_t *server, lumilang_mode_t shown);

/* "HH:MM" or "H:MM", 00:00 to 23:59, into minutes; false for anything else. */
bool theme_minutes_read(const char *text, uint16_t *minutes);
void theme_minutes_write(uint16_t minutes, char out[6]);

/* The mode's word on the settings sheet and in flash: server, light, dark, sun, schedule. */
const char *theme_mode_name(theme_mode_t mode);
bool theme_mode_read(const char *word, theme_mode_t *mode);

/* The stored line, "look,mode,HH:MM,HH:MM"; reading refuses a line it cannot take whole and leaves `choice` as it was. */
bool theme_choice_read(const char *text, theme_choice_t *choice);
void theme_choice_write(const theme_choice_t *choice, char *out, size_t room);
