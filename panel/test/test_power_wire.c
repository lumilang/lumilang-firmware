/* @req PWR-3 @req DEV-38 @req PWR-4 @req PWR-7 @req PWR-9
 *
 *     cc -Wall -Wextra -Werror -o test_power_wire test_power_wire.c ../main/power_state.c ../main/power_config.c \
 *        ../main/power_report.c -I../main
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "power_config.h"
#include "power_report.h"

static int fails, checks;

static void ok(int cond, const char *what)
{
    checks++;
    if (!cond) {
        fails++;
        printf("  FAIL  %s\n", what);
    }
}

static power_config_result_t parse(power_config_t *config, const char *json)
{
    return power_config_parse(config, json, strlen(json));
}

static void defaults(void)
{
    power_config_t config;
    power_config_defaults(&config);
    ok(config.mode == POWER_MODE_OFF && config.interval_seconds == 900 && config.battery_every == 4 && config.change_only &&
       config.update_check_seconds == 3600 && config.low_percent == 20 && config.critical_percent == 8 && config.revision == 0,
       "with no retained message the defaults are sleep off, 900 s, every 4, change only, hourly check, 20 %, 8 %");
    ok(power_config_interval(&config, 600, false) == 900, "the interval is the default");
}

static void parsing(void)
{
    power_config_t config;
    power_config_defaults(&config);
    ok(parse(&config, "{\"rev\":7,\"sleep\":\"deep\",\"interval_s\":1800,\"battery_every\":6,\"change_only\":false,"
                      "\"update_check_s\":7200,\"night\":{\"from\":\"22:00\",\"to\":\"06:30\",\"interval_s\":3600},"
                      "\"low\":{\"pct\":25,\"interval_x\":2},\"crit\":{\"pct\":10}}") == POWER_CONFIG_APPLIED, "a full message applies");
    ok(config.mode == POWER_MODE_DEEP && config.interval_seconds == 1800 && config.battery_every == 6 && !config.change_only &&
       config.update_check_seconds == 7200 && config.revision == 7, "its scalar keys are read");
    ok(config.night_enabled && config.night_from_minute == 1320 && config.night_to_minute == 390 && config.night_interval_seconds == 3600,
       "the night schedule is read");
    ok(config.low_percent == 25 && config.low_interval_factor == 2 && config.critical_percent == 10, "low and critical are read");
    ok(power_config_interval(&config, 1400, false) == 3600 && power_config_interval(&config, 100, false) == 3600 &&
       power_config_interval(&config, 600, false) == 1800, "the night interval holds across midnight only");
    ok(power_config_interval(&config, 600, true) == 3600, "a low cell stretches the interval by its factor");
}

static void clamping(void)
{
    power_config_t config;
    power_config_defaults(&config);
    ok(parse(&config, "{\"sleep\":\"deep\",\"interval_s\":5,\"battery_every\":0,\"update_check_s\":1,\"low\":{\"pct\":0,\"interval_x\":99}}") ==
       POWER_CONFIG_APPLIED, "out-of-range values apply");
    ok(config.interval_seconds == 60 && config.battery_every == 1 && config.update_check_seconds == 300 && config.low_percent == 1 &&
       config.low_interval_factor == 4, "and are clamped");
    ok(config.critical_percent == 1, "critical never exceeds low");
    parse(&config, "{\"interval_s\":9999999999999}");
    ok(config.interval_seconds == 86400, "a huge interval is a day");
    power_config_defaults(&config);
    parse(&config, "{\"sleep\":\"light\",\"interval_s\":5}");
    ok(config.interval_seconds == 10, "light sleep floors at 10 s");

    power_config_defaults(&config);
    parse(&config, "{\"sleep\":\"nap\",\"interval_s\":\"soon\",\"battery_every\":\"x\",\"change_only\":1,\"extra\":{\"a\":[1,2,{\"b\":\"}\"}]},\"interval_s2\":4}");
    ok(config.mode == POWER_MODE_OFF && config.interval_seconds == 900 && config.battery_every == 4 && config.change_only,
       "a wrong type or an unknown name changes nothing, nested junk included");
}

static void malformed(void)
{
    const char *bad[] = { "", "[]", "{", "{\"sleep\":\"deep\"", "{\"sleep\":\"deep\"} x", "{\"sleep\" \"deep\"}", "{\"a\":\"unterminated}",
                          "{\"interval_s\":900,}", "nonsense", "{\"night\":{\"from\":\"22:00\"" };
    for (unsigned index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        power_config_t config;
        power_config_t before;
        power_config_defaults(&config);
        before = config;
        power_config_result_t result = parse(&config, bad[index]);
        ok(result == POWER_CONFIG_MALFORMED && !memcmp(&config, &before, sizeof config), "a malformed message is ignored whole");
    }
    power_config_t config;
    power_config_defaults(&config);
    ok(parse(&config, "{\"night\":{\"from\":\"25:00\",\"to\":\"06:00\",\"interval_s\":600}}") == POWER_CONFIG_APPLIED && config.night_from_minute == 0 &&
       !config.night_enabled, "an impossible time leaves the night schedule off");
}

/* Every cut of a valid message is malformed and changes nothing; the copy is exact so a sanitizer sees any read past it. */
static void truncated(void)
{
    const char *full = "{\"rev\":7,\"sleep\":\"deep\",\"~s\":{\"sleep\":\"h3\"},\"night\":{\"from\":\"22:00\",\"to\":\"06:30\",\"interval_s\":3600},\"x\":[1,\"}\"]}";
    size_t full_length = strlen(full);
    int all_malformed = 1;
    for (size_t length = 0; length < full_length; length++) {
        char *copy = malloc(length ? length : 1);
        memcpy(copy, full, length);
        power_config_t config;
        power_config_t before;
        power_config_defaults(&config);
        before = config;
        all_malformed &= power_config_parse(&config, copy, length) == POWER_CONFIG_MALFORMED && !memcmp(&config, &before, sizeof config);
        free(copy);
    }
    ok(all_malformed, "every cut of a valid message is malformed and changes nothing");
}

