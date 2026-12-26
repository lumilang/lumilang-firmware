/* @req PLG-30 @req PROV-2
 * The operating system as a panel that stays on: app_main() unchanged, the clock the machine's own, the network real
 * (real_esp_mqtt.c, mqtt_link_lan.c) and a person's hand on stdin, one command a line:
 *   tap X Y | tree | shot PATH | pair [STEP [TEXT]] | forget | server LINE | quit
 * `pair` prints the pairing's state with its code, which the tree does not carry, after the step a button would take.
 * Each answer ends with a line `@@DONE`. plugin/host/live_panel.py builds and starts it. */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "board.h"
#include "cap_mqtt.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "lumilang.h"
#include "lumilang_dump.h"
#include "platform.h"
#include "png_write.h"

void app_main(void);

static void frames(int milliseconds)
{
    for (int64_t until = esp_timer_get_time() + milliseconds * 1000LL; esp_timer_get_time() < until; usleep(5000)) {
        host_task_pump();
    }
}

static void tap_at(int x, int y)
{
    g_board_pointer.x = x;
    g_board_pointer.y = y;
    g_board_pointer.pressed = true;
    frames(120);
    g_board_pointer.pressed = false;
    frames(200);
}

static void pair(char *step)
{
    char *text = strchr(step, ' ');
    if (text) *text++ = '\0';
    if (*step && !cap_mqtt_join_step(step, text)) printf("@@ERR %s is refused\n", step);
    cap_mqtt_join_t join = {0};
    bool read = cap_mqtt_join_read(&join);
    printf("@@PAIR {\"open\":%s,\"phase\":%d,\"code\":\"%s\",\"server\":\"%s\"}\n", read ? "true" : "false", join.phase, join.code, join.server);
}

/* False: quit. */
static bool command(char *line)
{
    line[strcspn(line, "\r\n")] = '\0';
    if (!strcmp(line, "quit")) return false;
    int x, y;
    if (sscanf(line, "tap %d %d", &x, &y) == 2) {
        tap_at(x, y);
    } else if (!strcmp(line, "tree")) {
        lumilang_dump_tree();
    } else if (!strncmp(line, "pair", 4) && (!line[4] || line[4] == ' ')) {
        pair(line + 4 + (line[4] == ' '));
    } else if (!strcmp(line, "forget")) {
        if (!cap_mqtt_forget()) printf("@@ERR nothing to forget\n");
    } else if (!strncmp(line, "server ", 7)) {   /* what the setup page's server line keeps, for the next start */
        if (!cap_mqtt_server_line_keep(line + 7)) printf("@@ERR no server in that line\n");
    } else if (!strncmp(line, "shot ", 5)) {
        lumilang_refresh_now();
        if (!png_write_rgb(line + 5, host_board_rgb(), host_board_width(), host_board_height())) printf("@@ERR no picture\n");
    } else {
        printf("@@ERR %s is no command\n", line);
    }
    printf("@@DONE\n");
    fflush(stdout);
    return true;
}

int main(int argc, char **argv)
{
    int width = argc > 1 ? atoi(argv[1]) : 480, height = argc > 2 ? atoi(argv[2]) : 480;
    const char *seed = getenv("PANEL_SEED");
    fake_platform_reset_all();
    host_board_reset();
    host_board_set_shape(argc > 3 ? argv[3] : "rect");
    host_clock_live();
    host_random_seed(seed ? (unsigned) strtoul(seed, NULL, 10) : (unsigned) getpid());   /* the seed is the panel's identity */
    esp_log_level_set("*", ESP_LOG_INFO);
    fake_app_desc("0.1.0+live", "panel");
    host_os_store_board(width, height, "dlc35010r");
    fake_nvs_put_str("wifi", "ssid", "workshop");
    fake_nvs_put_str("wifi", "pass", "hunter2");
    fake_wifi_join_succeeds(0x0A00A8C0u);
    app_main();
    printf("@@LIVE\n");
    fflush(stdout);
    char line[256];
    struct pollfd typed = {.fd = STDIN_FILENO, .events = POLLIN};
    for (bool on = true; on;) {
        frames(20);
        if (poll(&typed, 1, 0) == 1) on = fgets(line, sizeof line, stdin) && command(line);
    }
    return 0;
}
