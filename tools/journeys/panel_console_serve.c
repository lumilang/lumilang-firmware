/* @req WEB-101
 * @req WEB-111
 *
 *     panelserve [--chip NAME] [--stored LINE] [--written FILE] [--network NAME] [--untouched] [--misses-once] [--touch-mirrored]   lines in on stdin, the panel's console out on stdout
 *
 * `panel/main/panel_setup.c` compiled unchanged, so the page meets the firmware's own words. No bootloader, no OTA slot
 * and no partition table: a restart is this process booting again with the store kept, which is what a restart leaves
 * behind and not what it does. Those go to QEMU and to glass.
 */
#include "../../panel/main/store_url.h"
/* @req WEB-111. An image is built for one target; this process stands for whichever board it is told to be. */
static const char *s_target = "esp32s3";
#undef PANEL_TARGET
#define PANEL_TARGET s_target
#include "../../panel/main/panel_setup.c"

bool panel_display_epd_check(struct epd_check *out) { (void) out; return false; }   /* no display here. @req HW-133 */
#include "../../panel/main/screen_confirm.c"
#include "fake_nvs_big.c"
#include "fakes.h"

#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include "hostplug.h"
#include "platform.h"   /* fake_chip_model: the silicon this board reports */

/* panel_glass.c runs the firmware's own panel_confirm.c, so the test stubs of its functions go under another name. */
#define panel_confirm_command  stub_confirm_command
#define panel_confirm_wake     stub_confirm_wake
#define panel_confirm_restart  stub_confirm_restart
#define panel_confirm_firmware stub_confirm_firmware
#define panel_confirm_random   stub_confirm_random
#define panel_wifi_have_creds   stub_wifi_have_creds
#define panel_wifi_store        stub_wifi_store
#define panel_wifi_forget       stub_wifi_forget
#define panel_wifi_provision    stub_wifi_provision
#define panel_wifi_scan_start   stub_wifi_scan_start
#define panel_wifi_scan_take    stub_wifi_scan_take
#define esp_read_mac the_stub_address   /* this board has the address it is told, as its ROM loader does */
#include "real_config_stubs.h"
#undef esp_read_mac
static uint8_t s_address[6] = {0xab, 0xab, 0xab, 0xab, 0xab, 0xab};
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    (void) type;
    memcpy(mac, s_address, sizeof(s_address));
    return ESP_OK;
}

static void take_address(const char *text)
{
    unsigned bytes[6];
    if (sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x", &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5]) != 6) {
        fprintf(stderr, "panelserve: %s is no address\n", text);
        exit(2);
    }
    for (size_t at = 0; at < 6; at++) s_address[at] = (uint8_t) bytes[at];
}
#undef panel_confirm_command
#undef panel_confirm_wake
#undef panel_confirm_restart
#undef panel_confirm_firmware
#undef panel_confirm_random
#undef panel_wifi_have_creds
#undef panel_wifi_store
#undef panel_wifi_forget
#undef panel_wifi_provision
#undef panel_wifi_scan_start
#undef panel_wifi_scan_take

/* ---- the radio: two networks in reach, and what the firmware stored of them told to the harness on stderr, never to the page ---- */
static char s_network[33], s_password[65];
bool panel_wifi_have_creds(void) { return s_network[0] != '\0'; }   /* namecheck: ok the name panel_setup.c links against */
void panel_wifi_forget(void) { s_network[0] = s_password[0] = '\0'; }
bool panel_wifi_scan_start(void) { return true; }
esp_err_t panel_wifi_store(const char *ssid, const char *pass)
{
    snprintf(s_network, sizeof(s_network), "%s", ssid);
    snprintf(s_password, sizeof(s_password), "%s", pass);
    fprintf(stderr, "@@WIFI %s\t%s\n", s_network, s_password);
    return ESP_OK;
}
void panel_wifi_provision(const char *ssid, const char *pass) { panel_wifi_store(ssid, pass); }
int panel_wifi_scan_take(panel_wifi_ap_t **rows)
{
    static const panel_wifi_ap_t IN_REACH[] = {{.ssid = "Home net+5", .rssi = -41}, {.ssid = "Gäste & Café", .rssi = -70, .open = true}};
    *rows = malloc(sizeof(IN_REACH));
    memcpy(*rows, IN_REACH, sizeof(IN_REACH));
    return sizeof(IN_REACH) / sizeof(IN_REACH[0]);
}
#include "esp_chip_info.h"
#include "panel_glass.h"