static void stamps(void)
{
    power_config_t config;
    power_config_defaults(&config);
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":10,\"interval_s\":600}") == POWER_CONFIG_APPLIED && config.interval_seconds == 600, "a stamped key applies");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":10,\"interval_s\":700}") == POWER_CONFIG_STALE && config.interval_seconds == 600, "the same stamp again is a repeat");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":9,\"interval_s\":700}") == POWER_CONFIG_DROPPED && config.interval_seconds == 600, "an older stamp is dropped whole");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":9,\"interval_s\":700,\"sleep\":\"deep\",\"~s\":{\"sleep\":\"h11\"}}") == POWER_CONFIG_DROPPED &&
       config.mode == POWER_MODE_OFF, "one stale key drops the message, a fresh key beside it included");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":11,\"interval_s\":700}") == POWER_CONFIG_APPLIED && config.interval_seconds == 700, "a newer stamp applies");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":3,\"sleep\":\"deep\",\"~s\":{\"sleep\":\"h12\"}}") == POWER_CONFIG_APPLIED && config.mode == POWER_MODE_DEEP,
       "a key's own stamp beats the message's");
    ok(config.clock >= 13, "the clock moves past what it saw");
}

static void stamps_local(void)
{
    power_config_t config;
    power_config_defaults(&config);
    parse(&config, "{\"~o\":\"h\",\"~n\":65530,\"interval_s\":600}");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":2,\"interval_s\":700}") == POWER_CONFIG_APPLIED && config.interval_seconds == 700, "the counter wraps modulo 2^16");

    power_config_defaults(&config);
    parse(&config, "{\"~o\":\"h\",\"~n\":20,\"interval_s\":600}");
    ok(power_config_set_local(&config, POWER_KEY_INTERVAL, 1200) && config.interval_seconds == 1200, "a gesture at the panel sets the key");
    ok(config.stamps[POWER_KEY_INTERVAL].origin == 'p' && config.stamps[POWER_KEY_INTERVAL].counter == 22, "stamped from the clock it keeps, one past what it saw");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":22,\"interval_s\":900}") == POWER_CONFIG_DROPPED && config.interval_seconds == 1200,
       "an automation on the same counter loses to the gesture");
    ok(parse(&config, "{\"~o\":\"e\",\"~n\":22,\"interval_s\":900}") == POWER_CONFIG_APPLIED && config.interval_seconds == 900,
       "the editor on the same counter beats the panel");
    ok(parse(&config, "{\"interval_s\":1500}") == POWER_CONFIG_APPLIED && config.interval_seconds == 1500, "an unstamped message is newer than anything held");
    ok(!power_config_set_local(&config, POWER_KEY_NIGHT, 1) && !power_config_set_local(&config, POWER_KEY_SLEEP, 3), "a nested key or a bad mode is no local change");
    ok(power_config_set_local(&config, POWER_KEY_SLEEP, POWER_MODE_DEEP) && config.mode == POWER_MODE_DEEP, "the mode is set from the panel");

    power_config_defaults(&config);
    ok(parse(&config, "{\"rev\":4}") == POWER_CONFIG_STALE && config.revision == 4, "a bare revision is acknowledged");
}

