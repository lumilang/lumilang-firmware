/* @req PROV-1 @req SEC-2. panel_wifi.c's setup portal, unchanged, over the httpd, Wi-Fi, NVS and keep doubles:
 * what POST /save stores is what the form named, or nothing, and a name of 32 bytes or a key of 64 digits reaches the
 * radio whole; a server line lands in mqtt-link's keep as address, login and secret password.
 * Run by build.yml's "The serial door's keep and Wi-Fi verbs". */
#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_wifi.h"
#include "fakes.h"
#include "hostplug.h"
#include "freertos/task.h"

void fake_keep_reset(void);   /* fake_cap_keep.c's, which fakes.h leaves to fake_reset() */
#include "nvs.h"
#include "nvs_flash.h"

#include "panel.h"
#include "platform.h"
#include "power_sleep.h"
#include "../../plugin/plugins/mqtt-link/mqtt_link_address.c"   /* mqtt_link_server_line.c needs it; CI names that file alone */

static int s_failures, s_restarts, s_piece;

void panel_restart_planned(void) { s_restarts++; }

#define CHECK(condition, what, of) do { if (!(condition)) { printf("  FAIL  %s: %s\n", of, what); s_failures++; } } while (0)

static bool stored(const char *key, char *out, size_t room)
{
    nvs_handle_t handle;
    if (nvs_open("wifi", NVS_READONLY, &handle) != ESP_OK) return false;
    bool found = nvs_get_str(handle, key, out, &room) == ESP_OK;
    nvs_close(handle);
    return found;
}

static void portal_up(void)
{
    fake_nvs_reset();
    fake_keep_reset();
    nvs_flash_init();
    fake_wifi_reset();
    fake_httpd_reset();
    fake_httpd_receive_in_pieces(s_piece);
    s_restarts = 0;
    panel_wifi_start(NULL);
}

/* One form sent to a portal with nothing stored; `ssid` NULL: the form must be refused. */
static void sent(const char *what, const char *body, const char *ssid, const char *password)
{
    char got_ssid[128] = "", got_password[128] = "";
    portal_up();
    CHECK(fake_httpd_running(), "no portal", what);
    fake_httpd_request("/save", HTTP_POST, body);
    bool kept = stored("ssid", got_ssid, sizeof got_ssid);
    if (!ssid) {
        CHECK(!kept, "something was stored", what);
        CHECK(s_restarts == 0, "the panel restarted", what);
        return;
    }
    stored("pass", got_password, sizeof got_password);
    CHECK(kept && !strcmp(got_ssid, ssid), "another network name was stored", what);
    CHECK(!strcmp(got_password, password), "another password was stored", what);
    CHECK(s_restarts == 1, "the panel did not restart", what);
    fake_httpd_reset();
    panel_wifi_start(NULL);   /* the restart: what was stored is what the radio is told */
    CHECK(!strcmp(fake_wifi_sta_ssid(), ssid), "the radio was given another network name", what);
    CHECK(!strcmp(fake_wifi_sta_pass(), password), "the radio was given another password", what);
}

/* A form with a server line: Wi-Fi as sent, and the broker kept as `uri`, `id` and secret `pass`; `uri` NULL: none kept. */
static void server_sent(const char *what, const char *body, const char *uri, const char *login, const char *password)
{
    bool secret = false;
    sent(what, body, "Home", "correcthorse");
    const char *kept_uri = fake_keep_peek("mqtt-link", "uri", NULL);
    if (!uri) {
        CHECK(!kept_uri, "a broker was kept", what);
        return;
    }
    const char *kept_login = fake_keep_peek("mqtt-link", "id", NULL);
    const char *kept_password = fake_keep_peek("mqtt-link", "pass", &secret);
    CHECK(kept_uri && !strcmp(kept_uri, uri), "another address was kept", what);
    CHECK(kept_login && !strcmp(kept_login, login), "another login was kept", what);
    CHECK(kept_password && !strcmp(kept_password, password) && secret, "the password was not kept as a secret", what);
}

/* An install link's line, as the page's script writes it: the claim is kept as a secret and is no part of the address. */
static void claim_sent(void)
{
    bool secret = false;
    server_sent("a server line with a claim", "ssid=Home&pass=correcthorse&server=mqtt%3A%2F%2Fdfp_01%3Apw%40192.168.1.10%3A1883%23Zm9vYmFy",
                "mqtt://192.168.1.10:1883", "dfp_01", "pw");
    const char *claim = fake_keep_peek("mqtt-link", "claim", &secret);
    CHECK(claim && !strcmp(claim, "Zm9vYmFy") && secret, "the claim was not kept as a secret", "a server line with a claim");
}

/* A server line the panel cannot keep: nothing is stored, neither Wi-Fi nor broker. */
static void server_refused(const char *what, const char *body)
{
    sent(what, body, NULL, NULL);
    CHECK(!fake_keep_peek("mqtt-link", "uri", NULL), "a broker address was kept", what);
}

