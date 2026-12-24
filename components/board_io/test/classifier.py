#!/usr/bin/env python3
# @req HW-64
"""board_io_select.c compiled with a small driver, and the questions it answers: a controller name's panel and touch family, the driver a name chooses, an expander chip.
Shared by test_board_io.py and tools/hwsupport.py, which asks it what the firmware drives."""
import subprocess
from pathlib import Path

COMPONENT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_io.h"
#include "board_io_caps.h"
#include "board_io_st7701.h"
/* A touch bus: each word pair is an address that answers and the byte its register reads (-1 none). */
static char **s_simulated;
static int s_simulated_count;
static bool sim_answers(void *context, uint8_t address)
{
    (void) context;
    for (int index = 0; index + 1 < s_simulated_count; index += 2) {
        if (strtol(s_simulated[index], NULL, 0) == address) return true;
    }
    return false;
}
static bool sim_read(void *context, uint8_t address, uint16_t register_index, uint8_t *value)
{
    (void) context;
    (void) register_index;
    for (int index = 0; index + 1 < s_simulated_count; index += 2) {
        if (strtol(s_simulated[index], NULL, 0) == address && atoi(s_simulated[index + 1]) >= 0) {
            *value = (uint8_t) atoi(s_simulated[index + 1]);
            return true;
        }
    }
    return false;
}
int main(int count, char **words)
{
    char line[256];
    if (count > 2 && !strcmp(words[1], "expander")) {
        board_io_expander_kind_t kind = board_io_expander_kind(words[2]);
        printf("%s\n", kind == BOARD_IO_EXPANDER_CH422G ? "ch422g" : kind == BOARD_IO_EXPANDER_TCA9554 ? "tca9554"
                      : kind == BOARD_IO_EXPANDER_XL9535 ? "xl9535" : kind == BOARD_IO_EXPANDER_PI4IOE5V6408 ? "pi4ioe5v6408"
                      : kind == BOARD_IO_EXPANDER_AW9523 ? "aw9523" : kind == BOARD_IO_EXPANDER_PCF8574 ? "pcf8574"
                      : kind == BOARD_IO_EXPANDER_NONE ? "none" : "refused");
        return 0;
    }
    if (count > 1 && !strncmp(words[1], "tables", 6)) {   /* tables: the name tables as board_io_tables_json writes them; tables_length: its return, whole and into 20 bytes */
        char report[4096];
        int whole = board_io_tables_json(report, sizeof report);
        if (!strcmp(words[1], "tables")) {
            printf("%s\n", report);
        } else {
            printf("%d %d\n", whole, board_io_tables_json(report, 20));
        }
        return 0;
    }
    if (count > 2 && !strcmp(words[1], "rgb")) {   /* rgb <controller>: board_io_rgb_init */
        printf("%d\n", (int) board_io_rgb_init(words[2]));
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "touch_names")) {   /* every touch kind's name, UNKNOWN excluded */
        for (int kind = 1; kind < BOARD_IO_TOUCH_KIND_COUNT; kind++) printf("%s\n", board_io_touch_name((board_io_touch_kind_t) kind));
        return 0;
    }
    if (count > 2 && !strcmp(words[1], "pi4ioe")) {   /* pi4ioe <id byte>: 1 when it names the chip */
        printf("%d\n", board_io_diodes_identity((uint8_t) strtol(words[2], NULL, 0)));
        return 0;
    }
    if (count > 2 && !strcmp(words[1], "st7701")) {   /* st7701 <board>: the sequence it is sent */
        int steps = 0;
        const st7701_op_t *sequence = board_io_st7701_sequence(words[2], &steps);
        for (int step = 0; step < steps; step++) {
            printf("%02x %u %u", sequence[step].cmd, sequence[step].n, sequence[step].ms);
            for (int byte = 0; byte < sequence[step].n; byte++) printf(" %02x", sequence[step].d[byte]);
            printf("\n");
        }
        return 0;
    }
    if (count > 2 && !strcmp(words[1], "st7701-blank")) {   /* st7701-blank <board>: the command that blanks it in sleep, or none */
        int steps = 0;
        const st7701_op_t *blank = board_io_st7701_blank(words[2], true, &steps);
        if (blank) printf("%02x\n", blank->cmd); else printf("none\n");
        return 0;
    }
    if (count > 2 && !strcmp(words[1], "revision")) {   /* revision <board> [answering address register-byte]... */
        const board_io_revisions_t *table = board_io_revisions(words[2]);
        board_io_revision_bus_t bus = {.answers = sim_answers, .read = sim_read, .context = NULL};
        s_simulated = words + 3;
        s_simulated_count = count - 3;
        const board_io_revision_t *found = board_io_revision_pick(table, &bus);
        printf("%s\n", !table ? "no table" : found ? found->controller : "none");
        if (found) {
            printf("%s %d %d %d %d %d %d %d %d %d %d\n", found->touch, found->touch_address, found->hold_low_gpio,
                   found->lane_mbps, found->pclk_hz, found->hsync_pulse, found->hsync_back, found->hsync_front,
                   found->vsync_pulse, found->vsync_back, found->vsync_front);
        }
        return 0;
    }
    if (count > 3 && !strcmp(words[1], "override")) {
        const board_io_init_override_t *found = board_io_init_override(words[2], board_io_panel_kind(words[3]));
        for (int step = 0; found && step < found->count; step++) {
            const board_io_lcd_command_t *command = &found->commands[step];
            printf("%02x %u %u", command->command, (unsigned) command->length, command->delay_ms);
            for (size_t byte = 0; byte < command->length; byte++) {
                printf(" %02x", ((const unsigned char *) command->data)[byte]);
            }
            printf("\n");
        }
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "dsi")) {
        for (int kind = 0; kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
            printf("%s %d\n", board_io_panel_name((board_io_panel_kind_t) kind),
                   board_io_dsi_controller((board_io_panel_kind_t) kind));
        }
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "ids")) {
        for (int address = 0; address < 128; address++) {
            const board_io_chip_id_t *id = board_io_chip_id_for((uint8_t) address);
            if (id) printf("%d %d %d\n", address, id->length, id->register_length);
        }
        printf("known %d\n", BOARD_IO_KNOWN_I2C_COUNT);
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "tries")) {   /* tries <kind> <address>: kind address reset, per attempt */
        board_io_touch_try_t tries[BOARD_IO_TOUCH_TRIES];
        board_io_touch_tries((board_io_touch_kind_t) atoi(words[2]), (uint16_t) strtol(words[3], NULL, 0), tries);
        for (int i = 0; i < BOARD_IO_TOUCH_TRIES; i++) printf("%d %d %d\n", tries[i].kind, tries[i].address, tries[i].reset);
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "range")) {   /* range b0 b1 b2 b3 x_max y_max: verdict gx gy */
        uint8_t reg[4];
        for (int i = 0; i < 4; i++) reg[i] = (uint8_t) strtol(words[2 + i], NULL, 0);
        int gx, gy, verdict = board_io_gt911_range(reg, atoi(words[6]), atoi(words[7]), &gx, &gy);
        printf("%d %d %d\n", verdict, gx, gy);
        return 0;
    }
    if (count > 3 && !strcmp(words[1], "cst816")) {   /* cst816 <claimed> <id>: the variant letter (0 none), then identified */
        uint8_t id = (uint8_t) strtol(words[3], NULL, 0);
        printf("%d %d\n", board_io_cst816_variant(id), board_io_cst816_identified(words[2], id));
        return 0;
    }
    if (count > 5 && !strcmp(words[1], "gt911id")) {   /* gt911id b0 b1 b2 b3: the product number, -1 none */
        uint8_t id[4];
        for (int byte = 0; byte < 4; byte++) id[byte] = (uint8_t) strtol(words[2 + byte], NULL, 0);
        printf("%d\n", board_io_gt911_product(id));
        return 0;
    }
    if (count > 1 && !strcmp(words[1], "scale")) {   /* scale v from to */
        printf("%d\n", board_io_touch_scale((uint16_t) atoi(words[2]), atoi(words[3]), atoi(words[4])));
        return 0;
    }
    board_io_panel_kind_t carried[16];
    int carried_count = 0;
    for (int word = 2; count > 1 && !strcmp(words[1], "choose") && word < count && carried_count < 16; word++) {
        for (int kind = 0; kind < BOARD_IO_PANEL_KIND_COUNT; kind++) {
            if (!strcmp(words[word], board_io_panel_name((board_io_panel_kind_t) kind))) {
                carried[carried_count++] = (board_io_panel_kind_t) kind;
            }
        }
    }
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = 0;
        if (count > 1 && !strcmp(words[1], "choose")) {
            board_io_panel_kind_t kind;
            static const char *const CHOICES[] = {"own", "fallthrough", "refused"};
            board_io_lcd_choice_t choice = board_io_lcd_choice(line, carried, carried_count, &kind);
            printf("%s\t%s\n", CHOICES[choice], board_io_panel_name(kind));
            continue;
        }
        printf("%s\t%s\n", board_io_panel_name(board_io_panel_kind(line)),
               board_io_touch_name(board_io_touch_kind(line)));
    }
    return 0;
}
"""


def build(directory):
    source = Path(directory) / "driver.c"
    source.write_text(DRIVER)
    program = Path(directory) / "board_io_driver"
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", f"-I{COMPONENT / 'include'}", "-o", str(program),
                    str(source), str(COMPONENT / "board_io_select.c"), str(COMPONENT / "board_io_init.c"),
                    str(COMPONENT / "board_io_revision.c"), str(COMPONENT / "board_io_st7701.c")], check=True)
    return program


def classify(program, names, *mode):
    """{name: (panel family, touch family)}, or with `mode` ("choose", carried...) {name: (choice, family)}."""
    answer = subprocess.run([str(program), *mode], input="".join(f"{name}\n" for name in names),
                            capture_output=True, text=True, check=True).stdout.splitlines()
    return {name: tuple(line.split("\t")) for name, line in zip(names, answer)}


def choose(program, carried, names):
    return classify(program, names, "choose", *carried)