/* @req HW-1. The loop below counts UNSET_PERIOD_MS itself, never as the poll's timeout: the page writes `!sync` every
 * 2 s, which would end the wait and starve a line the firmware repeats regardless, so the board would look silent. */
static bool nothing_is_stored;
static char why_nothing_is_stored[64];

static int64_t now_milliseconds(void)
{
    struct timespec when;
    clock_gettime(CLOCK_MONOTONIC, &when);
    return (int64_t) when.tv_sec * 1000 + when.tv_nsec / 1000000;
}

static void say_needcfg(void)
{
    emit("{\"t\":\"needcfg\",\"why\":\"%s\",\"note\":\"no board is known, so no pin is driven "
         "and Wi-Fi is off. Send one with 'setup ...' and it will restart into it.\"}", why_nothing_is_stored);
}

static void boot_and_announce(void)
{
    panel_config_t config;
    screen_confirm_boot();   /* as app_main: before the configuration is read, since a second boot on trial reverts it */
    panel_config_load(&config);
    panel_setup_announce(&config);
    nothing_is_stored = !config.from_nvs;
    snprintf(why_nothing_is_stored, sizeof(why_nothing_is_stored), "%s",
             config.unset_why ? config.unset_why : "no stored configuration");
    if (nothing_is_stored) {
        say_needcfg();
    }
}

/* @req WEB-111. Held to the pinned ESP-IDF's own list by `tools/journeys.py chips`; CHIP_POSIX_LINUX is no board. */
static const struct { const char *name; int model; const char *target; } CHIPS[] = {
    {"ESP32", CHIP_ESP32, "esp32"}, {"ESP32-S2", CHIP_ESP32S2, "esp32s2"}, {"ESP32-S3", CHIP_ESP32S3, "esp32s3"},
    {"ESP32-C3", CHIP_ESP32C3, "esp32c3"}, {"ESP32-C2", CHIP_ESP32C2, "esp32c2"}, {"ESP32-C6", CHIP_ESP32C6, "esp32c6"},
    {"ESP32-H2", CHIP_ESP32H2, "esp32h2"}, {"ESP32-P4", CHIP_ESP32P4, "esp32p4"}, {"ESP32-C61", CHIP_ESP32C61, "esp32c61"},
    {"ESP32-C5", CHIP_ESP32C5, "esp32c5"}, {"ESP32-H21", CHIP_ESP32H21, "esp32h21"}, {"ESP32-H4", CHIP_ESP32H4, "esp32h4"},
    {"ESP32-S31", CHIP_ESP32S31, "esp32s31"},
};

/* The chip the ROM loader of the rig reports, so the page's own chip check is judged against the same answer. */
static void become_chip(const char *name)
{
    for (size_t at = 0; at < sizeof(CHIPS) / sizeof(CHIPS[0]); at++) {
        if (strcmp(name, CHIPS[at].name)) continue;
        s_target = CHIPS[at].target;
        fake_chip_model(CHIPS[at].model);
        return;
    }
    fprintf(stderr, "panelserve: no chip named %s; tools/journeys.py chips holds this table\n", name);
    exit(2);
}

/* A previous install stored `setup_line` and its check was kept: what the firmware says while that happens belongs to that
 * day's console, and this boot has nothing on trial. */
static void set_up_long_ago(const char *setup_line)
{
    fflush(stdout);
    int console = dup(STDOUT_FILENO), nowhere = open("/dev/null", O_WRONLY);
    dup2(nowhere, STDOUT_FILENO);
    panel_setup_feed(setup_line);
    screen_confirm_bench_kept();
    trial_end();
    fflush(stdout);
    dup2(console, STDOUT_FILENO);
    close(console);
    close(nowhere);
    if (!s_restarts) {
        fprintf(stderr, "panelserve: the firmware refused the stored line, so this board was never set up: %s\n", setup_line);
        exit(2);
    }
    s_restarts = 0;
}

