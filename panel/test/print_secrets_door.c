/* @req SEC-60. The panel's serial door (test_setup_door.c's panel over its doubles) fed standard input line by line;
 * what it prints and logs is what test_no_secret_printed.py searches. */
#define main serial_door_test_main
#include "test_setup_door.c"
#undef main

int main(void)
{
    char line[SETUP_LINE_MAX];
    host_log_level = ESP_LOG_VERBOSE;
    fake_nvs_reset();
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        printf("line %s\n", panel_setup_feed(line) ? "taken" : "left");
    }
    return 0;
}
