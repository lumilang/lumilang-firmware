/*
 * The probe's command console.
 *
 * Identifying an unknown panel is a search, not a report: try a pin map, read
 * what came back, try the next. A one-shot firmware makes every step of that
 * search cost a reflash, which is why this exists.
 *
 * The reader and the dispatcher are separate tasks on purpose. It means a
 * command handler can itself ask the operator a question and block waiting for
 * the answer, while lines keep arriving — which is what probe_ask() needs.
 */
/* @req HW-3 begin */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "probe.h"
#include "board_profiles.h"

#define CTRL_UART   UART_NUM_0
#define PROBE_LINE_MAX    96
#define QUEUE_DEPTH 4

static QueueHandle_t s_lines;

/* ---- output sink ------------------------------------------------------- */

static void stdout_sink(const char *line)
{
    printf("%s\n", line);
    fflush(stdout);
}

static probe_sink_fn s_sink = stdout_sink;

void probe_emit_set(probe_sink_fn sink)
{
    s_sink = sink ? sink : stdout_sink;
}

void probe_emitf(const char *fmt, ...)
{
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    s_sink(buf);
}

/* ---- asking the operator ----------------------------------------------- */

static bool pop_line(char *out, TickType_t wait)
{
    return s_lines && xQueueReceive(s_lines, out, wait) == pdTRUE;
}

/* Matches an answer to an option: the option word itself, its unique first
 * letter, or its index. Anything else is rejected out loud rather than
 * guessed at - a misread answer during bring-up is worse than no answer. */
static int match_option(const char *ans, const char *const *opts)
{
    if (ans[0] == '\0') {
        return -1;
    }
    for (int i = 0; opts[i]; i++) {
        if (strcasecmp(ans, opts[i]) == 0) {
            return i;
        }
        if (ans[1] == '\0' && tolower((unsigned char) ans[0])
                           == tolower((unsigned char) opts[i][0])) {
            return i;
        }
        char idx[12];
        snprintf(idx, sizeof(idx), "%d", i + 1);
        if (strcmp(ans, idx) == 0) {
            return i;
        }
    }
    return -1;
}

static int console_ask(const char *question, const char *const *opts, int timeout_ms)
{
    char opt_json[160] = "";
    for (int i = 0; opts[i]; i++) {
        strlcat(opt_json, i ? ",\"" : "\"", sizeof(opt_json));
        strlcat(opt_json, opts[i], sizeof(opt_json));
        strlcat(opt_json, "\"", sizeof(opt_json));
    }
    probe_emitf("{\"t\":\"ask\",\"q\":\"%s\",\"opts\":[%s]}", question, opt_json);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    char line[PROBE_LINE_MAX];
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline) {
            probe_emitf("{\"t\":\"ask\",\"answer\":null,\"note\":\"timed out\"}");
            return -1;
        }
        if (!pop_line(line, deadline - now)) {
            continue;
        }
        int idx = match_option(line, opts);
        if (idx >= 0) {
            probe_emitf("{\"t\":\"ask\",\"answer\":\"%s\"}", opts[idx]);
            return idx;
        }
        probe_emitf("{\"t\":\"err\",\"msg\":\"not one of the options\",\"got\":\"%s\"}",
                    line);
    }
}

static probe_ask_fn s_asker = console_ask;

void probe_ask_set(probe_ask_fn asker)
{
    s_asker = asker ? asker : console_ask;
}

int probe_ask(const char *question, const char *const *opts, int timeout_ms)
{
    return s_asker(question, opts, timeout_ms);
}

/* ---- commands ---------------------------------------------------------- */

static const char *HELP[] = {
    "help              this list",
    "board             chip, flash, PSRAM, MAC",
    "efuse             what the silicon says about its own package",
    "boards            the board table generated from boards/*.yml",
    "i2c               scan every safe candidate pin pair",
    "i2c <sda> <scl>   scan one named bus",
    "gpio <n> <0|1>    drive one pin, if it is safe to drive",
    "ask               check that question-and-answer works end to end",
    NULL,
};

static bool next_int(char **p, int *out)
{
    while (**p == ' ') {
        (*p)++;
    }
    if (**p == '\0') {
        return false;
    }
    char *end = NULL;
    long v = strtol(*p, &end, 0);
    if (end == *p) {
        return false;
    }
    *p = end;
    *out = (int) v;
    return true;
}

