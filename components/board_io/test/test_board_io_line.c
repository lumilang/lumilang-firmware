/* @req HW-157 @req HW-158. board_io_line, board_io_caps, board_io_verdict and the id lookup, asked by test_board_io_line.py.
 * Built with board_io_panel.c over the host fakes, so the capability report is of a real driver table.
 *   line   stdin: "pins<TAB>text" per case ("!" as text: a NULL line); out: ok|refused, the refusals, the normalised line
 *   check  stdin: a line body; out: the verdict of board_io_line_check as "word key". argv[2]: allowed|refused
 *   ids    stdin: a board id; out: which table rows it finds
 *   caps, words: the capability report and the reason words */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_io_caps.h"
#include "board_io_id.h"
#include "board_io_st7701.h"

static board_io_pin_class_t classify(void *context, int gpio)
{
    const char *classes = context;
    char class = gpio >= 0 && gpio < 64 ? classes[gpio] : 0;
    return class == 'R' ? BOARD_IO_PIN_RESERVED : class ? BOARD_IO_PIN_FREE : BOARD_IO_PIN_ABSENT;
}

/* "0=L00 12=R--" into one class letter a GPIO. */
static void read_pins(const char *record, char classes[64])
{
    memset(classes, 0, 64);
    for (const char *at = record; *at;) {
        char *end;
        long gpio = strtol(at, &end, 10);
        if (*end == '=' && gpio >= 0 && gpio < 64) {
            classes[gpio] = end[1];
        }
        at = strchr(end, ' ');
        at = at ? at + 1 : end + strlen(end);
    }
}

static void print_problems(const board_io_line_t *line)
{
    for (int problem = 0; problem < line->problem_count; problem++) {
        const board_io_verdict_t *each = &line->problem[problem];
        if (each->key[0]) {
            printf("%sline.%s:%s", problem ? " " : "", each->key, board_io_reject_word(each->code));
        } else {
            printf("%sline:%s", problem ? " " : "", board_io_reject_word(each->code));
        }
    }
}

static int read_cases(void)
{
    static char input[4096];
    while (fgets(input, sizeof input, stdin)) {
        input[strcspn(input, "\n")] = '\0';
        char *text = strchr(input, '\t');
        char classes[64];
        board_io_line_t line;
        char written[1024];
        *text++ = '\0';
        read_pins(input, classes);
        board_io_verdict_t verdict = board_io_line_parse(strcmp(text, "!") ? text : NULL, strcmp(input, "-") ? classify : NULL, classes, &line);
        printf("%s\t", verdict.code == BOARD_IO_REJECT_NONE ? "ok" : "refused");
        print_problems(&line);
        printf("\t%s\n", board_io_line_write(&line, written, sizeof written) >= 0 ? written : "-");
    }
    return 0;
}

static int check_lines(const char *borrow)
{
    static char input[4096];
    board_io_caps_t caps;
    board_io_caps_here(&caps);
    while (fgets(input, sizeof input, stdin)) {
        board_io_line_t line;
        input[strcspn(input, "\n")] = '\0';
        board_io_line_parse(input, NULL, NULL, &line);
        board_io_verdict_t verdict = board_io_line_check(&line, &caps, !strcmp(borrow, "allowed") ? BOARD_IO_BORROW_ALLOWED : BOARD_IO_BORROW_REFUSED);
        printf("%s %s\n", board_io_reject_word(verdict.code), verdict.key);
    }
    return 0;
}

/* The controllers `id` has an init override for, comma-separated, or "-". */
static void print_overrides(const char *id)
{
    const char *separator = "";
    for (int kind = 1; kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
        if (board_io_init_override(id, (board_io_panel_kind_t) kind)) {
            printf("%s%s", separator, board_io_panel_name((board_io_panel_kind_t) kind));
            separator = ",";
        }
    }
    printf("%s", *separator ? "" : "-");
}

static int look_up_ids(void)
{
    char id[512];
    while (fgets(id, sizeof id, stdin)) {
        id[strcspn(id, "\n")] = '\0';
        const board_io_revisions_t *revisions = board_io_revisions(id);
        size_t size = 0;
        const uint8_t *sequence = board_io_st7701_sequence(id, &size);
        printf("%s\t", revisions ? revisions->board : "-");
        print_overrides(id);
        printf("\t%s\n", sequence != board_io_st7701_sequence(NULL, &size) ? "own" : "default");
    }
    return 0;
}

int main(int count, char **words)
{
    char report[8192];
    if (count > 1 && !strcmp(words[1], "line")) {
        return read_cases();
    }
    if (count > 2 && !strcmp(words[1], "check")) {
        return check_lines(words[2]);
    }
    if (count > 1 && !strcmp(words[1], "ids")) {
        return look_up_ids();
    }
    if (count > 1 && !strcmp(words[1], "caps")) {
        board_io_caps_t caps;
        board_io_caps_here(&caps);
        printf("%d %s\n", board_io_caps_json(&caps, report, sizeof report), report);
        printf("%d\n", board_io_caps_json(&caps, report, 20));
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "words")) {
        for (int code = 0; code < BOARD_IO_REJECT_COUNT; code++) {
            printf("%s\t%s\n", board_io_reject_word((board_io_reject_t) code), board_io_reject_text((board_io_reject_t) code));
        }
        return 0;
    }
    return 2;
}
