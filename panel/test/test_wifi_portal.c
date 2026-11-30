/* @req PROV-1 @req SEC-2. panel_wifi.c's setup portal, unchanged, over the httpd, Wi-Fi and NVS doubles: what POST /save
 * stores is what the form named, or nothing, and a name of 32 bytes or a key of 64 digits reaches the radio whole.
 * Run by build.yml's "The serial door's keep and Wi-Fi verbs". */
#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "panel.h"
#include "platform.h"
#include "power_sleep.h"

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

/* `count` copies of `piece` after `text`. */
static void repeat(char *text, const char *piece, int count)
{
    for (int copy = 0; copy < count; copy++) strcat(text, piece);
}

int main(void)
{
    char body[512], ssid[128], password[128];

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
    repeat(body, "a", 300);
    sent("a body longer than the form can be", body, NULL, NULL);

    sent("no name", "pass=correcthorse", NULL, NULL);
    sent("an empty name", "ssid=&pass=correcthorse", NULL, NULL);
    sent("an escape that is no hex", "ssid=Home&pass=%zzabcdefgh", NULL, NULL);
    sent("an escape cut by the end", "ssid=Home&pass=abcdefgh%4", NULL, NULL);
    sent("a NUL escape", "ssid=Home%00evil&pass=correcthorse", NULL, NULL);

    s_piece = 7;
    sent("a body that arrives in pieces", "ssid=Home+Net&pass=correct+horse", "Home Net", "correct horse");
    s_piece = 0;

    portal_up();
    fake_httpd_request("/", HTTP_GET, NULL);
    CHECK(strstr(fake_httpd_reply(), "<meta charset=utf-8>"), "the form does not say it sends UTF-8", "the page");

    printf(s_failures ? "wifi portal: %d FAILED\n" : "wifi portal: ok\n", s_failures);
    return s_failures != 0;
}
