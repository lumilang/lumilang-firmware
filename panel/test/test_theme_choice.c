/* @req UI-194
 *
 *     cc -Wall -Wextra -Werror -o test_theme_choice test_theme_choice.c ../main/theme_choice.c -I../main -I../../lumilang/include
 *
 * The mode a choice shows at each boundary, across midnight, with no clock and with sun times that arrive late, and the
 * stored line read back whole or not at all.
 */
#include <stdio.h>
#include <string.h>

#include "theme_choice.h"

static int fails, checks;

static void ok(int condition, const char *what)
{
    checks++;
    if (!condition) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

#define AT(hours, minutes) ((uint16_t) ((hours) * 60 + (minutes)))
static const theme_server_t NO_SERVER = {.has_mode = false, .sunrise = THEME_NO_MINUTE, .sunset = THEME_NO_MINUTE};

static lumilang_mode_t shown(theme_mode_t mode, const theme_server_t *server, uint16_t minute, lumilang_mode_t current)
{
    theme_choice_t choice = theme_choice_default();
    choice.mode = mode;
    return theme_choice_mode(&choice, server, minute, LUMILANG_MODE_DARK, current);
}

static void server_and_by_hand(void)
{
    theme_server_t night = NO_SERVER;
    night.has_mode = true;
    night.mode = LUMILANG_MODE_NIGHT;
    ok(shown(THEME_BY_SERVER, &NO_SERVER, AT(12, 0), LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "no server mode: the panel's own");
    ok(shown(THEME_BY_SERVER, &night, AT(12, 0), LUMILANG_MODE_DARK) == LUMILANG_MODE_NIGHT, "the server's mode, night included");
    ok(shown(THEME_LIGHT, &night, AT(12, 0), LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "Light holds over the server");
    ok(shown(THEME_DARK, &night, THEME_NO_MINUTE, LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "Dark needs no clock");
    ok(theme_server_colours_fit(&night, LUMILANG_MODE_NIGHT), "colours fit the mode they were sent for");
    ok(!theme_server_colours_fit(&night, LUMILANG_MODE_LIGHT), "colours sent for night do not fit light");
    ok(theme_server_colours_fit(&NO_SERVER, LUMILANG_MODE_LIGHT), "colours with no mode fit any");
}

static void schedule_boundaries(void)
{
    theme_choice_t choice = theme_choice_default();   /* dark 22:00 to 07:00 */
    choice.mode = THEME_BY_SCHEDULE;
    static const struct { uint16_t minute; lumilang_mode_t mode; const char *what; } across[] = {
        {AT(21, 59), LUMILANG_MODE_LIGHT, "21:59 light"},  {AT(22, 0), LUMILANG_MODE_DARK, "22:00 dark"},
        {AT(23, 59), LUMILANG_MODE_DARK, "23:59 dark"},    {AT(0, 0), LUMILANG_MODE_DARK, "00:00 dark, past midnight"},
        {AT(6, 59), LUMILANG_MODE_DARK, "06:59 dark"},     {AT(7, 0), LUMILANG_MODE_LIGHT, "07:00 light"},
    };
    for (size_t row = 0; row < sizeof across / sizeof across[0]; row++)
        ok(theme_choice_mode(&choice, &NO_SERVER, across[row].minute, LUMILANG_MODE_DARK, LUMILANG_MODE_NIGHT) == across[row].mode,
           across[row].what);
    choice.dark_from = AT(13, 0);
    choice.light_from = AT(14, 0);
    ok(theme_choice_mode(&choice, &NO_SERVER, AT(12, 59), LUMILANG_MODE_DARK, LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "13-14: 12:59 light");
    ok(theme_choice_mode(&choice, &NO_SERVER, AT(13, 30), LUMILANG_MODE_DARK, LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "13-14: 13:30 dark");
    ok(theme_choice_mode(&choice, &NO_SERVER, AT(14, 0), LUMILANG_MODE_DARK, LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "13-14: 14:00 light");
    choice.light_from = choice.dark_from;
    ok(theme_choice_mode(&choice, &NO_SERVER, AT(13, 0), LUMILANG_MODE_DARK, LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "two equal times: never dark");
    ok(theme_choice_mode(&choice, &NO_SERVER, THEME_NO_MINUTE, LUMILANG_MODE_DARK, LUMILANG_MODE_LIGHT) == LUMILANG_MODE_LIGHT,
       "no clock: the mode on the glass stays");
}

static void sun_arriving_late(void)
{
    theme_server_t server = NO_SERVER;
    ok(shown(THEME_BY_SUN, &server, AT(12, 0), LUMILANG_MODE_DARK) == LUMILANG_MODE_DARK, "no sun times yet: kept dark at noon");
    ok(shown(THEME_BY_SUN, &server, AT(23, 0), LUMILANG_MODE_LIGHT) == LUMILANG_MODE_LIGHT, "no sun times yet: kept light at night");
    server.sunrise = AT(6, 12);
    server.sunset = AT(17, 48);
    ok(shown(THEME_BY_SUN, &server, AT(12, 0), LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "the times arrive: noon is light");
    ok(shown(THEME_BY_SUN, &server, AT(6, 11), LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "06:11 dark");
    ok(shown(THEME_BY_SUN, &server, AT(6, 12), LUMILANG_MODE_DARK) == LUMILANG_MODE_LIGHT, "06:12 light, at sunrise");
    ok(shown(THEME_BY_SUN, &server, AT(17, 48), LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "17:48 dark, at sunset");
    ok(shown(THEME_BY_SUN, &server, THEME_NO_MINUTE, LUMILANG_MODE_LIGHT) == LUMILANG_MODE_LIGHT, "sun times, no clock: kept");
    server.has_mode = true;
    server.mode = LUMILANG_MODE_NIGHT;
    ok(shown(THEME_BY_SUN, &server, AT(23, 0), LUMILANG_MODE_LIGHT) == LUMILANG_MODE_DARK, "the night side is dark, not the server's night");
}

static void stored_line(void)
{
    uint16_t minutes = 1;
    ok(theme_minutes_read("7:05", &minutes) && minutes == AT(7, 5), "7:05");
    ok(theme_minutes_read("23:59", &minutes) && minutes == AT(23, 59), "23:59");
    static const char *const wrong[] = {"24:00", "12:60", "1200", "12:5", " 1:00", "-1:00", "ab:cd", "", "123:45"};
    for (size_t row = 0; row < sizeof wrong / sizeof wrong[0]; row++) {
        minutes = 1;
        ok(!theme_minutes_read(wrong[row], &minutes) && minutes == 1, wrong[row]);
    }
    theme_choice_t choice = theme_choice_default();
    strcpy(choice.look, "lumen");
    choice.mode = THEME_BY_SCHEDULE;
    choice.dark_from = AT(21, 30);
    char line[THEME_TEXT_MAX];
    theme_choice_write(&choice, line, sizeof line);
    ok(!strcmp(line, "lumen,schedule,21:30,07:00"), "written as one line");
    theme_choice_t back = theme_choice_default();
    ok(theme_choice_read(line, &back) && !memcmp(&back, &choice, sizeof back), "read back the same");
    static const char *const refused[] = {"lumen,dusk,21:30,07:00", "lumen,sun,21:30", "lumen,sun,21:30,07:00,x",
                                          "a-look-name-too-long,sun,21:30,07:00", "lumen,sun,25:00,07:00"};
    for (size_t row = 0; row < sizeof refused / sizeof refused[0]; row++) {
        theme_choice_t kept = choice;
        ok(!theme_choice_read(refused[row], &kept) && !memcmp(&kept, &choice, sizeof kept), refused[row]);
    }
    theme_choice_t own = theme_choice_default();
    ok(theme_choice_read(",server,22:00,07:00", &own) && !own.look[0], "the panel's own look is empty");
}

int main(void)
{
    server_and_by_hand();
    schedule_boundaries();
    sun_arriving_late();
    stored_line();
    printf("%s  %d of %d\n", fails ? "FAIL" : "ok", checks - fails, checks);
    return fails != 0;
}
