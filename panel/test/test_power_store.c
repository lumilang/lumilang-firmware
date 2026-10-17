/* @req PWR-3
 *
 *     cc -Wall -Wextra -Werror -o test_power_store test_power_store.c ../main/power_store.c ../main/power_config.c \
 *        ../main/power_state.c -I../main -I../../components/board_io/include
 */
#include <stdio.h>
#include <string.h>

#include "fake_panel_nvs.h"
#include "power_store.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static void verb(const char *arguments, char *out)
{
    power_store_verb(arguments, out, POWER_VERB_REPLY_MAX);
}

int main(void)
{
    char reply[POWER_VERB_REPLY_MAX];
    power_config_t config;
    power_store_load(&config);
    ok(config.mode == POWER_MODE_OFF && config.interval_seconds == 900, "nothing stored: the defaults, sleep off");
    verb("", reply);
    ok(!strncmp(reply, "@@POWER {\"result\":\"current\",\"config\":{\"rev\":0,\"sleep\":\"off\"", 56) && reply[strlen(reply) - 1] == '\n',
       "a bare POWER shows the config");

    ok(power_store_set_local(POWER_KEY_SLEEP, POWER_MODE_DEEP) && power_store_set_local(POWER_KEY_INTERVAL, 3600), "a change at the panel is stored");
    power_store_load(&config);
    ok(config.mode == POWER_MODE_DEEP && config.interval_seconds == 3600 && config.stamps[POWER_KEY_SLEEP].origin == 'p',
       "and read back, stamped as the panel's own");
    ok(!power_store_set_local(POWER_KEY_NIGHT, 1), "a key that is not one value is refused");
    verb("  {\"sleep\":\"deep\",\"interval_s\":1200}", reply);
    ok(strstr(reply, "stored, applies at the next wake") && strstr(reply, "\"sleep\":\"deep\"") && strstr(reply, "\"interval_s\":1200"), "a config is stored");
    power_store_load(&config);
    ok(config.mode == POWER_MODE_DEEP && config.interval_seconds == 1200, "and read back after a reboot");
    ok(config.stamps[POWER_KEY_SLEEP].origin == 'h', "a console change is newer than anything held");

    verb("{\"interval_s\":1200}", reply);
    ok(strstr(reply, "\"result\":\"stored") != NULL, "a second unstamped message is newer again");
    verb("{\"~o\":\"h\",\"~n\":1,\"interval_s\":600}", reply);
    ok(!strncmp(reply, "@@ERR POWER a key names an older stamp", 38), "an older stamp is refused with the reason");
    power_store_load(&config);
    ok(config.interval_seconds == 1200, "and changes nothing");
    verb("{\"~o\":\"e\",\"~n\":900,\"interval_s\":600}", reply);
    verb("{\"~o\":\"e\",\"~n\":900,\"interval_s\":600}", reply);
    ok(strstr(reply, "\"result\":\"unchanged\"") != NULL, "the same message again is unchanged");
    verb("not json", reply);
    ok(!strncmp(reply, "@@ERR POWER takes nothing or a JSON object", 42), "a malformed message is refused");
    power_store_load(&config);
    ok(config.interval_seconds == 600, "and the stored config is the last good one");

    const char retained[] = "{\"~o\":\"e\",\"~n\":1200,\"interval_s\":300}";
    ok(power_store_accept(retained, sizeof retained - 1), "a retained message is accepted");
    power_store_load(&config);
    ok(config.interval_seconds == 300, "and stored");
    ok(power_store_accept(retained, sizeof retained - 1), "the same message on the next wake is already held");
    ok(!power_store_accept("{\"~o\":\"e\",\"~n\":5,\"interval_s\":60}", 33), "an older stamp is refused");
    ok(!power_store_accept("{\"sleep", 7), "a cut message is refused");
    power_store_load(&config);
    ok(config.interval_seconds == 300, "and neither changed the config");

    panel_nvs_text_set("power", "cfg", "garbage");
    power_store_load(&config);
    ok(config.mode == POWER_MODE_OFF && config.interval_seconds == 900, "a stored text that does not parse gives the defaults");
    power_config_defaults(&config);
    config.stamps[POWER_KEY_SLEEP].origin = 'h';
    ok(power_store_save(&config), "a default config with one stamp saves");
    char tiny[10];
    power_store_verb("", tiny, sizeof tiny);
    ok(tiny[0] != '\0', "a tiny reply buffer is cut, not overrun");
    printf("test_power_store: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
