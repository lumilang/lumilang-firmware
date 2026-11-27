/* @req UI-194 */
#include "theme_choice.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define DAY_MINUTES 1440

static const char *const MODE_NAMES[] = {"server", "light", "dark", "sun", "schedule"};
#define MODE_COUNT ((int) (sizeof MODE_NAMES / sizeof MODE_NAMES[0]))

theme_choice_t theme_choice_default(void)
{
    return (theme_choice_t) {.look = "", .mode = THEME_BY_SERVER, .dark_from = 22 * 60, .light_from = 7 * 60};
}

/* Whether `minute` lies in [from, to), the span running past midnight when `from` is the later; an empty span holds none. */
static bool within(uint16_t minute, uint16_t from, uint16_t to)
{
    return from <= to ? minute >= from && minute < to : minute >= from || minute < to;
}

lumilang_mode_t theme_choice_mode(const theme_choice_t *choice, const theme_server_t *server, uint16_t minute,
                               lumilang_mode_t own, lumilang_mode_t current)
{
    bool clock = minute < DAY_MINUTES;
    switch (choice->mode) {
    case THEME_LIGHT:
        return LUMILANG_MODE_LIGHT;
    case THEME_DARK:
        return LUMILANG_MODE_DARK;
    case THEME_BY_SUN:
        if (!clock || server->sunrise >= DAY_MINUTES || server->sunset >= DAY_MINUTES) return current;
        return within(minute, server->sunrise, server->sunset) ? LUMILANG_MODE_LIGHT : LUMILANG_MODE_DARK;
    case THEME_BY_SCHEDULE:
        if (!clock) return current;
        return within(minute, choice->dark_from, choice->light_from) ? LUMILANG_MODE_DARK : LUMILANG_MODE_LIGHT;
    case THEME_BY_SERVER:
    default:
        return server->has_mode ? server->mode : own;
    }
}

bool theme_server_colours_fit(const theme_server_t *server, lumilang_mode_t shown)
{
    return !server->has_mode || server->mode == shown;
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

void theme_minutes_write(uint16_t minutes, char out[6])
{
    if (minutes >= DAY_MINUTES) minutes = 0;
    snprintf(out, 6, "%02u:%02u", (unsigned) (minutes / 60), (unsigned) (minutes % 60));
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
    char dark[6], light[6];
    theme_minutes_write(choice->dark_from, dark);
    theme_minutes_write(choice->light_from, light);
    snprintf(out, room, "%s,%s,%s,%s", choice->look, theme_mode_name(choice->mode), dark, light);
}
