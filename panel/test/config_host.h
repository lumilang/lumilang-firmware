/* What a host test of panel_config.c links besides it: include after panel_config.c. */
#pragma once
#include <stdio.h>
#include <stdlib.h>

void host_error_check_failed(esp_err_t result, const char *expression, const char *file, int line)
{
    fprintf(stderr, "%s:%d: %s = %d\n", file, line, expression, result);
    abort();
}

void screen_confirm_carry(const panel_config_t *before) { (void) before; }   /* screen_confirm.c's: no trial here */