/* The rows of an NVS image the page wrote, `namespace key type value` a line: panel_config.c reads them back itself. */
static void take_written_settings(const char *path)
{
    char row[4200], space[16], key[16], type[8];
    int value_at;
    FILE *rows = fopen(path, "r");
    while (rows && fgets(row, sizeof(row), rows)) {
        nvs_handle_t handle;
        row[strcspn(row, "\n")] = '\0';
        if (sscanf(row, "%15s %15s %7s %n", space, key, type, &value_at) != 3 || nvs_open(space, NVS_READWRITE, &handle) != ESP_OK) continue;
        const char *value = row + value_at;
        if (!strcmp(type, "str")) nvs_set_str(handle, key, value);
        if (!strcmp(type, "u8")) nvs_set_u8(handle, key, (uint8_t) atoi(value));
        if (!strcmp(type, "i32")) nvs_set_i32(handle, key, (int32_t) strtol(value, NULL, 10));
        nvs_commit(handle);
        nvs_close(handle);
    }
    if (rows) fclose(rows);
}

/* The board as the command line describes it: its silicon, what a previous install stored, and who stands at the glass. */
static glass_person_t board_as_told(int argc, char **argv)
{
    glass_person_t person = {.taps = true};
    for (int index = 1; index < argc; index++) {
        person.taps = person.taps && strcmp(argv[index], "--untouched");
        person.misses += !strcmp(argv[index], "--misses-once");
        person.wired_mirror_x = person.wired_mirror_x || !strcmp(argv[index], "--touch-mirrored");
        if (!strcmp(argv[index], "--chip") && index + 1 < argc) {
            become_chip(argv[++index]);
        } else if (!strcmp(argv[index], "--mac") && index + 1 < argc) {
            take_address(argv[++index]);
        } else if (!strcmp(argv[index], "--network") && index + 1 < argc) {
            snprintf(s_network, sizeof(s_network), "%s", argv[++index]);
        } else if (!strcmp(argv[index], "--written") && index + 1 < argc) {
            take_written_settings(argv[++index]);
        } else if (!strcmp(argv[index], "--stored") && index + 1 < argc) {
            set_up_long_ago(argv[++index]);
        }
    }
    return person;
}

/* Whether the firmware shares its screen reports, told to the harness whenever it changes. */
static void tell_sharing(void)
{
    static int told = -1;
    if (told != screen_confirm_sharing()) {
        told = screen_confirm_sharing();
        fprintf(stderr, "@@SHARE %d\n", told);
    }
}

/* One look at the cable and the glass, about every 100 ms; false when the cable is pulled. */
static bool serve_once(void)
{
    static int64_t ticked_at, said_needcfg_at;
    char line[SETUP_LINE_MAX + 64];
    struct pollfd waiting = {.fd = 0, .events = POLLIN};
    int before = s_restarts;   /* real_config_stubs.h counts the restarts the firmware asks for */
    ticked_at = ticked_at ? ticked_at : now_milliseconds();
    said_needcfg_at = said_needcfg_at ? said_needcfg_at : ticked_at;
    int ready = poll(&waiting, 1, 100);
    host_clock_advance_us((now_milliseconds() - ticked_at) * 1000);   /* the host's clock stands still by itself, and the check has a deadline */
    ticked_at = now_milliseconds();
    glass_tick();
    tell_sharing();
    if (ready != 0) {
        if (!fgets(line, sizeof(line), stdin)) {
            return false;
        }
        line[strcspn(line, "\r\n")] = '\0';
        /* A line the panel does not know gets no answer, because that is what the firmware does: an `unknown command`
         * line here would be this harness inventing a word no board says, which is the fault it exists to find. */
        (void) (line[0] && panel_setup_feed(line));
    }
    if (s_restarts != before) {   /* new settings, or a check that ended in a revert */
        glass_restart();
        boot_and_announce();
        said_needcfg_at = now_milliseconds();
    } else if (nothing_is_stored && now_milliseconds() - said_needcfg_at >= UNSET_PERIOD_MS) {
        say_needcfg();
        said_needcfg_at = now_milliseconds();
    }
    return true;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    (void) fails;   /* real_config_stubs.h counts a test's failures; this is not a test, and -Werror wants it read */
    fake_chip_model(CHIP_ESP32S3);
    if (panel_nvs_start() != ESP_OK) {
        fprintf(stderr, "panelserve: the settings store did not mount\n");
        return 2;
    }
    glass_start(board_as_told(argc, argv));
    boot_and_announce();
    while (serve_once()) {
    }
    return 0;
}