static bool same_stamps(const power_config_t *one, const power_config_t *other)
{
    for (int key = 0; key < POWER_KEY_COUNT; key++)
        if (one->stamps[key].origin != other->stamps[key].origin || one->stamps[key].counter != other->stamps[key].counter) return false;
    return true;
}

static bool is_the_stored_config(const power_config_t *back)
{
    return back->mode == POWER_MODE_DEEP && back->interval_seconds == 1800 && back->battery_every == 8 && back->revision == 9 &&
           back->night_enabled && back->night_from_minute == 1320 && back->night_to_minute == 390 &&
           back->night_interval_seconds == 3600 && back->low_percent == 25 && back->low_interval_factor == 2 &&
           back->critical_percent == 8 && back->change_only;
}

static void storage(void)
{
    power_config_t config, back;
    char json[POWER_CONFIG_JSON_MAX];
    power_config_defaults(&config);
    ok(power_config_json(&config, true, json, sizeof json) && !strcmp(json, "{\"rev\":0}"), "stored, a config nobody set is only its revision");
    ok(power_config_json(&config, false, json, sizeof json) && strstr(json, "\"sleep\":\"off\"") && strstr(json, "\"interval_s\":900") &&
       strstr(json, "\"low\":{\"pct\":20,\"interval_x\":1}") && strstr(json, "\"crit\":{\"pct\":8}") && !strstr(json, "night"),
       "shown to a person, every key with its default and no night schedule");
    parse(&config, "{\"rev\":9,\"~o\":\"h\",\"~n\":30,\"sleep\":\"deep\",\"interval_s\":1800,\"night\":{\"from\":\"22:00\",\"to\":\"06:30\",\"interval_s\":3600},"
                    "\"low\":{\"pct\":25,\"interval_x\":2}}");
    power_config_set_local(&config, POWER_KEY_EVERY, 8);
    ok(power_config_json(&config, true, json, sizeof json), "a set config is stored");
    ok(!strstr(json, "change_only") && !strstr(json, "crit") && strstr(json, "\"battery_every\":8"), "and holds only what was set");
    power_config_defaults(&back);
    ok(parse(&back, json) == POWER_CONFIG_APPLIED, "it reads back");
    ok(is_the_stored_config(&back), "with every value");
    ok(same_stamps(&back, &config), "and every stamp, so a repeat of the message is a repeat");
    ok(parse(&back, "{\"~o\":\"h\",\"~n\":30,\"interval_s\":600}") == POWER_CONFIG_STALE, "a replay of the stored stamp does nothing after a reboot");
    ok(parse(&back, "{\"~o\":\"h\",\"~n\":29,\"interval_s\":600}") == POWER_CONFIG_DROPPED, "an older one is still dropped");
}

static void storage_limits(void)
{
    power_config_t config;
    char json[POWER_CONFIG_JSON_MAX];
    char small[12];
    power_config_defaults(&config);
    parse(&config, "{\"~o\":\"h\",\"~n\":30,\"sleep\":\"deep\",\"interval_s\":1800,\"night\":{\"from\":\"22:00\",\"to\":\"06:30\",\"interval_s\":3600}}");
    ok(!power_config_json(&config, false, small, sizeof small) && small[0] == '\0', "a small buffer gets false and an empty string");
    ok(!power_config_json(&config, false, small, 0), "a zero buffer gets false");
    ok(power_config_json(&config, false, json, sizeof json) && strlen(json) < POWER_CONFIG_JSON_MAX - 100, "the whole config fits with room");
    ok(power_config_interval(&config, 1400, false) == 3600 && power_config_interval(&config, 1440, false) == 1800 &&
       power_config_interval(&config, 0xFFFFFFFFu, false) == 1800, "with the time unknown there is no night");
}