static void lines_refused(void)
{
    server_refused("a WebSocket server line that is no install link", "ssid=Home&pass=correcthorse&server=ws://panel:pw@homeassistant.local:8123/api/lumilang/mqtt");
    server_refused("a web address as the server line", "ssid=Home&pass=correcthorse&server=http://panel:pw@10.0.0.2");
    server_refused("a server line with an empty login", "ssid=Home&pass=correcthorse&server=mqtt://:pw@10.0.0.2");
    server_refused("a bad escape in the server line", "ssid=Home&pass=correcthorse&server=mqtt://a:%zz@10.0.0.2");
}

/* `count` copies of `piece` after `text`. */
static void repeat(char *text, const char *piece, int count)
{
    for (int copy = 0; copy < count; copy++) strcat(text, piece);
}

/* The access point is named after the board's address, also on a chip without Wi-Fi of its own. */
static void named(void)
{
    fake_wifi_set_mac((const uint8_t[]) {0x02, 0x00, 0x5E, 0x10, 0xC4, 0x31});
    portal_up();
    CHECK(!strcmp(fake_wifi_ap_ssid(), "panel-setup-C432"), "the access point has another name", "a chip with Wi-Fi");
    fake_wifi_no_radio(true);
    portal_up();
    CHECK(!strcmp(fake_wifi_ap_ssid(), "panel-setup-C431"), "the access point is not named after the board", "a chip without Wi-Fi");
    fake_wifi_no_radio(false);
}

/* `seconds` of the panel's time, its tasks and timers running. */
static void pass(int seconds)
{
    for (int step = 0; step < seconds * 10; step++) {
        host_clock_advance_us(100 * 1000);
        host_task_pump();
    }
}

/* A store that takes no write: said on the page, and the panel stays as it is. */
static void unsaved(void)
{
    portal_up();
    fake_nvs_refuse_writes(1);
    fake_httpd_request("/save", HTTP_POST, "ssid=Home&pass=correcthorse");
    fake_nvs_refuse_writes(0);
    CHECK(s_restarts == 0, "the panel restarted", "a store that takes no write");
    CHECK(strstr(fake_httpd_reply(), "could not save"), "the page does not say so", "a store that takes no write");
}

static void joining(const char *ssid)
{
    fake_nvs_reset();
    nvs_flash_init();
    panel_wifi_store(ssid, "correcthorse");
    fake_wifi_reset();
}

/* A join is asked for again until the network answers, at most 30 s apart, and no longer. */
static void joins_again(void)
{
    joining("Home");
    fake_wifi_refuse_connects(9);
    fake_wifi_join_succeeds(0x0100000a);
    panel_wifi_start(NULL);
    pass(1 + 2 + 3 + 4 + 5 + 6 + 30 + 30 + 30 + 2);
    CHECK(fake_wifi_connect_count() == 10 && panel_wifi_is_connected(), "a refused join is not asked for again", "nine refusals");
    pass(60);
    CHECK(fake_wifi_connect_count() == 10, "a joined panel joins again", "nine refusals");

    joining("Home");
    fake_wifi_join_fails();
    panel_wifi_start(NULL);
    pass(120);
    int asked = fake_wifi_connect_count();
    CHECK(asked >= 9 && asked <= 11, "the back-off is not 1 to 6 s, then 30 s", "a network that is away");
}

/* A radio that does not start: the panel runs on and says why. The last case, as the radio stays off until a restart. */
static void no_radio(void)
{
    joining("Home");
    fake_wifi_start_fail(ESP_ERR_NO_MEM);
    CHECK(!panel_wifi_unavailable(), "it is said before it happened", "a radio that does not start");
    CHECK(panel_wifi_start(NULL) == ESP_ERR_NO_MEM, "the error is not passed on", "a radio that does not start");
    CHECK(panel_wifi_unavailable(), "the Wi-Fi screen has no reason to show", "a radio that does not start");
    CHECK(!fake_wifi_holds_driver(), "its memory is not given back", "a radio that does not start");
    pass(60);
    CHECK(fake_wifi_connect_count() == 0 && !panel_wifi_is_connected(), "a join is tried on it", "a radio that does not start");
}

static void around_the_page(void)
{
    unsaved();
    joins_again();
    no_radio();
}