void probe_console_dispatch(const char *line, probe_sink_fn reply)
{
    probe_sink_fn saved = s_sink;
    if (reply) {
        s_sink = reply;
    }

    char buf[PROBE_LINE_MAX];
    strlcpy(buf, line, sizeof(buf));
    char *arg = buf;
    while (*arg && *arg != ' ') {
        arg++;
    }
    if (*arg) {
        *arg++ = '\0';
    }

    if (buf[0] == '\0') {
        /* blank line - a prompt, not an error */
    } else if (strcmp(buf, "help") == 0 || strcmp(buf, "?") == 0) {
        for (int i = 0; HELP[i]; i++) {
            probe_emitf("{\"t\":\"help\",\"cmd\":\"%s\"}", HELP[i]);
        }
    } else if (strcmp(buf, "board") == 0) {
        probe_report_board();
    } else if (strcmp(buf, "efuse") == 0) {
        probe_report_efuse();
    } else if (strcmp(buf, "boards") == 0) {
        probe_report_boards();
    } else if (strcmp(buf, "i2c") == 0) {
        int sda, scl;
        char *p = arg;
        if (next_int(&p, &sda) && next_int(&p, &scl)) {
            int n = probe_scan_i2c_pins(sda, scl);
            if (n < 0) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"pins unusable on this chip\","
                            "\"sda\":%d,\"scl\":%d}", sda, scl);
            } else if (n == 0) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"nothing answered\","
                            "\"sda\":%d,\"scl\":%d}", sda, scl);
            }
        } else {
            if (probe_scan_i2c() == 0) {
                probe_emitf("{\"t\":\"note\",\"msg\":\"nothing answered on any "
                            "safe candidate pair\"}");
            }
        }
    } else if (strcmp(buf, "gpio") == 0) {
        int n, level;
        char *p = arg;
        if (next_int(&p, &n) && next_int(&p, &level)) {
            probe_emitf("{\"t\":\"gpio\",\"pin\":%d,\"level\":%d,\"done\":%s}",
                        n, level ? 1 : 0,
                        probe_pin_is_dangerous(n) ? "false" : "true");
            if (probe_pin_is_dangerous(n)) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"refused: flash/PSRAM pin or "
                            "not usable as an output on this chip\",\"pin\":%d}", n);
            }
        } else {
            probe_emitf("{\"t\":\"err\",\"msg\":\"usage: gpio <n> <0|1>\"}");
        }
    } else if (strcmp(buf, "ask") == 0) {
        static const char *const YN[] = {"yes", "no", NULL};
        probe_ask("can you read this line?", YN, 30000);
    } else {
        probe_emitf("{\"t\":\"err\",\"msg\":\"unknown command\",\"cmd\":\"%s\","
                    "\"note\":\"try help\"}", buf);
    }

    s_sink = saved;
}

/* ---- transport --------------------------------------------------------- */

static void reader_task(void *arg)
{
    (void) arg;
    static char line[PROBE_LINE_MAX];
    size_t len = 0;

    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(CTRL_UART, &ch, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            line[len] = '\0';
            /* Trailing spaces are the difference between a command working and
             * a baffling "unknown command" after a paste. */
            while (len && line[len - 1] == ' ') {
                line[--len] = '\0';
            }
            xQueueSend(s_lines, line, 0);
            len = 0;
        } else if (len < PROBE_LINE_MAX - 1) {
            line[len++] = (char) ch;
        }
    }
}

static void console_task(void *arg)
{
    (void) arg;
    char line[PROBE_LINE_MAX];
    for (;;) {
        if (pop_line(line, portMAX_DELAY)) {
            probe_console_dispatch(line, NULL);
        }
    }
}

void probe_console_start(void)
{
    s_lines = xQueueCreate(QUEUE_DEPTH, PROBE_LINE_MAX);
    if (!s_lines) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"console queue alloc failed\"}");
        return;
    }
    if (uart_driver_install(CTRL_UART, 1024, 0, 0, NULL, 0) != ESP_OK) {
        probe_emitf("{\"t\":\"err\",\"msg\":\"console uart install failed\"}");
        return;
    }
    xTaskCreate(reader_task, "probe_rx", 3072, NULL, 5, NULL);
    xTaskCreate(console_task, "probe_cmd", 4096, NULL, 4, NULL);
    probe_emitf("{\"t\":\"console\",\"ready\":true,\"note\":\"type help\"}");
}
/* @req end */