static char last_leaf[16];
static char last_payload[POWER_REPORT_JSON_MAX];
static int last_qos;
static bool last_retain;
static int published;

static bool fake_publish(const char *leaf, const char *bytes, size_t length, int qos, bool retain)
{
    snprintf(last_leaf, sizeof last_leaf, "%s", leaf);
    snprintf(last_payload, sizeof last_payload, "%.*s", (int) length, bytes);
    last_qos = qos;
    last_retain = retain;
    published++;
    return true;
}

static power_report_t sample(void)
{
    power_report_t report = { .mode = POWER_MODE_DEEP, .wake = POWER_WAKE_TIMER, .interval_seconds = 900, .sequence = 42, .config_revision = 7,
                              .revision_seen = 12, .timings = { 1100, 600, 3500, 6100 }, .charging = -1, .external = -1, .fault = -1 };
    return report;
}

static void report(void)
{
    power_report_t report = sample();
    ok(power_report_publish(&report, fake_publish) && !strcmp(last_leaf, "power") && last_qos == 1 && last_retain, "up/power is retained QoS 1");
    ok(!strcmp(last_payload, "{\"v\":1,\"mode\":\"deep\",\"interval_s\":900,\"seq\":42,\"wake\":\"timer\",\"cfg_rev\":7,\"rev_seen\":12,"
                             "\"t_ms\":{\"wifi\":1100,\"broker\":600,\"render\":3500,\"total\":6100}}"), "the report has no battery before one is sampled");
    report.document_hash = 0xcbf29ce484222325ULL;
    report.state_hash = 0xaf63dc4c8601ec8cULL;
    power_report_publish(&report, fake_publish);
    ok(!!strstr(last_payload, "\"rev_seen\":12,\"seen\":{\"doc\":\"cbf29ce484222325\",\"state\":\"af63dc4c8601ec8c\"},\"t_ms\""),
       "the hashes the glass was built from ride in the report as 16 hex digits");
    report.document_hash = 0;
    report.update_refused = true;
    power_report_publish(&report, fake_publish);
    ok(!!strstr(last_payload, "\"rev_seen\":12,\"upd\":\"low_battery\",\"t_ms\""), "a refused update is said");
    report.update_refused = false;
    report.has_battery = true;
    report.battery_millivolts = 3987;
    report.battery_percent = 71;
    power_report_publish(&report, fake_publish);
    ok(strstr(last_payload, "\"batt\":{\"mv\":3987,\"pct\":71}}") && !strstr(last_payload, "chg"), "a board with no charge pin has no chg");
    report.charging = 1;
    report.failures = 2;
    report.wake = POWER_WAKE_KEY;
    power_report_publish(&report, fake_publish);
    ok(strstr(last_payload, "\"batt\":{\"mv\":3987,\"pct\":71,\"chg\":true}}") && strstr(last_payload, "\"fail\":2") && strstr(last_payload, "\"wake\":\"key\""),
       "chg, fail and the key wake are reported");
    report.mode = POWER_MODE_OFF;
    report.wake = POWER_WAKE_FIRST;
    power_report_publish(&report, fake_publish);
    ok(strstr(last_payload, "\"mode\":\"off\"") && strstr(last_payload, "\"wake\":\"first\""), "mode off and the first wake are named");
    ok(!strstr(last_payload, "wake_src") && !strstr(last_payload, "wake_allowed"), "no wake source is named until one is known");
    report.wake_source = "act";
    report.wake_allowed = "prev,act";
    power_report_publish(&report, fake_publish);
    ok(!!strstr(last_payload, "\"wake_src\":\"act\",\"wake_allowed\":[\"prev\",\"act\"]"), "@req PWR-9: the source that woke it and those armed are named");
    report.wake_allowed = "";
    power_report_publish(&report, fake_publish);
    ok(!!strstr(last_payload, "\"wake_allowed\":[]"), "none armed is an empty list");
    report.wake_source = report.wake_allowed = NULL;
    char small[40];
    int before = published;
    ok(!power_report_json(&report, small, sizeof small) && small[0] == '\0', "a buffer too small gets false and an empty string");
    ok(!power_report_json(&report, small, 0), "a zero buffer gets false");
    ok(before == published, "nothing is published when it does not fit");
    ok(power_status_sleeping(fake_publish) && !strcmp(last_leaf, "status") && !strcmp(last_payload, "sleeping") && last_qos == 1 && last_retain,
       "status sleeping is retained QoS 1");
    ok(strlen(last_payload) == 8, "sleeping is eight bytes on the wire");
    report = sample();
    report.has_battery = true;
    report.battery_millivolts = 65535;
    report.battery_percent = 255;
    report.sequence = 0xFFFFFFFFu;
    report.timings = (power_timings_t) { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    report.charging = 0;
    report.external = 0;
    report.fault = 0;   /* @req PWR-14: three `false`s, the longest */
    report.failures = 255;
    report.document_hash = report.state_hash = 0xFFFFFFFFFFFFFFFFULL;
    report.update_refused = true;
    report.boot_ms = 0xFFFFFFFFu;
    power_draws_t draws = { .open = -1 };
    for (int index = 0; index < 300; index++) {
        power_draws_begin(&draws, 0xFFFFFFFFu, 0xFFFFFFFFu, POWER_REFRESH_PARTIAL);
        power_draws_end(&draws, 0xFFFFFFFEu);
    }
    report.draws = &draws;
    char names[POWER_LEASE_NAMES_MAX];
    ok(power_lease_names(POWER_LEASE_TRANSFER | POWER_LEASE_CHARACTERISATION | POWER_LEASE_CONSOLE | POWER_LEASE_STARTUP, names, sizeof names), "the four longest names held together fit their buffer");
    report.lease = names;
    report.wake_source = "abcdefgh";
    report.wake_allowed = "abcdefgh,bcdefghi,cdefghij,defghijk,efghijkl,fghijklm,ghijklmn,hijklmno";
    char widest[POWER_REPORT_JSON_MAX];
    ok(power_report_json(&report, widest, sizeof widest), "the widest report fits its maximum");
    printf("  widest report: %zu of %d bytes\n", strlen(widest), POWER_REPORT_JSON_MAX);
}

static void wake_stamps(void)
{
    power_report_t report = sample();
    power_draws_t draws = { .open = -1 };
    power_draws_begin(&draws, 0xdeadbeefu, 3100, POWER_REFRESH_FULL);
    power_draws_end(&draws, 6600);
    power_draws_end(&draws, 9999);   /* a second settle closes nothing */
    power_draws_begin(&draws, 0xabcdu, 7000, POWER_REFRESH_NONE);
    power_draws_end(&draws, 7100);
    power_draws_begin(&draws, 1, 7200, POWER_REFRESH_PARTIAL);
    power_draws_begin(&draws, 2, 7300, POWER_REFRESH_PARTIAL);
    power_draws_begin(&draws, 3, 7400, POWER_REFRESH_PARTIAL);
    power_draws_begin(&draws, 4, 7500, POWER_REFRESH_PARTIAL);
    power_draws_begin(&draws, 5, 7600, POWER_REFRESH_PARTIAL);
    ok(draws.total == 7 && draws.open == -1, "seven draws are counted though four are kept");
    report.boot_ms = 640;
    report.lease = "startup";
    report.draws = &draws;
    report.timings.radio_ms = 410;
    report.timings.association_ms = 1130;
    report.timings.acknowledged_ms = 1290;
    power_report_publish(&report, fake_publish);
    ok(!strcmp(last_payload, "{\"v\":1,\"mode\":\"deep\",\"interval_s\":900,\"seq\":42,\"wake\":\"timer\",\"cfg_rev\":7,\"rev_seen\":12,"
                             "\"boot_ms\":640,\"lease\":\"startup\","
                             "\"draws\":[{\"h\":\"deadbeef\",\"k\":\"full\",\"at\":3100,\"ms\":3500},{\"h\":\"0000abcd\",\"k\":\"skipped\",\"at\":7000,\"ms\":0},"
                             "{\"h\":\"00000001\",\"k\":\"partial\",\"at\":7200,\"ms\":0},{\"h\":\"00000002\",\"k\":\"partial\",\"at\":7300,\"ms\":0}],"
                             "\"draws_more\":3,\"t_ms\":{\"wifi\":1100,\"broker\":600,\"render\":3500,\"total\":6100,\"radio\":410,\"assoc\":1130,\"ack\":1290}}"),
       "boot_ms, the lease, the draws and the Wi-Fi split ride in the report in the order the wire documents");
    report = sample();
    power_report_publish(&report, fake_publish);
    ok(!strstr(last_payload, "boot_ms") && !strstr(last_payload, "lease") && !strstr(last_payload, "draws") && !strstr(last_payload, "assoc"),
       "a wake with none of them says none of them");
    char names[POWER_LEASE_NAMES_MAX];
    ok(power_lease_names(POWER_LEASE_STARTUP | POWER_LEASE_TRANSFER, names, sizeof names) && !strcmp(names, "transfer+startup"),
       "leases are named in bit order, joined with a plus");
    ok(power_lease_names(POWER_LEASE_INTERACTION | POWER_LEASE_HOLD_REQUEST, names, sizeof names) && !strcmp(names, "hold+interaction"),
       "the bit order decides, not the order the bits were set in");
    ok(power_lease_names(0, names, sizeof names) && !names[0], "no lease is an empty name");
    char small[12];
    ok(!power_lease_names(POWER_LEASE_STARTUP | POWER_LEASE_CHARACTERISATION, small, sizeof small) && !small[0], "names that do not fit give false and an empty string");
    ok(!power_lease_names(POWER_LEASE_STARTUP, small, 0), "a zero buffer gets false");
}

/* @req PWR-3: the user's switch-off of declared wake sources, a list stamped like any key. */
static void wake_off(void)
{
    power_config_t config;
    char json[POWER_CONFIG_JSON_MAX];
    power_config_defaults(&config);
    ok(!config.wake_off[0], "by default no source is switched off");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":5,\"wake_off\":[\"act\", \"next\"]}") == POWER_CONFIG_APPLIED && !strcmp(config.wake_off, "act,next"),
       "wake_off takes a list of ids");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":4,\"wake_off\":[]}") == POWER_CONFIG_DROPPED && !strcmp(config.wake_off, "act,next"),
       "an older stamp is dropped");
    ok(parse(&config, "{\"~o\":\"p\",\"~n\":6,\"wake_off\":[]}") == POWER_CONFIG_APPLIED && !config.wake_off[0], "the newest change wins, an empty list too");
    static const char *const refused[] = { "\"act\"", "[\"Act\"]", "[\"toolongid\"]", "[\"a\",1]", "[\"\"]",
                                           "[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\"]" };
    for (size_t index = 0; index < sizeof refused / sizeof refused[0]; index++) {
        snprintf(json, sizeof json, "{\"~o\":\"h\",\"~n\":%u,\"wake_off\":%s,\"interval_s\":1200}", (unsigned) (10 + index), refused[index]);
        ok(parse(&config, json) == POWER_CONFIG_APPLIED && !config.wake_off[0] && config.stamps[POWER_KEY_WAKE_OFF].counter == 6 &&
           config.interval_seconds == 1200, "a value that is not a list of up to eight ids skips the key, not the message");
        config.interval_seconds = 900;
    }
    ok(parse(&config, "{\"wake_off\":[\"a\"") == POWER_CONFIG_MALFORMED && parse(&config, "{\"wake_off\":[\"a\" \"b\"]}") == POWER_CONFIG_MALFORMED,
       "a list cut short or without its commas is malformed");
    ok(parse(&config, "{\"~o\":\"h\",\"~n\":40,\"wake_off\":[\"a1\",\"b_2\",\"c\",\"d\",\"e\",\"f\",\"g\",\"abcdefgh\"]}") == POWER_CONFIG_APPLIED &&
       !strcmp(config.wake_off, "a1,b_2,c,d,e,f,g,abcdefgh"), "eight ids of up to eight characters are kept");
    ok(power_config_json(&config, true, json, sizeof json) && strstr(json, "\"wake_off\":[\"a1\",\"b_2\",\"c\",\"d\",\"e\",\"f\",\"g\",\"abcdefgh\"]") &&
       strstr(json, "\"wake_off\":\"h40\""), "stored with its stamp");
    power_config_t back;
    power_config_defaults(&back);
    ok(parse(&back, json) == POWER_CONFIG_APPLIED && !strcmp(back.wake_off, config.wake_off), "and read back");
    power_config_defaults(&config);
    ok(power_config_json(&config, false, json, sizeof json) && strstr(json, "\"wake_off\":[]"), "shown to a person, an empty list");
}

