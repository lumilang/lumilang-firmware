/*
 * The probe's console — which mostly means the probe asking, not being asked.
 *
 * Identifying an unknown panel is a search, not a report: try a pin map, read
 * what came back, try the next. A one-shot firmware makes every step of that
 * search cost a reflash, which is why a console exists at all.
 *
 * But a console you have to know the vocabulary of is its own barrier, so the
 * probe leads: it offers what to do next as named choices and waits. Each
 * question goes out as a structured line carrying its own options, so the
 * flashing page can draw buttons or a drop-down without knowing a thing about
 * the command set — and a plain terminal can still answer by typing the value.
 *
 * The reader and the interaction loop are separate tasks on purpose: it lets a
 * handler ask the operator a question and block for the answer while lines
 * keep arriving.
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

#include "board_profiles.h"
#include "probe.h"

#define CTRL_UART       UART_NUM_0
#define PROBE_LINE_MAX  96
#define QUEUE_DEPTH     4
#define MENU_TIMEOUT_MS 300000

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

/* An answer may be the option value, its label, or its 1-based index. Anything
 * else is rejected out loud rather than guessed at: a misread answer during
 * bring-up is worse than no answer, because it looks like progress. */
static int match_option(const char *ans, const probe_option_t *opts, size_t n)
{
    if (ans[0] == '\0') {
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        if (strcasecmp(ans, opts[i].value) == 0 ||
            strcasecmp(ans, opts[i].label) == 0) {
            return (int) i;
        }
        char idx[12];
        snprintf(idx, sizeof(idx), "%u", (unsigned) i + 1);
        if (strcmp(ans, idx) == 0) {
            return (int) i;
        }
    }
    return -1;
}

static int console_ask(const char *id, const char *question, probe_ui_t ui,
                       const probe_option_t *opts, size_t n, int timeout_ms)
{
    /* Emitted as one line so a host can parse it without buffering state. */
    char buf[380];
    int len = snprintf(buf, sizeof(buf),
                       "{\"t\":\"ask\",\"id\":\"%s\",\"q\":\"%s\",\"ui\":\"%s\",\"opts\":[",
                       id, question, ui == PROBE_UI_SELECT ? "select" : "buttons");
    for (size_t i = 0; i < n && len > 0 && len < (int) sizeof(buf); i++) {
        len += snprintf(buf + len, sizeof(buf) - len, "%s{\"v\":\"%s\",\"l\":\"%s\"}",
                        i ? "," : "", opts[i].value, opts[i].label);
    }
    snprintf(buf + len, sizeof(buf) - len, "],\"timeout_ms\":%d}", timeout_ms);
    s_sink(buf);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    char line[PROBE_LINE_MAX];
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        if (now >= deadline) {
            probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"value\":null,"
                        "\"note\":\"timed out\"}", id);
            return -1;
        }
        if (!pop_line(line, deadline - now)) {
            continue;
        }
        int idx = match_option(line, opts, n);
        if (idx >= 0) {
            probe_emitf("{\"t\":\"answer\",\"id\":\"%s\",\"value\":\"%s\"}",
                        id, opts[idx].value);
            return idx;
        }
        probe_emitf("{\"t\":\"err\",\"msg\":\"not one of the options\","
                    "\"id\":\"%s\",\"got\":\"%s\"}", id, line);
    }
}

static probe_ask_fn s_asker = console_ask;

void probe_ask_set(probe_ask_fn asker)
{
    s_asker = asker ? asker : console_ask;
}

int probe_ask(const char *id, const char *question, probe_ui_t ui,
              const probe_option_t *opts, size_t n, int timeout_ms)
{
    return s_asker(id, question, ui, opts, n, timeout_ms);
}

/* ---- commands ---------------------------------------------------------- */

