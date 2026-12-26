/* @req SEC-60. The panel's Wi-Fi code over its doubles: each line of standard input is a body sent to the setup page's form,
 * then the panel joins what it stored, is refused, tries again, and forgets it; `glass <name>\t<password>` is what the
 * on-screen keyboard hands over. test_no_secret_printed.py searches what it prints and logs. */
#define main wifi_portal_test_main
#include "test_wifi_portal.c"
#undef main

#include "esp_log.h"

int main(void)
{
    char line[2048];
    host_log_level = ESP_LOG_VERBOSE;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        portal_up();
        char *tab = strncmp(line, "glass ", 6) ? NULL : strchr(line, '\t');
        if (tab) {
            *tab = '\0';
            panel_wifi_provision(line + 6, tab + 1);
        } else {
            fake_httpd_request("/save", HTTP_POST, line);
        }
        char name[128] = "";
        printf("stored %d\n", stored("ssid", name, sizeof name));
        fake_wifi_reset();
        fake_wifi_join_fails();
        panel_wifi_start(NULL);
        panel_wifi_forget();
    }
    return 0;
}
