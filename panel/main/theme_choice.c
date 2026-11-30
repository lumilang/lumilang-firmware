/* @req UI-194 */
#include "theme_choice.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define DAY_MINUTES 1440

static const char *const MODE_NAMES[] = {"server", "light", "dark", "sun", "schedule"};
#define MODE_COUNT ((int) (sizeof MODE_NAMES / sizeof MODE_NAMES[0]))

/* Whether `minute` lies in [from, to), the span running past midnight when `from` is the later; an empty span holds none. */
static bool within(uint16_t minute, uint16_t from, uint16_t to)
{
    return from <= to ? minute >= from && minute < to : minute >= from || minute < to;
}

lumilang_mode_t theme_choice_mode(const theme_choice_t *choice, const theme_server_t *server, uint16_t minute,
                               lumilang_mode_t own, lumilang_mode_t current)
{
    if (choice->mode == THEME_LIGHT) return LUMILANG_MODE_LIGHT;
    if (choice->mode == THEME_DARK) return LUMILANG_MODE_DARK;
    if (choice->mode != THEME_BY_SUN && choice->mode != THEME_BY_SCHEDULE) return server->has_mode ? server->mode : own;
    bool by_sun = choice->mode == THEME_BY_SUN;
    uint16_t from = by_sun ? server->sunrise : choice->dark_from, to = by_sun ? server->sunset : choice->light_from;
    if (minute >= DAY_MINUTES || from >= DAY_MINUTES || to >= DAY_MINUTES) return current;
    return within(minute, from, to) == by_sun ? LUMILANG_MODE_LIGHT : LUMILANG_MODE_DARK;   /* the sun's span is light, the schedule's dark */
}

bool theme_minutes_read(const char *text, uint16_t *minutes)
{
    size_t length = text ? strlen(text) : 0;
    if ((length != 4 && length != 5) || text[length - 3] != ':') return false;
    unsigned hours = 0, minute_part = 0;
    for (size_t at = 0; at < length; at++) {
        if (at == length - 3) continue;
        if (!isdigit((unsigned char) text[at])) return false;
        unsigned *part = at < length - 3 ? &hours : &minute_part;
        *part = *part * 10 + (unsigned) (text[at] - '0');
    }
    if (hours > 23 || minute_part > 59) return false;
    *minutes = (uint16_t) (hours * 60 + minute_part);
    return true;
}

const char *theme_mode_name(theme_mode_t mode)
{
    return (unsigned) mode < MODE_COUNT ? MODE_NAMES[mode] : MODE_NAMES[0];
}

bool theme_mode_read(const char *word, theme_mode_t *mode)
{
    for (int index = 0; word && index < MODE_COUNT; index++) {
        if (!strcmp(word, MODE_NAMES[index])) {
            *mode = (theme_mode_t) index;
            return true;
        }
    }
    return false;
}

bool theme_choice_read(const char *text, theme_choice_t *choice)
{
    char line[THEME_TEXT_MAX], *fields[4];
    if (!text || strlen(text) >= sizeof line) return false;
    strcpy(line, text);
    int commas = 0;
    for (const char *at = line; *at; at++) commas += *at == ',';
    if (commas != 3) return false;
    fields[0] = line;
    for (int index = 1; index < 4; index++) {
        char *comma = strchr(fields[index - 1], ',');
        *comma = '\0';
        fields[index] = comma + 1;
    }
    theme_choice_t taken = *choice;
    if (strlen(fields[0]) >= sizeof taken.look || !theme_mode_read(fields[1], &taken.mode)
        || !theme_minutes_read(fields[2], &taken.dark_from) || !theme_minutes_read(fields[3], &taken.light_from)) {
        return false;
    }
    strcpy(taken.look, fields[0]);
    *choice = taken;
    return true;
}

void theme_choice_write(const theme_choice_t *choice, char *out, size_t room)
{
    snprintf(out, room, "%s,%s," THEME_CLOCK_FORMAT "," THEME_CLOCK_FORMAT, choice->look, theme_mode_name(choice->mode),
             THEME_CLOCK(choice->dark_from), THEME_CLOCK(choice->light_from));
}