/* Every key set at its widest and stamped at its longest: the stored text and the POWER verb's reply fit. */
static void widest_config(void)
{
    power_config_t config;
    char json[POWER_CONFIG_JSON_MAX];
    power_config_defaults(&config);
    ok(parse(&config, "{\"rev\":4294967295,\"~o\":\"h\",\"~n\":65535,\"sleep\":\"light\",\"interval_s\":4294967295,\"battery_every\":4294967295,"
                      "\"change_only\":false,\"update_check_s\":4294967295,\"night\":{\"from\":\"23:59\",\"to\":\"00:00\",\"interval_s\":4294967295},"
                      "\"low\":{\"pct\":100,\"interval_x\":4},\"crit\":{\"pct\":100},"
                      "\"wake_off\":[\"abcdefgh\",\"bcdefghi\",\"cdefghij\",\"defghijk\",\"efghijkl\",\"fghijklm\",\"ghijklmn\",\"hijklmno\"]}") ==
       POWER_CONFIG_APPLIED, "the widest config applies");
    ok(power_config_json(&config, true, json, sizeof json) && power_config_json(&config, false, json, sizeof json), "the widest config fits its maximum");
    printf("  widest config: %zu of %d bytes\n", strlen(json), POWER_CONFIG_JSON_MAX);
}