int main(int count, char **arguments)
{
    if (count > 1 && !strcmp(arguments[1], "page")) {   /* for test_wifi_portal_link.js */
        portal_up();
        fake_httpd_request("/", HTTP_GET, NULL);
        fputs(fake_httpd_reply(), stdout);
        return 0;
    }
    char body[2048], ssid[128], password[128];

    named();
    sent("a plain form", "ssid=Home+Net&pass=correct+horse", "Home Net", "correct horse");
    sent("an open network", "ssid=Cafe&pass=", "Cafe", "");
    sent("escapes", "ssid=Caf%C3%A9&pass=a%26b%3Dc%2Bd%25", "Caf\xc3\xa9", "a&b=c+d%");

    strcpy(body, "ssid=Home&pass=");
    repeat(body, "%21", 30);
    password[0] = '\0';
    repeat(password, "!", 30);
    sent("a password of 30 symbols, 90 bytes encoded", body, "Home", password);

    strcpy(body, "ssid=");
    repeat(body, "%C3%A9", 16);
    strcat(body, "&pass=");
    repeat(body, "%66", 64);
    ssid[0] = password[0] = '\0';
    repeat(ssid, "\xc3\xa9", 16);
    repeat(password, "f", 64);
    sent("a name of 32 bytes and a key of 64 digits, all escaped", body, ssid, password);

    strcpy(body, "ssid=");
    repeat(body, "a", 33);
    strcat(body, "&pass=correcthorse");
    sent("a name of 33 bytes", body, NULL, NULL);

    strcpy(body, "ssid=Home&pass=");
    repeat(body, "a", 65);
    sent("a password of 65 bytes", body, NULL, NULL);

    strcpy(body, "ssid=Home&pass=correcthorse&more=");
    repeat(body, "a", 1200);
    sent("a body longer than the form can be", body, NULL, NULL);

    sent("no name", "pass=correcthorse", NULL, NULL);
    sent("an empty name", "ssid=&pass=correcthorse", NULL, NULL);
    sent("an escape that is no hex", "ssid=Home&pass=%zzabcdefgh", NULL, NULL);
    sent("an escape cut by the end", "ssid=Home&pass=abcdefgh%4", NULL, NULL);
    sent("a NUL escape", "ssid=Home%00evil&pass=correcthorse", NULL, NULL);

    s_piece = 7;
    sent("a body that arrives in pieces", "ssid=Home+Net&pass=correct+horse", "Home Net", "correct horse");
    s_piece = 0;

    server_sent("a server line", "ssid=Home&pass=correcthorse&server=mqtt%3A%2F%2Fpanel%3As%40cret%3A%2540%40192.168.1.10%3A1883",
                "mqtt://192.168.1.10:1883", "panel", "s@cret:@");
    server_sent("a WebSocket server line with a path",
                "ssid=Home&pass=correcthorse&server=ws://panel:pw@homeassistant.local:8123/api/lumilang/mqtt%23",
                "ws://homeassistant.local:8123/api/lumilang/mqtt", "panel", "pw");
    server_sent("a login without a password", "ssid=Home&pass=correcthorse&server=mqtt://panel@10.0.0.2", "mqtt://10.0.0.2:1883",
                "panel", "");
    server_sent("an empty server line", "ssid=Home&pass=correcthorse&server=", NULL, NULL, "");
    server_sent("no server field", "ssid=Home&pass=correcthorse", NULL, NULL, "");
    server_sent("a server line without a login", "ssid=Home&pass=correcthorse&server=mqtt://10.0.0.2", "mqtt://10.0.0.2:1883", "", "");
    server_sent("an address alone", "ssid=Home&pass=correcthorse&server=10.0.0.2", "mqtt://10.0.0.2:1883", "", "");
    lines_refused();
    strcpy(body, "ssid=Home&pass=correcthorse&server=mqtt://");
    repeat(body, "a", 32);
    strcat(body, ":pw@10.0.0.2");
    server_refused("a login of 32 bytes", body);
    strcpy(body, "ssid=Home&pass=correcthorse&server=mqtt://a:pw@");
    repeat(body, "h", 90);
    server_refused("an address of 97 bytes", body);
    claim_sent();
    strcpy(body, "ssid=Home&pass=correcthorse&server=mqtt://a:pw@10.0.0.2%23");
    repeat(body, "c", 48);
    server_refused("a claim of 48 bytes", body);
    /* Every part as long as it may be and every byte escaped: panel_wifi.c's SERVER_LINE_BYTES holds it. */
    char address[96] = "mqtt://", login[32] = "", key[96] = "";
    repeat(address, "h", 88);
    repeat(login, "l", 31);
    repeat(key, "k", 95);
    strcpy(body, "ssid=Home&pass=correcthorse&server=%6D%71%74%74%3A%2F%2F");
    repeat(body, "%6C", 31);
    strcat(body, "%3A");
    repeat(body, "%6B", 95);
    strcat(body, "%40");
    repeat(body, "%68", 88);
    strcat(body, "%23");
    repeat(body, "%63", 47);
    server_sent("the longest server line, all escaped", body, address, login, key);

    portal_up();
    fake_httpd_request("/", HTTP_GET, NULL);
    CHECK(strstr(fake_httpd_reply(), "<meta charset=utf-8>"), "the form does not say it sends UTF-8", "the page");
    around_the_page();
    printf(s_failures ? "wifi portal: %d FAILED\n" : "wifi portal: ok\n", s_failures);
    return s_failures != 0;
}