static const char *HELP[] = {
    "menu              go back to being asked what to do",
    "help              this list",
    "identify          board, efuse and a full I2C sweep",
    "board             chip, flash, PSRAM, MAC",
    "efuse             what the silicon says about its own package",
    "boards            the board table generated from boards/*.yml",
    "i2c               scan every safe candidate pin pair",
    "i2c <sda> <scl>   scan one named bus",
    "gpio <n> <0|1>    drive one pin, if it is safe to drive",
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

static void cmd_identify(void)
{
    probe_report_board();
    probe_report_efuse();
    probe_emitf("{\"t\":\"scan\",\"note\":\"probing safe touch I2C pin pairs\"}");
    if (probe_scan_i2c() == 0) {
        probe_emitf("{\"t\":\"note\",\"msg\":\"no I2C touch found = likely "
                    "resistive (XPT2046 on SPI), which this scan cannot see\"}");
    }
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
    } else if (strcmp(buf, "identify") == 0) {
        cmd_identify();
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
        } else if (probe_scan_i2c() == 0) {
            probe_emitf("{\"t\":\"note\",\"msg\":\"nothing answered on any safe "
                        "candidate pair\"}");
        }
    } else if (strcmp(buf, "gpio") == 0) {
        int n, level;
        char *p = arg;
        if (next_int(&p, &n) && next_int(&p, &level)) {
            if (probe_pin_is_dangerous(n)) {
                probe_emitf("{\"t\":\"err\",\"msg\":\"refused: flash/PSRAM pin or "
                            "not usable as an output on this chip\",\"pin\":%d}", n);
            } else {
                probe_emitf("{\"t\":\"gpio\",\"pin\":%d,\"level\":%d}", n, level ? 1 : 0);
            }
        } else {
            probe_emitf("{\"t\":\"err\",\"msg\":\"usage: gpio <n> <0|1>\"}");
        }
    } else {
        probe_emitf("{\"t\":\"err\",\"msg\":\"unknown command\",\"cmd\":\"%s\","
                    "\"note\":\"try help, or menu to be asked instead\"}", buf);
    }

    s_sink = saved;
}

/* ---- the interaction loop ---------------------------------------------- */

typedef enum { MODE_MENU, MODE_COMMAND } mode_t;
static mode_t s_mode = MODE_MENU;

/* Values double as commands, so choosing from the menu and typing the word are
 * literally the same path. There is no second implementation to drift. */
static const probe_option_t MAIN_MENU[] = {
    {"identify", "Identify this board"},
    {"i2c",      "Scan the I2C buses"},
    {"boards",   "Show the known boards"},
    {"console",  "Type commands instead"},
};

static void menu_once(void)
{
    int i = probe_ask("main", "What next?", PROBE_UI_BUTTONS,
                      MAIN_MENU, sizeof(MAIN_MENU) / sizeof(MAIN_MENU[0]),
                      MENU_TIMEOUT_MS);
    if (i < 0) {
        /* Nobody is watching. Stop asking into an empty room, but leave the
         * port useful rather than dead. */
        s_mode = MODE_COMMAND;
        probe_emitf("{\"t\":\"note\",\"msg\":\"no answer - switching to typed "
                    "commands. Type menu to be asked again.\"}");
        return;
    }
    if (strcmp(MAIN_MENU[i].value, "console") == 0) {
        s_mode = MODE_COMMAND;
        probe_emitf("{\"t\":\"note\",\"msg\":\"typed commands. help lists them; "
                    "menu goes back to being asked.\"}");
        return;
    }
    probe_console_dispatch(MAIN_MENU[i].value, NULL);
}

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

static void interaction_task(void *arg)
{
    (void) arg;
    char line[PROBE_LINE_MAX];
    for (;;) {
        if (s_mode == MODE_MENU) {
            menu_once();
        } else if (pop_line(line, portMAX_DELAY)) {
            if (strcmp(line, "menu") == 0) {
                s_mode = MODE_MENU;
            } else {
                probe_console_dispatch(line, NULL);
            }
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
    xTaskCreate(interaction_task, "probe_ui", 4096, NULL, 4, NULL);
}
/* @req end */