static void battery(void)
{
    ok(power_battery_band(POWER_BAND_OK, 25, 20, 8) == POWER_BAND_OK && power_battery_band(POWER_BAND_OK, 19, 20, 8) == POWER_BAND_LOW &&
       power_battery_band(POWER_BAND_OK, 7, 20, 8) == POWER_BAND_CRITICAL, "the bands start at the thresholds");
    ok(power_battery_band(POWER_BAND_LOW, 22, 20, 8) == POWER_BAND_LOW && power_battery_band(POWER_BAND_LOW, 23, 20, 8) == POWER_BAND_OK,
       "leaving low needs 3 points more");
    ok(power_battery_band(POWER_BAND_CRITICAL, 10, 20, 8) == POWER_BAND_CRITICAL && power_battery_band(POWER_BAND_CRITICAL, 11, 20, 8) == POWER_BAND_LOW,
       "leaving critical needs 3 points more");

    power_record_t record;
    power_record_reset(&record);
    int reports = 0;
    for (int wake = 1; wake <= 12; wake++) reports += power_battery_report_due(&record, 4, POWER_BAND_OK);
    ok(reports == 3 && record.wakes_since_battery == 0, "every 4th check-in reports, a static screen included");
    power_record_reset(&record);
    ok(!power_battery_report_due(&record, 4, POWER_BAND_OK) && !power_battery_report_due(&record, 4, POWER_BAND_OK) &&
       power_battery_report_due(&record, 4, POWER_BAND_LOW) && record.wakes_since_battery == 0, "a crossing reports at once and restarts the count");
    ok(!power_battery_report_due(&record, 4, POWER_BAND_LOW), "staying in the band does not report again");
    power_record_reset(&record);
    ok(power_battery_report_due(&record, 1, POWER_BAND_OK) && power_battery_report_due(&record, 1, POWER_BAND_OK), "every 1 reports every time");
    ok(power_record_valid(&record), "the record stays sealed");
    power_record_reset(&record);
    for (int wake = 0; wake < 300; wake++) power_battery_report_due(&record, 100, POWER_BAND_OK);
    ok(record.wakes_since_battery < 100, "the count never wraps past the limit");
}

int main(void)
{
    defaults();
    parsing();
    clamping();
    malformed();
    truncated();
    stamps();
    stamps_local();
    storage();
    storage_limits();
    report();
    wake_stamps();
    wake_off();
    widest_config();
    battery();
    printf("test_power_wire: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
