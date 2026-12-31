/* @req HW-165 @req HW-288. What reached dcs_panel.c's fake io, as the lines both of its host tests print. */
#pragma once

#include <stdint.h>
#include <stdio.h>

#include "epd_stub.h"

static unsigned s_last_ms;

static void say_wait(void)
{
    if (epd_stub_now_ms != s_last_ms) {
        printf("wait %u\n", epd_stub_now_ms - s_last_ms);
        s_last_ms = epd_stub_now_ms;
    }
}

/* "tx CC DD ..." into `line`, after the pause before it. */
static void wire_line(char *line, size_t size, int command, const uint8_t *data, size_t length)
{
    say_wait();
    int used = snprintf(line, size, "tx %02X", (unsigned) command);
    for (size_t index = 0; data && index < length && (size_t) used < size; index++) {
        used += snprintf(line + used, size - (size_t) used, " %02X", data[index]);
    }
    printf("%s\n", line);
}

static void on_color(int command, const void *color, size_t length)
{
    (void) color;
    say_wait();
    printf("color %02X bytes=%zu\n", (unsigned) command, length);
}
