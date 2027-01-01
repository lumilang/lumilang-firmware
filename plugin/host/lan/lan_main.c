/* @req PLG-186
 * The OS on this machine in real time, with the panel's own page on a real socket: app_main() as host_os.c boots it,
 * then the UI loop runs until the input ends, taking one command a line:
 *
 *   press X Y | shot PATH | texts | open ID | home | quit
 *
 * Each answers one `@@LAN ...` line. State that survives a restart is in files ($CAP_KEEP_DIR, $LAN_STORAGE), so a
 * kill -9 is a power cut. */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/task.h"
#include "host_board.h"
#include "host_os_env.h"
#include "lumilang.h"
#include "lumilang_debug.h"
#include "lumilang_dump.h"
#include "panel.h"
#include "platform.h"
#include "plug.h"
#include "png_write.h"

void app_main(void);

static int64_t real_microseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t) now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* The harness clock follows the wall clock; the tasks run when due, every 10 ms at the latest. */
static void run_until(int64_t end)
{
    static int64_t last;
    if (!last) last = real_microseconds();
    do {
        int64_t now = real_microseconds();
        host_clock_advance_us(now - last);
        last = now;
        host_task_pump();
        host_task_idle(10000, true);
    } while (real_microseconds() < end);
}

static void run_ms(int milliseconds) { run_until(real_microseconds() + milliseconds * 1000LL); }

static void press(int x, int y)
{
    g_board_pointer.x = x;
    g_board_pointer.y = y;
    g_board_pointer.pressed = true;
    run_ms(120);
    g_board_pointer.pressed = false;
    run_ms(250);
}

/* The verbs that read or touch the screen; false when `word` is none of them. */
static bool screen_verb(const char *word, const char *argument, const char *second)
{
    if (!strcmp(word, "press") && second) {
        press(atoi(argument), atoi(second));
        printf("@@LAN {\"press\":true}\n");
    } else if (!strcmp(word, "shot") && argument) {
        lumilang_refresh_now();
        bool written = png_write_rgb(argument, host_board_rgb(), host_board_width(), host_board_height());
        printf("@@LAN {\"shot\":%s}\n", written ? "true" : "false");
    } else if (!strcmp(word, "texts")) {
        lumilang_dump_tree();
        printf("@@LAN {\"texts\":true}\n");
    } else {
        return false;
    }
    return true;
}

/* The verbs that choose what the panel runs, and the one that ends the run; false when `word` is none of them. */
static bool app_verb(const char *word, const char *argument)
{
    if (!strcmp(word, "open") && argument) {
        printf("@@LAN {\"open\":%s}\n", plug_open(argument) ? "true" : "false");
    } else if (!strcmp(word, "home")) {
        plug_home();
        printf("@@LAN {\"home\":true}\n");
    } else if (!strcmp(word, "quit")) {
        fflush(stdout);
        exit(0);
    } else {
        return false;
    }
    return true;
}

static void answer(char *line)
{
    char *word = strtok(line, " \r\n"), *argument = strtok(NULL, " \r\n"), *second = strtok(NULL, " \r\n");
    if (!word) return;
    if (!screen_verb(word, argument, second) && !app_verb(word, argument))
        printf("@@LAN {\"unknown\":\"%s\"}\n", word);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    int width = 320, height = 240;
    if (argc > 1 && sscanf(argv[1], "%dx%d", &width, &height) != 2) {
        fprintf(stderr, "usage: lan [WxH], commands on stdin\n");
        return 2;
    }
    fake_heap_spiram_free = 8u << 20;   /* a board with PSRAM, which `python` asks for */
    fake_platform_reset_all();
    host_board_reset();
    const char *shape = getenv("LAN_SHAPE");
    host_board_set_shape(shape ? shape : "rect");
    esp_log_level_set("*", ESP_LOG_INFO);   /* as a release image: a program reads the log */
    host_clock_set_us(0);
    fake_app_desc("0.1.0+hosted", "panel");
    host_os_store_board(width, height, "dlc35010r");
    fake_nvs_put_str("wifi", "ssid", "workshop");
    fake_nvs_put_str("wifi", "pass", "hunter2");
    fake_wifi_join_succeeds(0x0A00A8C0u);
    app_main();
    run_ms(1500);
    printf("@@LAN {\"ready\":true}\n");
    fflush(stdout);

    char line[512];
    size_t used = 0;
    fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK);
    for (;;) {
        run_ms(10);
        ssize_t got = read(STDIN_FILENO, line + used, sizeof line - 1 - used);
        if (got == 0) return 0;
        if (got > 0) used += (size_t) got;
        line[used] = '\0';
        for (char *end; (end = strchr(line, '\n')) != NULL;) {
            *end = '\0';
            char command[sizeof line];
            memcpy(command, line, (size_t) (end - line) + 1);
            used -= (size_t) (end - line) + 1;
            memmove(line, end + 1, used + 1);
            answer(command);
        }
        if (used == sizeof line - 1) used = 0;
    }
}
